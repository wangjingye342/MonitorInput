// Offscreen AppKit smoke test, appended to the types in main.swift by CI.
// Uses sample devices and never starts the app delegate or DDC service.
let app = NSApplication.shared
precondition(mi_hdr_read(0) == -1 && mi_hdr_write(0, 1) == 0)

// Exercise the same persistence and settings routes as the first-use guide
// without showing a guide, querying permissions, or opening System Settings.
do {
    let suite = "MonitorInput.PermissionsTest." + UUID().uuidString
    let defaults = UserDefaults(suiteName: suite)!
    defer { defaults.removePersistentDomain(forName: suite) }
    let history = Permissions.History(defaults: defaults)
    precondition(history.manual == [.network, .clipboard, .files, .disk])
    precondition(history.take(.files) == [.clipboard, .files, .disk])
    precondition(history.take(.clipboard).isEmpty)
    precondition(history.take(.network) == [.network])
    let restored = Permissions.History(defaults: UserDefaults(suiteName: suite)!)
    precondition(restored.take(.network).isEmpty && restored.take(.files).isEmpty)
    precondition(restored.manual.contains(.disk))
    precondition(restored.take(.files, denied: true) == [.files, .disk])
    precondition(restored.take(.files, denied: true).isEmpty && restored.manual.contains(.disk))
    for pane in [Permissions.Pane.network, .clipboard] {
        precondition(restored.take(pane, denied: true) == [pane])
        precondition(restored.take(pane, denied: true).isEmpty)
    }
    defaults.removePersistentDomain(forName: suite)
    precondition(history.take(.clipboard) == [.clipboard])
    precondition(history.take(.files) == [.files, .disk])
    let routes: [Permissions.Pane: String] = [
        .network: "Privacy_LocalNetwork", .clipboard: "Privacy_Pasteboard",
        .files: "Privacy_FilesAndFolders", .disk: "Privacy_AllFiles"
    ]
    for (pane, query) in routes {
        var attempts: [URL] = []
        precondition(pane.open { attempts.append($0); return attempts.count == 2 })
        // Foundation can treat the settings scheme as an opaque URI.
        // Compare what is passed to NSWorkspace, including the pane suffix.
        let root = "x-apple.systempreferences:com.apple.preference.security"
        precondition(attempts.map { $0.absoluteString } == [root + "?" + query, root])
        precondition(attempts.allSatisfy { $0.scheme == "x-apple.systempreferences" })
        attempts.removeAll()
        precondition(pane.open { attempts.append($0); return true } && attempts.count == 1)
    }
}

var sample = PanelModel()
sample.inputs = [InputSource(code: 16, title: "DisplayPort", short: "DP"),
                 InputSource(code: 17, title: "HDMI 1"),
                 InputSource(code: 18, title: "HDMI 2"),
                 InputSource(code: 15, title: "USB-C")]
