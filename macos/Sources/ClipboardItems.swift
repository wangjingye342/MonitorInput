import Foundation
import Darwin

enum ClipboardKind: Int32, CaseIterable {
    case image = 1, text = 2, files = 4
}

// Only the receiver and a background cleanup task touch the on-disk cache.
// All writes and deletions are relative to private, no-follow directory FDs.
struct ClipboardCache {
    private typealias Failure = ClipboardContent.Failure
    private static let marker = "cn.monitorinput.switcher.batch"
    private let root: URL

    init(parent: URL = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]) {
        root = parent.appendingPathComponent(ClipboardContent.cacheName, isDirectory: true)
    }

    struct Batch {
        let id: String
        let urls: [URL]
    }
    private struct Record: Codable {
        let name: String
        let inode: UInt64
        let size: Int64
        let seconds: Int
        let nanos: Int
        init(_ name: String, _ file: stat) {
            self.name = name
            inode = UInt64(file.st_ino)
            size = file.st_size
            seconds = Int(file.st_mtimespec.tv_sec)
            nanos = Int(file.st_mtimespec.tv_nsec)
        }
    }
    private struct Manifest: Codable {
        let id: String
        let files: [Record]
        let staging: Bool? // absent in older completed batches
    }

    private func directory(_ path: String, relativeTo parent: Int32 = AT_FDCWD) throws -> Int32 {
        let fd = openat(parent, ClipboardContent.localPath(path), O_RDONLY | O_DIRECTORY | O_NOFOLLOW_ANY | O_CLOEXEC)
        guard fd >= 0 else { throw Failure.invalid() }
        var info = stat(), volume = statfs()
        guard fstat(fd, &info) == 0, info.st_uid == geteuid(), info.st_mode & 0o077 == 0,
              fstatfs(fd, &volume) == 0, volume.f_flags & UInt32(MNT_LOCAL) != 0 else {
            close(fd)
            throw Failure.invalid()
        }
        return fd
    }

    private func setAttribute(_ fd: Int32, _ name: String, _ data: Data, replacing: Bool = false) throws {
        let ok = data.withUnsafeBytes { (buffer: UnsafeRawBufferPointer) in
            fsetxattr(fd, name, buffer.baseAddress, buffer.count, 0, replacing ? XATTR_REPLACE : XATTR_CREATE)
        }
        guard ok == 0 else { throw Failure.invalid() }
    }

    // Enumerate through the verified directory descriptor, never through a
    // URL which could have been replaced with a symlink during a scan.
    private func children(_ fd: Int32) throws -> [String] {
        let copy = dup(fd)
        guard copy >= 0 else { throw Failure.invalid() }
        guard let stream = fdopendir(copy) else {
            close(copy)
            throw Failure.invalid()
        }
        defer { closedir(stream) }
        var result = [String]()
        while true {
            errno = 0
            guard let item = readdir(stream) else {
                if errno != 0 { throw Failure.invalid() }
                return result
            }
            let name = withUnsafeBytes(of: &item.pointee.d_name) {
                String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self)
            }
            if name != "." && name != ".." { result.append(name) }
        }
    }

    static let budget = 4 * 1024 * 1024 * 1024
    static let reserve = 512 * 1024 * 1024
    private func checkSpace(_ fd: Int32, required: Int) throws {
        var volume = statfs()
        guard fstatfs(fd, &volume) == 0,
              volume.f_bsize > 0,
              UInt64(clamping: volume.f_bavail) >= UInt64(Self.reserve + required + Int(volume.f_bsize) - 1) / UInt64(volume.f_bsize)
        else { throw Failure.noSpace }
        // One serial receive worker. Include unfinished batches, even if
        // the app exited before the periodic cleanup could remove them.
        var remaining = Self.budget - required
        for id in try children(fd) where UUID(uuidString: id)?.uuidString == id {
            guard let folder = try? directory(id, relativeTo: fd) else { continue }
            defer { close(folder) }
            for name in try children(folder) {
                var file = stat()
                guard fstatat(folder, name, &file, AT_SYMLINK_NOFOLLOW) == 0,
                      file.st_mode & mode_t(S_IFMT) == mode_t(S_IFREG) else { continue }
                guard file.st_size <= remaining else { throw Failure.noSpace }
                remaining -= Int(file.st_size)
            }
        }
    }

    // The same transaction handles ordinary batches and streaming writes.
    // Receivers never expose file URLs until every file is complete.
    final class Writer {
        private struct Target {
            let name: String
            let size: Int
            let fd: Int32
            var position = 0
        }
        private let cache: ClipboardCache
        private let parent: Int32
        private let id: String
        private let dir: Int32
        private var files = [Target]()
        private var done = false

        fileprivate init(_ cache: ClipboardCache, parent: Int32, id: String, dir: Int32) {
            self.cache = cache
            self.parent = parent
            self.id = id
            self.dir = dir
        }

        deinit {
            for file in files {
                if !done {
                    var original = stat(), candidate = stat()
                    if fstat(file.fd, &original) == 0,
                       fstatat(dir, file.name, &candidate, AT_SYMLINK_NOFOLLOW) == 0,
                       original.st_dev == candidate.st_dev, original.st_ino == candidate.st_ino {
                        _ = unlinkat(dir, file.name, 0)
                    }
                }
                close(file.fd)
            }
            close(dir)
            if !done { _ = unlinkat(parent, id, AT_REMOVEDIR) }
            close(parent)
        }

        fileprivate func prepare(_ entries: [ClipboardContent.Entry]) throws {
            let stamp = String(Int(Date().timeIntervalSince1970), radix: 16)
            for entry in entries {
                let fd = openat(dir, entry.name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0o600)
                guard fd >= 0 else { throw Failure.invalid() }
                files.append(Target(name: entry.name, size: entry.range.count, fd: fd))
                // Preserve Gatekeeper checks when pasted elsewhere. Never
                // inherit execute bits or open the received file in an app.
                try cache.setAttribute(fd, "com.apple.quarantine", Data("0081;\(stamp);MonitorInput;\(id)".utf8))
            }
            // Persist ownership before the first payload byte. A power loss
            // during a transfer cannot strand an unmarked multi-GB file.
            try record(staging: true)
        }

        private func record(staging: Bool) throws {
            var records = [Record]()
            for file in files {
                var info = stat(), path = stat()
                guard fstat(file.fd, &info) == 0, info.st_nlink == 1,
                      fstatat(dir, file.name, &path, AT_SYMLINK_NOFOLLOW) == 0,
                      info.st_dev == path.st_dev, info.st_ino == path.st_ino,
                      info.st_size == file.position, staging || file.position == file.size else { throw Failure.invalid() }
                if staging { info.st_size = Int64(file.size) }
                records.append(Record(file.name, info))
            }
            let manifest = Manifest(id: id, files: records, staging: staging)
            try cache.setAttribute(dir, ClipboardCache.marker, JSONEncoder().encode(manifest), replacing: !staging)
        }

        func append(index: Int, offset: Int, bytes: UnsafeRawBufferPointer) throws {
            guard !done, files.indices.contains(index), offset == files[index].position,
                  bytes.count <= files[index].size - offset, let start = bytes.baseAddress else { throw Failure.invalid() }
            var pos = 0
            while pos < bytes.count {
                let n = Darwin.write(files[index].fd, start.advanced(by: pos), bytes.count - pos)
                if n < 0 && errno == EINTR { continue }
                if n < 0 && errno == ENOSPC { throw Failure.noSpace }
                guard n > 0 else { throw Failure.invalid() }
                pos += n
            }
            files[index].position += pos
        }

        func finish() throws -> Batch {
            guard !done else { throw Failure.invalid() }
            try record(staging: false)
            let folder = cache.root.appendingPathComponent(id, isDirectory: true)
            done = true
            return Batch(id: id, urls: files.map { folder.appendingPathComponent($0.name, isDirectory: false) })
        }
    }

    private func begin(_ entries: [ClipboardContent.Entry]) throws -> Writer {
        guard mkdir(ClipboardContent.localPath(root.path), 0o700) == 0 || errno == EEXIST else { throw Failure.invalid() }
        let parent = try directory(root.path)
        let id = UUID().uuidString
        let dir: Int32
        do {
            try checkSpace(parent, required: entries.reduce(0) { $0 + $1.range.count })
            guard mkdirat(parent, id, 0o700) == 0 else { throw Failure.invalid() }
            do { dir = try directory(id, relativeTo: parent) }
            catch {
                _ = unlinkat(parent, id, AT_REMOVEDIR)
                throw error
            }
        } catch {
            close(parent)
            throw error
        }
        let writer = Writer(self, parent: parent, id: id, dir: dir)
        try writer.prepare(entries)
        return writer
    }

    func begin(manifest: Data) throws -> Writer {
        try begin(ClipboardContent.parse(manifest, limit: 4 + 32 * 246, manifestOnly: true))
    }

    func receive(_ data: Data, limit: Int, current: () -> Bool = { true }) throws -> Batch {
        let entries = try ClipboardContent.parse(data, limit: limit)
        guard current() else { throw Failure.invalid() }
        let writer = try begin(entries)
        try data.withUnsafeBytes { (buffer: UnsafeRawBufferPointer) in
            for (index, entry) in entries.enumerated() {
                var pos = 0
                let start = entry.range.lowerBound - data.startIndex
                while pos < entry.range.count {
                    guard current() else { throw Failure.invalid() }
                    let end = min(entry.range.count, pos + 1024 * 1024)
                    let bytes = UnsafeRawBufferPointer(rebasing: buffer[(start + pos)..<(start + end)])
                    try writer.append(index: index, offset: pos, bytes: bytes)
                    pos = end
                }
            }
        }
        guard current() else { throw Failure.invalid() }
        return try writer.finish()
    }

    func discard(_ batch: Batch) { remove(batch.id, before: .distantFuture) }

    func cleanup(now: Date = Date()) {
        guard let fd = try? directory(root.path) else { return }
        defer { close(fd) }
        let cutoff = now.addingTimeInterval(-24 * 3600)
        for id in (try? children(fd)) ?? [] {
            remove(id, before: cutoff)
        }
    }

    private func remove(_ id: String, before cutoff: Date) {
        guard UUID(uuidString: id)?.uuidString == id, let parent = try? directory(root.path) else { return }
        defer { close(parent) }
        guard let dir = try? directory(id, relativeTo: parent) else { return }
        defer { close(dir) }
        var folder = stat()
        guard fstat(dir, &folder) == 0, Double(folder.st_birthtimespec.tv_sec) < cutoff.timeIntervalSince1970
        else { return }
        var bytes = Data(count: 32 * 1024)
        let count = bytes.withUnsafeMutableBytes { (buffer: UnsafeMutableRawBufferPointer) in
            fgetxattr(dir, Self.marker, buffer.baseAddress, buffer.count, 0, 0)
        }
        guard count > 0, count <= bytes.count,
              let manifest = try? JSONDecoder().decode(Manifest.self, from: bytes.prefix(count)),
              manifest.id == id, (1...32).contains(manifest.files.count) else { return }
        for entry in manifest.files {
            var info = stat()
            guard ClipboardContent.validName(entry.name),
                  fstatat(dir, entry.name, &info, AT_SYMLINK_NOFOLLOW) == 0,
                  info.st_mode & mode_t(S_IFMT) == mode_t(S_IFREG), info.st_uid == geteuid(),
                  info.st_nlink == 1, info.st_ino == entry.inode else { continue }
            if manifest.staging == true {
                // Unpublished partials have no final mtime. Require the same
                // inode, planned length bound and an expired write timestamp.
                guard info.st_size <= entry.size,
                      Double(info.st_mtimespec.tv_sec) < cutoff.timeIntervalSince1970 else { continue }
            } else {
                guard info.st_size == entry.size, info.st_mtimespec.tv_sec == entry.seconds,
                      info.st_mtimespec.tv_nsec == entry.nanos else { continue }
            }
            _ = unlinkat(dir, entry.name, 0)
        }
        // Non-empty directories are deliberately left alone.
        _ = unlinkat(parent, id, AT_REMOVEDIR)
    }
}

