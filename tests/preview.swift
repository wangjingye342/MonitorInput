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
