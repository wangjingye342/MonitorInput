import Cocoa

// The only text shown by the overlay comes from these fixed labels. No
// clipboard data, file names or peer addresses cross the UI callback.
struct ClipboardNotice {
    enum Icon { case progress, success, warning }
    let message: String
    let icon: Icon
    let percent: Int

    init?(phase: Int32, kind: Int32, percent: Int32, result: Int32) {
        guard let type = ClipboardKind(rawValue: kind) else { return nil }
        let name: String
        switch type {
        case .image: name = "图片"
        case .files: name = "文件"
        case .text: name = "文本"
        }
        let transfer = phase == Int32(MI_CLIP_SENDING) || phase == Int32(MI_CLIP_RECEIVING)
        self.percent = transfer && (0...100).contains(percent) ? Int(percent) : -1
        let suffix = self.percent < 0 ? "" : " \(self.percent)%"
        switch Int(phase) {
        case Int(MI_CLIP_PREPARING): message = "正在处理\(name)"
        case Int(MI_CLIP_SENDING): message = "正在发送\(name)\(suffix)"
        case Int(MI_CLIP_RECEIVING): message = "正在接收\(name)\(suffix)"
        case Int(MI_CLIP_APPLYING): message = "正在写入剪贴板"
        case Int(MI_CLIP_WAITING): message = "等待对端接收"
        case Int(MI_CLIP_DONE):
            switch Int(result) {
            case Int(MI_CLIP_SENT), Int(MI_CLIP_SENT_FILES), Int(MI_CLIP_SENT_TEXT):
                message = "\(name)已送达"; icon = .success; return
            case Int(MI_CLIP_RECEIVED), Int(MI_CLIP_RECEIVED_FILES), Int(MI_CLIP_RECEIVED_TEXT):
                message = "\(name)可粘贴"; icon = .success; return
            case Int(MI_CLIP_RECOVERED):
                message = "已恢复为可粘贴的图片"; icon = .success; return
            case Int(MI_CLIP_REPLACED): message = "接收后剪贴板已被替换"
            case Int(MI_CLIP_LIMIT): message = "超出大小上限"
            case Int(MI_CLIP_UNREACHABLE): message = "请检查对端的同步设置"
            case Int(MI_CLIP_DECLINED): message = "对端未开启此类型"
            case Int(MI_CLIP_UNSUPPORTED): message = "不支持此内容"
            case Int(MI_CLIP_PORT): message = "同步端口不可用"
            case Int(MI_CLIP_SKIPPED): message = "已跳过本次同步"
            default: return nil
            }
            icon = .warning
            return
        default: return nil
        }
        icon = .progress
    }
}

// The progress ring is drawn in the existing panel. Width changes never
// move the panel's center, and only an indeterminate ring needs animation.
final class ClipboardPill: NSView {
    static func canvasSize(enlarged: Bool) -> NSSize {
        let padding = 2 * PopupSizing.gutter
        return NSSize(width: (enlarged ? 238 : 214) + padding,
                      height: (enlarged ? 42 : 38) + padding)
    }
    static let size = canvasSize(enlarged: false)
    override var isOpaque: Bool { false }
    var notice: ClipboardNotice? { didSet { needsDisplay = true } }
    var angle: CGFloat = 0 { didSet { needsDisplay = true } }

