// MonitorInput for macOS — 菜单栏切换显示器输入源（DDC/CI / VCP 0x60）
//
// 适用于 Apple Silicon（M 系列）。通过 IOKit 的 IOAVService 私有接口
// 向显示器发送 DDC/CI 指令，无需任何驱动或第三方软件。
//
// 界面与 Windows 版保持一致：自绘面板、输入源滑块、淡入与缓动动画、跟随深浅色。
//
// 编译：见 build.sh（swiftc，arm64）

import Cocoa
import IOKit
import Darwin
import CoreGraphics
import QuartzCore

// MARK: - 日志
//
// Mac 这边出问题最难查：没有控制台，用户也说不清点了之后发生了什么。
// 写一份纯文本日志，设置窗口里能直接看到最后几行，不用让人去翻文件。

enum Log {
    static let path = ("~/Library/Application Support/MonitorInput/debug.log" as NSString)
        .expandingTildeInPath
    private static let q = DispatchQueue(label: "MonitorInput.log")
    private static let fmt: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss.SSS"
        return f
    }()

    static func w(_ s: String) {
        let line = "[\(fmt.string(from: Date()))] \(s)\n"
        q.async {
            let fm = FileManager.default
            let dir = (path as NSString).deletingLastPathComponent
            try? fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
            if let h = FileHandle(forWritingAtPath: path) {
                h.seekToEndOfFile()
                if let d = line.data(using: .utf8) { h.write(d) }
                h.closeFile()
            } else {
                try? line.write(toFile: path, atomically: true, encoding: .utf8)
            }
        }
    }

    /// 启动时调用：日志超过 256KB 就清掉，别让它无限长
    static func rotateIfNeeded() {
        let fm = FileManager.default
        guard let attr = try? fm.attributesOfItem(atPath: path),
              let size = attr[.size] as? Int, size > 256 * 1024 else { return }
        try? fm.removeItem(atPath: path)
    }

    static func tail(_ lines: Int) -> String {
        guard let t = try? String(contentsOfFile: path, encoding: .utf8) else { return "" }
        let all = t.components(separatedBy: .newlines).filter { !$0.isEmpty }
        return all.suffix(lines).joined(separator: "\n")
    }
}

// MARK: - IOAVService 私有接口声明

typealias IOAVServiceRef = CFTypeRef

@_silgen_name("IOAVServiceCreateWithService")
func IOAVServiceCreateWithService(_ allocator: CFAllocator?, _ service: io_service_t) -> Unmanaged<CFTypeRef>?

@_silgen_name("IOAVServiceReadI2C")
func IOAVServiceReadI2C(_ service: CFTypeRef, _ chipAddress: UInt32, _ offset: UInt32,
                        _ buffer: UnsafeMutableRawPointer, _ length: UInt32) -> IOReturn

@_silgen_name("IOAVServiceWriteI2C")
func IOAVServiceWriteI2C(_ service: CFTypeRef, _ chipAddress: UInt32, _ offset: UInt32,
                         _ buffer: UnsafeRawPointer, _ length: UInt32) -> IOReturn

private let DDC_CHIP: UInt32 = 0x37
private let DDC_OFFSET: UInt32 = 0x51
private let VCP_INPUT: UInt8 = 0x60

// MARK: - DDC 读写

final class DDCDisplay {
    let service: CFTypeRef
    let name: String
    /// 与 Windows MONITOR\XXXX 一致的 EDID 型号码（如 "LHC907D"）
    let key: String
    /// 对应的 CoreGraphics 外接屏 ID（多屏下只镜像被切走的那一块）
    let displayID: CGDirectDisplayID?

    init(service: CFTypeRef, name: String, key: String = "", displayID: CGDirectDisplayID? = nil) {
        self.service = service
        self.name = name
        self.key = key
        self.displayID = displayID
    }

    /// VESA DDC/CI 发送校验和：0x6E(目标写地址) ^ 0x51(主机源地址) ^ 报文体各字节
    private func checksum(_ bytes: [UInt8], _ count: Int) -> UInt8 {
        var c: UInt8 = 0x6E ^ UInt8(DDC_OFFSET)
        for i in 0..<count { c ^= bytes[i] }
        return c
    }

    /// 读取指定 VCP 代码的当前值
    ///
    /// I2C 通道偶发失败（尤其在显示器刚切换输入源、链路重训练时），
    /// 所以这里做 3 次短重试，而不是一次失败就当「未响应」。
    func read(_ vcp: UInt8) -> UInt16? {
        var req = [UInt8](repeating: 0, count: 4)
        req[0] = 0x82   // Get VCP Feature
        req[1] = 0x01   // 长度
        req[2] = vcp
        req[3] = checksum(req, 3)

        var lastNonZeroReply: [UInt8]? = nil

        for attempt in 0..<3 {
            if attempt > 0 { usleep(40_000) }

            let w = IOAVServiceWriteI2C(service, DDC_CHIP, DDC_OFFSET, req, 4)
            guard w == kIOReturnSuccess else { continue }
            usleep(50_000)

            var reply = [UInt8](repeating: 0, count: 16)
            var r = IOAVServiceReadI2C(service, DDC_CHIP, 0x00, &reply, 16)
            if r != kIOReturnSuccess {
                r = IOAVServiceReadI2C(service, DDC_CHIP, DDC_OFFSET, &reply, 16)
            }
            guard r == kIOReturnSuccess else { continue }

            if reply.contains(where: { $0 != 0 }) { lastNonZeroReply = reply }

            // 标准 VESA DDC/CI VCP Feature Reply（11 字节）：
            // [0] 0x6E  [1] 0x88  [2] 0x02  [3] result(0=OK)  [4] vcp
            // [5] type  [6] maxHi [7] maxLo [8] curHi         [9] curLo  [10] chk
            // 之前漏掉了 [3] 的 result 字节，误把 [3] 当 vcp、把 [7][8](maxLo/curHi) 当当前值，
            // 导致既解出 0x1200 垃圾值，又在加上 reply[i+3]==vcp 后恒返回 nil。
            for i in 0...(reply.count - 11) {
                guard reply[i] == 0x6E,
                      reply[i + 1] == 0x88,
                      reply[i + 2] == 0x02,
                      reply[i + 3] == 0x00,
                      reply[i + 4] == vcp else { continue }

                let curHi = reply[i + 8]
                let curLo = reply[i + 9]
                if vcp == VCP_INPUT {
                    // 部分显示器 VCP 0x60 高字节会带保留位（如 0x010F），低字节才是 MCCS 输入源代码
                    guard curLo != 0 else { continue }
                    return UInt16(curLo)
                }
                return UInt16(curHi) << 8 | UInt16(curLo)
            }
        }
        if let raw = lastNonZeroReply {
            let hex = raw.prefix(12).map { String(format: "%02X", $0) }.joined(separator: " ")
            Log.w("DDC 读 0x\(String(format: "%02X", vcp)) 解析失败，原始报文: [\(hex)]")
        }
        return nil
    }

    /// 写入指定 VCP 代码
    @discardableResult
    func write(_ vcp: UInt8, _ value: UInt16) -> Bool {
        var req = [UInt8](repeating: 0, count: 6)
        req[0] = 0x84   // Set VCP Feature
        req[1] = 0x03
        req[2] = vcp
        req[3] = UInt8(value >> 8)
        req[4] = UInt8(value & 0xFF)
        req[5] = checksum(req, 5)
        return IOAVServiceWriteI2C(service, DDC_CHIP, DDC_OFFSET, req, 6) == kIOReturnSuccess
    }

    var currentInput: UInt16? { read(VCP_INPUT) }

    @discardableResult func setInput(_ code: UInt16) -> Bool { write(VCP_INPUT, code) }

    /// 真正切一次输入源，并确认它到底成没成。
    ///
    /// 坑在这里：Apple Silicon 上 `IOAVServiceWriteI2C` 在显示器根本不在这一路
    /// 的时候**照样返回 kIOReturnSuccess** —— 总线层发出去了，显示器那头没收到。
    /// 光看返回值会以为切成功了，于是既不会去求对端帮忙，也不会报错。
    ///
    /// 所以改成看结果：
    ///   写之前能读到   → 说明屏在本机这一路，写进去是有意义的
    ///   写之后读不到   → 通道断了，说明确实切走了，算成功
    ///   写之后还是旧值 → 没切动，算失败
    ///   写之前就读不到 → 本机根本控制不了这块屏，算失败
    enum SwitchResult: Equatable {
        case done, failed
        case unreachable   // 本机够不着，得请对端代劳
    }

    func switchInput(_ code: UInt16) -> SwitchResult {
        guard let before = currentInput else {
            return .unreachable       // 写之前就读不到，写了也是白写
        }
        if before == code { return .done }
        let wrote = write(VCP_INPUT, code)
        usleep(800_000)
        guard let after = currentInput else {
            return wrote ? .done : .failed
        }
        if after == code { return .done }
        Log.w("写入返回成功但回读还是 0x\(String(format: "%02X", Int(after)))，判定没切动")
        // 有一种情况会走到这儿：屏在本机这一路但指令被吞了。再补一次。
        let retried = write(VCP_INPUT, code)
        usleep(600_000)
        if let again = currentInput { return again == code ? .done : .failed }
        return (wrote || retried) ? .done : .failed
    }
}

// MARK: - 显示器枚举

enum DisplayScanner {
    /// 把 15-bit EDID 厂商号 + 16-bit 型号号拼成与 Windows MONITOR\XXXX 一致的 7 位型号码（如 LHC907D）
    static func pnpKey(vendor: UInt32, model: UInt32) -> String {
        guard vendor != 0, model != 0 else { return "" }
        let c1 = ((vendor >> 10) & 0x1F) + 64
        let c2 = ((vendor >> 5) & 0x1F) + 64
        let c3 = (vendor & 0x1F) + 64
        guard (65...90).contains(c1), (65...90).contains(c2), (65...90).contains(c3),
              let u1 = UnicodeScalar(c1), let u2 = UnicodeScalar(c2), let u3 = UnicodeScalar(c3) else {
            return ""
        }
        return "\(Character(u1))\(Character(u2))\(Character(u3))" + String(format: "%04X", model & 0xFFFF)
    }

    /// 从 CoreGraphics 在线外接屏提取 (key, displayID) 列表
    private static func cgExternalDisplays() -> [(key: String, id: CGDirectDisplayID)] {
        DisplayMirror.onlineDisplays()
            .filter { CGDisplayIsBuiltin($0) == 0 }
            .map { id in
                let k = pnpKey(vendor: CGDisplayVendorNumber(id), model: CGDisplayModelNumber(id))
                return (key: k, id: id)
            }
    }

