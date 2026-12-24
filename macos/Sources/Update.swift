// Check the GitHub release API first. A rate limit or a bad response can
// still be resolved through the repository's public latest-release redirect.
import Foundation
import CryptoKit

enum Update {
    static let repo = "wangjingye342/MonitorInput"
    static let api = URL(string: "https://api.github.com/repos/\(repo)/releases/latest")!
    static let latest = URL(string: "https://github.com/\(repo)/releases/latest")!
    static let client = Client()

    struct Failed: LocalizedError {
        let message: String
        var errorDescription: String? { message }
    }

    struct Info {
        let version: String
        var tag: String { "v" + version }
        var filename: String { "MonitorInput-\(version).zip" }
        private var base: String { "https://github.com/\(repo)/releases/download/\(tag)/" }
        var zip: URL { URL(string: base + filename)! }
        var checksums: URL { URL(string: base + "SHA256SUMS.txt")! }

        init?(tag: String) {
            guard tag.first == "v" else { return nil }
            let parts = tag.dropFirst().split(separator: ".", omittingEmptySubsequences: false)
            guard parts.count == 3, parts.allSatisfy({ part in
                (1...9).contains(part.utf8.count) && (part == "0" || part.first != "0")
                    && part.utf8.allSatisfy { (48...57).contains($0) }
            }) else { return nil }
            version = String(tag.dropFirst())
        }
    }

    static var currentVersion: String {
        (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String) ?? "0"
    }

    static func compare(_ a: String, _ b: String) -> Int {
        let pa = a.split(separator: ".").map { Int($0) ?? 0 }
        let pb = b.split(separator: ".").map { Int($0) ?? 0 }
        for i in 0..<max(pa.count, pb.count) {
            let x = i < pa.count ? pa[i] : 0
            let y = i < pb.count ? pb[i] : 0
            if x != y { return x > y ? 1 : -1 }
        }
        return 0
    }

    // Inspect each Location ourselves, including the asset CDN handoff.
    private final class DirectOnly: NSObject, URLSessionTaskDelegate {
        func urlSession(_ session: URLSession, task: URLSessionTask,
                        willPerformHTTPRedirection response: HTTPURLResponse,
                        newRequest request: URLRequest,
                        completionHandler: @escaping (URLRequest?) -> Void) {
            completionHandler(nil)
        }
    }

    private static let session: URLSession = {
        let config = URLSessionConfiguration.ephemeral
        config.httpShouldSetCookies = false
        config.urlCache = nil
        config.timeoutIntervalForResource = 60
        return URLSession(configuration: config, delegate: DirectOnly(), delegateQueue: nil)
    }()

    typealias Reply = (data: Data, response: HTTPURLResponse)
    typealias Fetch = (URLRequest, Int) async throws -> Reply

    static func fetch(_ request: URLRequest, limit: Int) async throws -> Reply {
        // Read the original status and Location even on a bodyless redirect.
        if request.url?.host == "github.com" || request.url == api {
            let (stream, response) = try await session.bytes(for: request)
            defer { stream.task.cancel() }
            guard let http = response as? HTTPURLResponse else { throw invalidResponse }
            guard http.statusCode == 200 else { return (Data(), http) }
            var data = Data()
            for try await byte in stream {
                guard data.count < limit else { throw invalidResponse }
                data.append(byte)
            }
            return (data, http)
        }
        // Download CDN assets to disk and bound their size before reading.
        let (file, response) = try await session.download(for: request)
        defer { try? FileManager.default.removeItem(at: file) }
        guard let http = response as? HTTPURLResponse else { throw invalidResponse }
        guard http.statusCode == 200 else { return (Data(), http) }
        let size = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize
        guard let size, size > 0, size <= limit else { throw invalidResponse }
        return (try Data(contentsOf: file), http)
    }

    private static let invalidResponse = Failed(message: "GitHub 返回的更新信息无效，请稍后重试。")
    private static let invalidChecksum = Failed(message: "更新包校验失败，已停止安装。请稍后重试。")

    final class Client {
        private let defaults: UserDefaults
        private let now: () -> Date
        private let transport: Fetch
        private let pausedUntil = "Update.GitHubAPIRetryDate"
        private let redirects = [301, 302, 303, 307, 308]

        init(defaults: UserDefaults = .standard, now: @escaping () -> Date = Date.init,
             transport: @escaping Fetch = Update.fetch) {
            self.defaults = defaults
            self.now = now
            self.transport = transport
        }