enum ClipboardContent {
    enum Failure: Error {
        case rejected(line: Int, code: Int32), tooLarge, batchLimit, unavailable, noSpace
        case permissionDenied, missing, notDownloaded, changed, unsupportedFile
        static func invalid(line: Int = #line) -> Failure { .rejected(line: line, code: errno) }

        static func sourceError(_ code: Int32 = errno) -> Failure {
            switch code {
            case EACCES, EPERM: return .permissionDenied
            case ENOENT, ENOTDIR: return .missing
            case ELOOP, EISDIR: return .unsupportedFile
            default: return .unavailable
            }
        }
    }

    // Foundation can abbreviate /private/var and /private/tmp on a pasteboard
    // round trip. Expand only these system aliases before O_NOFOLLOW_ANY.
    static func localPath(_ path: String) -> String {
        if path.hasPrefix("/var/") || path.hasPrefix("/tmp/") { return "/private" + path }
        return path
    }
    static let maxText = 1024 * 1024

    static func text(_ data: Data) throws -> Data {
        guard !data.isEmpty, !data.contains(0) else { throw Failure.invalid() }
        guard data.count <= maxText else { throw Failure.tooLarge }
        guard let value = String(data: data, encoding: .utf8) else { throw Failure.invalid() }
        return Data(value.replacingOccurrences(of: "\r\n", with: "\n")
            .replacingOccurrences(of: "\r", with: "\n").utf8)
    }