    /// 从 IOKit (IOMobileFramebufferShim / AppleCLCD2) 兜底读取外接屏型号码（如 LHC907D）
    private static func iokitExternalKeys() -> [String] {
        var keys: [String] = []
        for cls in ["IOMobileFramebufferShim", "AppleCLCD2"] {
            let matching = IOServiceMatching(cls)
            var iter: io_iterator_t = 0
            guard IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) == KERN_SUCCESS else {
                continue
            }
            defer { IOObjectRelease(iter) }
            var entry = IOIteratorNext(iter)
            while entry != 0 {
                defer {
                    IOObjectRelease(entry)
                    entry = IOIteratorNext(iter)
                }
                guard let attrs = IORegistryEntryCreateCFProperty(entry, "DisplayAttributes" as CFString,
                                                                  kCFAllocatorDefault, 0)?
                                    .takeRetainedValue() as? [String: Any],
                      let prod = attrs["ProductAttributes"] as? [String: Any] else {
                    continue
                }
                if let legacy = prod["LegacyManufacturerID"] as? Int, legacy == 1552 { continue }
                let mfg = (prod["ManufacturerID"] as? String) ?? ""
                if mfg.count != 3 { continue }
                if let pid = prod["ProductID"] as? Int, pid > 0 {
                    let k = mfg.uppercased() + String(format: "%04X", pid & 0xFFFF)
                    if !keys.contains(k) { keys.append(k) }
                }
            }
            if !keys.isEmpty { break }
        }
        return keys
    }

    /// 找到所有外部显示器的 IOAVService（Apple Silicon 走 DCPAVServiceProxy）并绑定型号码与 CGDirectDisplayID
    static func scan() -> [DDCDisplay] {
        var result: [DDCDisplay] = []
        let matching = IOServiceMatching("DCPAVServiceProxy")
        var iter: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) == KERN_SUCCESS else {
            return []
        }
        defer { IOObjectRelease(iter) }

        let cgList = cgExternalDisplays()
        let ioKeys = iokitExternalKeys()

        var idx = 0
        var svc = IOIteratorNext(iter)
        while svc != 0 {
            defer {
                IOObjectRelease(svc)
                svc = IOIteratorNext(iter)
            }
            if let loc = IORegistryEntryCreateCFProperty(svc, "Location" as CFString,
                                                         kCFAllocatorDefault, 0)?
                            .takeRetainedValue() as? String, loc != "External" {
                continue
            }
            guard let av = IOAVServiceCreateWithService(kCFAllocatorDefault, svc)?.takeRetainedValue() else {
                continue
            }
            let i = idx
            idx += 1
            // 优先用 IOKit DisplayAttributes 里的 ManufacturerID+ProductID（与 Windows MONITOR\XXXX 严格一致），
            // 避免 CGDisplayModelNumber 在部分显示器上字节序或哈希不一致导致跨端型号码匹配失败。
            var key = i < ioKeys.count ? ioKeys[i] : ""
            var did: CGDirectDisplayID? = i < cgList.count ? cgList[i].id : nil
            if !key.isEmpty {
                if let matched = cgList.first(where: { $0.key.caseInsensitiveCompare(key) == .orderedSame }) {
                    did = matched.id
                }
                Store.setLastDisplayKey(key, i)
            } else if i < cgList.count && !cgList[i].key.isEmpty {
                key = cgList[i].key
                Store.setLastDisplayKey(key, i)
            }
            result.append(DDCDisplay(service: av, name: Store.displayName(i), key: key, displayID: did))
        }
        return result
    }
}

// MARK: - 输入源配置

struct InputSource {
    let code: UInt16
    let title: String
    /// 滑块上的短名。分段宽度只有 ~63pt，全名放不下
    let short: String

    init(code: UInt16, title: String, short: String? = nil) {
        self.code = code
        self.title = title
        self.short = short ?? InputSource.abbreviate(title)
    }

    /// "DisplayPort" -> "DP"，"HDMI 1" -> "HDMI1"，"USB-C" -> "USB-C"
    static func abbreviate(_ t: String) -> String {
        let compact = t.replacingOccurrences(of: " ", with: "")
        if compact.count <= 5 { return compact }
        // 取每个单词首字母
        let initials = t.split(separator: " ").compactMap { $0.first }.map(String.init).joined()
        if initials.count >= 2 && initials.count <= 5 { return initials.uppercased() }
        return String(compact.prefix(5))
    }
}

// MARK: - 设置存储
//
// 存 UserDefaults。显示器按序号（1、2…）索引 —— Mac 的 DDC 通道拿不到 Windows
// 那种稳定的 MONITOR\XXXX DeviceID，序号是唯一能用又不折腾的办法。
// 老版本那个 ~/Library/Application Support/MonitorInput/inputs.conf 仍然会读，
// 只是改东西不再往那儿写了。

enum Store {
    private static var ud: UserDefaults { UserDefaults.standard }

    static var shared: String {
        get { ud.string(forKey: "SharedDisplay") ?? "" }
        set { ud.set(newValue, forKey: "SharedDisplay") }
    }
    static var code: String {
        get { ud.string(forKey: "PairingCode") ?? "" }
        set { ud.set(newValue, forKey: "PairingCode") }
    }
    static func renewCode() {
        var buf = [CChar](repeating: 0, count: 21)
        if mi_generate(&buf) != 0 { code = String(cString: buf) }
    }
    static func monKey(_ index: Int) -> String {
        let key = lastDisplayKey(index)
        return key.isEmpty ? "mon\(index+1)" : "display.\(key)"
    }

    static func displayName(_ index: Int) -> String {
        ud.string(forKey: monKey(index) + ".name") ?? "显示器 \(index + 1)"
    }
    static func setDisplayName(_ v: String, _ index: Int) {
        let t = v.trimmingCharacters(in: .whitespaces)
        if t.isEmpty { ud.removeObject(forKey: monKey(index) + ".name") }
        else { ud.set(t, forKey: monKey(index) + ".name") }
    }

    /// 最近一次识别到的外接屏型号码（如 "LHC907D"），屏幕切到 Windows 暂时掉线时兜底使用
    static func lastDisplayKey(_ index: Int) -> String {
        ud.string(forKey: "mon\(index+1).lastKey") ?? ""
    }
    static func setLastDisplayKey(_ v: String, _ index: Int) {
        guard !v.isEmpty else { return }
        let old = lastDisplayKey(index)
        if old == v || old.isEmpty {
            for suffix in ["name", "self", "detectedSelf"] {
                let dest = "display.\(v).\(suffix)"
                if ud.object(forKey: dest) == nil, let value = ud.object(forKey: "mon\(index+1).\(suffix)") {
                    ud.set(value, forKey: dest)
                }
            }
        }
        ud.set(v, forKey: "mon\(index+1).lastKey")
    }

    /// 本机接在这块屏的哪一路（用户手动指定）。0 = 自动识别
    static func selfPort(_ index: Int) -> UInt16 {
        let v = ud.integer(forKey: monKey(index) + ".self")
        return (v > 0 && v <= 0xFF) ? UInt16(v) : 0
    }
    static func setSelfPort(_ v: UInt16, _ index: Int) {
        ud.set(Int(v), forKey: monKey(index) + ".self")
    }

    /// DDC 自动识别到的本机端口（持久保存，重启后即使屏幕在对端也能画出实心点）
    static func detectedSelfPort(_ index: Int) -> UInt16 {
        let v = ud.integer(forKey: monKey(index) + ".detectedSelf")
        return (v > 0 && v <= 0xFF) ? UInt16(v) : 0
    }
    static func setDetectedSelfPort(_ v: UInt16, _ index: Int) {
        guard v > 0 && v <= 0xFF else { return }
        ud.set(Int(v), forKey: monKey(index) + ".detectedSelf")
    }

    /// 生效的本机端口：手动指定优先，其次自动识别记录
    static func effectiveSelfPort(_ index: Int) -> UInt16 {
        let manual = selfPort(index)
        return manual != 0 ? manual : detectedSelfPort(index)
    }

    /// "0F" -> "USB-C|USB-C"
    static var selectedKey = ""
    static var inputOverrides: [String: String] {
        get { (ud.dictionary(forKey: "InputNames."+selectedKey) as? [String:String]) ?? (ud.dictionary(forKey: "InputNames") as? [String:String]) ?? [:] }
        set { ud.set(newValue, forKey: "InputNames."+selectedKey) }
    }
    static func setInput(_ code: UInt16, title: String, short: String) {
        var d = inputOverrides
        let k = String(format: "%02X", Int(code))
        let s = short.trimmingCharacters(in: .whitespaces)
        d[k] = s.isEmpty ? title : "\(title)|\(s)"
        inputOverrides = d
    }

    static var linkPort: UInt16 {
        get {
            let v = ud.integer(forKey: "LinkPort")
            return (v > 0 && v <= 65535) ? UInt16(v) : Link.defaultPort
        }
        set { ud.set(Int(newValue), forKey: "LinkPort") }
    }

    /// 联动总开关，关掉之后既不发也不认
    static var linkEnabled: Bool {
        get {
            if ud.object(forKey: "LinkEnabled") == nil { return true }
            return ud.bool(forKey: "LinkEnabled")
        }
        set { ud.set(newValue, forKey: "LinkEnabled") }
    }

    /// 切走之后把桌面收拢回内建屏。
    ///
    /// 默认开，但只在「用户主动点击切到其它端口」时执行一次（不再由后台轮询误触），
    /// 且会在切回 Mac 时自动还原扩展桌面；若用户在系统设置里手动改过布局则立刻退让。
    static var collapseDesktop: Bool {
        get {
            if ud.object(forKey: "CollapseDesktop") == nil { return true }
            return ud.bool(forKey: "CollapseDesktop")
        }
        set { ud.set(newValue, forKey: "CollapseDesktop") }
    }

    static var autostartMigrated: Bool {
        get { ud.bool(forKey: "AutostartMigrated") }
        set { ud.set(newValue, forKey: "AutostartMigrated") }
    }
}

enum Config {
    /// 与 Windows 版一致：10=DP, 11=HDMI1, 12=HDMI2, 0F=USB-C
    static var inputs: [InputSource] {
        var base: [InputSource] = [
            InputSource(code: 0x10, title: "DisplayPort", short: "DP"),
            InputSource(code: 0x11, title: "HDMI 1", short: "HDMI1"),
            InputSource(code: 0x12, title: "HDMI 2", short: "HDMI2"),
            InputSource(code: 0x0F, title: "USB-C", short: "USB-C")
        ]

        // 老的 inputs.conf 仍然生效（只在 UserDefaults 里没有对应项时兜底）
        if !Store.selectedKey.isEmpty && Store.selectedKey != "LHC907D" {
            base = [InputSource(code: 0x0F,title: "DisplayPort",short: "DP"),
                    base[1], base[2], InputSource(code: 0x10,title: "DisplayPort 2",short: "DP2")]
        }
        let path = ("~/Library/Application Support/MonitorInput/inputs.conf" as NSString)
            .expandingTildeInPath
        if let text = try? String(contentsOfFile: path, encoding: .utf8) {
            var parsed: [InputSource] = []
            for raw in text.components(separatedBy: .newlines) {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.isEmpty || line.hasPrefix(";") || line.hasPrefix("#") { continue }
                let parts = line.split(separator: "=", maxSplits: 1).map {
                    $0.trimmingCharacters(in: .whitespaces)
                }
                guard parts.count == 2, let code = UInt16(parts[0], radix: 16), !parts[1].isEmpty else { continue }
                let nameParts = parts[1].split(separator: "|", maxSplits: 1).map {
                    $0.trimmingCharacters(in: .whitespaces)
                }
                guard let title = nameParts.first else { continue }
                guard !title.isEmpty else { continue }
                let short = nameParts.count > 1 && !nameParts[1].isEmpty ? nameParts[1] : nil
                parsed.append(InputSource(code: code, title: title, short: short))
            }
            if !parsed.isEmpty { base = parsed }
        }

        // 设置窗口里改过的名字优先
        let over = Store.inputOverrides
        if !over.isEmpty {
            for i in base.indices {
                let k = String(format: "%02X", Int(base[i].code))
                guard let v = over[k] else { continue }
                let parts = v.split(separator: "|", maxSplits: 1).map {
                    $0.trimmingCharacters(in: .whitespaces)
                }
                guard let t = parts.first, !t.isEmpty else { continue }
                let short = parts.count > 1 && !parts[1].isEmpty ? parts[1] : nil
                base[i] = InputSource(code: base[i].code, title: t, short: short)
            }
        }
        return base
    }
}

