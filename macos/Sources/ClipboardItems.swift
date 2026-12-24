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

    private func setAttribute(_ fd: Int32, _ name: String, _ data: Data) throws {
        let ok = data.withUnsafeBytes { (buffer: UnsafeRawBufferPointer) in
            fsetxattr(fd, name, buffer.baseAddress, buffer.count, 0, XATTR_CREATE)
        }
        guard ok == 0 else { throw Failure.invalid() }
    }

    func receive(_ data: Data, limit: Int, current: () -> Bool = { true }) throws -> Batch {
        let entries = try ClipboardContent.parse(data, limit: limit)
        guard current(), mkdir(ClipboardContent.localPath(root.path), 0o700) == 0 || errno == EEXIST else { throw Failure.invalid() }
        let parent = try directory(root.path)
        defer { close(parent) }
        let id = UUID().uuidString
        guard mkdirat(parent, id, 0o700) == 0 else { throw Failure.invalid() }
        var done = false
        defer { if !done { _ = unlinkat(parent, id, AT_REMOVEDIR) } }
        let dir = try directory(id, relativeTo: parent)
        var names = [String](), files = [Record]()
        defer {
            if !done { for name in names { _ = unlinkat(dir, name, 0) } }
            close(dir)
        }
        for entry in entries {
            guard current() else { throw Failure.invalid() }
            let fd = openat(dir, entry.name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0o600)
            guard fd >= 0 else { throw Failure.invalid() }
            defer { close(fd) }
            names.append(entry.name)
            // Preserve Gatekeeper's downloaded-file checks even when pasted
            // elsewhere. Never inherit execute bits or open the received file.
            let stamp = String(Int(Date().timeIntervalSince1970), radix: 16)
            try setAttribute(fd, "com.apple.quarantine", Data("0081;\(stamp);MonitorInput;\(id)".utf8))
            try data.withUnsafeBytes { (buffer: UnsafeRawBufferPointer) in
                var pos = entry.range.lowerBound - data.startIndex
                let end = pos + entry.range.count
                while pos < end {
                    guard current() else { throw Failure.invalid() }
                    let n = Darwin.write(fd, buffer.baseAddress!.advanced(by: pos), min(1024 * 1024, end - pos))
                    if n < 0 && errno == EINTR { continue }
                    guard n > 0 else { throw Failure.invalid() }
                    pos += n
                }
            }
            var info = stat()
            guard fstat(fd, &info) == 0, info.st_size == entry.range.count else { throw Failure.invalid() }
            files.append(Record(entry.name, info))
        }
        try setAttribute(dir, Self.marker, JSONEncoder().encode(Manifest(id: id, files: files)))
        guard current() else { throw Failure.invalid() }
        let folder = root.appendingPathComponent(id, isDirectory: true)
        done = true
        return Batch(id: id, urls: names.map { folder.appendingPathComponent($0, isDirectory: false) })
    }

    func discard(_ batch: Batch) { remove(batch.id, before: .distantFuture) }

    func cleanup(now: Date = Date()) {
        guard let fd = try? directory(root.path) else { return }
        defer { close(fd) }
        let cutoff = now.addingTimeInterval(-24 * 3600)
        for id in (try? FileManager.default.contentsOfDirectory(atPath: root.path)) ?? [] {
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
                  info.st_nlink == 1, info.st_ino == entry.inode, info.st_size == entry.size,
                  info.st_mtimespec.tv_sec == entry.seconds, info.st_mtimespec.tv_nsec == entry.nanos
            else { continue }
            _ = unlinkat(dir, entry.name, 0)
        }
        // Non-empty directories are deliberately left alone.
        _ = unlinkat(parent, id, AT_REMOVEDIR)
    }
}