    static func validName(_ name: String) -> Bool {
        let forbidden = CharacterSet(charactersIn: "/\\:*?\"<>|").union(.controlCharacters)
        guard (1...240).contains(name.utf8.count), !name.hasSuffix("."), !name.hasSuffix(" "),
              name.rangeOfCharacter(from: forbidden) == nil else { return false }
        let shortcuts = ["lnk","url","webloc","inetloc","website","alias","desktop","scf","library-ms","search-ms"]
        if let dot = name.lastIndex(of: "."), shortcuts.contains(name[name.index(after: dot)...].lowercased()) {
            return false
        }
        let stem = name.prefix { $0 != "." }.trimmingCharacters(in: .whitespaces).uppercased()
        if ["CON","PRN","AUX","NUL","CONIN$","CONOUT$","CLOCK$"].contains(stem) { return false }
        if stem.count == 4, stem.hasPrefix("COM") || stem.hasPrefix("LPT"),
           let digit = stem.last, "0123456789¹²³".contains(digit) { return false }
        return true
    }

    static let cacheName = "cn.monitorinput.switcher.Clipboard"

    // Only accept explicit local file URLs. Never follow an alias, a cloud
    // placeholder or a temporary file reference published by another sync app.
    static func fileURL(_ bytes: Data) -> URL? {
        guard bytes.count <= 4096, let raw = String(data: bytes, encoding: .utf8),
              raw.hasPrefix("file:///"), !raw.lowercased().contains("%2f"),
              let parts = URLComponents(string: raw), parts.query == nil, parts.fragment == nil,
              parts.path.rangeOfCharacter(from: .controlCharacters) == nil else { return nil }
        let path = parts.path.dropFirst().split(separator: "/", omittingEmptySubsequences: false)
        guard let name = path.last, validName(String(name)),
              !["net","network","dev"].contains(path.first?.lowercased() ?? ""),
              !path.contains(where: { $0.isEmpty || $0 == "." || $0 == ".." }) else { return nil }
        for component in path.dropLast() {
            let folder = component.lowercased()
            if folder == cacheName.lowercased() || folder.contains("wetype") ||
               folder.contains("logioptions") || folder.contains("logiopt") ||
               folder.contains("logitech") || folder == "flow" { return nil }
        }
        return URL(fileURLWithPath: parts.path, isDirectory: false)
    }