// MARK: - 局域网联动
//
// Authenticated peer-to-peer v2 LAN transport.
enum Link {
    static let defaultPort: UInt16 = 47823

    /// 配置文件里的 port=，缺省 47823（要和 Windows 的 port= 一致）
    static var port: UInt16 {
        // 设置窗口里改的优先
        let stored = Store.linkPort
        if stored != defaultPort { return stored }

        let path = ("~/Library/Application Support/MonitorInput/inputs.conf" as NSString)
            .expandingTildeInPath
        guard let text = try? String(contentsOfFile: path, encoding: .utf8) else { return defaultPort }
        for raw in text.components(separatedBy: .newlines) {
            let line = raw.trimmingCharacters(in: .whitespaces)
            if line.isEmpty || line.hasPrefix(";") || line.hasPrefix("#") { continue }
            let parts = line.split(separator: "=", maxSplits: 1).map {
                $0.trimmingCharacters(in: .whitespaces)
            }
            if parts.count == 2, parts[0].lowercased() == "port",
               let p = UInt16(parts[1]), p > 0 {
                return p
            }
        }
        return defaultPort
    }

    /// 每个网段的定向广播地址。
    ///
    /// 只发 255.255.255.255 会按路由表挑出口：Mac 上只要有 utun（VPN / 代理）
    /// 抢了默认路由，包就进了隧道，永远到不了局域网。Windows 那边更典型 ——
    /// 插着 Meta Quest 的虚拟网卡（跃点数 0，WLAN 是 35），广播全从那张网卡出去。
    /// 所以按每张网卡算出 x.x.x.255 各发一份，路由表就没得挑了。
    static func directedBroadcasts() -> [in_addr] {
        var out: [in_addr] = []
        var ifap: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifap) == 0, let first = ifap else { return out }
        defer { freeifaddrs(first) }

        var cur: UnsafeMutablePointer<ifaddrs>? = first
        while let p = cur {
            defer { cur = p.pointee.ifa_next }
            let flags = UInt32(p.pointee.ifa_flags)
            if flags & UInt32(IFF_LOOPBACK) != 0 { continue }
            if flags & UInt32(IFF_UP) == 0 { continue }
            if flags & UInt32(IFF_BROADCAST) == 0 { continue }
            guard let sa = p.pointee.ifa_addr, sa.pointee.sa_family == sa_family_t(AF_INET) else { continue }
            guard let nm = p.pointee.ifa_netmask, nm.pointee.sa_family == sa_family_t(AF_INET) else { continue }

            let ip = sa.withMemoryRebound(to: sockaddr_in.self, capacity: 1) {
                UInt32(bigEndian: $0.pointee.sin_addr.s_addr)
            }
            let mask = nm.withMemoryRebound(to: sockaddr_in.self, capacity: 1) {
                UInt32(bigEndian: $0.pointee.sin_addr.s_addr)
            }
            if mask == 0 { continue }
            if (ip >> 24) == 127 { continue }                       // 回环
            if (ip >> 16) == 0xA9FE { continue }                    // 169.254 自动私有
            if (ip >> 16) == 0xC612 || (ip >> 16) == 0xC613 { continue }  // 198.18/19 TUN

            let bc = (ip & mask) | ~mask
            out.append(in_addr(s_addr: bc.bigEndian))
        }
        return out
    }

    /// Only fresh authenticated HELLO messages imply reachability.
    static var online: Bool {
        stateLock.lock(); defer { stateLock.unlock() }
        return Store.linkEnabled && !Store.shared.isEmpty && lastSeen > 0 && Date().timeIntervalSince1970 - lastSeen < 16
    }
    private static var lastSeen: TimeInterval = 0
    static var peerActive = false
    static var localActive = false
    static func reset() {
        stateLock.lock(); lastSeen = 0; stateLock.unlock()
        peerIp = ""; peerPort = 0; peerActive = false; localActive = false
        pair()
    }
    @discardableResult static func send(_ msg: String) -> Bool {
        let discovery = msg.hasPrefix("MONITORINPUT/2 HELLO ")
        guard Store.linkEnabled, discovery || online else { return false }
        var packet = [CChar](repeating: 0, count: Int(MI_CAP))
        guard mi_pack(Store.code, Store.shared, msg, &packet) != 0 else { return false }
        let data = Data(String(cString: packet).utf8)
        lastSent = msg
        if !discovery { Log.w("→ \(msg)") }
        let p = port

        let fd = socket(AF_INET, SOCK_DGRAM, 0)
        guard fd >= 0 else { return false }
        defer { close(fd) }

        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, socklen_t(MemoryLayout<Int32>.size))

        var sent = false
        func sendTo(_ ip: in_addr) {
            var addr = sockaddr_in()
            addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            addr.sin_family = sa_family_t(AF_INET)
            addr.sin_port = p.bigEndian
            addr.sin_addr = ip
            withUnsafePointer(to: &addr) { ptr in
                ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                    let count = data.withUnsafeBytes { buf in
                        sendto(fd, buf.baseAddress, buf.count, 0, sa,
                               socklen_t(MemoryLayout<sockaddr_in>.size))
                    }
                    if count == data.count { sent = true }
                }
            }
        }

        if discovery {
            for bc in directedBroadcasts() { sendTo(bc) }
            sendTo(in_addr(s_addr: INADDR_BROADCAST))
        }
        if online && !peerIp.isEmpty {
            var a = in_addr()
            if inet_pton(AF_INET, peerIp, &a) == 1 {
                for _ in 0..<(discovery ? 1 : 3) { sendTo(a) }
            }
        }
        return sent
    }

    static func announceRestore(code: UInt16, key: String = "") {
        guard Store.linkEnabled else { return }
        guard !key.isEmpty, key == Store.shared else { return }
        let k = key
        send(String(format: "MONITORINPUT/2 RESTORE %@ %02X", k, Int(code)))
    }

    /// 主动找对端：广播一条 HELLO，对方回了就记住 IP
    static func pair() {
        guard Store.linkEnabled else { return }
        send(String(format: "MONITORINPUT/2 HELLO %02X %@ %d", Int(sharedPort),
                    version.isEmpty ? "?" : version, localActive ? 1 : 0))
    }

    /// 请对端把指定型号的显示器切到 code（带型号码，多显示器下绝不误切其它屏幕）。
    static var sharedPort: UInt16 = 0
    static func requestSwitch(code: UInt16, key: String) -> Bool {
        guard !key.isEmpty, key == Store.shared else { return false }
        return send(String(format: "MONITORINPUT/2 SWITCH %@ %02X", key, Int(code)))
    }

    static func sendSyncInput(code: UInt16, title: String, short: String, key: String = "") {
        guard Store.linkEnabled else { return }
        let cleanTitle = title.replacingOccurrences(of: "\r", with: "")
            .replacingOccurrences(of: "\n", with: "")
            .replacingOccurrences(of: "|", with: " ")
            .trimmingCharacters(in: .whitespaces)
        guard !cleanTitle.isEmpty else { return }
        let rawShort = short.replacingOccurrences(of: "\r", with: "")
            .replacingOccurrences(of: "\n", with: "")
            .replacingOccurrences(of: "|", with: " ")
            .trimmingCharacters(in: .whitespaces)
        let cleanShort = rawShort.isEmpty ? cleanTitle : rawShort
        guard !key.isEmpty, key == Store.shared else { return }
        let k = key
        send(String(format: "MONITORINPUT/2 SYNC_INPUT %@ %02X %@|%@",
                    k, Int(code), cleanTitle, cleanShort))
    }

    /// 同步显示器自定义名称到对端
    static func sendSyncMon(key: String, name: String) {
        guard Store.linkEnabled, !key.isEmpty, key == Store.shared else { return }
        let cleanName = name.replacingOccurrences(of: "\r", with: "")
            .replacingOccurrences(of: "\n", with: "")
            .trimmingCharacters(in: .whitespaces)
        guard !cleanName.isEmpty else { return }
        send("MONITORINPUT/2 SYNC_MON \(key) \(cleanName)")
    }

    /// 收到对端的 SWITCH 请求（目标端口 + 可选显示器型号码，主线程回调）
    static var onSwitchRequest: ((UInt16, String) -> Void)?
    /// 收到对端 HELLO 更新了配对信息或对端端口（主线程回调）
    static var onPeerUpdated: (() -> Void)?
    /// 收到对端输入源名称同步（monKey, portCode, title, short，主线程回调）
    static var onSyncInput: ((String, UInt16, String, String) -> Void)?
    /// 收到对端显示器名称同步（monKey, name，主线程回调）
    static var onSyncMon: ((String, String) -> Void)?

    /// 本机版本号，带在 HELLO 里。对面在日志里能直接看出装的是哪一版，
    /// 排查"功能没生效"时先排除掉"版本不对"这一条。
    static var version = ""

    private static let stateLock = NSLock()
    private static var _selfPort: UInt16 = 0
    private static var _lastSent = ""
    private static var _lastRecv = ""
    private static var _lastPeerVersion = ""
    static var onRestored: ((String, UInt16) -> Void)?

    /// 对端插在哪一路（HELLO 报文里带过来的），持久保存以便重启后也能画空心点
    static var peerPort: UInt16 {
        get {
            let v = UserDefaults.standard.integer(forKey: "PeerPort")
            return (v > 0 && v <= 0xFF) ? UInt16(v) : 0
        }
        set {
            UserDefaults.standard.set(Int(newValue), forKey: "PeerPort")
        }
    }

    /// 最近一条发出去 / 收到的报文，设置窗口的「诊断」里会显示
    static var lastSent: String {
        get { stateLock.lock(); defer { stateLock.unlock() }; return _lastSent }
        set { stateLock.lock(); defer { stateLock.unlock() }; _lastSent = newValue }
    }
    static var lastRecv: String {
        get { stateLock.lock(); defer { stateLock.unlock() }; return _lastRecv }
        set { stateLock.lock(); defer { stateLock.unlock() }; _lastRecv = newValue }
    }
    static var lastPeerVersion: String {
        get { stateLock.lock(); defer { stateLock.unlock() }; return _lastPeerVersion }
        set { stateLock.lock(); defer { stateLock.unlock() }; _lastPeerVersion = newValue }
    }

    /// 本机在局域网里的地址（挑第一个像样的 IPv4），取不到返回空串
    static func localAddress() -> String {
        var out = ""
        var ifap: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifap) == 0, let first = ifap else { return out }
        defer { freeifaddrs(first) }

        var cur: UnsafeMutablePointer<ifaddrs>? = first
        while let p = cur {
            defer { cur = p.pointee.ifa_next }
            let flags = UInt32(p.pointee.ifa_flags)
            if flags & UInt32(IFF_LOOPBACK) != 0 { continue }
            if flags & UInt32(IFF_UP) == 0 { continue }
            guard let sa = p.pointee.ifa_addr, sa.pointee.sa_family == sa_family_t(AF_INET) else { continue }
            var buf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
            var a = sa.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { $0.pointee.sin_addr }
            guard inet_ntop(AF_INET, &a, &buf, socklen_t(INET_ADDRSTRLEN)) != nil else { continue }
            let ip = String(cString: buf)
            if ip.hasPrefix("169.254") { continue }      // 自动私有地址
            if ip.hasPrefix("198.18") || ip.hasPrefix("198.19") { continue }  // TUN
            out = ip
            break
        }
        return out
    }

    // MARK: 配对（被动）

    /// 本机接在这块屏的哪一路，回 HELLO 时带上，Windows 就能在滑块上打空心点
    static var selfPort: UInt16 {
        get { stateLock.lock(); defer { stateLock.unlock() }; return _selfPort }
        set { stateLock.lock(); defer { stateLock.unlock() }; _selfPort = newValue }
    }

    /// 配对到的对端地址。存 UserDefaults，跨启动也能记住，顺便避开跨线程读写 String。
    static var peerIp: String {
        get { UserDefaults.standard.string(forKey: "PeerIp") ?? "" }
        set { UserDefaults.standard.set(newValue, forKey: "PeerIp") }
    }

    private static var listening = false

    /// 监听同一个 UDP 端口。Windows 点「配对设备」时会广播 HELLO，
    /// 这里回一条自己的，对面就能把 IP 记下来——这就是全部的配对流程。
    static func startListening() {
        if listening { return }
        listening = true
        let p = port

        DispatchQueue.global(qos: .utility).async {
            let fd = socket(AF_INET, SOCK_DGRAM, 0)
            guard fd >= 0 else { listening = false; return }
            defer { close(fd) }

            var yes: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, socklen_t(MemoryLayout<Int32>.size))

            var addr = sockaddr_in()
            addr.sin_family = sa_family_t(AF_INET)
            addr.sin_port = p.bigEndian
            addr.sin_addr = in_addr(s_addr: INADDR_ANY)

            let bound = withUnsafePointer(to: &addr) { ptr in
                ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                    bind(fd, sa, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
            guard bound == 0 else { listening = false; return }

            var buf = [UInt8](repeating: 0, count: Int(MI_CAP))
            while true {
                var from = sockaddr_in()
                var fl = socklen_t(MemoryLayout<sockaddr_in>.size)
                let n = withUnsafeMutablePointer(to: &from) { fp in
                    fp.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                        recvfrom(fd, &buf, buf.count, 0, sa, &fl)
                    }
                }
                if n <= 0 { continue }
                guard Store.linkEnabled else { continue }
                guard n < buf.count, !buf[..<n].contains(0),
                      let packet = String(bytes: buf[0..<n], encoding: .utf8) else { continue }
                var decoded = [CChar](repeating: 0, count: Int(MI_CAP))
                guard mi_unpack(Store.code,Store.shared,packet,&decoded) != 0 else { continue }
                let text = String(cString: decoded)

                var a = from.sin_addr
                var ipbuf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
                inet_ntop(AF_INET, &a, &ipbuf, socklen_t(INET_ADDRSTRLEN))
                let ip = String(cString: ipbuf)

                // 自己发的广播会绕回来，别把自己的地址当成对端
                if ip.isEmpty || isSelf(ip) { continue }

                lastRecv = "\(ip) \(text)"
                if !text.hasPrefix("MONITORINPUT/2 HELLO ") { Log.w("← \(ip) \(text)") }

                if text.hasPrefix("MONITORINPUT/2 HELLO") {
                    // HELLO <端口> [版本]
                    let parts = text.split(separator: " ")
                    guard parts.count == 5, let p = UInt16(parts[2], radix: 16) else { continue }
                    peerPort = p
                    lastPeerVersion = String(parts[3])
                    peerIp = ip
                    stateLock.lock(); lastSeen = Date().timeIntervalSince1970; stateLock.unlock()
                    DispatchQueue.main.async {
                        peerActive = parts[4] == "1"
                        Link.onPeerUpdated?()
                    }
                } else if text.hasPrefix("MONITORINPUT/2 RESTORE ") || text.hasPrefix("MONITORINPUT/2 SWITCH ") {
                    let parts = text.split(separator: " ").map(String.init)
                    guard parts.count == 4, parts[2] == Store.shared, !Store.shared.isEmpty,
                          let code = UInt16(parts[3], radix: 16), code > 0, code <= 255 else { continue }
                    DispatchQueue.main.async {
                        guard Store.linkEnabled, parts[2] == Store.shared else { return }
                        if parts[1] == "RESTORE" { Link.onRestored?(parts[2],code) }
                        else { Link.onSwitchRequest?(code, parts[2]) }
                    }
                } else if text.hasPrefix("MONITORINPUT/2 SYNC_INPUT ") {
                    if peerIp != ip { peerIp = ip }
                    // MONITORINPUT/2 SYNC_INPUT <key|-> <hex> <title>|<short>
                    let rest = String(text.dropFirst("MONITORINPUT/2 SYNC_INPUT ".count))
                    let parts = rest.split(separator: " ", maxSplits: 2, omittingEmptySubsequences: true)
                    if parts.count == 3, let code = UInt16(parts[1], radix: 16) {
                        let key = (parts[0] == "-") ? "" : String(parts[0])
                        let payload = String(parts[2]).trimmingCharacters(in: .whitespacesAndNewlines)
                        let np = payload.split(separator: "|", maxSplits: 1).map {
                            $0.trimmingCharacters(in: .whitespaces)
                        }
                        if let title = np.first, !title.isEmpty {
                            let short = (np.count > 1 && !np[1].isEmpty) ? np[1] : title
                            DispatchQueue.main.async { Link.onSyncInput?(key, code, title, short) }
                        }
                    }
                } else if text.hasPrefix("MONITORINPUT/2 SYNC_MON ") {
                    if peerIp != ip { peerIp = ip }
                    // MONITORINPUT/2 SYNC_MON <key> <name>
                    let rest = String(text.dropFirst("MONITORINPUT/2 SYNC_MON ".count))
                    let parts = rest.split(separator: " ", maxSplits: 1, omittingEmptySubsequences: true)
                    if parts.count == 2 {
                        let key = String(parts[0])
                        let name = String(parts[1]).trimmingCharacters(in: .whitespacesAndNewlines)
                        if key != "-", !name.isEmpty {
                            DispatchQueue.main.async { Link.onSyncMon?(key, name) }
                        }
                    }
                }
            }
        }
    }

    /// 这个地址是不是本机自己的
    static func isSelf(_ ip: String) -> Bool {
        if ip.hasPrefix("127.") { return true }
        var ifap: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifap) == 0, let first = ifap else { return false }
        defer { freeifaddrs(first) }
        var cur: UnsafeMutablePointer<ifaddrs>? = first
        while let p = cur {
            defer { cur = p.pointee.ifa_next }
            guard let sa = p.pointee.ifa_addr, sa.pointee.sa_family == sa_family_t(AF_INET) else { continue }
            var buf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
            var a = sa.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { $0.pointee.sin_addr }
            if inet_ntop(AF_INET, &a, &buf, socklen_t(INET_ADDRSTRLEN)) != nil,
               String(cString: buf) == ip { return true }
        }
        return false
    }

}

