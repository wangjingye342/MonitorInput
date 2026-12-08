// MonitorInput for macOS — 菜单栏切换显示器输入源（DDC/CI / VCP 0x60）
//
// 适用于 Apple Silicon（M 系列）。通过 IOKit 的 IOAVService 私有接口
// 向显示器发送 DDC/CI 指令，无需任何驱动或第三方软件。
//
// 编译：见 build.sh（swiftc，arm64）

import Cocoa
import IOKit
import Darwin
import CoreGraphics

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

    init(service: CFTypeRef, name: String) {
        self.service = service
        self.name = name
    }

    private func checksum(_ bytes: [UInt8], _ count: Int) -> UInt8 {
        var c: UInt8 = 0
        for i in 0..<count { c ^= bytes[i] }
        return c ^ 0x6E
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

        for attempt in 0..<3 {
            if attempt > 0 { usleep(40_000) }

            let w = IOAVServiceWriteI2C(service, DDC_CHIP, DDC_OFFSET, req, 4)
            guard w == kIOReturnSuccess else { continue }
            usleep(50_000)

            var reply = [UInt8](repeating: 0, count: 16)
            let r = IOAVServiceReadI2C(service, DDC_CHIP, DDC_OFFSET, &reply, 16)
            guard r == kIOReturnSuccess else { continue }

            // 回复报文：6E 88 02 <vcp> <type> <maxHi> <maxLo> <curHi> <curLo> <chk>
            // 前面可能夹带无效字节，所以按特征位定位
            guard let i = reply.firstIndex(of: 0x6E),
                  i + 8 < reply.count,
                  reply[i + 1] == 0x88,
                  reply[i + 2] == 0x02 else { continue }
            return UInt16(reply[i + 7]) << 8 | UInt16(reply[i + 8])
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
}

// MARK: - 显示器枚举

enum DisplayScanner {
    /// 找到所有外部显示器的 IOAVService（Apple Silicon 走 DCPAVServiceProxy）
    static func scan() -> [DDCDisplay] {
        var result: [DDCDisplay] = []
        let matching = IOServiceMatching("DCPAVServiceProxy")
        var iter: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) == KERN_SUCCESS else {
            return []
        }
        defer { IOObjectRelease(iter) }

        var idx = 0
        var svc = IOIteratorNext(iter)
        while svc != 0 {
            defer {
                IOObjectRelease(svc)
                svc = IOIteratorNext(iter)
            }
            // 只要外接屏
            if let loc = IORegistryEntryCreateCFProperty(svc, "Location" as CFString,
                                                         kCFAllocatorDefault, 0)?
                            .takeRetainedValue() as? String, loc != "External" {
                continue
            }
            guard let av = IOAVServiceCreateWithService(kCFAllocatorDefault, svc)?.takeRetainedValue() else {
                continue
            }
            idx += 1
            result.append(DDCDisplay(service: av, name: "显示器 \(idx)"))
        }
        return result
    }
}

// MARK: - 输入源配置

struct InputSource {
    let code: UInt16
    let title: String
}

enum Config {
    /// 与 Windows 版一致：10=DP, 11=HDMI1, 12=HDMI2, 0F=USB-C
    static var inputs: [InputSource] {
        let defaults: [InputSource] = [
            InputSource(code: 0x10, title: "DisplayPort"),
            InputSource(code: 0x11, title: "HDMI 1"),
            InputSource(code: 0x12, title: "HDMI 2"),
            InputSource(code: 0x0F, title: "USB-C")
        ]
        // 可选：~/Library/Application Support/MonitorInput/inputs.conf
        // 每行 "十六进制值=名称"，存在时覆盖默认表
        let path = ("~/Library/Application Support/MonitorInput/inputs.conf" as NSString)
            .expandingTildeInPath
        guard let text = try? String(contentsOfFile: path, encoding: .utf8) else { return defaults }

        var parsed: [InputSource] = []
        for raw in text.components(separatedBy: .newlines) {
            let line = raw.trimmingCharacters(in: .whitespaces)
            if line.isEmpty || line.hasPrefix(";") || line.hasPrefix("#") { continue }
            let parts = line.split(separator: "=", maxSplits: 1).map {
                $0.trimmingCharacters(in: .whitespaces)
            }
            guard parts.count == 2, let code = UInt16(parts[0], radix: 16), !parts[1].isEmpty else { continue }
            parsed.append(InputSource(code: code, title: parts[1]))
        }
        return parsed.isEmpty ? defaults : parsed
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
    static func activeDisplays() -> [CGDirectDisplayID] {
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
        var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetActiveDisplayList(count, &ids, &count) == .success else { return [] }
        return Array(ids.prefix(Int(count)))
    }

    static var builtin: CGDirectDisplayID? {
        activeDisplays().first { CGDisplayIsBuiltin($0) != 0 }
    }

    static var external: CGDirectDisplayID? {
        activeDisplays().first { CGDisplayIsBuiltin($0) == 0 }
    }

    /// 外接屏当前是否处于镜像状态
    static var isMirrored: Bool {
        guard let ext = external else { return false }
        return CGDisplayIsInMirrorSet(ext) != 0
    }

    /// on = true  → 外接屏镜像到内建屏（不再扩展）
    /// on = false → 恢复扩展桌面
    @discardableResult
    static func set(_ on: Bool) -> Bool {
        guard let ext = external, let host = builtin else { return false }
        var config: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&config) == .success, let cfg = config else { return false }

        let err = on
            ? CGConfigureDisplayMirrorOfDisplay(cfg, ext, host)
            : CGConfigureDisplayMirrorOfDisplay(cfg, ext, kCGNullDirectDisplay)

        guard err == .success else {
            CGCancelDisplayConfiguration(cfg)
            return false
        }
        return CGCompleteDisplayConfiguration(cfg, .permanently) == .success
    }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var statusItem: NSStatusItem!
    private var displays: [DDCDisplay] = []

