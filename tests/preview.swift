// Offscreen AppKit smoke test, appended to the types in main.swift by CI.
// Uses sample devices and never starts the app delegate or DDC service.
let app = NSApplication.shared
precondition(mi_hdr_read(0) == -1 && mi_hdr_write(0, 1) == 0)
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
for dark in [false, true] {
    let panel = PanelView(model: sample)
    panel.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
    let size = panel.bounds.size
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width)*2,
                               pixelsHigh: Int(size.height)*2, bitsPerSample: 8, samplesPerPixel: 4,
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
    panel.draw(panel.bounds)
    NSGraphicsContext.restoreGraphicsState()
    try rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: dark ? "mac-dark.png" : "mac-light.png"))
}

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
precondition(["剪贴板同步", "同步图片", "同步文本", "同步文件", "单次大小上限", "同步状态"]
    .allSatisfy(linkLabels.contains))
content.cacheDisplay(in:content.bounds,to:bitmap)
try bitmap.representation(using:.png,properties:[:])!.write(to:URL(fileURLWithPath:"mac-pairing.png"))
window.close()

// Synthetic status events only. Exercise the same non-activating panel used
// by the menu bar app without starting clipboard or network monitoring.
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
let hudPreview = ClipboardPill(frame: NSRect(origin: .zero, size: ClipboardPill.size))
let grid = NSSize(width: 470, height: 240)
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(grid.width)*2, pixelsHigh: Int(grid.height)*2,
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
    ctx.cgContext.translateBy(x: CGFloat(10 + index % 2 * 235), y: CGFloat(191 - index / 2 * 60))
    hudPreview.draw(hudPreview.bounds)
    ctx.cgContext.restoreGState()
}
NSGraphicsContext.restoreGraphicsState()
try rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: "mac-clipboard.png"))
print("Clipboard HUD phases, progress, quiet text, stale callbacks and non-activating panel passed.")