// MARK: - 开机自启（LaunchAgent）

enum Autostart {
    static var plistPath: String {
        ("~/Library/LaunchAgents/cn.monitorinput.switcher.plist" as NSString).expandingTildeInPath
    }

    static var isEnabled: Bool {
        FileManager.default.fileExists(atPath: plistPath)
    }

    /// 应用被改名或挪了位置（比如从 MonitorInputMac.app 换成 MonitorInput.app）之后，
    /// 旧的开机项还指着老路径，开机就起不来了。启动时悄悄修一下。
    static func repair() {
        guard isEnabled, let exe = Bundle.main.executablePath else { return }
        guard let dict = NSDictionary(contentsOfFile: plistPath) as? [String: Any],
              let args = dict["ProgramArguments"] as? [String],
              let current = args.first else { return }
        if current == exe { return }
        set(true)          // 用当前路径重写一份
    }

    static func set(_ on: Bool) {
        if on {
            guard let exe = Bundle.main.executablePath else { return }
            let dict: [String: Any] = [
                "Label": "cn.monitorinput.switcher",
                "ProgramArguments": [exe],
                "RunAtLoad": true,
                "KeepAlive": false
            ]
            let dir = (plistPath as NSString).deletingLastPathComponent
            try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
            (dict as NSDictionary).write(toFile: plistPath, atomically: true)
        } else {
            try? FileManager.default.removeItem(atPath: plistPath)
        }
    }
}

// MARK: - 镜像控制
//
// 为什么需要它：
// USB-C 一旦插上，显示器就会通过 DP Alt Mode 向 Mac 上报「我接了屏」，
// 即使显示器当前显示的是 DP 画面。macOS 于是照常扩展桌面，
// 窗口/光标跑到那块看不见的屏上就找不回来了。
// 把外接屏设为「镜像内建屏」后，桌面不再被扩展出去，内容只会重复，不会丢失。
// 这是纯软件手段，和「换一根纯充电线」互为补充。

enum DisplayMirror {
    /// 必须用 CGGetOnlineDisplayList：外接屏进入镜像后会从 CGGetActiveDisplayList 里消失，
    /// 用 Active 列表会导致还原扩展桌面时找不到外接屏而永远无法取消镜像。
    static func onlineDisplays() -> [CGDirectDisplayID] {
        var count: UInt32 = 0
        guard CGGetOnlineDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
        var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetOnlineDisplayList(count, &ids, &count) == .success else { return [] }
        return Array(ids.prefix(Int(count)))
    }

    static var builtin: CGDirectDisplayID? {
        onlineDisplays().first { CGDisplayIsBuiltin($0) != 0 }
    }

    static var external: CGDirectDisplayID? {
        onlineDisplays().first { CGDisplayIsBuiltin($0) == 0 }
    }

    /// 指定外接屏（默认第一块）当前是否处于镜像状态
    static func isMirrored(target: CGDirectDisplayID? = nil) -> Bool {
        guard let ext = target ?? external else { return false }
        return CGDisplayIsInMirrorSet(ext) != 0
    }

    static var isMirrored: Bool { isMirrored(target: nil) }

    /// on = true  → 将指定外接屏临时镜像到内建屏（多屏时只收拢这一块，不影响其它外接屏）
    /// on = false → 恢复该外接屏为扩展桌面
    @discardableResult
    static func set(_ on: Bool, target: CGDirectDisplayID? = nil) -> Bool {
        guard let ext = target ?? external, let host = builtin else {
            Log.w("镜像切换跳过：未同时检测到内建屏与外接屏")
            return false
        }
        var config: CGDisplayConfigRef?
        let beginErr = CGBeginDisplayConfiguration(&config)
        guard beginErr == .success, let cfg = config else {
            Log.w("CGBeginDisplayConfiguration 失败: \(beginErr.rawValue)")
            return false
        }

        let err = on
            ? CGConfigureDisplayMirrorOfDisplay(cfg, ext, host)
            : CGConfigureDisplayMirrorOfDisplay(cfg, ext, kCGNullDirectDisplay)

        guard err == .success else {
            CGCancelDisplayConfiguration(cfg)
            Log.w("CGConfigureDisplayMirrorOfDisplay(\(on)) 失败: \(err.rawValue)")
            return false
        }
        let done = CGCompleteDisplayConfiguration(cfg, .forSession)
        if done != .success {
            Log.w("CGCompleteDisplayConfiguration 失败: \(done.rawValue)")
            return false
        }
        return true
    }
}

// MARK: - 主题

struct Theme {
    let dark: Bool

    /// 强调色与 Windows 版保持一致（琥珀），也和应用图标同色
    static let accentRGB: (CGFloat, CGFloat, CGFloat) = (1.0, 0.69, 0.125)

    var bgTint: NSColor
    var border: NSColor
    var divider: NSColor
    var textPrimary: NSColor
    var textSecondary: NSColor
    var textTertiary: NSColor
    var track: NSColor
    var hover: NSColor
    var pillBg: NSColor
    var pillActiveBg: NSColor
    var accent: NSColor
    var onAccent: NSColor
    var switchOff: NSColor