enum ClipboardContent {
    enum Failure: Error {
        case rejected(line: Int, code: Int32), tooLarge
        static func invalid(line: Int = #line) -> Failure { .rejected(line: line, code: errno) }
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

    private static func regular(_ info: stat) -> Bool {
        (info.st_mode & mode_t(S_IFMT)) == mode_t(S_IFREG) &&
            info.st_nlink == 1 && info.st_flags & UInt32(SF_DATALESS) == 0
    }

    private static func openLocal(_ url: URL) throws -> (Int32, stat) {
        var before = stat(), after = stat(), volume = statfs()
        let path = localPath(url.path)
        guard url.isFileURL, lstat(path, &before) == 0, regular(before),
              statfs(path, &volume) == 0, volume.f_flags & UInt32(MNT_LOCAL) != 0,
              let values = try? url.resourceValues(forKeys: [.isAliasFileKey, .isRegularFileKey]),
              values.isAliasFile != true, values.isRegularFile == true else { throw Failure.invalid() }
        let fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW_ANY)
        guard fd >= 0 else { throw Failure.invalid() }
        guard fstat(fd, &after) == 0, regular(after), before.st_dev == after.st_dev,
              before.st_ino == after.st_ino, after.st_size >= 0,
              fstatfs(fd, &volume) == 0, volume.f_flags & UInt32(MNT_LOCAL) != 0 else {
            close(fd)
            throw Failure.invalid()
        }
        return (fd, after)
    }

    static func pack(_ urls: [URL], limit: Int, current: () -> Bool = { true }) throws -> Data {
        guard (1...32).contains(urls.count), limit <= 50 * 1024 * 1024 else { throw Failure.invalid() }
        var result = Data(), names = Set<String>()
        func append(_ value: Int, bytes: Int) {
            for shift in (0..<bytes).reversed() {
                result.append(UInt8(truncatingIfNeeded: value >> (8 * shift)))
            }
        }
        append(urls.count, bytes: 4)
        for url in urls {
            let name = url.lastPathComponent.precomposedStringWithCanonicalMapping
            guard current(), fileURL(Data(url.absoluteString.utf8)) != nil,
                  validName(name), names.insert(name.uppercased()).inserted else { throw Failure.invalid() }
            let (fd, file) = try openLocal(url)
            defer { close(fd) }
            let length = Int(file.st_size)
            guard length <= limit - result.count - 6 - name.utf8.count else { throw Failure.tooLarge }
            append(name.utf8.count, bytes: 2)
            append(length, bytes: 4)
            result.append(contentsOf: name.utf8)
            let offset = result.count
            result.count += length
            try result.withUnsafeMutableBytes { (buffer: UnsafeMutableRawBufferPointer) in
                var pos = 0
                while pos < length {
                    guard current() else { throw Failure.invalid() }
                    let n = Darwin.read(fd, buffer.baseAddress!.advanced(by: offset + pos),
                                        min(1024 * 1024, length - pos))
                    if n < 0 && errno == EINTR { continue }
                    guard n > 0 else { throw Failure.invalid() }
                    pos += n
                }
            }
            var final = stat()
            guard fstat(fd, &final) == 0, regular(final), final.st_size == file.st_size,
                  final.st_mtimespec.tv_sec == file.st_mtimespec.tv_sec,
                  final.st_mtimespec.tv_nsec == file.st_mtimespec.tv_nsec else { throw Failure.invalid() }
        }
        return result
    }

    struct Entry {
        let name: String
        let range: Range<Int>
    }

    static func parse(_ bytes: Data, limit: Int) throws -> [Entry] {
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
        var entries = [Entry](), names = Set<String>()
        for _ in 0..<count {
            let nameSize = try number(2), size = try number(4)
            guard (1...240).contains(nameSize),
                  let name = String(data: bytes[try take(nameSize)], encoding: .utf8),
                  validName(name), names.insert(name.uppercased()).inserted else { throw Failure.invalid() }
            entries.append(Entry(name: name, range: try take(size)))
        }
        guard index == bytes.endIndex else { throw Failure.invalid() }
        return entries
    }
}