    // A downloaded attachment can have a second hard link in a chat cache.
    // Both names refer to the same bytes. Only relax the link count for
    // read-only sources owned by this user. Cache publication and cleanup
    // still require an exclusive single-link file.
    private static func validateSource(_ info: stat) throws {
        guard info.st_mode & mode_t(S_IFMT) == mode_t(S_IFREG), info.st_size >= 0
        else { throw Failure.unsupportedFile }
        guard info.st_flags & UInt32(SF_DATALESS) == 0 else { throw Failure.notDownloaded }
        guard info.st_nlink > 0 else { throw Failure.changed }
        guard info.st_nlink == 1 || info.st_uid == geteuid() else { throw Failure.unsupportedFile }
    }

    private static func checkSource(_ fd: Int32, against expected: stat) throws -> stat {
        var actual = stat()
        guard fstat(fd, &actual) == 0 else { throw Failure.sourceError() }
        try validateSource(actual)
        guard actual.st_dev == expected.st_dev, actual.st_ino == expected.st_ino,
              actual.st_nlink == expected.st_nlink, actual.st_size == expected.st_size,
              actual.st_mtimespec.tv_sec == expected.st_mtimespec.tv_sec,
              actual.st_mtimespec.tv_nsec == expected.st_mtimespec.tv_nsec,
              actual.st_ctimespec.tv_sec == expected.st_ctimespec.tv_sec,
              actual.st_ctimespec.tv_nsec == expected.st_ctimespec.tv_nsec
        else { throw Failure.changed }
        return actual
    }

