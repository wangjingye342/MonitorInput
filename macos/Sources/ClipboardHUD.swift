import Cocoa

// The only text shown by the overlay comes from these fixed labels. No
// clipboard data, file names or peer addresses cross the UI callback.
struct ClipboardNotice {
    enum Icon { case progress, success, warning, confirmation }
    let message: String
    let icon: Icon
    let percent: Int

    static func fileFailure(_ code: Int32) -> String? {
        switch Int(code) {
        case Int(MI_CLIP_FILE_PERMISSION): return "文件读取权限不足"
        case Int(MI_CLIP_FILE_OFFLINE): return "文件尚未下载"
        case Int(MI_CLIP_FILE_MISSING): return "文件已移动或删除"
        case Int(MI_CLIP_FILE_CHANGED): return "文件已更改，请重新拷贝"
        case Int(MI_CLIP_FILE_KIND): return "仅支持本地普通文件"
        case Int(MI_CLIP_FILE_REFERENCE): return "未取得本地文件，请另存后拷贝"
        case Int(MI_CLIP_FILE_UNAVAILABLE): return "文件读取失败，请重试"
        default: return nil
        }
    }

    init(count: UInt32, bytes: UInt64) {
        // Round up so a single extra byte never appears as "50 MB".
        let mb: UInt64 = 1024 * 1024
        let tenths = (bytes * 10 + mb - 1) / mb
        let fraction = tenths % 10 == 0 ? "" : ".\(tenths % 10)"
        message = "\(count) 个文件 · \(tenths / 10)\(fraction) MB"
        icon = .confirmation
        percent = -1
    }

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
            case Int(MI_CLIP_CANCELLED): message = "已取消文件发送"
            case Int(MI_CLIP_NO_SPACE): message = "接收端暂存空间不足"
            case Int(MI_CLIP_UPDATE_REQUIRED): message = "请更新对端软件"
            case Int(MI_CLIP_BATCH_LIMIT): message = "单次最多 32 个文件、2 GB"
            default:
                guard let issue = Self.fileFailure(result) else { return nil }
                message = issue
            }
            icon = .warning
            return
        default: return nil
        }
        icon = .progress
    }
}

// These controls exist only during consent. Use standard NSButton tracking
// to require a complete click on one button without activating the app.
private final class ClipboardChoice: NSButton {
    var answer: (() -> Void)?
    private var tracking: NSTrackingArea?
    private var hovered = false

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(rect: .zero, options: [.mouseEnteredAndExited, .activeAlways, .inVisibleRect],
                                  owner: self, userInfo: nil)
        addTrackingArea(area)
        tracking = area
    }
    override func mouseEntered(with event: NSEvent) { hovered = true; needsDisplay = true }
    override func mouseExited(with event: NSEvent) { hovered = false; needsDisplay = true }

    @objc func choose() { answer?() }

    override func draw(_ dirtyRect: NSRect) {
        let glass = Glass(dark: true)
        let color = tag == 1 ? glass.color(isHighlighted ? 0x195cb6 : hovered ? 0x3080eb : 0x246fd4)
                             : glass.color(0xffffff, isHighlighted ? 0.06 : hovered ? 0.17 : 0.10)
        color.setFill()
        NSBezierPath(roundedRect: bounds, xRadius: bounds.midY, yRadius: bounds.midY).fill()
        let attrs: [NSAttributedString.Key:Any] = [
            .font: NSFont.systemFont(ofSize: bounds.height > 30 ? 15 : 13, weight: .medium),
            .foregroundColor: NSColor.white
        ]
        let label = title as NSString
        let size = label.size(withAttributes: attrs)
        label.draw(at: NSPoint(x: (bounds.midX - size.width / 2).rounded(),
                               y: (bounds.midY - size.height / 2).rounded()), withAttributes: attrs)
    }
}

// The progress ring is drawn in the existing panel. Width changes never
// move the panel's center, and only an indeterminate ring needs animation.
final class ClipboardPill: NSView {
    static func canvasSize(enlarged: Bool, confirming: Bool = false) -> NSSize {
        let padding = 2 * PopupSizing.gutter
        if confirming {
            return NSSize(width: (enlarged ? 340 : 304) + padding,
                          height: (enlarged ? 46 : 42) + padding)
        }
        return NSSize(width: (enlarged ? 238 : 214) + padding,
                      height: (enlarged ? 42 : 38) + padding)
    }
    static let size = canvasSize(enlarged: false)
    override var isOpaque: Bool { false }
    var notice: ClipboardNotice? { didSet { needsDisplay = true } }
    var angle: CGFloat = 0 { didSet { needsDisplay = true } }

