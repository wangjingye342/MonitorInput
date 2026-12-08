// Update.swift — 应用内更新
//
// 为什么非要在应用内更新：macOS 的 Gatekeeper 会给"从浏览器下载的东西"打上
// com.apple.quarantine 标记，装进 /Applications 之后每次都要去
// 「系统设置 → 隐私与安全性 → 仍要打开」点一次。应用是 ad-hoc 签名的，
// 每次重新编译 cdhash 都变，所以这个拦截永远绕不过去。
//
// 但通过 URLSession 下载的文件不带 quarantine 标记（应用本身没开
// LSFileQuarantineEnabled），所以"应用自己下载 → 自己替换 → 自己重启"
// 这条路径装出来的新版本，一次授权都不用。
//
// 产物约定：Release 里挂一个 MonitorInput-<版本>.zip，里面是 MonitorInput.app。

import Cocoa

enum Update {

    static let repo = "wangjingye342/MonitorInput"

    /// 失败原因。String 不满足 Error，得包一层
    struct Failed: Error {
        let message: String
    }

    struct Info {
        let tag: String
        let version: String
        let zip: URL
    }

    static var currentVersion: String {
        (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String) ?? "0"
    }

    // MARK: 查

    static func check(_ done: @escaping (Info?) -> Void) {
        guard let url = URL(string: "https://api.github.com/repos/\(repo)/releases/latest") else {
            done(nil)
            return
        }
        var req = URLRequest(url: url)
        req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        req.timeoutInterval = 15

        URLSession.shared.dataTask(with: req) { data, _, _ in
            guard let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let tag = obj["tag_name"] as? String else {
                done(nil)
                return
            }
            let ver = tag.hasPrefix("v") ? String(tag.dropFirst()) : tag
            guard compare(ver, currentVersion) > 0 else {
                done(nil)
                return
            }

            var zip: URL?
            if let assets = obj["assets"] as? [[String: Any]] {
                for a in assets {
                    guard let name = a["name"] as? String,
                          let u = a["browser_download_url"] as? String else { continue }
                    if name.hasPrefix("MonitorInput") && name.hasSuffix(".zip") {
                        zip = URL(string: u)
                        break
                    }
                }
            }
            guard let z = zip else { done(nil); return }
            done(Info(tag: tag, version: ver, zip: z))
        }.resume()
    }

    /// 版本号按数字段比较，别用字符串比（"1.10" < "1.9" 就错了）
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

    // MARK: 装

    static func install(_ info: Info, _ done: @escaping (Result<Void, Failed>) -> Void) {
        let dest = Bundle.main.bundlePath
        if dest.hasPrefix("/Volumes/") {
            done(.failure(Failed(message: "现在是从 DMG 里直接运行的，没法自我替换。\n"
                                    + "请先把 MonitorInput 拖进「应用程序」再更新。")))
            return
        }

        URLSession.shared.downloadTask(with: info.zip) { tmp, _, err in
            guard let tmp else {
                done(.failure(Failed(message: err?.localizedDescription ?? "下载失败")))
                return
            }
            do {
                try apply(zip: tmp, dest: dest)
                done(.success(()))
            } catch {
                done(.failure(Failed(message: error.localizedDescription)))
            }
        }.resume()
    }

    private static func apply(zip: URL, dest: String) throws {
        let fm = FileManager.default
        let work = URL(fileURLWithPath: NSTemporaryDirectory())
            .appendingPathComponent("mi-update-\(UUID().uuidString)")
        try fm.createDirectory(at: work, withIntermediateDirectories: true)

        let local = work.appendingPathComponent("pkg.zip")
        try fm.copyItem(at: zip, to: local)

        // ditto 比 unzip 靠谱：能保留符号链接、扩展属性和可执行位
        let ditto = Process()
        ditto.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
        ditto.arguments = ["-x", "-k", local.path, work.path]
        try ditto.run()
        ditto.waitUntilExit()
        guard ditto.terminationStatus == 0 else { throw simple("解压失败") }

        let newApp = work.appendingPathComponent("MonitorInput.app")
        guard fm.fileExists(atPath: newApp.path) else {
            throw simple("压缩包里没找到 MonitorInput.app")
        }

        // 真正替换的动作交给一个脚本：它得等本进程退出，才能把 .app 挪走
        let script = work.appendingPathComponent("install.sh")
        // 先复制成 .new 再换名 —— 不能像以前那样先 rm 旧的再 cp：
        // cp 中途失败（磁盘满、没权限）就两头都没有，用户手上什么都没了。
        let text = """
        #!/bin/sh
        PID=\(ProcessInfo.processInfo.processIdentifier)
        while kill -0 "$PID" 2>/dev/null; do sleep 0.3; done
        NEW="\(dest).new"
        rm -rf "$NEW"
        if ! /usr/bin/ditto "\(newApp.path)" "$NEW"; then
            rm -rf "$NEW"
            /usr/bin/open "\(dest)"
            exit 1
        fi
        /usr/bin/xattr -dr com.apple.quarantine "$NEW" 2>/dev/null
        rm -rf "\(dest).old"
        mv "\(dest)" "\(dest).old" 2>/dev/null
        if ! mv "$NEW" "\(dest)"; then
            mv "\(dest).old" "\(dest)" 2>/dev/null
            /usr/bin/open "\(dest)"
            exit 1
        fi
        rm -rf "\(dest).old"
        /usr/bin/open "\(dest)"
        cd /tmp && rm -rf "\(work.path)"
        rm -f "$0"
        """
        try text.write(to: script, atomically: true, encoding: .utf8)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: script.path)

        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        p.arguments = [script.path]
        try p.run()
    }

    private static func simple(_ s: String) -> NSError {
        NSError(domain: "MonitorInput", code: 1, userInfo: [NSLocalizedDescriptionKey: s])
    }
}
