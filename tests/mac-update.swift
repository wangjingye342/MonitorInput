// swiftc macos/Sources/Update.swift tests/mac-update.swift -o update-test
// No installation or extraction. Only --live uses the network.
import Foundation
import CryptoKit

@main
struct UpdateTests {
    static let info = Update.Info(tag: "v2.10.0")!
    static let path = "/wangjingye342/MonitorInput/releases/tag/"
    static let tagURL = "https://github.com" + path + info.tag
    static let metadata = Data("""
        {"tag_name":"v2.10.0","draft":false,"prerelease":false,"assets":[
         {"name":"MonitorInput-2.10.0.zip","browser_download_url":"https://example.org/ignored"},
         {"name":"SHA256SUMS.txt"}]}
        """.utf8)

    static func reply(_ request: URLRequest, _ status: Int, _ data: Data = Data(),
                      _ headers: [String: String] = [:]) -> Update.Reply {
        (data, HTTPURLResponse(url: request.url!, statusCode: status, httpVersion: "HTTP/1.1",
                               headerFields: headers)!)
    }

    static func mustFail(_ work: () async throws -> Void) async {
        do {
            try await work()
            fatalError("Unexpected successful update request")
        } catch {}
    }

    static func testDiscovery(_ defaults: UserDefaults) async throws {
        let primary = Update.Client(defaults: defaults, transport: { request, _ in
            precondition(request.url == Update.api)
            return reply(request, 200, metadata)
        })
        let newer = try await primary.check(current: "2.9.9")
        precondition(newer?.zip.absoluteString ==
                     "https://github.com/wangjingye342/MonitorInput/releases/download/v2.10.0/MonitorInput-2.10.0.zip")
        let same = try await primary.check(current: info.version)
        let older = try await primary.check(current: "3.0.0")
        precondition(same == nil && older == nil)
        await mustFail { _ = try await primary.verifiedArchive(info, current: info.version) }

        for status in [0, 200, 502] {
            var calls = [URL]()
            let client = Update.Client(defaults: defaults, transport: { request, _ in
                calls.append(request.url!)
                if request.url == Update.api {
                    if status == 0 { throw URLError(.timedOut) }
                    return reply(request, status, Data("<html>unavailable</html>".utf8))
                }
                return reply(request, 302, Data(), ["Location": path + info.tag])
            })
            let latest = try await client.check(current: "2.4.0")
            precondition(latest?.version == info.version && calls == [Update.api, Update.latest])
        }

        for location in ["", "http://github.com" + path + info.tag, "https://example.org" + path + info.tag,
                         "//github.com" + path + info.tag, "/other/MonitorInput/releases/tag/v2.10.0",
                         path + "v2.4", path + "2.4.1", path + "v2.4.1.0", path + "v2.04.1",
                         path + "v2.４.1", tagURL + "-rc1", tagURL + "/", tagURL + "?x=1", tagURL + "#x"] {
            let client = Update.Client(defaults: defaults, transport: { request, _ in
                if request.url == Update.api { return reply(request, 404) }
                precondition(request.url == Update.latest)
                return reply(request, 302, Data(), ["Location": location])
            })
            await mustFail { _ = try await client.check(current: "0.0.0") }
        }
        let offline = Update.Client(defaults: defaults, transport: { _, _ in throw URLError(.notConnectedToInternet) })
        await mustFail { _ = try await offline.check(current: "2.4.0") }
    }

    static func testRateLimits(_ defaults: UserDefaults) async throws {
        var clock = Date(timeIntervalSince1970: 1_900_000_000)
        for status in [403, 429] {
            let headers = status == 403 ? ["X-RateLimit-Reset": String(Int(clock.timeIntervalSince1970) + 120)]
                                       : ["Retry-After": "120"]
            var calls = [URL]()
            let transport: Update.Fetch = { request, _ in
                calls.append(request.url!)
                if request.url == Update.api {
                    if calls.count == 1 { return reply(request, status, Data(), headers) }
                    return reply(request, 200, metadata)
                }
                return reply(request, 302, Data(), ["Location": tagURL])
            }
            // A fresh client on each check simulates an application restart.
            for seconds in [0, 119, 1] {
                clock.addTimeInterval(TimeInterval(seconds))
                let client = Update.Client(defaults: defaults, now: { clock }, transport: transport)
                let newer = try await client.check(current: "2.9.9")
                precondition(newer?.version == info.version)
            }
            precondition(calls == [Update.api, Update.latest, Update.latest, Update.api])
        }
    }