    private var selIndex: Int {
        get { UserDefaults.standard.integer(forKey: "SelectedDisplay") }
        set { UserDefaults.standard.set(newValue, forKey: "SelectedDisplay") }
    }

    /// 当前操作的显示器；多屏时按上次选择，越界就退回第一台
    private var current: DDCDisplay? {
        guard !displays.isEmpty else { return nil }
        let i = selIndex
        return (i >= 0 && i < displays.count) ? displays[i] : displays[0]
    }

    private var currentIndex: Int {
        let i = selIndex
        return (i >= 0 && i < displays.count) ? i : 0
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.accessory)

        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let button = statusItem.button {
            let img = NSImage(systemSymbolName: "arrow.left.arrow.right",
                              accessibilityDescription: "切换显示器输入源")
            img?.isTemplate = true
            button.image = img
            button.toolTip = "显示器输入源"
        }

        let menu = NSMenu()
        menu.delegate = self
        statusItem.menu = menu

        displays = DisplayScanner.scan()
    }
    // 每次展开菜单时重建，保证勾选状态是最新的
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()

        if displays.isEmpty { displays = DisplayScanner.scan() }

        guard let d = current else {
            let item = NSMenuItem(title: "未检测到外接显示器", action: nil, keyEquivalent: "")
            item.isEnabled = false
            menu.addItem(item)
            menu.addItem(.separator())
            addFooter(to: menu)
            return
        }

        let code = d.currentInput
        let header = NSMenuItem(title: code.map { "当前输入：\(title(for: $0))" } ?? "当前输入：未响应",
                                action: nil, keyEquivalent: "")
        header.isEnabled = false
        menu.addItem(header)
        menu.addItem(.separator())

        // 多屏时才出现显示器切换
        if displays.count > 1 {
            let monItem = NSMenuItem(title: "显示器", action: nil, keyEquivalent: "")
            let sub = NSMenu()
            for (i, one) in displays.enumerated() {
                let mi = NSMenuItem(title: one.name, action: #selector(selectDisplay(_:)), keyEquivalent: "")
                mi.target = self
                mi.tag = i
                mi.state = (i == currentIndex) ? .on : .off
                sub.addItem(mi)
            }
            monItem.submenu = sub
            menu.addItem(monItem)
            menu.addItem(.separator())
        }

        for input in Config.inputs {
            let item = NSMenuItem(title: input.title, action: #selector(selectInput(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = NSNumber(value: input.code)
            if let c = code, c == input.code { item.state = .on }
            menu.addItem(item)
        }

        menu.addItem(.separator())
        addFooter(to: menu)
    }

    private func addFooter(to menu: NSMenu) {
        let mirror = NSMenuItem(title: "镜像到内建屏幕",
                                action: #selector(toggleMirror), keyEquivalent: "")
        mirror.target = self
        mirror.state = DisplayMirror.isMirrored ? .on : .off
        mirror.toolTip = "开启后桌面不再扩展到此显示器，窗口和光标不会跑到看不见的屏幕上"
        menu.addItem(mirror)

        menu.addItem(.separator())

        let auto = NSMenuItem(title: "开机自动启动", action: #selector(toggleAutostart), keyEquivalent: "")
        auto.target = self
        auto.state = Autostart.isEnabled ? .on : .off
        menu.addItem(auto)

        menu.addItem(.separator())

        let about = NSMenuItem(title: "关于", action: #selector(showAbout), keyEquivalent: "")
        about.target = self
        menu.addItem(about)

        let quit = NSMenuItem(title: "退出", action: #selector(quit), keyEquivalent: "q")
        quit.target = self
        menu.addItem(quit)
    }

    private func title(for code: UInt16) -> String {
        Config.inputs.first { $0.code == code }?.title ?? String(format: "0x%02X", code)
    }

    @objc private func selectInput(_ sender: NSMenuItem) {
        guard let d = current, let num = sender.representedObject as? NSNumber else { return }
        d.setInput(num.uint16Value)
    }

    @objc private func selectDisplay(_ sender: NSMenuItem) {
        selIndex = sender.tag
    }

    @objc private func toggleAutostart() {
        Autostart.set(!Autostart.isEnabled)
    }

    @objc private func toggleMirror() {
        DisplayMirror.set(!DisplayMirror.isMirrored)
    }

    @objc private func showAbout() {
        let alert = NSAlert()
        alert.messageText = "MonitorInput"
        var info = "通过 DDC/CI 协议（VCP 0x60）切换显示器输入源。\n"
        if let d = current, let cur = d.currentInput {
            info += "\n当前输入：\(title(for: cur))"
        }
        info += "\n\n配置文件（可选）：\n~/Library/Application Support/MonitorInput/inputs.conf"
        alert.informativeText = info
        alert.alertStyle = .informational
        alert.addButton(withTitle: "好")
        NSApp.activate(ignoringOtherApps: true)
        alert.runModal()
    }

    @objc private func quit() {
        NSApp.terminate(nil)
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.run()
