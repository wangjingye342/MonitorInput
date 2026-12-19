// Offscreen AppKit smoke test, appended to the types in main.swift by CI.
// Uses sample devices and never starts the app delegate or DDC service.
let app = NSApplication.shared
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
// Run the actual buttons and the UDP inbox with a simulated, non-networked peer.
func button(_ title:String, in view:NSView) -> NSButton? {
    if let b = view as? NSButton, b.title == title { return b }
    for v in view.subviews { if let b = button(title,in:v) { return b } }
    return nil
}
UserDefaults.standard.register(defaults:["SharedDisplay":"LHC907D","LinkEnabled":true])
let fakePeer = mi_pair_new()
settings.localAddress = { "192.0.2.11" }
settings.pairTransport = { data,broadcast,ip in
    let packet = String(data:data,encoding:.utf8)!
    let reply = mi_pair_input(fakePeer,"LHC907D","192.0.2.11",packet,ProcessInfo.processInfo.systemUptime)
    if reply != 0 { _ = mi_pair_enqueue("192.0.2.10",mi_pair_packet(fakePeer)) }
    return true
}
button("局域网联动",in:content)!.performClick(nil)
button("搜索附近电脑",in:content)!.performClick(nil)
RunLoop.current.run(until:Date().addingTimeInterval(1.9))
let accept = button("词组相同，确认配对",in:content)!
precondition(mi_pair_state(fakePeer)==MI_COMPARE)
content.layoutSubtreeIfNeeded()
window.displayIfNeeded()
content.cacheDisplay(in:content.bounds,to:bitmap)
try bitmap.representation(using:.png,properties:[:])!.write(to:URL(fileURLWithPath:"mac-pairing.png"))
accept.performClick(nil)
precondition(button("等待对方确认",in:content) != nil && mi_pair_key(fakePeer)==nil)
button("取消",in:content)!.performClick(nil)
precondition(mi_pair_state(fakePeer)==MI_DECLINED)
window.close()
mi_pair_free(fakePeer)