    override func draw(_ dirtyRect: NSRect) {
        NSGraphicsContext.current?.cgContext.clear(bounds)
        guard let item = notice else { return }
        let body = bounds.insetBy(dx: PopupSizing.gutter, dy: PopupSizing.gutter)
        let enlarged = body.height > 38
        let glass = Glass(dark: true)
        let attrs: [NSAttributedString.Key:Any] = [
            .font: NSFont.monospacedDigitSystemFont(ofSize: enlarged ? 15 : 13, weight: .medium),
            .foregroundColor: NSColor.white
        ]
        let title = item.message as NSString
        let label = title.size(withAttributes: attrs)
        // Reserve the same digit field for 0%, 10% and 100% so neither
        // the icon nor the left side of the label jumps during a transfer.
        let reserved = ("正在发送图片 100%" as NSString).size(withAttributes: attrs).width
        let group = ceil(item.percent < 0 ? label.width : reserved) + (enlarged ? 28 : 25)
        let width = min(body.width, max(enlarged ? 166 : 150, ceil((group + 34) / 2) * 2))
        let frame = NSRect(x: body.midX - width / 2, y: body.minY, width: width, height: body.height)
        let alpha: CGFloat = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency ? 1 : 0.95
        glass.floatingSurface(frame, radius: frame.height / 2, fill: glass.color(0x202329, alpha),
                              edge: glass.color(0xffffff, 0.16))
        let center = NSPoint(x: (body.midX - group / 2).rounded() + (enlarged ? 9 : 8), y: body.midY)
        let radius: CGFloat = enlarged ? 8 : 7.2
        let circle = NSBezierPath(ovalIn: NSRect(x: center.x - radius, y: center.y - radius,
                                                 width: 2 * radius, height: 2 * radius))
        circle.lineWidth = enlarged ? 1.8 : 1.6
        let mark = NSBezierPath()
        mark.lineWidth = enlarged ? 2 : 1.8
        mark.lineCapStyle = .round
        mark.lineJoinStyle = .round
        switch item.icon {
        case .progress:
            glass.color(0x65b2ff, 0.28).setStroke()
            circle.stroke()
            glass.color(0x65b2ff).setStroke()
            let start = item.percent < 0 ? 90 - angle : 90
            let sweep: CGFloat = item.percent < 0 ? 105 : max(1, CGFloat(item.percent) * 3.6)
            mark.appendArc(withCenter: center, radius: radius, startAngle: start, endAngle: start - sweep, clockwise: true)
        case .success:
            glass.color(0x5fde9c).setStroke()
            circle.stroke()
            mark.move(to: NSPoint(x: center.x - 3.3, y: center.y))
            mark.line(to: NSPoint(x: center.x - 1, y: center.y - 2.3))
            mark.line(to: NSPoint(x: center.x + 3.6, y: center.y + 2.4))
        case .warning:
            glass.color(0xffc05e).setStroke()
            circle.stroke()
            mark.move(to: NSPoint(x: center.x, y: center.y + 3.4))
            mark.line(to: NSPoint(x: center.x, y: center.y - 0.4))
            mark.move(to: NSPoint(x: center.x, y: center.y - 3.1))
            mark.line(to: NSPoint(x: center.x, y: center.y - 3.3))
        }
        mark.stroke()
        title.draw(at: NSPoint(x: center.x + (enlarged ? 19 : 17), y: (bounds.midY - label.height / 2).rounded()), withAttributes: attrs)
    }
}

private final class ClipboardPanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