    static func make(dark: Bool) -> Theme {
        let (ar, ag, ab) = Theme.accentRGB
        if dark {
            let accent = NSColor(srgbRed: ar, green: ag, blue: ab, alpha: 1)
            return Theme(
                dark: true,
                bgTint: NSColor(srgbRed: 0.10, green: 0.11, blue: 0.13, alpha: 0.35),
                border: NSColor(white: 1.0, alpha: 0.14),
                divider: NSColor(white: 1.0, alpha: 0.08),
                textPrimary: NSColor(white: 0.96, alpha: 1),
                textSecondary: NSColor(white: 0.66, alpha: 1),
                textTertiary: NSColor(white: 0.48, alpha: 1),
                track: NSColor(white: 1.0, alpha: 0.075),
                hover: NSColor(white: 1.0, alpha: 0.085),
                pillBg: NSColor(white: 1.0, alpha: 0.08),
                pillActiveBg: accent.withAlphaComponent(0.18),
                accent: accent,
                onAccent: NSColor(srgbRed: 0.12, green: 0.08, blue: 0.02, alpha: 1),
                switchOff: NSColor(white: 1.0, alpha: 0.18)
            )
        } else {
            let accent = NSColor(srgbRed: 0.95, green: 0.62, blue: 0.08, alpha: 1)
            return Theme(
                dark: false,
                bgTint: NSColor(white: 1.0, alpha: 0.30),
                border: NSColor(white: 0.0, alpha: 0.11),
                divider: NSColor(white: 0.0, alpha: 0.075),
                textPrimary: NSColor(srgbRed: 0.10, green: 0.11, blue: 0.13, alpha: 1),
                textSecondary: NSColor(srgbRed: 0.38, green: 0.41, blue: 0.46, alpha: 1),
                textTertiary: NSColor(srgbRed: 0.54, green: 0.57, blue: 0.62, alpha: 1),
                track: NSColor(white: 0.0, alpha: 0.055),
                hover: NSColor(white: 0.0, alpha: 0.06),
                pillBg: NSColor(white: 0.0, alpha: 0.055),
                pillActiveBg: accent.withAlphaComponent(0.16),
                accent: accent,
                onAccent: NSColor(srgbRed: 0.14, green: 0.09, blue: 0.02, alpha: 1),
                switchOff: NSColor(white: 0.0, alpha: 0.16)
            )
        }
    }
}

// MARK: - 布局常量

enum L {
    static let width: CGFloat = 312
    static let pad: CGFloat = 14
    static let headerH: CGFloat = 32
    static let monH: CGFloat = 28
    static let segH: CGFloat = 54
    static let legendH: CGFloat = 18
    static let mirrorH: CGFloat = 40
    static let footerH: CGFloat = 34
    static let radius: CGFloat = 14
    static let gap: CGFloat = 10
    static let segGap: CGFloat = 4
}

// MARK: - 面板数据

struct PanelModel {
    var inputs: [InputSource] = []
    var currentCode: UInt16?
    var currentLabel: String = "未响应"
    var monitors: [String] = []
    var monIndex: Int = 0
    /// 本机插在哪一路（实心点）
    var selfCode: UInt16?
    /// 配对的那台电脑插在哪一路（空心点）
    var peerCode: UInt16?
    /// 配对对端 IP（用于简洁状态提示）
    var peerIp: String = ""
    /// 是否同时存在内建屏与外接屏（可收拢/扩展）
    var canMirror: Bool = false
    /// 外接屏当前是否已镜像到内建屏
    var isMirrored: Bool = false

    var hasDisplay: Bool { !inputs.isEmpty }

    var headerTitle: String {
        if monitors.indices.contains(monIndex) { return monitors[monIndex] }
        return "显示器输入"
    }

    var selectedSeg: Int? {
        guard let c = currentCode else { return nil }
        return inputs.firstIndex { $0.code == c }
    }

    static func height(for m: PanelModel) -> CGFloat {
        var h = L.pad + L.headerH + L.gap
        if m.monitors.count > 1 { h += L.monH + L.gap }
        if m.hasDisplay {
            h += L.segH + 6 + L.legendH + L.gap
        }
        if m.canMirror {
            h += 1 + L.gap + L.mirrorH + L.gap
        }
        h += 1 + 8 + L.footerH + 10
        return h
    }
}

enum RowKind: Int, CaseIterable {
    case settings, quit

    var title: String {
        switch self {
        case .settings: return "设置…"
        case .quit:     return "退出"
        }
    }

    var symbol: String {
        switch self {
        case .settings: return "gearshape"
        case .quit:     return "power"
        }
    }
}

// MARK: - 自绘面板视图

final class PanelView: NSView {

    var model: PanelModel
    private let theme: Theme

    var onPickInput: ((UInt16) -> Void)?
    var onPickMonitor: ((Int) -> Void)?
    var onToggleMirror: (() -> Void)?
    var onRow: ((RowKind) -> Void)?

    // 命中区域
    private var headerRect: NSRect = .zero
    private var monRect: NSRect = .zero
    private var segRect: NSRect = .zero
    private var legendRect: NSRect = .zero
    private var divMirrorRect: NSRect = .zero
    private var mirrorRowRect: NSRect = .zero
    private var divFooterRect: NSRect = .zero
    private var footerRects: [NSRect] = []

    // 交互状态
    private var hoverFooter: Int = -1
    private var hoverMon: Int = -1
    private var hoverSeg: Int = -1
    private var hoverMirror: Bool = false
    private var trackingArea: NSTrackingArea?

    // 指示器动画
    private var indX: CGFloat = 0
    private var indFrom: CGFloat = 0
    private var indTo: CGFloat = 0
    private var indStart: TimeInterval = 0
    private var indDur: TimeInterval = 0
    private var animTimer: Timer?
    private var keyboardIndex: Int?

    init(model: PanelModel, theme: Theme) {
        self.model = model
        self.theme = theme
        super.init(frame: NSRect(x: 0, y: 0, width: L.width, height: PanelModel.height(for: model)))
        wantsLayer = true
        layoutRects()
        syncIndicator(animated: false)
    }

    deinit {
        animTimer?.invalidate()
    }

    required init?(coder: NSCoder) { fatalError() }

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    // MARK: 布局

    private var contentW: CGFloat { L.width - L.pad * 2 }

    private func layoutRects() {
        var y: CGFloat = L.pad

        headerRect = NSRect(x: L.pad, y: y, width: contentW, height: L.headerH)
        y += L.headerH + L.gap

        if model.monitors.count > 1 {
            monRect = NSRect(x: L.pad, y: y, width: contentW, height: L.monH)
            y += L.monH + L.gap
        } else {
            monRect = .zero
        }

        if model.hasDisplay {
            segRect = NSRect(x: L.pad, y: y, width: contentW, height: L.segH)
            y += L.segH + 6
            legendRect = NSRect(x: L.pad + 2, y: y, width: contentW - 4, height: L.legendH)
            y += L.legendH + L.gap
        } else {
            segRect = .zero
            legendRect = .zero
        }

        if model.canMirror {
            divMirrorRect = NSRect(x: L.pad, y: y, width: contentW, height: 1)
            y += 1 + L.gap
            mirrorRowRect = NSRect(x: L.pad - 4, y: y, width: contentW + 8, height: L.mirrorH)
            y += L.mirrorH + L.gap
        } else {
            divMirrorRect = .zero
            mirrorRowRect = .zero
        }

        divFooterRect = NSRect(x: L.pad, y: y, width: contentW, height: 1)
        y += 1 + 8

        let halfW = (contentW - 8) / 2
        footerRects = [
            NSRect(x: L.pad, y: y, width: halfW, height: L.footerH),
            NSRect(x: L.pad + halfW + 8, y: y, width: halfW, height: L.footerH)
        ]
    }

    private func segFrames() -> [NSRect] {
        let n = model.inputs.count
        guard n > 0 else { return [] }
        let inner = segRect.insetBy(dx: L.segGap, dy: L.segGap)
        let count = CGFloat(n)
        let w = (inner.width - L.segGap * (count - 1)) / count
        return (0..<n).map { i in
            NSRect(x: inner.minX + CGFloat(i) * (w + L.segGap),
                   y: inner.minY, width: w, height: inner.height)
        }
    }

    private func monFrames() -> [NSRect] {
        let n = model.monitors.count
        guard n > 0 else { return [] }
        let inner = monRect.insetBy(dx: 3, dy: 3)
        let count = CGFloat(n)
        let w = (inner.width - L.segGap * (count - 1)) / count
        return (0..<n).map { i in
            NSRect(x: inner.minX + CGFloat(i) * (w + L.segGap),
                   y: inner.minY, width: w, height: inner.height)
        }
    }

    // MARK: 指示器

    private func syncIndicator(animated: Bool) {
        guard let idx = model.selectedSeg, idx < segFrames().count else {
            indX = 0
            return
        }
        let target = segFrames()[idx].minX
        if animated {
            animateIndicator(to: target, duration: 0.24)
        } else {
            indX = target
            indTo = target
        }
    }

