// MonitorInput for macOS — 菜单栏切换显示器输入源（DDC/CI / VCP 0x60）
//
// 适用于 Apple Silicon（M 系列）。通过 IOKit 的 IOAVService 私有接口
// 向显示器发送 DDC/CI 指令，无需任何驱动或第三方软件。
//
// 界面与 Windows 版保持一致：自绘面板、输入源按钮、淡入与缓动动画、跟随深浅色。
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

    func switchInput(_ code: UInt16, activePeer: UInt16? = nil) -> SwitchResult {
        var detected = currentInput
        for _ in 0..<2 where detected == nil {
            usleep(250_000)
            detected = currentInput
        }
        guard let before = detected else { return .unreachable }
        if before == code { return .done }
        // Some monitors permit a read but reject writes on the inactive cable.
        if before == activePeer { return .unreachable }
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
    /// 按钮上的短名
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
    static let memory = DisplayMemory()
    private static var ud: UserDefaults { UserDefaults.standard }

    static var shared: String {
        get { ud.string(forKey: "SharedDisplay") ?? "" }
        set { ud.set(newValue, forKey: "SharedDisplay") }
    }
    static var identity: String {
        if let id = ud.string(forKey: "AutoIdentity") { return id }
        var buf = [CChar](repeating: 0, count: 65)
        guard mi_identity(&buf) != 0 else { return "" }
        let id = String(cString: buf)
        ud.set(id, forKey: "AutoIdentity")
        return id
    }
    static var peerPin: String {
        get { ud.string(forKey: "PeerPin") ?? "" }
        set { ud.set(newValue, forKey: "PeerPin") }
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

    /// DDC 自动识别到的本机端口（持久保存，重启后即使屏幕在对端也能标出本机）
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
// Main run loop, independent of the settings window.
enum AutoLink {
    private static let session = mi_pair_new()
    static var conflict: Bool { mi_pair_conflict(session) != 0 }
    static func stop() { mi_pair_reset(session) }

    static func tick(_ keys: [String]) -> Bool {
        guard Store.linkEnabled, let session else { stop(); return false }
        if Link.online || Store.peerPin == "legacy" {
            if Store.peerPin.isEmpty { Store.peerPin = "legacy" }
            stop()
            return false
        }
        let selected = Store.shared
        let models: String
        if selected.isEmpty {
            models = keys.filter { k in k.utf8.count == 7 && keys.filter { $0 == k }.count == 1 }
                .sorted().joined(separator: ",")
        } else {
            models = keys.filter { $0 == selected }.count > 1 ? "" : selected
        }
        let wasConflict = conflict
        mi_pair_tick(session,Store.identity,models,Store.peerPin,ProcessInfo.processInfo.systemUptime)
        while let packet = mi_pair_next(session) {
            let target = String(cString: mi_pair_target(session))
            Link.transmit(Data(String(cString: packet).utf8),broadcast: target.isEmpty,destination: target)
        }
        guard let result = mi_pair_key(session), !Link.online else { return wasConflict != conflict }
        let code = String(cString: result)
        guard Store.peerPin.isEmpty || Store.code != code else { return false }
        Store.shared = String(cString: mi_pair_screen(session))
        Store.code = code
        Store.peerPin = String(cString: mi_pair_pin(session))
        Link.reset()
        return true
    }
}

// The listeners and codecs run off the UI thread. Only short pasteboard
// snapshots and the final compare-and-write belong on the main queue.
enum ClipboardSync {
    private struct Session: Equatable {
        let peer: String
        let ip: String
        let port: UInt16
        let limit: Int
        let mask: Int32
        let generation: UInt64
    }
    private static let preferences = ClipboardPreferences()
    private static var session: Session?
    private static var clipboard: ImageClipboard?
    private static var watch: Timer?
    private static var nextCleanup: TimeInterval = 0

    private static var binding: String {
        var value = [CChar](repeating: 0, count: 33)
        mi_clip_binding(&value, Store.peerPin, Store.code)
        return String(cString: value)
    }

    static var enabled: Bool { preferences.mask(binding) != 0 }
    static func isEnabled(_ kind: ClipboardKind) -> Bool { preferences.authorized(binding, for: kind) }
    static var canEnable: Bool { Link.online && !Link.peerIp.isEmpty && !binding.isEmpty }
    static var limitMB: Int {
        get { preferences.limitMB }
        set { preferences.limitMB = newValue; tick() }
    }

    static func enable(_ on: Bool, for kind: ClipboardKind) {
        preferences.setEnabled(on, binding: binding, online: canEnable, for: kind)
        tick()
    }

    static var status: String {
        if !Store.linkEnabled { return "请先启用局域网联动" }
        if !enabled { return canEnable ? "已关闭" : "请先连接另一台电脑" }
        guard Link.online else { return "等待对端上线" }
        if clipboard?.readFailed == true { return "无法读取图片，请重新复制" }
        if clipboardDenied { return "请允许从其他 App 粘贴" }
        let result = mi_clip_status()
        if let issue = ClipboardNotice.fileFailure(result) { return issue }
        switch Int(result) {
        case Int(MI_CLIP_SENT): return "已发送图片"
        case Int(MI_CLIP_RECEIVED): return "已接收图片"
        case Int(MI_CLIP_RECOVERED): return "已恢复为可粘贴的图片"
        case Int(MI_CLIP_REPLACED): return "接收后剪贴板已被替换"
        case Int(MI_CLIP_SENT_TEXT): return "已发送文本"
        case Int(MI_CLIP_RECEIVED_TEXT): return "已接收文本"
        case Int(MI_CLIP_SENT_FILES): return "已发送文件"
        case Int(MI_CLIP_RECEIVED_FILES): return "已接收文件"
        case Int(MI_CLIP_UNSUPPORTED): return "不支持此内容"
        case Int(MI_CLIP_DECLINED): return "对端未开启此类型"
        case Int(MI_CLIP_LIMIT): return "超出大小上限"
        case Int(MI_CLIP_UNREACHABLE): return "请检查对端的同步设置"
        case Int(MI_CLIP_PORT): return "同步端口不可用"
        case Int(MI_CLIP_SKIPPED): return "已跳过本次同步"
        case Int(MI_CLIP_CANCELLED): return "已取消文件发送"
        case Int(MI_CLIP_NO_SPACE): return "接收端暂存空间不足"
        case Int(MI_CLIP_UPDATE_REQUIRED): return "请更新对端软件"
        case Int(MI_CLIP_BATCH_LIMIT): return "单次最多 32 个文件、2 GB"
        default: return "等待复制内容"
        }
    }

    private static var clipboardDenied: Bool {
        #if compiler(>=6.1)
        if #available(macOS 15.4, *) { return NSPasteboard.general.accessBehavior == .alwaysDeny }
        #endif
        return false
    }

    static func stop() {
        guard session != nil else { return }
        watch?.invalidate()
        watch = nil
        session = nil
        clipboard = nil
        mi_clip_disable()
        mi_clip_observe(nil)
        mi_clip_confirm_handler(nil)
        ClipboardHUD.shared.clear(through: mi_clip_last_activity())
        mi_clip_watch_replacement(nil)
    }

    static func tick() {
        // Keep purging expired batches even when file syncing has since been disabled.
        let now = ProcessInfo.processInfo.systemUptime
        if now >= nextCleanup {
            nextCleanup = now + 15 * 60
            DispatchQueue.global(qos: .utility).async { ClipboardCache().cleanup() }
        }
        let peer = binding, mask = preferences.mask(peer)
        guard mask != 0, Link.online, !Link.peerIp.isEmpty else {
            stop()
            return
        }
        if clipboardDenied {
            stop()
            Permissions.clipboardAccessDenied()
            return
        }
        let active = Session(peer: peer, ip: Link.peerIp, port: Link.port, limit: limitMB, mask: mask,
                             generation: Link.generation)
        if session != active {
            stop()
            session = active
            Permissions.introduceClipboard(files: mask & ClipboardKind.files.rawValue != 0)
            clipboard = ImageClipboard(.general, enabled: mask, isChatActive: {
                ImageClipboard.isWeChat(NSWorkspace.shared.frontmostApplication?.bundleIdentifier)
            })
            mi_clip_observe { token, phase, kind, percent, result in
                DispatchQueue.main.async {
                    guard ClipboardSync.session != nil else { return }
                    if phase == Int32(MI_CLIP_DONE), result == Int32(MI_CLIP_FILE_PERMISSION),
                       token == mi_clip_last_activity() {
                        Permissions.fileAccessDenied()
                    }
                    ClipboardHUD.shared.update(token: token, phase: phase, kind: kind,
                                               percent: percent, result: result)
                }
            }
            mi_clip_confirm_handler { token, count, bytes in
                DispatchQueue.main.async {
                    guard ClipboardSync.activeBoard != nil else { mi_clip_confirm(token, 0); return }
                    ClipboardHUD.shared.confirm(token: token, count: count, bytes: bytes) {
                        mi_clip_confirm(token, $0 ? 1 : 0)
                    }
                }
            }
            mi_clip_file_sink(
                { expected, data, length in ClipboardSync.beginFiles(expected, data, length) },
                { context, index, offset, data, length in
                    ClipboardSync.appendFiles(context, index, offset, data, length)
                },
                { context, commit in ClipboardSync.endFiles(context, commit) })
            mi_clip_watch_replacement { previous, current in
                DispatchQueue.main.sync {
                    ClipboardSync.activeBoard?.mayRepair(previous: previous, current: current) == true ? 1 : 0
                }
            }
            // Only poll when authorized and online. Avoid reloading link
            // settings or rebuilding the panel on each pasteboard check.
            let timer = Timer(timeInterval: 0.05, repeats: true) { _ in
                guard Link.online, session?.generation == Link.generation,
                      session?.ip == Link.peerIp else { stop(); return }
                if let next = clipboard?.poll() { mi_clip_changed(next) }
            }
            timer.tolerance = 0.005
            RunLoop.main.add(timer, forMode: .common)
            watch = timer
        }
        mi_clip_configure_content(Store.code, active.ip, Int32(active.port), Int32(active.limit), mask,
            { DispatchQueue.main.sync { ClipboardSync.activeBoard?.sequence ?? 0 } },
            { expected, limit, mask, kind, length in ClipboardSync.read(expected, limit, mask, kind, length) },
            { expected, kind, data, length in ClipboardSync.write(expected, kind, data, length) })
    }

    private static var activeBoard: ImageClipboard? {
        guard let session, Link.online, session.generation == Link.generation,
              session.ip == Link.peerIp, session.peer == binding,
              preferences.mask(session.peer) == session.mask, session.limit == limitMB else { return nil }
        return clipboard
    }

    private static func fileError(_ error: Error) -> Int32 {
        switch error {
        case ClipboardContent.Failure.permissionDenied: return Int32(MI_CLIP_FILE_PERMISSION)
        case ClipboardContent.Failure.notDownloaded: return Int32(MI_CLIP_FILE_OFFLINE)
        case ClipboardContent.Failure.missing: return Int32(MI_CLIP_FILE_MISSING)
        case ClipboardContent.Failure.changed: return Int32(MI_CLIP_FILE_CHANGED)
        case ClipboardContent.Failure.unsupportedFile: return Int32(MI_CLIP_FILE_KIND)
        case ClipboardContent.Failure.rejected: return Int32(MI_CLIP_FILE_REFERENCE)
        default: return Int32(MI_CLIP_FILE_UNAVAILABLE)
        }
    }

    private static func read(_ expected: UInt64, _ limit: Int, _ mask: Int32,
                             _ kind: UnsafeMutablePointer<Int32>?, _ length: UnsafeMutablePointer<Int>?)
        -> UnsafeMutablePointer<UInt8>? {
        guard let length, let kind else { return nil }
        length.pointee = 0
        return autoreleasepool {
            guard let (source, type, received) = DispatchQueue.main.sync(execute: {
                () -> (ImageClipboard, ClipboardKind, [ImageClipboard.Fingerprint])? in
                guard let board = activeBoard, board.enabled == mask, let type = board.announcedKind,
                      board.sequence == expected, mask & type.rawValue != 0 else { return nil }
                return (board, type, type == .image ? board.receivedFingerprints() : [])
            }) else { return nil }
            kind.pointee = type.rawValue
            mi_clip_preparing(expected, type.rawValue)
            func current() -> Bool {
                DispatchQueue.main.sync { activeBoard === source && source.sequence == expected }
            }
            let payload: Data
            do {
                switch type {
                case .image:
                    let outgoing = ImageClipboard.readOutgoing(limit: limit, received: received, current: current, snapshot: { index in
                        DispatchQueue.main.sync { () -> ImageClipboard.Snapshot in
                            guard activeBoard === source else { return .cancelled }
                            return source.snapshot(expected, from: index)
                        }
                    })
                    switch outgoing {
                    case .ignore, .echo: return nil
                    case .permissionDenied: throw ClipboardContent.Failure.permissionDenied
                    case .unreadable:
                        DispatchQueue.main.sync {
                            if activeBoard === source { source.markReadFailure(expected) }
                        }
                        return nil
                    case .tooLarge: throw ClipboardContent.Failure.tooLarge
                    case .send(let png): payload = png
                    }
                case .text:
                    guard let bytes = DispatchQueue.main.sync(execute: {
                        activeBoard === source ? source.textSnapshot(expected) : nil
                    }) else { return nil }
                    payload = try ClipboardContent.text(bytes)
                case .files:
                    // Some copy providers publish the type before its URL.
                    var selection: [URL]?
                    for delay in [0.0, 0.04, 0.12] {
                        if delay > 0 { Thread.sleep(forTimeInterval: delay) }
                        guard current() else { return nil }
                        selection = try DispatchQueue.main.sync { () throws -> [URL]? in
                            guard activeBoard === source else { return nil }
                            if source.tooManyFiles(expected) { throw ClipboardContent.Failure.batchLimit }
                            return source.fileSnapshot(expected)
                        }
                        if selection != nil { break }
                    }
                    guard let urls = selection else { throw ClipboardContent.Failure.invalid() }
                    let files = try ClipboardContent.Outgoing(urls, current: current)
                    guard current() else { return nil }
                    // Synchronous worker call. The context stays alive through
                    // consent and all chunk reads, without retaining the board.
                    let handled = withExtendedLifetime(files) {
                        files.manifest.withUnsafeBytes { (bytes: UnsafeRawBufferPointer) in
                            mi_clip_offer_files(expected, bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count,
                                                Unmanaged.passUnretained(files).toOpaque()) {
                                context, index, offset, out, count in
                                guard let context, let out else { return 0 }
                                let source = Unmanaged<ClipboardContent.Outgoing>.fromOpaque(context).takeUnretainedValue()
                                do {
                                    let buffer = UnsafeMutableRawBufferPointer(start: out, count: count)
                                    try source.read(index: Int(index), offset: Int(offset), into: buffer)
                                    return 1
                                } catch { return -ClipboardSync.fileError(error) }
                            }
                        }
                    }
                    if handled != 0 { return nil }
                    payload = try files.pack(limit: ClipboardContent.automaticLimit, current: current)
                }
            } catch ClipboardContent.Failure.batchLimit {
                if current() { length.pointee = -2 }
                return nil
            } catch ClipboardContent.Failure.tooLarge {
                if current() { length.pointee = limit + 1 }
                return nil
            } catch {
                if current() {
                    if type == .text { length.pointee = -1 }
                    else { mi_clip_read_error(expected, fileError(error)) }
                }
                return nil
            }
            guard DispatchQueue.main.sync(execute: {
                activeBoard === source && source.stillEligible(expected, kind: type)
            }), let result = malloc(payload.count)?.assumingMemoryBound(to: UInt8.self) else { return nil }
            payload.copyBytes(to: result, count: payload.count)
            length.pointee = payload.count
            return result
        }
    }

    // One retained receiver per accepted stream. The transport always
    // balances a successful begin with end, including a disconnected peer.
    private final class FileTransfer {
        let board: ImageClipboard
        let expected: UInt64
        let writer: ClipboardCache.Writer
        init(_ board: ImageClipboard, _ expected: UInt64, _ writer: ClipboardCache.Writer) {
            self.board = board
            self.expected = expected
            self.writer = writer
        }
    }

    private static func beginFiles(_ expected: UInt64, _ data: UnsafePointer<UInt8>?,
                                   _ length: Int) -> UnsafeMutableRawPointer? {
        autoreleasepool {
            guard let data, (1...(4 + 32 * 246)).contains(length), mi_clip_can_write() != 0,
                  let source = DispatchQueue.main.sync(execute: { () -> ImageClipboard? in
                      guard let board = activeBoard, board.enabled & ClipboardKind.files.rawValue != 0,
                            board.sequence == expected else { return nil }
                      return board
                  }) else { return nil }
            let manifest = Data(bytes: data, count: length)
            guard let writer = try? ClipboardCache().begin(manifest: manifest), mi_clip_can_write() != 0
            else { return nil }
            return Unmanaged.passRetained(FileTransfer(source, expected, writer)).toOpaque()
        }
    }

    private static func appendFiles(_ context: UnsafeMutableRawPointer?, _ index: UInt32, _ offset: UInt64,
                                    _ data: UnsafePointer<UInt8>?, _ length: Int) -> Int32 {
        guard let context, let data, mi_clip_can_write() != 0 else { return 0 }
        let transfer = Unmanaged<FileTransfer>.fromOpaque(context).takeUnretainedValue()
        do {
            try transfer.writer.append(index: Int(index), offset: Int(offset),
                                       bytes: UnsafeRawBufferPointer(start: data, count: length))
            return 1
        } catch { return 0 }
    }

    private static func endFiles(_ context: UnsafeMutableRawPointer?, _ commit: Int32) -> Int32 {
        guard let context else { return 0 }
        return autoreleasepool {
            let transfer = Unmanaged<FileTransfer>.fromOpaque(context).takeRetainedValue()
            guard commit != 0, mi_clip_can_write() != 0, let batch = try? transfer.writer.finish() else { return 0 }
            return publishFiles(batch, source: transfer.board, expected: transfer.expected)
        }
    }

    private static func publishFiles(_ batch: ClipboardCache.Batch, source: ImageClipboard,
                                     expected: UInt64) -> Int32 {
        let applied = DispatchQueue.main.sync {
            guard activeBoard === source, mi_clip_can_write() != 0,
                  source.commitFiles(batch, expected: expected, authorized: { mi_clip_can_write() != 0 })
            else { return false }
            mi_clip_committed(source.sequence)
            return true
        }
        if !applied { ClipboardCache().discard(batch) }
        return applied ? 1 : 0
    }

    private static func write(_ expected: UInt64, _ kind: Int32, _ data: UnsafePointer<UInt8>?,
                              _ length: Int) -> Int32 {
        guard let type = ClipboardKind(rawValue: kind), let data, length > 0,
              length <= 50 * 1024 * 1024, mi_clip_can_write() != 0 else { return 0 }
        return autoreleasepool {
            guard let (source, limit) = DispatchQueue.main.sync(execute: { () -> (ImageClipboard, Int)? in
                guard let board = activeBoard, let session, board.enabled & kind != 0,
                      board.sequence == expected else { return nil }
                let limit = type == .files ? ClipboardContent.automaticLimit : session.limit * 1024 * 1024
                return length <= limit ? (board, limit) : nil
            }) else { return 0 }
            func authorized() -> Bool { mi_clip_can_write() != 0 }
            func publish(_ commit: () -> Bool) -> Int32 {
                DispatchQueue.main.sync {
                    guard activeBoard === source, authorized(), commit() else { return 0 }
                    mi_clip_committed(source.sequence)
                    return 1
                }
            }
            switch type {
            case .image:
                let bytes = Data(bytes: data, count: length)
                guard let image = ImageClipboard.incoming(bytes) else { return 0 }
                return publish { source.commit(image, expected: expected, authorized: authorized) }
            case .text:
                guard let text = try? ClipboardContent.text(Data(bytes: data, count: length)) else { return 0 }
                return publish { source.commitText(text, expected: expected, authorized: authorized) }
            case .files:
                // The cache writer finishes synchronously and retains only
                // file URLs. Borrow the transport buffer for the duration of
                // this call, avoiding a second copy of the whole batch.
                let bytes = Data(bytesNoCopy: UnsafeMutableRawPointer(mutating: data),
                                 count: length, deallocator: .none)
                do {
                    let batch = try ClipboardCache().receive(bytes, limit: limit, current: authorized)
                    return publishFiles(batch, source: source, expected: expected)
                } catch ClipboardContent.Failure.noSpace { return -1 }
                catch { return 0 }
            }
        }
    }
}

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
    static func directedBroadcasts(matching source: UInt32? = nil) -> [in_addr] {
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

            if let source, (source & mask) != (ip & mask) { continue }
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
    // If the Mac slept past the timeout, the first post-wake HELLO may
    // arrive before the main timer observes the offline interval.
    private static var connectionGeneration: UInt64 = 0
    static var generation: UInt64 {
        stateLock.lock(); defer { stateLock.unlock() }
        return connectionGeneration
    }
    static var peerActive = false
    static var localActive = false
    static func reset() {
        ClipboardSync.stop()
        stateLock.lock(); lastSeen = 0; stateLock.unlock()
        peerIp = ""; peerPort = 0; peerActive = false; localActive = false; lastPeerVersion = ""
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
        return transmit(data,broadcast: discovery,destination: online ? peerIp : "")
    }

    @discardableResult static func transmit(_ data: Data,broadcast: Bool,destination: String) -> Bool {
        let p = port
        let fd = socket(AF_INET, SOCK_DGRAM, 0)
        guard fd >= 0 else { return false }
        defer { close(fd) }

        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, socklen_t(MemoryLayout<Int32>.size))

        var sent = false, denied = false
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
                    else if count < 0 && (errno == EPERM || errno == EACCES) { denied = true }
                }
            }
        }

        if broadcast {
            for bc in directedBroadcasts() { sendTo(bc) }
            sendTo(in_addr(s_addr: INADDR_BROADCAST))
        }
        if !destination.isEmpty {
            var a = in_addr()
            if inet_pton(AF_INET, destination, &a) == 1 {
                for _ in 0..<(broadcast ? 1 : 3) { sendTo(a) }
            }
        }
        if !sent && denied {
            DispatchQueue.main.async { if Store.linkEnabled { Permissions.networkAccessDenied() } }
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

    /// 对端插在哪一路（HELLO 报文里带过来的），持久保存以便重启后也能标出对端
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

    /// 本机接在这块屏的哪一路，回 HELLO 时带上，Windows 就能在按钮上标出对端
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

    /// 同一端口接收自动发现和经验证的控制消息。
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
                var a = from.sin_addr
                var ipbuf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
                inet_ntop(AF_INET, &a, &ipbuf, socklen_t(INET_ADDRSTRLEN))
                let ip = String(cString: ipbuf)

                // 自己发的广播会绕回来，别把自己的地址当成对端
                if ip.isEmpty || isSelf(ip) { continue }

                if packet.hasPrefix("MIA2 ") {
                    if !directedBroadcasts(matching: UInt32(bigEndian: a.s_addr)).isEmpty {
                        _ = mi_pair_enqueue(ip,packet)
                    }
                    continue
                }
                var decoded = [CChar](repeating: 0, count: Int(MI_CAP))
                guard mi_unpack(Store.code,Store.shared,packet,&decoded) != 0 else { continue }
                let text = String(cString: decoded)

                lastRecv = "\(ip) \(text)"
                if !text.hasPrefix("MONITORINPUT/2 HELLO ") { Log.w("← \(ip) \(text)") }

                if text.hasPrefix("MONITORINPUT/2 HELLO") {
                    // HELLO <端口> [版本]
                    let parts = text.split(separator: " ")
                    guard parts.count == 5, let p = UInt16(parts[2], radix: 16) else { continue }
                    peerPort = p
                    lastPeerVersion = String(parts[3])
                    peerIp = ip
                    let now = Date().timeIntervalSince1970
                    stateLock.lock()
                    if lastSeen == 0 || now < lastSeen || now - lastSeen >= 16 {
                        connectionGeneration &+= 1
                    }
                    lastSeen = now
                    stateLock.unlock()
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

enum L {
    static let width: CGFloat = 368
    static let radius: CGFloat = 18
}

struct PanelModel {
    var inputs: [InputSource] = []
    var currentCode: UInt16?
    var currentLabel: String = "未响应"
    var monitors: [String] = []
    var monIndex: Int = 0
    /// 本机插在哪一路
    var selfCode: UInt16?
    /// 配对的那台电脑插在哪一路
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

    var shared = false
    var heroY: CGFloat { monitors.count > 1 ? 93 : 44 }
    var gridY: CGFloat { heroY + 70 }
    var footerY: CGFloat { gridY + CGFloat((inputs.count + 1) / 2) * 57 + 11 }
    static func height(for m: PanelModel) -> CGFloat { m.footerY + 42 }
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

final class PopupPanel: NSPanel {
    convenience init(view: PanelView, surfaceOrigin: NSPoint) {
        let frame = NSRect(origin: NSPoint(x: surfaceOrigin.x - PopupSizing.gutter,
                                           y: surfaceOrigin.y - PopupSizing.gutter), size: view.frame.size)
        self.init(contentRect: frame, styleMask: [.borderless], backing: .buffered, defer: false)
        isReleasedWhenClosed = false
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        level = .statusBar
        isFloatingPanel = true
        hidesOnDeactivate = false
        animationBehavior = .none
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
        contentView = view
        setFrame(frame, display: false)
    }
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
    private var autoMirrored: Bool {
        !Store.shared.isEmpty && Store.memory.temporary(Store.shared)
    }
    /// 区分程序自己改镜像与用户在系统设置里手动改布局
    private var applyingMirror = false
    private var closingPanel = false
    /// 连续几次读不到 DDC，用来消抖与状态文案判断
    private var darkTicks = 0
    private var discoveryTimer: Timer?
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
        ClipboardHUD.shared.unavailableDisplay = { [weak self] in
            guard Link.online, Link.peerActive, !Link.localActive,
                  let self, let index = self.sharedIndex else { return nil }
            return self.displays[index].displayID
        }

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
            let oldDisplay = self.current?.displayID
            self.displays = DisplayScanner.scan()
            if self.current?.displayID != oldDisplay { self.lastKnownInput = nil }
            Store.selectedKey = self.current?.key ?? Store.shared
            Link.selfPort = Store.effectiveSelfPort(self.currentIndex)
            self.updateSharedPort()
            self.settingsWC?.refreshDynamicLabels()
            if let v = self.panelView {
                v.refresh(model: self.buildModel())
            }
            // Notifications also fire for HDR, refresh-rate and wake changes.
            // They are not evidence of a deliberate mirror choice.
            if !self.applyingMirror { self.refreshCurrentInput() }
        }

        Link.onRestored = { [weak self] key, code in
            guard let self, key == Store.shared else { return }
            self.displays = DisplayScanner.scan()
            if let idx = self.sharedIndex, code == Store.effectiveSelfPort(idx) {
                Store.memory.reset(key)
                self.refreshCurrentInput()
            }
        }
        Link.onSwitchRequest = { [weak self] code, key in self?.applyRemoteSwitch(code, key: key) }
        Link.onPeerUpdated = { [weak self] in
            guard let self else { return }
            ClipboardSync.tick()
            self.settingsWC?.refreshDynamicLabels()
            if let v = self.panelView {
                v.updateStatus(self.buildModel())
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
        if Store.linkEnabled { Permissions.introduceNetwork() }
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

    private func buildModel() -> PanelModel {
        var m = PanelModel()
        m.inputs = Array(Config.inputs.prefix(8))
        m.shared = Store.linkEnabled && !Store.shared.isEmpty && Store.selectedKey == Store.shared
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
        let oldDisplay = current?.displayID
        displays = DisplayScanner.scan()
        if current?.displayID != oldDisplay { lastKnownInput = nil }
        Link.selfPort = Store.effectiveSelfPort(currentIndex)

        Store.selectedKey = current?.key ?? Store.shared
        let model = buildModel()
        let screen = statusItem.button?.window?.screen ?? NSScreen.main
        let view = PanelView(model: model, enlarged: PopupSizing.compactUltrawide(screen))
        view.onPickInput = { [weak self] code in self?.commitInput(code) }
        view.onPickMonitor = { [weak self] i in self?.selectMonitor(i) }
        view.onToggleMirror = { [weak self] in self?.toggleMirrorManual() }
        view.onLink = { [weak self] in
            self?.closePanel()
            self?.showSettings(openLink: true)
        }
        view.onRow = { [weak self] kind in self?.handleRow(kind) }

        let origin = panelOrigin(for: view.surface.size)
        let p = PopupPanel(view: view, surfaceOrigin: origin)
        p.delegate = self
        panel = p
        panelView = view

        let animate = !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion
        p.alphaValue = animate ? 0 : 1
        NSApp.activate(ignoringOtherApps: true)
        p.makeKeyAndOrderFront(nil)
        p.makeFirstResponder(view)

        NSAnimationContext.runAnimationGroup { ctx in
            ctx.duration = animate ? 0.18 : 0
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
            y = max(vf.minY + 6, min(y, vf.maxY - size.height - 6))
        }
        let scale = win.backingScaleFactor
        return NSPoint(x: (x * scale).rounded() / scale, y: (y * scale).rounded() / scale)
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
        view?.stopMotion()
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
                    let shared = idx == self.sharedIndex && Store.linkEnabled
                    let old = Store.effectiveSelfPort(idx)
                    // An inactive cable may still report the other input.
                    // Never learn the peer's port as our own.
                    if Config.inputs.contains(where: { $0.code == c }),
                       !shared || (c != Link.peerPort && (old == 0 || old == Link.peerPort)) {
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
                }
                self.syncMirror(ddcOK: code != nil, currentCode: code)
                if let v = self.panelView {
                    v.updateStatus(self.buildModel())
                }
            }
        }
    }

    // MARK: 动作

    private func toggleMirrorManual() {
        let targetOn = !DisplayMirror.isMirrored(target: current?.displayID)
        if setMirror(targetOn) {
            manuallyExtended = !targetOn
            if let model = current?.key, !model.isEmpty {
                Store.memory.setTemporary(false, for: model)
                if Link.localActive && currentIndex == sharedIndex {
                    Store.memory.prefer(.mirror(targetOn), for: model)
                }
            }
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
        if shared && Link.localActive && !applyingMirror, let id = preferenceDisplay {
            let mirrored = DisplayMirror.builtin == nil ? nil : DisplayMirror.isMirrored(target: id)
            Store.memory.remember(key, mirrored: mirrored, hdr: readHDR(id))
        }
        let activePeer: UInt16? = !remote && shared && local != 0 && local == code &&
            Link.online && Link.peerActive && Link.peerPort != local ? Link.peerPort : nil
        switching = true
        ddcQueue.async { [weak self] in
            let result = target?.switchInput(code, activePeer: activePeer) ?? .unreachable
            DispatchQueue.main.async {
                guard let self else { return }
                self.switching = false
                guard !shared || (Store.linkEnabled && Store.shared == key) else { return }
                switch result {
                case .unreachable:
                    if !remote {
                        if shared && local != 0 && code == local && Link.online && Link.peerActive &&
                            Link.peerPort != 0 && Link.peerPort != local && Link.requestSwitch(code: code,key: key) {
                            self.pendingTarget = code
                            self.pendingSince = Date()
                            self.status("已请求对端切换")
                        } else {
                            self.status("本机无法读取此屏的 DDC/CI，请检查显示器连接和本机端口")
                        }
                    }
                case .failed:
                    self.status("切换未成功，已保留当前桌面")
                case .done:
                    self.lastKnownInput = nil
                    if shared {
                        Store.memory.reset(key)
                        Link.localActive = false
                        Link.announceRestore(code: code,key: key)
                        Link.pair()

                    }
                }
                self.displays = DisplayScanner.scan()
                self.refreshCurrentInput()
            }
        }
    }

    private func startTicking() {
        discoveryTimer?.invalidate()
        let timer = Timer(timeInterval: 1, repeats: true) { [weak self] _ in
            ClipboardSync.tick()
            self?.settingsWC?.updateClipboardUI()
            guard let self, AutoLink.tick(self.displays.map(\.key)) else { return }
            self.updateSharedPort()
            self.settingsWC?.connectionChanged()
            self.panelView?.refresh(model: self.buildModel())
        }
        discoveryTimer = timer
        RunLoop.main.add(timer, forMode: .common)
        tickTimer?.invalidate()
        tickTimer = Timer.scheduledTimer(withTimeInterval: 4, repeats: true) { [weak self] _ in
            self?.tick()
        }
    }

    private func tick() {
        if displays.isEmpty || autoMirrored {
            displays = DisplayScanner.scan()
            Store.selectedKey = current?.key ?? Store.shared
        }
        if currentIndex != sharedIndex { Link.localActive = false }
        if pendingTarget != nil && Date().timeIntervalSince(pendingSince) > 15 {
            pendingTarget = nil
            status("未确认切换，请检查对端及输入源")
        }
        updateSharedPort()
        Link.startListening()
        Link.pair()
        settingsWC?.refreshDynamicLabels()
        if let panelView { panelView.updateStatus(buildModel()) }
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

    // Only address the uniquely identified external panel. In mirror mode it
    // can be online while absent from the list of active desktops.
    private var preferenceDisplay: CGDirectDisplayID? {
        guard let d = current, currentIndex == sharedIndex, !d.key.isEmpty,
              let id = d.displayID, CGDisplayIsOnline(id) != 0, CGDisplayIsBuiltin(id) == 0 else { return nil }
        let targets = DisplayMirror.onlineDisplays().filter { CGDisplayIsBuiltin($0) == 0 }
        guard targets == [id] else { return nil }
        let model = DisplayScanner.pnpKey(vendor: CGDisplayVendorNumber(id), model: CGDisplayModelNumber(id))
        return model.isEmpty || model == d.key ? id : nil
    }

    private func readHDR(_ id: CGDirectDisplayID) -> Bool? {
        let value = mi_hdr_read(id)
        return value < 0 ? nil : value != 0
    }

    private func syncMirror(ddcOK: Bool, currentCode: UInt16?) {
        guard !switching, !applyingMirror, let id = preferenceDisplay else { return }
        let key = Store.shared
        let host = DisplayMirror.builtin != nil
        let mirrored: Bool? = host ? DisplayMirror.isMirrored(target: id) : nil
        let local = ddcOK && Link.sharedPort != 0 && currentCode == Link.sharedPort
        if !local {
            settingsWC?.clearHDRStatus()
            if autoMirrored && (!Store.collapseDesktop || !Store.linkEnabled) {
                if mirrored == false || (host && setMirror(false, target: id)) {
                    Store.memory.setTemporary(false, for: key)
                }
            }
            let remote = Link.online && Link.peerActive && Link.peerPort != 0 &&
                Link.peerPort != Link.sharedPort && (currentCode == nil || currentCode == Link.peerPort)
            guard remote, pendingTarget == nil else { darkTicks = 0; return }
            Store.memory.reset(key)
            darkTicks = min(2, darkTicks + 1)
            if darkTicks >= 2 && !manuallyExtended && Store.collapseDesktop && mirrored == false {
                if setMirror(true, target: id) {
                    Store.memory.setTemporary(true, for: key)
                    settingsWC?.refreshDynamicLabels()
                }
            }
            return
        }

        darkTicks = 0
        guard Store.linkEnabled else { return }
        let hdr = readHDR(id)
        settingsWC?.updateHDRStatus(hdr)
        let action = Store.memory.local(key, mirrored: mirrored, hdr: hdr,
                                        now: ProcessInfo.processInfo.systemUptime)
        switch action {
        case .mirror(let on):
            if !setMirror(on, target: id) { Log.w("暂时无法恢复外接屏布局") }
        case .hdr(let on):
            if mi_hdr_write(id, on ? 1 : 0) == 0 { Log.w("当前显示模式不支持调整 HDR") }
        case nil: return
        }
        // Verify the result after the display reconfigures. Do not issue an
        // HDR change on the same sample that changed the mirror topology.
        DispatchQueue.main.asyncAfter(deadline: .now() + 2.3) { [weak self] in
            guard let self, key == Store.shared else { return }
            self.refreshCurrentInput()
            self.settingsWC?.refreshDynamicLabels()
        }
    }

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

    private func showSettings(openLink: Bool = false) {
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
                self.refreshCurrentInput()
                self.panelView?.refresh(model: self.buildModel())
            }
            c.onToggleMirrorNow = { [weak self] in self?.toggleMirrorManual() }
            c.onAbout = { [weak self] in self?.showAbout() }
            settingsWC = c
        }
        settingsWC?.show(openLink: openLink)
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
            info += "（启用联动后自动发现同一局域网的电脑）"
        } else {
            info += "（已连接：\(Link.peerIp)）"
        }
        alert.informativeText = info
        alert.alertStyle = .informational
        alert.addButton(withTitle: "好")
        NSApp.activate(ignoringOtherApps: true)
        alert.runModal()
    }

    func applicationWillTerminate(_ notification: Notification) {
        ClipboardSync.stop()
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