    private static func openLocal(_ url: URL) throws -> (Int32, stat) {
        var before = stat(), volume = statfs()
        let path = localPath(url.path)
        guard url.isFileURL else { throw Failure.unsupportedFile }
        guard lstat(path, &before) == 0 else { throw Failure.sourceError() }
        try validateSource(before)
        guard statfs(path, &volume) == 0 else { throw Failure.sourceError() }
        guard volume.f_flags & UInt32(MNT_LOCAL) != 0 else { throw Failure.unsupportedFile }
        // A Finder alias can itself be a POSIX regular file.
        let alias: Bool?
        do {
            alias = try url.resourceValues(forKeys: [.isAliasFileKey]).isAliasFile
        } catch {
            let failure = error as NSError
            if failure.domain == NSCocoaErrorDomain {
                if failure.code == CocoaError.Code.fileReadNoPermission.rawValue { throw Failure.permissionDenied }
                if failure.code == CocoaError.Code.fileReadNoSuchFile.rawValue { throw Failure.missing }
            }
            let cause = failure.userInfo[NSUnderlyingErrorKey] as? NSError ?? failure
            if cause.domain == NSPOSIXErrorDomain { throw Failure.sourceError(Int32(cause.code)) }
            throw Failure.unavailable
        }
        guard alias != true else { throw Failure.unsupportedFile }
        let fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW_ANY)
        guard fd >= 0 else { throw Failure.sourceError() }
        do {
            let opened = try checkSource(fd, against: before)
            guard fstatfs(fd, &volume) == 0 else { throw Failure.sourceError() }
            guard volume.f_flags & UInt32(MNT_LOCAL) != 0 else { throw Failure.unsupportedFile }
            return (fd, opened)
        } catch {
            close(fd)
            throw error
        }
    }

    static let automaticLimit = 50 * 1024 * 1024
    static let maximumBatch = 2 * 1024 * 1024 * 1024

    // Inspect the whole selection first. No file content is read, buffered
    // or sent while waiting for the user to answer a large-batch prompt.
    final class Outgoing {
        // Preserve the actual pasteboard URL and any access handed to us
        // with it. Ordinary URLs can be readable without a security scope.
        // Release acquired scopes even if a later file fails preflight.
        private final class Access {
            let url: URL
            private let acquired: Bool

            init(_ url: URL) {
                self.url = url
                acquired = url.startAccessingSecurityScopedResource()
            }
            deinit {
                if acquired { url.stopAccessingSecurityScopedResource() }
            }
        }
        private struct File {
            let access: Access
            let info: stat
            let header: Range<Int>
        }
        let manifest: Data
        let size: Int
        private let files: [File]
        private var fd: Int32 = -1
        private var activeIndex = -1
        private var position = 0

        init(_ urls: [URL], current: () -> Bool = { true }) throws {
            guard (1...32).contains(urls.count) else { throw Failure.batchLimit }
            var entries = [File](), header = Data(), names = Set<String>()
            var total = 0
            func append(_ value: Int, bytes: Int) {
                for shift in (0..<bytes).reversed() {
                    header.append(UInt8(truncatingIfNeeded: value >> (8 * shift)))
                }
            }
            append(urls.count, bytes: 4)
            for url in urls {
                let name = url.lastPathComponent.precomposedStringWithCanonicalMapping
                guard current(), ClipboardContent.fileURL(Data(url.absoluteString.utf8)) != nil,
                      ClipboardContent.validName(name), names.insert(name.uppercased()).inserted
                else { throw Failure.invalid() }
                let access = Access(url)
                let (handle, file) = try ClipboardContent.openLocal(access.url)
                close(handle)
                let length = Int(file.st_size)
                guard length <= ClipboardContent.maximumBatch - total else { throw Failure.batchLimit }
                total += length
                let start = header.count
                append(name.utf8.count, bytes: 2)
                append(length, bytes: 4)
                header.append(contentsOf: name.utf8)
                entries.append(File(access: access, info: file, header: start..<header.count))
            }
            files = entries
            manifest = header
            size = total
        }