    private func animateIndicator(to x: CGFloat, duration: TimeInterval) {
        indFrom = indX
        indTo = x
        indStart = CACurrentMediaTime()
        indDur = duration
        animTimer?.invalidate()
        animTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] t in
            guard let self else { t.invalidate(); return }
            let p = min(1.0, (CACurrentMediaTime() - self.indStart) / self.indDur)
            let e = 1 - pow(1 - p, 3)          // easeOutCubic
            self.indX = self.indFrom + (self.indTo - self.indFrom) * CGFloat(e)
            self.needsDisplay = true
            if p >= 1 {
                t.invalidate()
                self.animTimer = nil
                self.indX = self.indTo
            }
        }
    }

    // MARK: 外部更新

    func apply(currentCode: UInt16?, label: String, animated: Bool) {
        guard keyboardIndex == nil else { return }
        model.currentCode = currentCode
        model.currentLabel = label
        syncIndicator(animated: animated)
        needsDisplay = true
    }

    func flushPendingInput() {
        animTimer?.invalidate()
        animTimer = nil
    }

    func refresh(model newModel: PanelModel) {
        keyboardIndex = nil
        model = newModel
        layoutRects()
        syncIndicator(animated: false)
        needsDisplay = true
    }

    // MARK: 绘制

    override func draw(_ dirtyRect: NSRect) {
        let bounds = self.bounds

        // 轻柔半透明叠色 + 细边高光（配合底层 NSVisualEffectView 毛玻璃）
        let path = NSBezierPath(roundedRect: bounds.insetBy(dx: 0.5, dy: 0.5),
                                xRadius: L.radius, yRadius: L.radius)
        theme.bgTint.setFill()
        path.fill()
        theme.border.setStroke()
        path.lineWidth = 1
        path.stroke()

        drawHeader()
        if model.monitors.count > 1 { drawMonitorRow() }
        if model.hasDisplay {
            drawSegments()
            drawLegend()
        }
        if model.canMirror {
            fill(divMirrorRect, theme.divider)
            drawMirrorRow()
        }
        fill(divFooterRect, theme.divider)
        drawFooter()
    }

    private func fill(_ r: NSRect, _ color: NSColor) {
        guard r.width > 0, r.height > 0 else { return }
        color.setFill()
        NSBezierPath(rect: r).fill()
    }

    private func drawHeader() {
        // 左侧标题（显示器名）
        text(model.headerTitle,
             in: NSRect(x: headerRect.minX, y: headerRect.minY,
                        width: headerRect.width * 0.52, height: headerRect.height),
             size: 13.5, weight: .semibold, color: theme.textPrimary)

        // 右侧状态胶囊（● USB-C 或 不在这一路）
        let ok = model.currentCode != nil
        let value = model.currentLabel
        let font = NSFont.systemFont(ofSize: 11.5, weight: .semibold)
        let textW = (value as NSString).size(withAttributes: [.font: font]).width
        let dotSize: CGFloat = 6
        let padH: CGFloat = 9
        let pillH: CGFloat = 24
        let pillW = padH * 2 + textW + (ok ? dotSize + 6 : 0)
        let pillRect = NSRect(x: headerRect.maxX - pillW,
                              y: headerRect.midY - pillH / 2,
                              width: pillW, height: pillH)

        (ok ? theme.pillActiveBg : theme.pillBg).setFill()
        NSBezierPath(roundedRect: pillRect, xRadius: pillH / 2, yRadius: pillH / 2).fill()

        var tx = pillRect.minX + padH
        if ok {
            let dotRect = NSRect(x: tx, y: pillRect.midY - dotSize / 2, width: dotSize, height: dotSize)
            theme.accent.setFill()
            NSBezierPath(ovalIn: dotRect).fill()
            tx += dotSize + 6
        }
        text(value,
             in: NSRect(x: tx, y: pillRect.minY, width: textW + 2, height: pillRect.height),
             size: 11.5, weight: .semibold,
             color: ok ? theme.accent : theme.textSecondary)
    }

    private func drawMonitorRow() {
        let bg = NSBezierPath(roundedRect: monRect, xRadius: 8, yRadius: 8)
        theme.track.setFill()
        bg.fill()

        let frames = monFrames()
        for (i, f) in frames.enumerated() {
            let selected = (i == model.monIndex)
            let hovered = (i == hoverMon)

            if selected {
                theme.pillActiveBg.setFill()
                NSBezierPath(roundedRect: f, xRadius: 6, yRadius: 6).fill()
            } else if hovered {
                theme.hover.setFill()
                NSBezierPath(roundedRect: f, xRadius: 6, yRadius: 6).fill()
            }

            text(model.monitors[i], in: f, size: 11.5, weight: selected ? .semibold : .regular,
                 color: selected ? theme.accent : theme.textSecondary, align: .center)
        }
    }

    private func drawSegments() {
        let track = NSBezierPath(roundedRect: segRect, xRadius: 11, yRadius: 11)
        theme.track.setFill()
        track.fill()

        let frames = segFrames()
        guard !frames.isEmpty else { return }

        // 悬停提示（非选中段）
        if hoverSeg >= 0, hoverSeg < frames.count, hoverSeg != model.selectedSeg {
            let f = frames[hoverSeg]
            theme.hover.setFill()
            NSBezierPath(roundedRect: f, xRadius: 8, yRadius: 8).fill()
        }

        // 选中高亮块（带柔和阴影和滑动动画）
        if let idx = model.selectedSeg, idx < frames.count {
            let f = frames[idx]
            let r = NSRect(x: indX, y: f.minY, width: f.width, height: f.height)
            NSGraphicsContext.saveGraphicsState()
            let shadow = NSShadow()
            shadow.shadowColor = NSColor.black.withAlphaComponent(theme.dark ? 0.30 : 0.16)
            shadow.shadowOffset = NSSize(width: 0, height: -1)
            shadow.shadowBlurRadius = 4
            shadow.set()
            theme.accent.setFill()
            NSBezierPath(roundedRect: r, xRadius: 8, yRadius: 8).fill()
            NSGraphicsContext.restoreGraphicsState()
        }

        for (i, f) in frames.enumerated() {
            let selected = (i == model.selectedSeg)
            text(model.inputs[i].short, in: f, size: 12, weight: selected ? .semibold : .medium,
                 color: selected ? theme.onAccent : theme.textPrimary.withAlphaComponent(0.82),
                 align: .center)
        }

        // 右上角小圆点：实心 = 本机，空心 = 对端
        let dot: CGFloat = 5.5
        for (i, f) in frames.enumerated() {
            let selected = (i == model.selectedSeg)
            let code = model.inputs[i].code
            let dx = f.maxX - 11.5
            let dy = f.minY + 6.5
            let rect = NSRect(x: dx, y: dy, width: dot, height: dot)

            if let selfCode = model.selfCode, code == selfCode {
                (selected ? theme.onAccent : theme.accent).setFill()
                NSBezierPath(ovalIn: rect).fill()
            }
            if let peer = model.peerCode, code == peer, peer != model.selfCode {
                let p = NSBezierPath(ovalIn: rect)
                p.lineWidth = 1.25
                (selected ? theme.onAccent : theme.textSecondary).setStroke()
                p.stroke()
            }
        }
    }

    private func drawLegend() {
        let dotSize: CGFloat = 5
        var x = legendRect.minX
        let cy = legendRect.midY

        // 实心 = 本机
        theme.accent.setFill()
        NSBezierPath(ovalIn: NSRect(x: x, y: cy - dotSize / 2, width: dotSize, height: dotSize)).fill()
        x += dotSize + 5
        text("本机", in: NSRect(x: x, y: legendRect.minY, width: 32, height: legendRect.height),
             size: 10.5, weight: .regular, color: theme.textTertiary)
        x += 34

        // 空心 = 对端
        let ring = NSBezierPath(ovalIn: NSRect(x: x, y: cy - dotSize / 2, width: dotSize, height: dotSize))
        ring.lineWidth = 1.1
        theme.textTertiary.setStroke()
        ring.stroke()
        x += dotSize + 5
        text("对端", in: NSRect(x: x, y: legendRect.minY, width: 32, height: legendRect.height),
             size: 10.5, weight: .regular, color: theme.textTertiary)

        // 右侧显示配对状态
        let status = !Store.linkEnabled ? "联动已关闭" : (Store.selectedKey != Store.shared || Store.shared.isEmpty ? "本机独用" : (model.peerIp.isEmpty ? "离线" : "已联机 · \(model.peerIp)"))
        text(status,
             in: NSRect(x: x + 32, y: legendRect.minY, width: legendRect.maxX - (x + 32), height: legendRect.height),
             size: 10.5, weight: .regular, color: theme.textTertiary, align: .right)
    }

    private func drawMirrorRow() {
        let r = mirrorRowRect
        if hoverMirror {
            theme.hover.setFill()
            NSBezierPath(roundedRect: r, xRadius: 8, yRadius: 8).fill()
        }

        let sw = switchRect(in: r)
        let titleRect = NSRect(x: r.minX + 8, y: r.minY + 3, width: sw.minX - r.minX - 16, height: 18)
        let subRect = NSRect(x: r.minX + 8, y: r.minY + 20, width: sw.minX - r.minX - 16, height: 15)

        text("收拢外接屏", in: titleRect, size: 12.5, weight: .medium, color: theme.textPrimary)
        text(model.isMirrored ? "已镜像到内建屏，窗口不再跑偏" : "当前为扩展桌面",
             in: subRect, size: 10.5, weight: .regular,
             color: model.isMirrored ? theme.accent : theme.textTertiary)

        drawSwitch(model.isMirrored, in: sw)
    }

    private func drawFooter() {
        for kind in RowKind.allCases {
            let i = kind.rawValue
            guard i < footerRects.count else { continue }
            let r = footerRects[i]
            let hovered = (i == hoverFooter)

            if hovered {
                theme.hover.setFill()
                NSBezierPath(roundedRect: r, xRadius: 8, yRadius: 8).fill()
            }

            let fg = kind == .quit ? theme.textSecondary : theme.textPrimary
            let iconSize: CGFloat = 13
            let font = NSFont.systemFont(ofSize: 12, weight: .medium)
            let tw = (kind.title as NSString).size(withAttributes: [.font: font]).width
            let totalW = iconSize + 5 + tw
            let startX = r.midX - totalW / 2

            if let sym = NSImage(systemSymbolName: kind.symbol, accessibilityDescription: nil)?
                .withSymbolConfiguration(.init(pointSize: 12, weight: .medium)) {
                let tinted = tint(image: sym, color: fg)
                tinted.draw(in: NSRect(x: startX, y: r.midY - iconSize / 2, width: iconSize, height: iconSize))
            }
            text(kind.title,
                 in: NSRect(x: startX + iconSize + 5, y: r.minY, width: tw + 2, height: r.height),
                 size: 12, weight: .medium, color: fg)
        }
    }

    private func tint(image: NSImage, color: NSColor) -> NSImage {
        let out = image.copy() as! NSImage
        out.lockFocus()
        color.set()
        NSRect(origin: .zero, size: out.size).fill(using: .sourceAtop)
        out.unlockFocus()
        out.isTemplate = false
        return out
    }

    private func switchRect(in row: NSRect) -> NSRect {
        let w: CGFloat = 34, h: CGFloat = 20
        return NSRect(x: row.maxX - w - 8, y: row.midY - h / 2, width: w, height: h)
    }

    private func drawSwitch(_ on: Bool, in r: NSRect) {
        let radius = r.height / 2
        (on ? theme.accent : theme.switchOff).setFill()
        NSBezierPath(roundedRect: r, xRadius: radius, yRadius: radius).fill()

        let d = r.height - 4
        let x = on ? r.maxX - d - 2 : r.minX + 2
        let knob = NSRect(x: x, y: r.minY + 2, width: d, height: d)
        NSColor.white.setFill()
        NSBezierPath(ovalIn: knob).fill()
    }

    private func text(_ s: String, in rect: NSRect, size: CGFloat, weight: NSFont.Weight,
                      color: NSColor, align: NSTextAlignment = .left) {
        let p = NSMutableParagraphStyle()
        p.alignment = align
        p.lineBreakMode = .byTruncatingTail
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: size, weight: weight),
            .foregroundColor: color,
            .paragraphStyle: p
        ]
        let h = (s as NSString).size(withAttributes: attrs).height
        let drawRect = NSRect(x: rect.minX, y: rect.midY - h / 2, width: rect.width, height: h)
        (s as NSString).draw(in: drawRect, withAttributes: attrs)
    }

    // MARK: 交互

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let t = trackingArea { removeTrackingArea(t) }
        let t = NSTrackingArea(rect: bounds,
                               options: [.mouseMoved, .mouseEnteredAndExited, .activeAlways, .inVisibleRect],
                               owner: self, userInfo: nil)
        addTrackingArea(t)
        trackingArea = t
    }

    override func mouseMoved(with event: NSEvent) {
        let p = convert(event.locationInWindow, from: nil)
        let ftr = footerRects.firstIndex { $0.contains(p) } ?? -1
        let mon = monFrames().firstIndex { $0.contains(p) } ?? -1
        let seg = segFrames().firstIndex { $0.contains(p) } ?? -1
        let mir = model.canMirror && mirrorRowRect.contains(p)
        if ftr != hoverFooter || mon != hoverMon || seg != hoverSeg || mir != hoverMirror {
            hoverFooter = ftr
            hoverMon = mon
            hoverSeg = seg
            hoverMirror = mir
            needsDisplay = true
        }
    }

    override func mouseExited(with event: NSEvent) {
        if hoverFooter != -1 || hoverMon != -1 || hoverSeg != -1 || hoverMirror {
            hoverFooter = -1; hoverMon = -1; hoverSeg = -1; hoverMirror = false
            needsDisplay = true
        }
    }

    override func mouseDown(with event: NSEvent) {
        let p = convert(event.locationInWindow, from: nil)

        if let i = monFrames().firstIndex(where: { $0.contains(p) }) {
            if i != model.monIndex { onPickMonitor?(i) }
            return
        }

        if let i = segFrames().firstIndex(where: { $0.contains(p) }) {
            pickSegment(i)
            return
        }

        if model.canMirror && mirrorRowRect.contains(p) {
            onToggleMirror?()
            return
        }

        if let i = footerRects.firstIndex(where: { $0.contains(p) }) {
            onRow?(RowKind.allCases[i])
            return
        }
    }

    private func pickSegment(_ i: Int) {
        guard model.inputs.indices.contains(i) else { return }
        onPickInput?(model.inputs[i].code)
    }

    override func keyDown(with event: NSEvent) {
        if event.keyCode == 53 { window?.resignKey(); return }
        let n = model.inputs.count
        guard n > 0 else { return }
        switch event.keyCode {
        case 123,124:
            let right = event.keyCode == 124
            let idx = keyboardIndex ?? model.selectedSeg ?? (right ? -1 : 0)
            let next = (idx + (right ? 1 : -1) + n) % n
            keyboardIndex = next
            model.currentCode = model.inputs[next].code
            model.currentLabel = "回车切换 · " + model.inputs[next].title
            syncIndicator(animated: true)
            needsDisplay = true
        case 36,76:
            if let idx = keyboardIndex ?? model.selectedSeg { pickSegment(idx) }
        default: super.keyDown(with: event)
        }
    }
}