    static func testDownload(_ defaults: UserDefaults) async throws {
        // A tiny ZIP fixture with a single placeholder entry.
        let zip = Data(base64Encoded: "UEsDBBQAAAAAAIaEmF0N2lBSBQAAAAUAAAAhAAAATW9uaXRvcklucHV0LmFwcC9Db250ZW50cy92ZXJzaW9uMi41LjBQSwECFAAUAAAAAACGhJhdDdpQUgUAAAAFAAAAIQAAAAAAAAAAAAAAgAEAAAAATW9uaXRvcklucHV0LmFwcC9Db250ZW50cy92ZXJzaW9uUEsFBgAAAAABAAEATwAAAEQAAAAAAA==")!
        let digest = SHA256.hash(data: zip).map { String(format: "%02x", $0) }.joined()
        let line = "\(digest)  \(info.filename)\n"
        let sums = Data(line.utf8)
        let cdn = URL(string: "https://release-assets.githubusercontent.com/asset/example?token=x%2By")!
        var calls = [URL]()
        let valid = Update.Client(defaults: defaults, transport: { request, _ in
            calls.append(request.url!)
            if request.url == info.checksums { return reply(request, 200, sums) }
            if request.url == info.zip { return reply(request, 302, Data(), ["Location": cdn.absoluteString]) }
            precondition(request.url == cdn)
            return reply(request, 200, zip)
        })
        let bytes = try await valid.verifiedArchive(info, current: "2.4.0")
        precondition(bytes == zip && calls == [info.checksums, info.zip, cdn])
        for malformed in ["", "<html>Error</html>", "\(digest)  other.zip", line + line,
                          "xyz  \(info.filename)", String(repeating: "a", count: 65537)] {
            let client = Update.Client(defaults: defaults, transport: { request, _ in
                precondition(request.url == info.checksums)
                return reply(request, 200, Data(malformed.utf8))
            })
            await mustFail { _ = try await client.verifiedArchive(info, current: "2.4.0") }
        }
        for location in ["https://example.org/file", "http://release-assets.githubusercontent.com/file",
                         "https://release-assets.githubusercontent.com@evil.invalid/file",
                         "https://release-assets.githubusercontent.com.evil.invalid/file"] {
            let client = Update.Client(defaults: defaults, transport: { request, _ in
                precondition(request.url == info.checksums)
                return reply(request, 302, Data(), ["Location": location])
            })
            await mustFail { _ = try await client.verifiedArchive(info, current: "2.4.0") }
        }
        for status in [200, 404] {
            let client = Update.Client(defaults: defaults, transport: { request, _ in
                if request.url == info.checksums { return reply(request, 200, sums) }
                precondition(request.url == info.zip)
                return reply(request, status, status == 200 ? zip + Data([1]) : zip)
            })
            await mustFail { _ = try await client.verifiedArchive(info, current: "2.4.0") }
        }
    }

    static func main() async throws {
        let suite = "MonitorInput.UpdateTests." + UUID().uuidString
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        if CommandLine.arguments.contains("--live") {
            let client = Update.Client(defaults: defaults, transport: { request, limit in
                if request.url == Update.api { return reply(request, 403) }
                return try await Update.fetch(request, limit: limit)
            })
            guard let latest = try await client.check(current: "0.0.0") else { fatalError("No release") }
            let bytes = try await client.verifiedArchive(latest, current: "0.0.0")
            print("Verified \(latest.filename) (\(bytes.count) bytes) via fallback. No installation.")
            return
        }
        try await testDiscovery(defaults)
        try await testRateLimits(defaults)
        try await testDownload(defaults)
        print("Mac update channel and integrity tests passed")
    }
}