        private func get(_ url: URL, limit: Int) async throws -> Reply {
            var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData,
                                     timeoutInterval: url == api ? 8 : 20)
            request.setValue("MonitorInput/\(currentVersion)", forHTTPHeaderField: "User-Agent")
            if url == api { request.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept") }
            let reply = try await transport(request, limit)
            guard reply.response.url == url, reply.data.count <= limit else { throw invalidResponse }
            return reply
        }

        private func pauseAPI(_ response: HTTPURLResponse) {
            let start = now().timeIntervalSince1970
            var until = Double(response.value(forHTTPHeaderField: "X-RateLimit-Reset") ?? "") ?? 0
            if let retry = response.value(forHTTPHeaderField: "Retry-After") {
                if let seconds = Int(retry), seconds >= 0 {
                    until = max(until, start + Double(seconds))
                } else {
                    let format = DateFormatter()
                    format.locale = Locale(identifier: "en_US_POSIX")
                    format.timeZone = TimeZone(secondsFromGMT: 0)
                    format.dateFormat = "EEE, dd MMM yyyy HH:mm:ss zzz"
                    if let date = format.date(from: retry) { until = max(until, date.timeIntervalSince1970) }
                }
            }
            defaults.set(until > start ? min(until, start + 86400) : start + 60, forKey: pausedUntil)
        }

        private struct Release: Decodable {
            let tag_name: String
            let draft, prerelease: Bool
            let assets: [Asset]
            struct Asset: Decodable { let name: String }
        }

        private func discover() async throws -> Info {
            if defaults.double(forKey: pausedUntil) <= now().timeIntervalSince1970,
               let result = try? await get(api, limit: 1_048_576) {
                switch result.response.statusCode {
                case 403, 429: pauseAPI(result.response)
                case 200:
                    if let release = try? JSONDecoder().decode(Release.self, from: result.data),
                       !release.draft, !release.prerelease, let info = Info(tag: release.tag_name),
                       release.assets.contains(where: { $0.name == info.filename }),
                       release.assets.contains(where: { $0.name == "SHA256SUMS.txt" }) {
                        return info
                    }
                default: break
                }
            }
            try Task.checkCancellation()
            let (_, response) = try await get(latest, limit: 65_536)
            let path = "/\(repo)/releases/tag/"
            guard redirects.contains(response.statusCode),
                  let location = response.value(forHTTPHeaderField: "Location"),
                  let prefix = ["https://github.com" + path, path].first(where: { location.hasPrefix($0) }),
                  let info = Info(tag: String(location.dropFirst(prefix.count))) else {
                throw invalidResponse
            }
            return info
        }

        // nil is reserved for a successful check with no newer release.
        func check(current: String) async throws -> Info? {
            let info = try await discover()
            return compare(info.version, current) > 0 ? info : nil
        }

        private func asset(_ url: URL, limit: Int) async throws -> Data {
            var reply = try await get(url, limit: limit)
            if redirects.contains(reply.response.statusCode) {
                let hosts = ["release-assets.githubusercontent.com", "objects.githubusercontent.com",
                             "github-releases.githubusercontent.com"]
                guard let raw = reply.response.value(forHTTPHeaderField: "Location"),
                      hosts.contains(where: { raw.hasPrefix("https://" + $0 + "/") }),
                      let parts = URLComponents(string: raw), parts.scheme == "https",
                      let host = parts.host, hosts.contains(host), parts.port == nil,
                      parts.user == nil, parts.password == nil, parts.fragment == nil,
                      parts.path.count > 1, !parts.path.hasPrefix("//"),
                      let destination = parts.url, destination.absoluteString == raw
                else { throw invalidResponse }
                reply = try await get(destination, limit: limit)
            }
            guard reply.response.statusCode == 200, !reply.data.isEmpty,
                  reply.response.mimeType != "text/html" else { throw invalidResponse }
            return reply.data
        }

        private func checksum(_ data: Data, filename: String) throws -> String {
            guard let manifest = String(data: data, encoding: .utf8) else { throw invalidChecksum }
            var expected: String?
            for line in manifest.split(whereSeparator: { $0.isNewline }) {
                let fields = line.split(separator: " ")
                guard fields.count == 2, fields[0].utf8.count == 64,
                      fields[0].allSatisfy({ $0.isASCII && $0.isHexDigit }) else { throw invalidChecksum }
                if fields[1] == filename {
                    guard expected == nil else { throw invalidChecksum }
                    expected = fields[0].lowercased()
                }
            }
            guard let expected else { throw invalidChecksum }
            return expected
        }