// MARK: - 无边框面板

final class PopupPanel: NSPanel {
    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { false }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private var statusItem: NSStatusItem!
    private var displays: [DDCDisplay] = []
    private var panel: PopupPanel?
    private var panelView: PanelView?
    private var lastKnownInput: UInt16?
    private var refreshing = false
    private let ddcQueue = DispatchQueue(label: "MonitorInput.DDC")
    private var switching = false
    private var pendingTarget: UInt16?
    private var pendingSince = Date.distantPast
    private var sharedIndex: Int? {
        let matches = displays.indices.filter { displays[$0].key == Store.shared }
        guard !Store.shared.isEmpty, displays.count == 1, matches.count == 1 else { return nil }
        return matches[0]
    }
    private var linkedSelection: Bool {
        Link.online && (current?.key ?? Store.shared) == Store.shared
    }
    private func updateSharedPort() {
        Link.sharedPort = sharedIndex.map { Store.effectiveSelfPort($0) } ?? 0
        if displays.count > 1 { Link.localActive = false }
    }
    private func status(_ text: String) {
        Log.w(text)
        statusItem.button?.toolTip = text
        if let button = statusItem.button {
            let tip = NSPopover()
            let vc = NSViewController()
            let label = NSTextField(labelWithString: text)
            label.sizeToFit()
            label.setFrameOrigin(NSPoint(x: 12, y: 10))
            vc.view = NSView(frame: NSRect(x: 0, y: 0, width: label.frame.width+24, height: label.frame.height+20))
            vc.view.addSubview(label)
            tip.contentViewController = vc
            tip.behavior = .transient
            tip.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
            DispatchQueue.main.asyncAfter(deadline: .now()+3) { tip.close() }
        }
    }
    /// 是我们自己把外接屏镜像掉的（仅用户主动切走且开了 collapseDesktop 时）。
    private var manuallyExtended = false
    private var autoMirrored = false
    /// 区分程序自己改镜像与用户在系统设置里手动改布局
    private var applyingMirror = false
    private var closingPanel = false
    /// 连续几次读不到 DDC，用来消抖与状态文案判断
    private var darkTicks = 0
    private var tickTimer: Timer?

    private var selIndex: Int {
        get { UserDefaults.standard.integer(forKey: "SelectedDisplay") }
        set { UserDefaults.standard.set(newValue, forKey: "SelectedDisplay") }
    }

    private var currentIndex: Int {
        if let key = UserDefaults.standard.string(forKey: "SelectedKey"), !key.isEmpty,
           let idx = displays.firstIndex(where: { $0.key == key }) { return idx }
        let i = selIndex
        return (i >= 0 && i < displays.count) ? i : 0
    }

    private var current: DDCDisplay? {
        guard !displays.isEmpty else { return nil }
        return displays[currentIndex]
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.accessory)

        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let button = statusItem.button {
            let img = NSImage(systemSymbolName: "arrow.left.arrow.right",
                              accessibilityDescription: "切换显示器输入源")
            img?.isTemplate = true
            button.image = img
            button.toolTip = "MonitorInput"
            button.target = self
            button.action = #selector(togglePanel)
            button.sendAction(on: [.leftMouseUp, .rightMouseUp])
        }

        Log.rotateIfNeeded()
        Link.version = (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String) ?? "?"
        if mi_valid(Store.code) == 0 { Store.renewCode() }

        Autostart.repair()
        displays = DisplayScanner.scan()
        Link.selfPort = Store.effectiveSelfPort(currentIndex)
        Log.w("启动 v\(Link.version)，扫到 \(displays.count) 块外接屏，本机端口 0x\(String(format: "%02X", Int(Link.selfPort)))")
        for (i, d) in displays.enumerated() {
            let k = d.key.isEmpty ? "未知型号" : d.key
            Log.w("  显示器 \(i + 1)：\(d.name) [\(k)]")
        }

        NotificationCenter.default.addObserver(
            forName: NSApplication.didChangeScreenParametersNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            guard let self else { return }
            self.displays = DisplayScanner.scan()
            Store.selectedKey = self.current?.key ?? Store.shared
            self.updateSharedPort()
            self.settingsWC?.refreshDynamicLabels()
            if let v = self.panelView {
                v.model.canMirror = (DisplayMirror.external != nil && DisplayMirror.builtin != nil)
                v.model.isMirrored = DisplayMirror.isMirrored(target: self.current?.displayID)
                v.needsDisplay = true
            }
            guard !self.applyingMirror else { return }
            if self.autoMirrored {
                self.autoMirrored = false
                self.manuallyExtended = true
                Log.w("检测到用户手动调整了显示布局，停止自动还原/镜像")
            }
        }