final class ClipboardHUD {
    static let shared = ClipboardHUD()
    var unavailableDisplay: (() -> CGDirectDisplayID?)?
    private let pill = ClipboardPill(frame: NSRect(origin: .zero, size: ClipboardPill.size))
    private lazy var panel: NSPanel = {
        let view = ClipboardPanel(contentRect: pill.bounds, styleMask: [.borderless, .nonactivatingPanel],
                                  backing: .buffered, defer: false)
        view.isOpaque = false
        view.backgroundColor = .clear
        view.hasShadow = false
        view.hidesOnDeactivate = false
        view.ignoresMouseEvents = true
        view.isExcludedFromWindowsMenu = true
        view.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle, .stationary]
        view.level = .statusBar
        view.animationBehavior = .none
        view.contentView = pill
        return view
    }()
    private var latest: UInt64 = 0, retired: UInt64 = 0
    private var firstEvent: TimeInterval = 0, shown: TimeInterval = 0, hideAt: TimeInterval = 0
    private var destination = NSPoint.zero
    private var animate = true
    private var delay: Timer?, animation: Timer?

    func clear(through token: UInt64) {
        retired = max(retired, token)
        guard latest <= retired else { return }
        delay?.invalidate()
        delay = nil
        dismiss()
    }

    private func dismiss() {
        animation?.invalidate()
        animation = nil
        if pill.window?.isVisible == true { panel.orderOut(nil) }
        pill.notice = nil
    }

    func update(token: UInt64, phase: Int32, kind: Int32, percent: Int32, result: Int32) {
        guard token > retired, token >= latest else { return }
        if phase == Int32(MI_CLIP_HIDE) { clear(through: token); return }
        guard let notice = ClipboardNotice(phase: phase, kind: kind, percent: percent, result: result) else { return }
        let now = ProcessInfo.processInfo.systemUptime
        if token != latest { latest = token; firstEvent = now }
        delay?.invalidate()
        delay = nil
        // No overlay for a fast text copy. Ignore brief image preparation
        // events too, e.g. when an echo is discarded by the worker.
        let text = kind == Int32(MI_CLIP_TEXT)
        let wait = firstEvent + (text ? 0.35 : 0.05) - now
        if wait > 0 {
            if text && notice.icon == .success { return }
            if notice.icon == .progress {
                let timer = Timer(timeInterval: wait, repeats: false) { [weak self] _ in
                    self?.present(notice)
                }
                timer.fireDate = Date(timeIntervalSinceNow: wait)
                delay = timer
                RunLoop.main.add(timer, forMode: .common)
                return
            }
        }
        present(notice)
    }

    private func present(_ item: ClipboardNotice) {
        let now = ProcessInfo.processInfo.systemUptime
        // The shared display can remain in the extended desktop while its
        // input is on the other computer. Prefer a screen we can still see.
        let screens = NSScreen.screens
        let excluded = screens.count > 1 ? unavailableDisplay?() : nil
        let usable = screens.filter { screen in
            guard let excluded else { return true }
            let id = screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber
            return id?.uint32Value != excluded
        }
        let mouse = NSEvent.mouseLocation
        guard let screen = usable.first(where: { $0.frame.contains(mouse) }) ?? usable.first ?? NSScreen.main
        else { return }
        let frame = screen.visibleFrame
        let size = ClipboardPill.canvasSize(enlarged: PopupSizing.compactUltrawide(screen))
        if pill.frame.size != size { panel.setContentSize(size) }
        destination = NSPoint(x: (frame.midX - pill.bounds.width / 2).rounded(),
                              y: (frame.minY + frame.height * 0.10 - PopupSizing.gutter).rounded())
        if !panel.isVisible {
            animate = !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion
            shown = now
            panel.alphaValue = animate ? 0 : 1
            panel.setFrameOrigin(destination)
            panel.orderFrontRegardless()
        }
        pill.notice = item
        // Also retire a missing terminal event after the transport timeout.
        hideAt = now + (item.icon == .progress ? 45 : item.icon == .success ? 1.05 : 2.1)
        refresh()
        if animation == nil {
            let timer = Timer(timeInterval: 1 / 30.0, repeats: true) { [weak self] _ in self?.refresh() }
            animation = timer
            RunLoop.main.add(timer, forMode: .common)
        }
    }

    private func refresh() {
        let now = ProcessInfo.processInfo.systemUptime
        guard now < hideAt else { dismiss(); return }
        let rise = animate ? CGFloat(min(1, (now - shown) / 0.15)) : 1
        let alpha = min(1 - (1 - rise) * (1 - rise), CGFloat((hideAt - now) / 0.18))
        if panel.alphaValue != alpha { panel.alphaValue = alpha }
        let y = destination.y - 6 * (1 - rise) * (1 - rise)
        if panel.frame.origin != NSPoint(x: destination.x, y: y.rounded()) {
            panel.setFrameOrigin(NSPoint(x: destination.x, y: y.rounded()))
        }
        if animate, let notice = pill.notice, notice.icon == .progress, notice.percent < 0 {
            pill.angle = CGFloat((now - shown) * 360)
        }
    }
}