    func choices(_ answer: ((Bool) -> Void)?) {
        for case let button as ClipboardChoice in subviews {
            button.answer = nil
            button.removeFromSuperview()
        }
        guard let answer else { return }
        let body = bounds.insetBy(dx: PopupSizing.gutter, dy: PopupSizing.gutter)
        let width: CGFloat = body.height > 42 ? 60 : 54
        for (index, title) in ["取消", "发送"].enumerated() {
            let button = ClipboardChoice(title: title, target: nil, action: #selector(ClipboardChoice.choose))
            button.target = button
            button.isBordered = false
            button.tag = index
            button.setAccessibilityLabel(title)
            button.answer = { answer(index == 1) }
            button.frame = NSRect(x: body.maxX - (width + 6) * CGFloat(2 - index), y: body.minY + 6,
                                  width: width, height: body.height - 12)
            addSubview(button)
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        NSGraphicsContext.current?.cgContext.clear(bounds)
        guard let item = notice else { return }
        let body = bounds.insetBy(dx: PopupSizing.gutter, dy: PopupSizing.gutter)
        let confirming = item.icon == .confirmation
        let enlarged = body.height > (confirming ? 42 : 38)
        let glass = Glass(dark: true)
        var attrs: [NSAttributedString.Key:Any] = [
            .font: NSFont.monospacedDigitSystemFont(ofSize: enlarged ? 15 : 13, weight: .medium),
            .foregroundColor: NSColor.white
        ]
        let title = item.message as NSString
        if confirming && title.size(withAttributes: attrs).width > (enlarged ? 156 : 135) {
            attrs[.font] = NSFont.monospacedDigitSystemFont(ofSize: enlarged ? 14 : 12, weight: .medium)
        }
        let label = title.size(withAttributes: attrs)
        // Reserve the same digit field for 0%, 10% and 100% so neither
        // the icon nor the left side of the label jumps during a transfer.
        let reserved = ("正在发送图片 100%" as NSString).size(withAttributes: attrs).width
        let group = ceil(item.percent < 0 ? label.width : reserved) + (enlarged ? 28 : 25)
        let width = confirming ? body.width : min(body.width, max(enlarged ? 166 : 150, ceil((group + 34) / 2) * 2))
        let frame = NSRect(x: body.midX - width / 2, y: body.minY, width: width, height: body.height)
        let alpha: CGFloat = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency ? 1 : 0.95
        glass.floatingSurface(frame, radius: frame.height / 2, fill: glass.color(0x202329, alpha),
                              edge: glass.color(0xffffff, 0.16))
        let left = confirming ? body.minX + 16 : (body.midX - group / 2).rounded()
        let center = NSPoint(x: left + (enlarged ? 9 : 8), y: body.midY)
        let radius: CGFloat = enlarged ? 8 : 7.2
        let circle = NSBezierPath(ovalIn: NSRect(x: center.x - radius, y: center.y - radius,
                                                 width: 2 * radius, height: 2 * radius))
        circle.lineWidth = enlarged ? 1.8 : 1.6
        let mark = NSBezierPath()
        mark.lineWidth = enlarged ? 2 : 1.8
        mark.lineCapStyle = .round
        mark.lineJoinStyle = .round
        switch item.icon {
        case .confirmation:
            glass.color(0x65b2ff).setStroke()
            circle.stroke()
            mark.move(to: NSPoint(x: center.x - 3, y: center.y))
            mark.line(to: NSPoint(x: center.x, y: center.y + 3.2))
            mark.line(to: NSPoint(x: center.x + 3, y: center.y))
            mark.move(to: NSPoint(x: center.x, y: center.y + 3.2))
            mark.line(to: NSPoint(x: center.x, y: center.y - 3.2))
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
    private var latest: UInt64 = 0, retired: UInt64 = 0, answered: UInt64 = 0
    private var prompt: UInt64?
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
        if prompt != nil {
            prompt = nil
            pill.choices(nil)
            panel.ignoresMouseEvents = true
        }
        pill.notice = nil
    }

    func confirm(token: UInt64, count: UInt32, bytes: UInt64,
                 answer: @escaping (Bool) -> Void) {
        guard token > retired, token >= latest, token > answered, prompt != token else { return }
        guard (1...32).contains(count), bytes > UInt64(ClipboardContent.automaticLimit),
              bytes <= UInt64(ClipboardContent.maximumBatch) else { answer(false); return }
        delay?.invalidate()
        delay = nil
        latest = token
        firstEvent = ProcessInfo.processInfo.systemUptime
        prompt = token
        let notice = ClipboardNotice(count: count, bytes: bytes)
        present(notice) { [weak self] allow in
            guard let self, self.prompt == token, self.latest == token else { return }
            self.answered = token
            self.dismiss()
            answer(allow)
        }
    }

    func update(token: UInt64, phase: Int32, kind: Int32, percent: Int32, result: Int32) {
        guard token > retired, token >= latest else { return }
        if phase == Int32(MI_CLIP_HIDE) { clear(through: token); return }
        if phase == Int32(MI_CLIP_PREPARING) {
            guard prompt != token, token > answered else { return }
        } else { answered = max(answered, token) }
        if prompt != nil { dismiss() }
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

    private func present(_ item: ClipboardNotice, answer: ((Bool) -> Void)? = nil) {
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
        else { answer?(false); return }
        let frame = screen.visibleFrame
        let size = ClipboardPill.canvasSize(enlarged: PopupSizing.compactUltrawide(screen),
                                           confirming: answer != nil)
        if pill.frame.size != size { panel.setContentSize(size) }
        if let answer { pill.choices(answer) }
        panel.ignoresMouseEvents = answer == nil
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
        hideAt = now + (answer != nil ? 30 : item.icon == .progress ? 45 : item.icon == .success ? 1.05 : 2.1)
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