        Link.onRestored = { [weak self] key, code in
            guard let self, key == Store.shared else { return }
            self.displays = DisplayScanner.scan()
            if let idx = self.sharedIndex, code == Store.effectiveSelfPort(idx) {
                self.refreshCurrentInput()
            }
        }
        Link.onSwitchRequest = { [weak self] code, key in self?.applyRemoteSwitch(code, key: key) }
        Link.onPeerUpdated = { [weak self] in
            guard let self else { return }
            self.settingsWC?.refreshDynamicLabels()
            if let v = self.panelView {
                v.model.peerCode = self.linkedSelection && Link.peerPort != 0 ? Link.peerPort : nil
                v.model.peerIp = self.linkedSelection ? Link.peerIp : ""
                v.needsDisplay = true
            }
        }
        Link.onSyncInput = { [weak self] key, code, title, short in
            guard let self else { return }
            if !key.isEmpty {
                let knownKeys = self.displays.map(\.key).filter { !$0.isEmpty }
                if !knownKeys.isEmpty && !knownKeys.contains(where: { $0.caseInsensitiveCompare(key) == .orderedSame }) {
                    Log.w("忽略非本机显示器 [\(key)] 的输入源改名同步")
                    return
                }
            }
            guard key == Store.shared, self.sharedIndex != nil else { return }
            let previous = Store.selectedKey
            Store.selectedKey = key
            Store.setInput(code, title: title, short: short)
            Store.selectedKey = previous
            Log.w("已同步对端输入源名称：0x\(String(format: "%02X", Int(code))) -> \(title)|\(short)")
            self.panelView?.refresh(model: self.buildModel())
            self.settingsWC?.reloadForExternalSync()
        }
        Link.onSyncMon = { [weak self] key, name in
            guard let self else { return }
            guard key == Store.shared, self.sharedIndex != nil else { return }
            let idx: Int?
            if let hit = self.displays.firstIndex(where: { $0.key.caseInsensitiveCompare(key) == .orderedSame }) {
                idx = hit
            } else if self.displays.count == 1 && self.displays[0].key.isEmpty {
                idx = 0
            } else {
                idx = nil
            }
            guard let i = idx else {
                Log.w("忽略非本机显示器 [\(key)] 的显示器改名同步")
                return
            }
            Store.setDisplayName(name, i)
            self.displays = DisplayScanner.scan()
            Log.w("已同步对端显示器名称：[\(key)] -> \(name)")
            self.panelView?.refresh(model: self.buildModel())
            self.settingsWC?.reloadForExternalSync()
        }
        Store.selectedKey = current?.key ?? Store.shared
        updateSharedPort()
        Link.startListening()
        if Store.linkEnabled {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) {
                Link.pair()
            }
        }
        startTicking()
    }

    // MARK: 面板

    @objc private func togglePanel() {
        if panel != nil { closePanel(); return }
        showPanel()
    }

    private func isDark() -> Bool {
        let appearance = NSApp.effectiveAppearance
        return appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua
    }

    private func buildModel() -> PanelModel {
        var m = PanelModel()
        m.inputs = Config.inputs
        m.monitors = displays.map { $0.name }
        m.monIndex = currentIndex
        let selfP = Link.selfPort != 0 ? Link.selfPort : Store.effectiveSelfPort(currentIndex)
        m.selfCode = selfP != 0 ? selfP : nil
        m.peerCode = linkedSelection && Link.peerPort != 0 ? Link.peerPort : nil
        m.peerIp = linkedSelection ? Link.peerIp : ""
        m.canMirror = (DisplayMirror.external != nil && DisplayMirror.builtin != nil)
        m.isMirrored = DisplayMirror.isMirrored(target: current?.displayID)

        m.currentCode = lastKnownInput ?? (linkedSelection && Link.peerActive ? m.peerCode : nil)
        if let c = m.currentCode {
            m.currentLabel = title(for: c)
        } else if displays.isEmpty || darkTicks >= 1 {
            m.currentLabel = "输入未知"
        } else {
            m.currentLabel = "读取中…"
        }
        return m
    }

    private func showPanel() {
        displays = DisplayScanner.scan()
        Link.selfPort = Store.effectiveSelfPort(currentIndex)

        Store.selectedKey = current?.key ?? Store.shared
        let theme = Theme.make(dark: isDark())
        let model = buildModel()
        let h = PanelModel.height(for: model)
        let size = NSSize(width: L.width, height: h)

        let view = PanelView(model: model, theme: theme)
        view.onPickInput = { [weak self] code in self?.commitInput(code) }
        view.onPickMonitor = { [weak self] i in self?.selectMonitor(i) }
        view.onToggleMirror = { [weak self] in self?.toggleMirrorManual() }
        view.onRow = { [weak self] kind in self?.handleRow(kind) }

        // 原生毛玻璃底层容器
        let effect = NSVisualEffectView(frame: NSRect(origin: .zero, size: size))
        effect.material = .popover
        effect.blendingMode = .behindWindow
        effect.state = .active
        effect.wantsLayer = true
        effect.layer?.cornerRadius = L.radius
        effect.layer?.masksToBounds = true
        view.frame = effect.bounds
        view.autoresizingMask = [.width, .height]
        effect.addSubview(view)

        let p = PopupPanel(contentRect: NSRect(origin: .zero, size: size),
                           styleMask: [.borderless],
                           backing: .buffered,
                           defer: false)
        p.contentView = effect
        p.isOpaque = false
        p.backgroundColor = .clear
        p.hasShadow = true
        p.level = .statusBar
        p.isFloatingPanel = true
        p.hidesOnDeactivate = false
        p.animationBehavior = .none
        p.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
        p.delegate = self
        p.setFrame(NSRect(origin: panelOrigin(for: size), size: size), display: false)

        panel = p
        panelView = view

        p.alphaValue = 0
        NSApp.activate(ignoringOtherApps: true)
        p.makeKeyAndOrderFront(nil)
        p.makeFirstResponder(view)

        NSAnimationContext.runAnimationGroup { ctx in
            ctx.duration = 0.13
            ctx.timingFunction = CAMediaTimingFunction(name: .easeOut)
            p.animator().alphaValue = 1
        }

        refreshCurrentInput()
    }

    private func panelOrigin(for size: NSSize) -> NSPoint {
        guard let button = statusItem.button, let win = button.window else {
            return NSPoint(x: 200, y: 200)
        }
        let rectInWindow = button.convert(button.bounds, to: nil)
        let rectOnScreen = win.convertToScreen(rectInWindow)

        var x = rectOnScreen.midX - size.width / 2
        var y = rectOnScreen.minY - size.height - 6

        if let screen = win.screen ?? NSScreen.main {
            let vf = screen.visibleFrame
            x = min(max(x, vf.minX + 6), vf.maxX - size.width - 6)
            if y < vf.minY + 6 {
                y = rectOnScreen.maxY + 6
            }
        }
        return NSPoint(x: x, y: y)
    }

    private func closePanel() {
        guard !closingPanel else { return }
        closingPanel = true
        let view = panelView
        panel?.delegate = nil
        panel?.orderOut(nil)
        panel?.close()
        panel = nil
        panelView = nil
        closingPanel = false
        view?.flushPendingInput()
    }

    private func refreshCurrentInput() {
        guard !switching, !refreshing, let d = current else { return }
        refreshing = true
        let idx = currentIndex
        ddcQueue.async { [weak self] in
            let code = d.currentInput
            DispatchQueue.main.async {
                guard let self else { return }
                self.refreshing = false
                guard !self.switching, idx == self.currentIndex, self.current?.key == d.key else { return }
                self.lastKnownInput = code
                if let c = code {
                    self.darkTicks = 0
                    if Config.inputs.contains(where: { $0.code == c }) {
                        Store.setDetectedSelfPort(c,idx)
                    }
                    Link.selfPort = Store.effectiveSelfPort(idx)
                    if self.pendingTarget == c && d.key == Store.shared {
                        self.pendingTarget = nil
                        self.status("已确认共享屏切回本机")
                    }
                }
                if idx == self.sharedIndex {
                    self.updateSharedPort()
                    Link.localActive = code != nil && code == Link.sharedPort
                    if Link.localActive { self.manuallyExtended = false }
                    if !self.manuallyExtended && self.displays.count == 1 && code == nil && self.darkTicks >= 1 && Link.online && Link.peerActive &&
                        self.pendingTarget == nil && Link.peerPort != 0 && Link.peerPort != Link.sharedPort,
                        let did = d.displayID {
                        self.mirrorNow(target: did)
                    }
                }
                self.syncMirror(ddcOK: code != nil, currentCode: code)
                if let v = self.panelView {
                    let model = self.buildModel()
                    v.model.selfCode = model.selfCode
                    v.model.peerCode = model.peerCode
                    v.model.peerIp = model.peerIp
                    v.model.isMirrored = model.isMirrored
                    v.apply(currentCode: model.currentCode,label: model.currentLabel,animated: true)
                }
            }
        }
    }

    // MARK: 动作

    private func toggleMirrorManual() {
        let targetOn = !DisplayMirror.isMirrored(target: current?.displayID)
        if setMirror(targetOn) {
            manuallyExtended = !targetOn
            autoMirrored = false
            Log.w(targetOn ? "手动收拢外接屏到内建屏" : "手动恢复扩展桌面")
            if let v = panelView {
                v.model.isMirrored = targetOn
                v.needsDisplay = true
            }
            settingsWC?.refreshDynamicLabels()
        }
    }

    private func commitInput(_ code: UInt16) {
        let target = current
        closePanel()
        switchDisplay(target, code: code, remote: false)
    }

    private func switchDisplay(_ target: DDCDisplay?, code: UInt16, remote: Bool) {
        guard !switching else { return }
        let key = target?.key ?? Store.shared
        let shared = !key.isEmpty && key == Store.shared && Store.linkEnabled
        if remote && (!shared || sharedIndex == nil || displays.count != 1) { return }
        if shared && displays.count > 1 {
            status("多个外接屏无法可靠匹配 DDC，已暂停联动")
            return
        }
        let idx = target.flatMap { t in displays.firstIndex { $0 === t } }
        let local = idx.map { Store.effectiveSelfPort($0) } ?? 0
        if remote && (local == code || (Link.online && Link.peerPort != 0 && code != Link.peerPort)) { return }
        switching = true
        ddcQueue.async { [weak self] in
            let result = target?.switchInput(code) ?? .unreachable
            DispatchQueue.main.async {
                guard let self else { return }
                self.switching = false
                switch result {
                case .unreachable:
                    if !remote {
                        if shared && (local == 0 || code == local) && Link.requestSwitch(code: code,key: key) {
                            self.pendingTarget = code
                            self.pendingSince = Date()
                            self.status("已请求对端切换")
                        } else {
                            self.status("无法读取此屏，请检查共享屏和对端状态")
                        }
                    }
                case .failed:
                    self.status("切换未成功，已保留当前桌面")
                case .done:
                    self.lastKnownInput = nil
                    if shared {
                        Link.localActive = false
                        Link.announceRestore(code: code,key: key)

                    }
                }
                self.displays = DisplayScanner.scan()
                self.refreshCurrentInput()
            }
        }
    }

    private func startTicking() {
        tickTimer?.invalidate()
        tickTimer = Timer.scheduledTimer(withTimeInterval: 4, repeats: true) { [weak self] _ in
            self?.tick()
        }
    }

    private func tick() {
        if displays.isEmpty || autoMirrored { displays = DisplayScanner.scan() }
        if currentIndex != sharedIndex { Link.localActive = false }
        if pendingTarget != nil && Date().timeIntervalSince(pendingSince) > 15 {
            pendingTarget = nil
            status("未确认切换，请检查对端及输入源")
        }
        updateSharedPort()
        Link.startListening()
        Link.pair()
        settingsWC?.refreshDynamicLabels()
        refreshCurrentInput()
    }

    private func setMirror(_ on: Bool, target: CGDirectDisplayID? = nil) -> Bool {
        applyingMirror = true
        let ok = DisplayMirror.set(on, target: target ?? current?.displayID)
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { [weak self] in
            self?.applyingMirror = false
        }
        return ok
    }

    /// 轮询阶段只负责「把之前收拢的屏在画面切回本机时还原回来」，绝不主动触发镜像。
    private func syncMirror(ddcOK: Bool, currentCode: UInt16?) {
        if ddcOK { darkTicks = 0 } else { darkTicks += 1 }
        guard autoMirrored, currentIndex == sharedIndex, DisplayMirror.external != nil else { return }

        let selfP = Link.selfPort != 0 ? Link.selfPort : Store.effectiveSelfPort(currentIndex)
        let isOnMac = ddcOK && (selfP == 0 || currentCode == selfP)

        if !Store.collapseDesktop || isOnMac {
            if setMirror(false, target: current?.displayID) {
                autoMirrored = false
                Log.w(Store.collapseDesktop ? "画面已回到本机，自动还原扩展桌面" : "自动收拢已关闭，还原扩展桌面")
            }
        }
    }

    /// Called after peer confirmation and repeated local read failures.
    private func mirrorNow(target: CGDirectDisplayID? = nil) {
        guard Store.collapseDesktop else { return }
        let did = target ?? current?.displayID
        guard (did ?? DisplayMirror.external) != nil, !DisplayMirror.isMirrored(target: did) else { return }
        if setMirror(true, target: did) {
            autoMirrored = true
            darkTicks = 2
            Log.w("画面已切离本机，外接屏已镜像收拢到内建屏")
            settingsWC?.refreshDynamicLabels()
        } else {
            Log.w("收拢桌面失败（可能未连接外接屏或无内建屏）")
        }
    }

    /// Only a uniquely bound display can accept a remote write.
    private func applyRemoteSwitch(_ code: UInt16, key: String) {
        guard !key.isEmpty, key == Store.shared, Store.linkEnabled else { return }
        displays = DisplayScanner.scan()
        guard let idx = sharedIndex else { return }
        let old = Store.selectedKey
        Store.selectedKey = key
        let valid = Config.inputs.contains { $0.code == code }
        Store.selectedKey = old
        if valid { switchDisplay(displays[idx], code: code, remote: true) }
    }

    private func selectMonitor(_ index: Int) {
        guard index >= 0, index < displays.count else { return }
        selIndex = index
        Store.selectedKey = displays[index].key
        UserDefaults.standard.set(Store.selectedKey,forKey: "SelectedKey")
        lastKnownInput = nil
        Link.selfPort = Store.effectiveSelfPort(index)
        guard let view = panelView else { return }
        var m = buildModel()
        m.monIndex = index
        m.selfCode = Link.selfPort != 0 ? Link.selfPort : nil
        m.currentCode = nil
        m.currentLabel = "读取中…"
        view.refresh(model: m)
        refreshCurrentInput()
    }

    private func handleRow(_ kind: RowKind) {
        switch kind {
        case .settings:
            closePanel()
            showSettings()
        case .quit:
            NSApp.terminate(nil)
        }
    }

    // MARK: 设置

    private var settingsWC: SettingsWindowController?

    private func showSettings() {
        if settingsWC == nil {
            let c = SettingsWindowController()
            c.displayCount = { [weak self] in self?.displays.count ?? 0 }
            c.displayKey = { [weak self] i in
                guard let self, self.displays.indices.contains(i) else { return "" }
                return self.displays[i].key
            }
            c.inputList = { Config.inputs }
            c.onChanged = { [weak self] in
                guard let self else { return }
                self.displays = DisplayScanner.scan()
                self.updateSharedPort()
                Link.selfPort = Store.effectiveSelfPort(self.currentIndex)
                self.syncMirror(ddcOK: self.lastKnownInput != nil, currentCode: self.lastKnownInput)
                self.panelView?.refresh(model: self.buildModel())
            }
            c.onToggleMirrorNow = { [weak self] in self?.toggleMirrorManual() }
            c.onAbout = { [weak self] in self?.showAbout() }
            settingsWC = c
        }
        settingsWC?.show()
    }

    private func title(for code: UInt16) -> String {
        Config.inputs.first { $0.code == code }?.title ?? String(format: "0x%02X", code)
    }

    private func showAbout() {
        let ver = (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String) ?? ""
        let alert = NSAlert()
        alert.messageText = "MonitorInput \(ver)"
        var info = "通过 DDC/CI 协议（VCP 0x60）切换显示器输入源。\n"
        if let cur = lastKnownInput {
            info += "\n当前输入：\(title(for: cur))"
        }
        info += "\n\n局域网联动端口：\(Link.port)"
        if !Link.online {
            info += "（尚未配对，可在设置里点「搜索另一台电脑」）"
        } else {
            info += "（已配对：\(Link.peerIp)）"
        }
        alert.informativeText = info
        alert.alertStyle = .informational
        alert.addButton(withTitle: "好")
        NSApp.activate(ignoringOtherApps: true)
        alert.runModal()
    }

    // MARK: NSWindowDelegate

    func windowDidResignKey(_ notification: Notification) {
        closePanel()
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.run()
