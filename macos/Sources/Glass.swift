import Cocoa
import QuartzCore

// The window supplies a real vibrancy backdrop. Only the controls catch highlights.
struct Glass {
    let dark: Bool
    var ink: NSColor { color(dark ? 0xf5f9ff : 0x122039) }
    var sub: NSColor { color(dark ? 0xb7c9e3 : 0x465a76) }
    var accent: NSColor { color(dark ? 0x8fdcff : 0x1354bd) }
    var motion: Bool { !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }
    func color(_ hex: Int,_ alpha: CGFloat = 1) -> NSColor {
        NSColor(srgbRed: CGFloat(hex >> 16)/255,green: CGFloat((hex >> 8)&255)/255,
                blue: CGFloat(hex&255)/255,alpha: alpha)
    }
    func fill(_ rect: NSRect, _ rad: CGFloat, _ a: NSColor, _ b: NSColor, _ rim: CGFloat) {
        let p = NSBezierPath(roundedRect: rect, xRadius: rad, yRadius: rad)
        NSGradient(starting: a,ending: b)?.draw(in: p,angle: 90)
        NSColor.white.withAlphaComponent(rim).setStroke()
        p.lineWidth = 0.85
        p.stroke()
    }
    func control(_ r: NSRect, _ radius: CGFloat, _ hover: CGFloat = 0) {
        fill(r,radius,color(0xffffff,(dark ? 0.11 : 0.58)+hover*0.12),
             color(dark ? 0xa8caff : 0xffffff,(dark ? 0.05 : 0.32)+hover*0.11),dark ? 0.2 : 0.85)
    }
    func blue(_ r: NSRect, _ radius: CGFloat) {
        let p = NSBezierPath(roundedRect: r,xRadius: radius,yRadius: radius)
        NSGradient(colors: [color(0x359bf9),color(0x2669ec),color(0x494fdd)])?.draw(in: p,angle: 35)
        color(0xd0f4ff,0.75).setStroke()
        p.stroke()
    }
    func background(_ r: NSRect,_ radius: CGFloat) {
        let alpha: CGFloat = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency ? 1 : 0.82
        let p = NSBezierPath(roundedRect:r.insetBy(dx:0.5,dy:0.5),xRadius:radius,yRadius:radius)
        NSGraphicsContext.saveGraphicsState()
        p.addClip()
        let a = color(dark ? 0x192941 : 0xdef2ff,alpha)
        let b = color(dark ? 0x101625 : 0xe9eafa,alpha)
        NSGradient(starting:a,ending:b)?.draw(in:p,angle:65)
        func glow(_ x: CGFloat, _ tint: NSColor) {
            let center = NSPoint(x:r.width*x,y:r.height*0.15)
            NSGradient(starting:tint,ending:tint.withAlphaComponent(0))?.draw(
                fromCenter:center, radius:0, toCenter:center, radius:r.width*0.63, options:[])
        }
        glow(0.97,color(dark ? 0x7764ee : 0xbbabff,dark ? 0.24 : 0.4))
        glow(0.06,color(dark ? 0x1299bb : 0x74e5ee,dark ? 0.26 : 0.34))
        NSGraphicsContext.restoreGraphicsState()
        color(0xffffff,dark ? 0.26 : 0.85).setStroke()
        p.stroke()
    }
    func symbol(_ name: String,_ rect: NSRect,_ tint: NSColor) {
        guard let image = NSImage(systemSymbolName:name,accessibilityDescription:nil) else { return }
        let scale = min(rect.width/image.size.width,rect.height/image.size.height)
        let size = NSSize(width:image.size.width*scale,height:image.size.height*scale)
        let frame = NSRect(x:rect.midX-size.width/2,y:rect.midY-size.height/2,width:size.width,height:size.height)
        NSGraphicsContext.saveGraphicsState()
        if let ctx = NSGraphicsContext.current?.cgContext {
            ctx.beginTransparencyLayer(auxiliaryInfo:nil)
            image.draw(in:frame,from:.zero,operation:.sourceOver,fraction:1,respectFlipped:true,hints:nil)
            ctx.setBlendMode(.sourceIn)
            ctx.setFillColor(tint.cgColor)
            ctx.fill(frame)
            ctx.endTransparencyLayer()
        }
        NSGraphicsContext.restoreGraphicsState()
    }
    func brand(_ r: NSRect) {
        blue(r, r.width/3)
        symbol("arrow.left.arrow.right",r.insetBy(dx:5,dy:5),.white)
    }
    func monitor(_ y: CGFloat,_ phase: CGFloat) {
        fill(NSRect(x:66,y:y+54,width:16,height:12),2,color(0x5d748f),color(0xc0d3ec),0.3)
        fill(NSRect(x:55,y:y+65,width:38,height:3),1.5,color(0xedfaff),color(0x8299bc),0.45)
        fill(NSRect(x:23,y:y,width:102,height:59),7,color(0x333d57),color(0x101832),0.68)
        let r = NSRect(x:26,y:y+3,width:96,height:53)
        let path = NSBezierPath(roundedRect:r,xRadius:4.5,yRadius:4.5)
        NSGraphicsContext.saveGraphicsState()
        path.addClip()
        NSGradient(colors:[color(0x3252d8),color(0x60efff),color(0xb9aaff)])?.draw(in:path,angle:24)
        let top = [0xe4fbff,0x63f8ef,0x68bcff,0xb299ff]
        let end = [0x2967e8,0x1634b6,0x1e1786,0x514ce6]
        for i in 0..<4 {
            let line = y + 11 + CGFloat(i)*10
            let drift = phase*CGFloat(4-i)
            let wave = NSBezierPath()
            wave.move(to:NSPoint(x:19,y:line+4))
            wave.curve(to:NSPoint(x:133,y:line-7),controlPoint1:NSPoint(x:59,y:line+48-drift),
                       controlPoint2:NSPoint(x:86,y:line-34+drift))
            wave.line(to:NSPoint(x:133,y:y+68))
            wave.line(to:NSPoint(x:19,y:y+68))
            wave.close()
            NSGradient(starting:color(top[i]),ending:color(end[i]))?.draw(in:wave,angle:65)
            color(0xffffff,0.5).setStroke()
            wave.lineWidth = 0.65
            wave.stroke()
        }
        NSGraphicsContext.restoreGraphicsState()
    }
}