sample.currentCode = 15
sample.currentLabel = "USB-C"
sample.monitors = ["工作室"]
sample.shared = true
sample.peerIp = "192.0.2.1"
sample.selfCode = 15
sample.peerCode = 16
sample.canMirror = true
for (width, height, scale, expected) in [(2560,1080,1,true), (3840,1080,1,true),
                                       (1920,1080,1,false), (3440,1440,1,false),
                                       (2560,1080,2,false), (1728,1117,2,false)] {
    precondition(PopupSizing.compactUltrawide(NSSize(width: CGFloat(width), height: CGFloat(height)),
                                              backingScale: CGFloat(scale)) == expected)
}
for enlarged in [false,true] {
    for dark in [false,true] {
        let panel = PanelView(model: sample, enlarged: enlarged)
        panel.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
        let size = panel.bounds.size
        precondition(panel.surface.width == (enlarged ? 400 : 368))
        for scale in [1,2] {
            let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width)*scale,
                                       pixelsHigh: Int(size.height)*scale, bitsPerSample: 8, samplesPerPixel: 4,
                                       hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                                       bytesPerRow: 0, bitsPerPixel: 0)!
            rep.size = size
            NSGraphicsContext.saveGraphicsState()
            let ctx = NSGraphicsContext(bitmapImageRep: rep)!
            NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx.cgContext, flipped: true)
            let transform = NSAffineTransform()
            transform.translateX(by: 0, yBy: size.height)
            transform.scaleX(by: 1, yBy: -1)
            transform.concat()
            // Start with white corners to catch stale rectangular pixels.
            NSColor.white.setFill()
            panel.bounds.fill()
            panel.draw(panel.bounds)
            NSGraphicsContext.restoreGraphicsState()
            let pad = Int(PopupSizing.gutter)
            for x in [pad+1, Int(size.width)-pad-2] {
                for y in [pad+1, Int(size.height)-pad-2] {
                    let pixel = rep.colorAt(x: x*scale, y: y*scale)!.usingColorSpace(.deviceRGB)!
                    // Only a faint black shadow is allowed outside the curve.
                    precondition(pixel.alphaComponent < 0.4)
                    precondition(pixel.alphaComponent < 0.01 ||
                                 max(pixel.redComponent, pixel.greenComponent, pixel.blueComponent) < 0.20)
                }
            }
            precondition(rep.colorAt(x: rep.pixelsWide/2, y: rep.pixelsHigh/2)!.alphaComponent > 0.9)
            if (scale == 2 && !enlarged) || scale == 1 {
                let suffix = scale == 2 ? "" : enlarged ? "-wide" : "-1x"
                let theme = dark ? "dark" : "light"
                try rep.representation(using: .png, properties: [:])!.write(
                    to: URL(fileURLWithPath: "mac-\(theme)\(suffix).png"))
            }
        }
        // Construct the real borderless window too. A rectangular backdrop
        // behind the custom view cannot be detected by draw(_:) alone.
        let popup = PopupPanel(view: panel, surfaceOrigin: NSPoint(x: 120, y: 120))
        panel.stopMotion()
        precondition(popup.contentView === panel && !popup.hasShadow && !popup.isOpaque)
        precondition(!panel.isOpaque && popup.backgroundColor.alphaComponent == 0)
        precondition(panel.surface.size == NSSize(width: enlarged ? 400 : 368, height: enlarged ? 305 : 281))
        var selected: UInt16?
        panel.onPickInput = { selected = $0 }
        let point = NSPoint(x: panel.surface.minX + 210 * panel.drawScale,
                            y: panel.surface.minY + (sample.gridY + 20) * panel.drawScale)
        let location = panel.convert(point, to: nil)
        for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
            let event = NSEvent.mouseEvent(with: type, location: location, modifierFlags: [], timestamp: 1,
                                           windowNumber: popup.windowNumber, context: nil,
                                           eventNumber: 1, clickCount: 1, pressure: 1)!
            if type == .leftMouseDown { panel.mouseDown(with: event) } else { panel.mouseUp(with: event) }
        }
        precondition(selected == 17)
        let top = popup.frame.maxY
        var expanded = sample
        expanded.monitors = ["第一块", "第二块"]
        panel.refresh(model: expanded)
        precondition(popup.frame.maxY == top && panel.frame.size == PanelView.windowSize(expanded, scale: panel.drawScale))
        panel.stopMotion()
        popup.close()
    }
}
print("Panel alpha at all four corners, both themes, display sizing and input hit areas passed.")

// Capture the display tab on the isolated runner. Keep network settings out of previews.
UserDefaults.standard.register(defaults:["SharedDisplay":"LHC907D","LinkEnabled":true])
let settings = SettingsWindowController()
settings.displayCount = { 1 }
settings.displayKey = { _ in "LHC907D" }
settings.inputList = { sample.inputs }
settings.show()
let window = app.windows.first { $0.title == "MonitorInput 设置" }!
let content = window.contentView!
content.layoutSubtreeIfNeeded()
window.displayIfNeeded()
let bitmap = content.bitmapImageRepForCachingDisplay(in: content.bounds)!
content.cacheDisplay(in: content.bounds, to: bitmap)
try bitmap.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: "mac-settings.png"))
// Settings are informational. Opening them does not transmit anything.
settings.localAddress = { "192.0.2.11" }
settings.show(openLink:true)
content.layoutSubtreeIfNeeded()
window.displayIfNeeded()
precondition(!ClipboardSync.enabled && !ClipboardSync.canEnable && ClipboardSync.limitMB == 30)
func visibleLabels(_ view: NSView) -> [String] {
    if let field = view as? NSTextField { return [field.stringValue] }
    return view.subviews.flatMap(visibleLabels)
}
let linkLabels = visibleLabels(content)
precondition(["剪贴板同步", "同步图片", "同步文本", "同步文件", "单张图片上限", "同步状态"]
    .allSatisfy(linkLabels.contains))