        deinit { if fd >= 0 { close(fd) } }

        // Reopen after confirmation. Refuse replacements, truncation or
        // modifications between the initial metadata snapshot and each read.
        func read(index: Int, offset: Int, into buffer: UnsafeMutableRawBufferPointer) throws {
            guard files.indices.contains(index), offset >= 0, !buffer.isEmpty,
                  let start = buffer.baseAddress else { throw Failure.invalid() }
            let file = files[index]
            if fd < 0 {
                guard offset == 0, index > activeIndex else { throw Failure.invalid() }
                do {
                    fd = try ClipboardContent.openLocal(file.access.url).0
                } catch Failure.missing { throw Failure.changed }
                activeIndex = index
                position = 0
            }
            guard activeIndex == index, position == offset, buffer.count <= Int(file.info.st_size) - offset
            else { throw Failure.invalid() }
            _ = try ClipboardContent.checkSource(fd, against: file.info)
            var pos = 0
            while pos < buffer.count {
                let n = Darwin.read(fd, start.advanced(by: pos), buffer.count - pos)
                if n < 0 && errno == EINTR { continue }
                if n < 0 { throw Failure.sourceError() }
                guard n > 0 else { throw Failure.changed }
                pos += n
            }
            _ = try ClipboardContent.checkSource(fd, against: file.info)
            position += pos
            if position == file.info.st_size {
                close(fd)
                fd = -1
            }
        }

        // Retain MIF1 compatibility for bounded small batches.
        func pack(limit: Int, current: () -> Bool = { true }) throws -> Data {
            let length = manifest.count + size
            guard length <= min(limit, ClipboardContent.automaticLimit) else { throw Failure.tooLarge }
            var result = Data(capacity: length)
            result.append(manifest.prefix(4))
            for (index, file) in files.enumerated() {
                guard current() else { throw Failure.invalid() }
                result.append(manifest[file.header])
                let start = result.count
                let size = Int(file.info.st_size)
                result.count += size
                try result.withUnsafeMutableBytes { (buffer: UnsafeMutableRawBufferPointer) in
                    var pos = 0
                    while pos < size {
                        guard current() else { throw Failure.invalid() }
                        let end = min(size, pos + 1024 * 1024)
                        let slice = UnsafeMutableRawBufferPointer(rebasing: buffer[(start + pos)..<(start + end)])
                        try read(index: index, offset: pos, into: slice)
                        pos = end
                    }
                }
            }
            return result
        }
    }

    struct Entry {
        let name: String
        let range: Range<Int>
    }

    static func parse(_ bytes: Data, limit: Int, manifestOnly: Bool = false) throws -> [Entry] {
        guard bytes.count <= min(limit, 50 * 1024 * 1024) else { throw Failure.tooLarge }
        var index = bytes.startIndex
        func take(_ count: Int) throws -> Range<Int> {
            guard count <= bytes.endIndex - index else { throw Failure.invalid() }
            defer { index += count }
            return index..<(index + count)
        }
        func number(_ count: Int) throws -> Int {
            let range = try take(count)
            return bytes[range].reduce(0) { ($0 << 8) | Int($1) }
        }
        let count = try number(4)
        guard (1...32).contains(count) else { throw Failure.invalid() }
        var entries = [Entry](), names = Set<String>(), remaining = maximumBatch
        for _ in 0..<count {
            let nameSize = try number(2), size = try number(4)
            guard (1...240).contains(nameSize),
                  let name = String(data: bytes[try take(nameSize)], encoding: .utf8),
                  validName(name), names.insert(name.uppercased()).inserted else { throw Failure.invalid() }
            guard size <= remaining else { throw Failure.batchLimit }
            remaining -= size
            // A manifest specifies lengths only, without interleaved data.
            let range = manifestOnly ? (0..<size) : try take(size)
            entries.append(Entry(name: name, range: range))
        }
        guard index == bytes.endIndex else { throw Failure.invalid() }
        return entries
    }
}