final class PanelView: NSView {
    var model: PanelModel
    var onPickInput: ((UInt16) -> Void)?
    var onPickMonitor: ((Int) -> Void)?
    var onToggleMirror: (() -> Void)?
    var onLink: (() -> Void)?
    var onRow: ((RowKind) -> Void)?
    private var glass: Glass { Glass(dark:effectiveAppearance.bestMatch(from:[.aqua,.darkAqua]) == .darkAqua) }
    private var tracking: NSTrackingArea?
    private var focus: Int?
    private var focusPoint = NSPoint.zero
    private var pointer = NSPoint(x:-1,y:-1)
    private var lifts = [CGFloat](repeating:0,count:8)
    private var mirrorAmount: CGFloat
    private var phase: CGFloat = 1
    private var timer: Timer?
    private var pressed = false
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event:NSEvent?) -> Bool { true }

    init(model: PanelModel) {
        self.model = model
        mirrorAmount = model.isMirrored ? 1 : 0
        super.init(frame:NSRect(x:0,y:0,width:L.width,height:PanelModel.height(for:model)))
        wantsLayer = true
    }
    required init?(coder:NSCoder) { fatalError() }
    deinit { timer?.invalidate() }
    func stopMotion() { timer?.invalidate(); timer = nil }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window != nil { animate() } else { stopMotion() }
    }
    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        needsDisplay = true
    }
    func updateStatus(_ newModel: PanelModel) {
        if newModel.monitors != model.monitors || newModel.monIndex != model.monIndex ||
           newModel.inputs.map({ $0.code }) != model.inputs.map({ $0.code }) {
            refresh(model: newModel)
            return
        }
        model = newModel
        animate()
    }
    func refresh(model newModel:PanelModel) {
        model = newModel
        pressed = false
        start = .zero
        focus = nil
        phase = 1
        if let w = window {
            var frame = w.frame
            let height = PanelModel.height(for:model)
            frame.origin.y += frame.height-height
            frame.size.height = height
            w.setFrame(frame,display:true)
        }
        animate()
    }
    private func tile(_ i:Int) -> NSRect {
        let wide = i%2==0 && i==model.inputs.count-1
        return NSRect(x:18+CGFloat(i%2)*170,y:model.gridY+CGFloat(i/2)*62,width:wide ? 332 : 162,height:54)
    }
    private func chip(_ i:Int) -> NSRect {
        let w = 324/CGFloat(max(1,model.monitors.count))
        return NSRect(x:22+CGFloat(i)*w,y:60,width:w,height:30)
    }
    private func footer(_ i:Int) -> NSRect { NSRect(x:i==0 ? 14 : 276,y:model.footerY,width:78,height:34) }
    private var statusPill: NSRect { NSRect(x:257,y:17,width:91,height:26) }
    private var mirror: NSRect { NSRect(x:99,y:model.footerY,width:170,height:34) }
    private func animate() {
        guard timer == nil else { return }
        if !glass.motion { step(1); return }
        let t = Timer(timeInterval:1/60,repeats:true) { [weak self] timer in
            guard let self else { timer.invalidate(); return }
            self.step(0.29)
        }
        timer = t
        RunLoop.main.add(t,forMode:.common)
    }
    private func step(_ rate:CGFloat) {
        var more = false
        func ease(_ value:CGFloat,_ target:CGFloat) -> CGFloat {
            let v = value+(target-value)*rate
            if abs(v-target)<0.01 { return target }
            more = true
            return v
        }
        phase = ease(phase,0)
        mirrorAmount = ease(mirrorAmount,model.isMirrored ? 1 : 0)
        for i in model.inputs.indices { lifts[i] = ease(lifts[i],tile(i).contains(pointer) ? 1 : 0) }
        if let i = focus {
            let r = tile(i)
            focusPoint = NSPoint(x:ease(focusPoint.x,r.minX),y:ease(focusPoint.y,r.minY))
        }
        needsDisplay = true
        if !more { stopMotion() }
    }
    private func text(_ title:String,_ x:CGFloat,_ y:CGFloat,_ w:CGFloat,_ h:CGFloat,_ size:CGFloat,
                      _ color:NSColor,_ weight:NSFont.Weight = .regular,_ align:NSTextAlignment = .left) {
        let p = NSMutableParagraphStyle()
        p.alignment = align
        p.lineBreakMode = .byTruncatingTail
        let attrs:[NSAttributedString.Key:Any] = [.font:NSFont.systemFont(ofSize:size,weight:weight),
                                                 .foregroundColor:color,.paragraphStyle:p]
        let height = (title as NSString).size(withAttributes:attrs).height
        (title as NSString).draw(in:NSRect(x:x,y:y+(h-height)/2,width:w,height:height+1),withAttributes:attrs)
    }
    override func draw(_ dirtyRect:NSRect) {
        let g = glass
        g.background(bounds,L.radius)
        g.brand(NSRect(x:20,y:17,width:26,height:26))
        text("MonitorInput",55,12,170,35,16,g.ink,.bold)
        let online = !model.peerIp.isEmpty
        g.control(statusPill,13,statusPill.contains(pointer) ? 1 : 0)
        g.color(online ? (g.dark ? 0x4cedb7 : 0x009872) : (model.shared ? 0xf39d39 : 0x8498b5)).setFill()
        NSBezierPath(ovalIn:NSRect(x:270,y:26,width:8,height:8)).fill()
        text(online ? "对端在线" : (model.shared ? "对端离线" : "本机独用"),285,16,60,27,12,g.ink)
        if model.monitors.count>1 {
            g.fill(NSRect(x:18,y:56,width:332,height:38),19,g.color(0x0b1a3b,g.dark ? 0.3 : 0.1),g.color(0x182c54,0.1),0.18)
            for i in model.monitors.indices {
                let r = chip(i), selected = i==model.monIndex
                if selected || r.contains(pointer) { g.control(r,15,selected ? 1 : 0) }
                text(model.monitors[i],r.minX+5,r.minY,r.width-10,30,12,selected ? g.ink : g.sub,selected ? .semibold : .regular,.center)
            }
        }
        let y = model.heroY
        g.monitor(y+10,phase)
        text(model.monitors.count==1 ? model.headerTitle : "当前输入",147,y+6,200,21,12,g.sub)
        text(model.currentLabel,146,y+25,205,36,model.currentLabel.count>12 ? 17 : 23,g.ink,.bold)
        var caption = "尚未确认输入"
        if let code = model.currentCode { caption = code==model.selfCode ? "本机端口" : (code==model.peerCode ? "对端端口" : "已选择") }
        text(focus==nil ? caption : "按回车键切换",147,y+59,200,21,12,g.accent)
        for i in model.inputs.indices {
            let item = model.inputs[i], active = model.selectedSeg==i
            var r = tile(i).offsetBy(dx:0,dy:-1.7*lifts[i])
            if pressed && r.contains(pointer) { r = r.insetBy(dx:2,dy:2) }
            if active { g.blue(r,17) } else { g.control(r,17,lifts[i]) }
            let tint:NSColor = active ? .white : g.accent
            let x = r.minX, y = r.minY
            let shape = NSBezierPath()
            if item.code == 17 || item.code == 18 {
                shape.move(to:NSPoint(x:x+15,y:y+21))
                for (dx,dy) in [(35,21),(35,27),(31,32),(19,32),(15,27)] {
                    shape.line(to:NSPoint(x:x+CGFloat(dx),y:y+CGFloat(dy)))
                }
                shape.close()
            } else {
                let radius:CGFloat = item.code==15 ? 6 : 2
                shape.appendRoundedRect(NSRect(x:x+15,y:y+21,width:20,height:11),xRadius:radius,yRadius:radius)
            }
            shape.move(to:NSPoint(x:x+20,y:y+26));shape.line(to:NSPoint(x:x+30,y:y+26))
            shape.lineWidth = 1.6;tint.setStroke();shape.stroke()
            let hint = item.code==model.selfCode ? "本机" : (item.code==model.peerCode ? "对端" : "")
            let available = r.width-(active ? 80 : 58)
            text(item.short,x+46,y+(hint.isEmpty ? 0 : 5),available,hint.isEmpty ? 54 : 24,14,active ? .white : g.ink,.semibold)
            text(hint,x+46,y+27,available,19,11,active ? .white : g.sub)
            if active { g.symbol("checkmark.circle.fill",NSRect(x:r.maxX-34,y:y+16,width:22,height:22),.white) }
        }
        if let focus {
            var r = tile(focus)
            r.origin = focusPoint
            let p = NSBezierPath(roundedRect:r.insetBy(dx:-2,dy:-2),xRadius:19,yRadius:19)
            g.accent.setStroke();p.lineWidth = 1.8;p.stroke()
        }
        let fy = model.footerY
        g.color(g.dark ? 0xffffff : 0x38587a,0.14).setFill()
        NSRect(x:21,y:fy-8,width:326,height:1).fill()
        for (i,kind) in RowKind.allCases.enumerated() {
            let r = footer(i)
            let hot = r.contains(pointer)
            if hot { g.control(r,17,1) }
            let c = hot ? (i==1 ? NSColor.systemRed : g.ink) : g.sub
            g.symbol(kind.symbol,NSRect(x:r.minX+10,y:fy+8,width:18,height:18),c)
            text(i==0 ? "设置" : "退出",r.minX+36,fy,40,34,13,c)
        }
        if model.canMirror {
            g.control(mirror,17,mirror.contains(pointer) ? 1 : 0)
            text("镜像到内建屏",114,fy,102,34,12,g.ink)
            let track = NSRect(x:218,y:fy+7,width:36,height:20)
            if model.isMirrored { g.blue(track,10) }
            else { g.fill(track,10,g.sub.withAlphaComponent(0.52),g.sub.withAlphaComponent(0.38),0.3) }
            NSColor.white.setFill()
            NSBezierPath(ovalIn:NSRect(x:220+16*mirrorAmount,y:fy+9,width:16,height:16)).fill()
        }
    }
    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(rect:bounds,options:[.mouseMoved,.mouseEnteredAndExited,.activeAlways,.inVisibleRect],owner:self,userInfo:nil)
        tracking = area
        addTrackingArea(area)
    }
    override func mouseMoved(with event:NSEvent) { pointer = convert(event.locationInWindow,from:nil);animate() }
    override func mouseExited(with event:NSEvent) { pointer = NSPoint(x:-1,y:-1);animate() }
    private var start = NSPoint.zero
    override func mouseDown(with event:NSEvent) {
        start = convert(event.locationInWindow,from:nil)
        pointer = start
        pressed = true
        needsDisplay = true
    }
    override func mouseUp(with event:NSEvent) {
        pressed = false
        needsDisplay = true
        let end = convert(event.locationInWindow,from:nil)
        func clicked(_ r:NSRect) -> Bool { r.contains(start) && r.contains(end) }
        if clicked(statusPill) { onLink?();return }
        for i in model.inputs.indices where clicked(tile(i)) { onPickInput?(model.inputs[i].code);return }
        if model.monitors.count>1 {
            for i in model.monitors.indices where clicked(chip(i)) && i != model.monIndex { onPickMonitor?(i);return }
        }
        if model.canMirror && clicked(mirror) { onToggleMirror?();animate();return }
        for (i,kind) in RowKind.allCases.enumerated() where clicked(footer(i)) { onRow?(kind);return }
    }
    override func keyDown(with event:NSEvent) {
        if event.keyCode==53 { window?.resignKey();return }
        let count = model.inputs.count
        guard count>0 else { return }
        let current = focus ?? model.selectedSeg
        if let step = [123: -1,124: 1,125: 2,126: -2][Int(event.keyCode)] {
            let idx = current.map { ($0+step+count*2)%count } ?? (step>0 ? 0 : count-1)
            if focus==nil { focusPoint = tile(current ?? idx).origin }
            focus = idx
            animate()
        } else if (event.keyCode==36 || event.keyCode==76), let current {
            onPickInput?(model.inputs[current].code)
        } else { super.keyDown(with:event) }
    }
}