content.cacheDisplay(in:content.bounds,to:bitmap)
try bitmap.representation(using:.png,properties:[:])!.write(to:URL(fileURLWithPath:"mac-pairing.png"))
// Verify the visible settings button opens the same window as the guide.
func permissionButton(_ view: NSView) -> NSButton? {
    if let button = view as? NSButton, button.title == "权限说明" { return button }
    for child in view.subviews {
        if let button = permissionButton(child) { return button }
    }
    return nil
}
let linkButton = permissionButton(content)!
precondition(!linkButton.visibleRect.isEmpty)
linkButton.performClick(nil)
window.close()
let guide = app.windows.first { $0.title == "MonitorInput · 权限说明" }!
let privacy = guide.contentView!
// cacheDisplay omits the standard panel background behind the content view.
privacy.wantsLayer = true
privacy.layer?.backgroundColor = NSColor.windowBackgroundColor.cgColor
privacy.layoutSubtreeIfNeeded()
guide.displayIfNeeded()
let headings = visibleLabels(privacy)
precondition(Permissions.Pane.allCases.allSatisfy { headings.contains($0.title) })
precondition(privacy.bounds.width >= 398 && privacy.bounds.height > 180)
let guidePreview = privacy.bitmapImageRepForCachingDisplay(in: privacy.bounds)!
privacy.cacheDisplay(in: privacy.bounds, to: guidePreview)
try guidePreview.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath:"mac-permissions.png"))
guide.close()

// Synthetic status events only. Exercise the same non-activating panel used
// by the menu bar app without starting clipboard or network monitoring.
let fileMessages = [MI_CLIP_FILE_PERMISSION, MI_CLIP_FILE_OFFLINE, MI_CLIP_FILE_MISSING,
                    MI_CLIP_FILE_CHANGED, MI_CLIP_FILE_KIND, MI_CLIP_FILE_REFERENCE,
                    MI_CLIP_FILE_UNAVAILABLE].map { code -> String in
    let notice = ClipboardNotice(phase: Int32(MI_CLIP_DONE), kind: ClipboardKind.files.rawValue,
                                 percent: -1, result: Int32(code))!
    precondition(notice.icon == .warning && ClipboardNotice.fileFailure(Int32(code)) == notice.message)
    return notice.message
}
precondition(Set(fileMessages).count == fileMessages.count)
let hud = ClipboardHUD()
func notifyHUD(_ token: UInt64, _ phase: Int32, _ kind: ClipboardKind, _ result: Int32 = 0) {
    hud.update(token: token, phase: phase, kind: kind.rawValue, percent: -1, result: result)
}
notifyHUD(1, Int32(MI_CLIP_PREPARING), .text)
notifyHUD(1, Int32(MI_CLIP_DONE), .text, Int32(MI_CLIP_SENT_TEXT))
precondition(!app.windows.contains { $0.contentView is ClipboardPill && $0.isVisible })
notifyHUD(2, Int32(MI_CLIP_DONE), .image, Int32(MI_CLIP_RECEIVED))
let hudWindow = app.windows.first { $0.contentView is ClipboardPill }!
let pill = hudWindow.contentView as! ClipboardPill
precondition(hudWindow.ignoresMouseEvents && !hudWindow.canBecomeMain && !hudWindow.canBecomeKey)
precondition(hudWindow.styleMask.contains(.nonactivatingPanel))
precondition(pill.notice?.message == "图片可粘贴")
notifyHUD(1, Int32(MI_CLIP_HIDE), .text)
precondition(pill.notice?.message == "图片可粘贴")
notifyHUD(2, Int32(MI_CLIP_DONE), .image, Int32(MI_CLIP_RECOVERED))
precondition(pill.notice?.icon == .success)
notifyHUD(3, Int32(MI_CLIP_DONE), .text, Int32(MI_CLIP_DECLINED))
precondition(pill.notice?.icon == .warning)
hud.clear(through: 3)
notifyHUD(3, Int32(MI_CLIP_DONE), .text, Int32(MI_CLIP_UNREACHABLE))
precondition(pill.notice == nil && !hudWindow.isVisible)