        func verifiedArchive(_ info: Info, current: String) async throws -> Data {
            guard compare(info.version, current) > 0 else { throw Failed(message: "当前版本无需更新。") }
            let sums = try await asset(info.checksums, limit: 65_536)
            let expected = try checksum(sums, filename: info.filename)
            let bytes = try await asset(info.zip, limit: 64 * 1024 * 1024)
            guard bytes.starts(with: [0x50, 0x4b, 3, 4]),
                  bytes.suffix(65_557).range(of: Data([0x50, 0x4b, 5, 6])) != nil,
                  SHA256.hash(data: bytes).map({ String(format: "%02x", $0) }).joined() == expected
            else { throw invalidChecksum }
            return bytes
        }
    }

    // MARK: Install only after confirmation in Settings.
    static func install(_ info: Info) async throws {
        let dest = Bundle.main.bundlePath
        guard !dest.hasPrefix("/Volumes/") else {
            throw Failed(message: "请先把 MonitorInput 从磁盘映像拖进「应用程序」再更新。")
        }
        let bytes = try await client.verifiedArchive(info, current: currentVersion)
        try apply(zip: bytes, dest: dest, version: info.version)
    }

    private static func apply(zip: Data, dest: String, version: String) throws {
        let fm = FileManager.default
        let work = fm.temporaryDirectory.appendingPathComponent("mi-update-\(UUID().uuidString)")
        try fm.createDirectory(at: work, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        var launched = false
        defer { if !launched { try? fm.removeItem(at: work) } }
        let local = work.appendingPathComponent("pkg.zip")
        try zip.write(to: local, options: .atomic)

        // ditto 比 unzip 靠谱：能保留符号链接、扩展属性和可执行位
        let ditto = Process()
        ditto.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
        ditto.arguments = ["-x", "-k", local.path, work.path]
        try ditto.run()
        ditto.waitUntilExit()
        guard ditto.terminationStatus == 0 else { throw simple("解压失败") }

        let newApp = work.appendingPathComponent("MonitorInput.app")
        guard let app = Bundle(url: newApp), app.bundleIdentifier == "cn.monitorinput.switcher",
              app.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String == version,
              let executable = app.executableURL, fm.isExecutableFile(atPath: executable.path) else {
            throw simple("安装包中的应用或版本不匹配。")
        }

        // Pass paths as positional arguments, including paths with "$" or
        // quotes. Keep the original bundle until the replacement launches.
        let script = work.appendingPathComponent("install.sh")
        let text = """
        #!/bin/sh
        PID="$1"
        DEST="$2"
        SOURCE="$3"
        WORK="$4"
        NEW="$DEST.$5.new.app"
        OLD="$DEST.$5.old.app"
        while kill -0 "$PID" 2>/dev/null; do sleep 0.3; done
        if [ -e "$NEW" ] || [ -e "$OLD" ]; then
            /usr/bin/open "$DEST"
            exit 1
        fi
        trap 'rm -rf "$NEW" "$WORK"' EXIT
        if ! /usr/bin/ditto "$SOURCE" "$NEW" || ! mv "$DEST" "$OLD"; then
            /usr/bin/open "$DEST"
            exit 1
        fi
        restore() {
            if mv "$OLD" "$DEST"; then
                /usr/bin/open "$DEST"
            else
                /usr/bin/open "$OLD"
            fi
            exit 1
        }
        if ! mv "$NEW" "$DEST"; then restore; fi
        if ! /usr/bin/open "$DEST"; then
            if mv "$DEST" "$NEW"; then restore; fi
            /usr/bin/open "$OLD"
            exit 1
        fi
        rm -rf "$OLD"
        """
        try text.write(to: script, atomically: true, encoding: .utf8)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: script.path)

        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        p.arguments = [script.path, String(ProcessInfo.processInfo.processIdentifier),
                       dest, newApp.path, work.path, UUID().uuidString]
        try p.run()
        launched = true
    }

    private static func simple(_ s: String) -> NSError {
        NSError(domain: "MonitorInput", code: 1, userInfo: [NSLocalizedDescriptionKey: s])
    }
}