let threshold = UInt64(ClipboardContent.automaticLimit)
var answers = [Bool]()
notifyHUD(4, Int32(MI_CLIP_PREPARING), .files)
hud.confirm(token: 4, count: 2, bytes: threshold + 1) { answers.append($0) }
precondition(pill.notice?.message == "2 个文件 · 50.1 MB")
precondition(!hudWindow.ignoresMouseEvents && !hudWindow.canBecomeMain && !hudWindow.canBecomeKey)
let stale = pill.subviews.compactMap { $0 as? NSButton }.first { $0.title == "发送" }!
hud.confirm(token: 5, count: 2, bytes: 63 * 1024 * 1024 + 512 * 1024) { answers.append($0) }
precondition(pill.notice?.message == "2 个文件 · 63.5 MB")
stale.performClick(nil)
precondition(answers.isEmpty && !hudWindow.ignoresMouseEvents)
let buttons = pill.subviews.compactMap { $0 as? NSButton }
precondition(buttons.map { $0.title } == ["取消", "发送"])
let promptBitmap = pill.bitmapImageRepForCachingDisplay(in: pill.bounds)!
pill.cacheDisplay(in: pill.bounds, to: promptBitmap)
try promptBitmap.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath:"mac-file-confirm.png"))
buttons[0].performClick(nil)
precondition(answers == [false] && hudWindow.ignoresMouseEvents && pill.subviews.isEmpty)
hud.confirm(token: 6, count: 32, bytes: 2 * 1024 * 1024 * 1024) { answers.append($0) }
precondition(pill.notice?.message == "32 个文件 · 2048 MB")
let send = pill.subviews.compactMap { $0 as? NSButton }.first { $0.title == "发送" }!
send.performClick(nil)
precondition(answers == [false, true] && hudWindow.ignoresMouseEvents)
hud.confirm(token: 7, count: 1, bytes: threshold + 1) { answers.append($0) }
notifyHUD(7, Int32(MI_CLIP_DONE), .files, Int32(MI_CLIP_CANCELLED))
precondition(answers == [false, true] && hudWindow.ignoresMouseEvents && pill.notice?.message == "已取消文件发送")
hud.clear(through: 7)

let examples: [(Int32, ClipboardKind, Int32, Int32, String)] = [
    (Int32(MI_CLIP_PREPARING), .image, -1, 0, "正在处理图片"),
    (Int32(MI_CLIP_SENDING), .image, 42, 0, "正在发送图片 42%"),
    (Int32(MI_CLIP_RECEIVING), .files, 78, 0, "正在接收文件 78%"),
    (Int32(MI_CLIP_APPLYING), .image, -1, 0, "正在写入剪贴板"),
    (Int32(MI_CLIP_WAITING), .image, -1, 0, "等待对端接收"),
    (Int32(MI_CLIP_DONE), .image, -1, Int32(MI_CLIP_SENT), "图片已送达"),
    (Int32(MI_CLIP_DONE), .files, -1, Int32(MI_CLIP_RECEIVED_FILES), "文件可粘贴"),
    (Int32(MI_CLIP_DONE), .text, -1, Int32(MI_CLIP_UNREACHABLE), "请检查对端的同步设置")
]
for enlarged in [false,true] {
    let tileSize = ClipboardPill.canvasSize(enlarged: enlarged)
    let hudPreview = ClipboardPill(frame: NSRect(origin: .zero, size: tileSize))
    let grid = NSSize(width: tileSize.width * 2, height: tileSize.height * 4)
    let scale = enlarged ? 1 : 2
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(grid.width)*scale, pixelsHigh: Int(grid.height)*scale,
                               bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    rep.size = grid
    NSGraphicsContext.saveGraphicsState()
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!
    NSGraphicsContext.current = ctx
    for (index, item) in examples.enumerated() {
        hudPreview.notice = ClipboardNotice(phase: item.0, kind: item.1.rawValue, percent: item.2, result: item.3)
        precondition(hudPreview.notice?.message == item.4)
        ctx.cgContext.saveGState()
        ctx.cgContext.translateBy(x: CGFloat(index % 2)*tileSize.width, y: CGFloat(3-index / 2)*tileSize.height)
        hudPreview.draw(hudPreview.bounds)
        ctx.cgContext.restoreGState()
    }
    NSGraphicsContext.restoreGraphicsState()
    let filename = enlarged ? "mac-clipboard-wide.png" : "mac-clipboard.png"
    try rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: filename))
}
print("Clipboard HUD phases, progress, quiet text, stale callbacks and non-activating panel passed.")
