import Cocoa
import QuartzCore

// Use the actual display, never the work area reduced by the Dock or menu bar.
// Retina and already scaled desktops keep the normal layout.
enum PopupSizing {
    static func compactUltrawide(_ size: NSSize, backingScale: CGFloat) -> Bool {
        backingScale == 1 && (900...1200).contains(size.height) && size.width >= 2 * size.height
    }
    static func compactUltrawide(_ screen: NSScreen?) -> Bool {
        guard let screen else { return false }
        return compactUltrawide(screen.frame.size, backingScale: screen.backingScaleFactor)
    }
    // The transparent border holds the complete shadow, including the area
    // between the bottom corners and the rectangle enclosing the panel.
    static let gutter: CGFloat = 12
}

struct Glass {
    let dark: Bool
    var ink: NSColor { color(dark ? 0xf3f3f5 : 0x202125) }
    var sub: NSColor { color(dark ? 0xb1b3bb : 0x646870) }
    var accent: NSColor { color(dark ? 0x86baff : 0x145cb6) }
    var motion: Bool { !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }
    func color(_ hex: Int,_ alpha: CGFloat = 1) -> NSColor {
        NSColor(srgbRed: CGFloat(hex >> 16)/255,green: CGFloat((hex >> 8)&255)/255,
                blue: CGFloat(hex&255)/255,alpha: alpha)
    }
    func flat(_ rect:NSRect,_ radius:CGFloat,_ fill:NSColor,_ stroke:NSColor? = nil) {
        let path = NSBezierPath(roundedRect:rect,xRadius:radius,yRadius:radius)
        fill.setFill()
        path.fill()
        if let stroke { stroke.setStroke(); path.stroke() }
    }
    func control(_ r:NSRect,_ radius:CGFloat,_ hover:CGFloat = 0) {
        flat(r,radius,color(0xffffff,dark ? 0.059+hover*0.055 : 1),
             color(dark ? 0xffffff : 0x17181a,dark ? 0.05 : 0.075))
        if !dark && hover>0 { flat(r,radius,color(0x13151a,0.047*hover)) }
    }
    func highlight(_ r:NSRect) { flat(r,8,color(dark ? 0xffffff : 0x101014,0.055)) }
    func track(_ r:NSRect) { flat(r,10,color(dark ? 0x16171a : 0xe7e8ec)) }
    func slider(_ r:NSRect) { flat(r,7,color(dark ? 0x3c3d42 : 0xffffff),color(0x101014,0.055)) }
    func background(_ r:NSRect,_ radius:CGFloat) {
        let alpha:CGFloat = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency ? 1 : 0.93
        flat(r.insetBy(dx:0.5,dy:0.5),radius,color(dark ? 0x202125 : 0xf5f5f7,alpha),
             color(dark ? 0xffffff : 0x101014,dark ? 0.14 : 0.09))
    }
    // One path for the fill, outline and shadow. A separate window backdrop
    // or system shadow can otherwise leave a square seam at the corners.
    func floatingSurface(_ rect: NSRect, radius: CGFloat, fill: NSColor, edge: NSColor) {
        let path = NSBezierPath(roundedRect: rect.insetBy(dx: 0.5, dy: 0.5),
                                xRadius: radius - 0.5, yRadius: radius - 0.5)
        NSGraphicsContext.saveGraphicsState()
        let shadow = NSShadow()
        shadow.shadowOffset = NSSize(width: 0, height: -2)
        shadow.shadowBlurRadius = 7
        shadow.shadowColor = NSColor.black.withAlphaComponent(dark ? 0.29 : 0.18)
        shadow.set()
        fill.setFill()
        path.fill()
        NSGraphicsContext.restoreGraphicsState()
        edge.setStroke()
        path.stroke()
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
        symbol("arrow.left.arrow.right",r.insetBy(dx:5,dy:5),color(0x4385dc))
    }
    func monitor(_ y: CGFloat) {
        let p = NSBezierPath(roundedRect:NSRect(x:23,y:y,width:38,height:25),xRadius:3.5,yRadius:3.5)
        p.move(to:NSPoint(x:42,y:y+25))
        p.line(to:NSPoint(x:42,y:y+31))
        p.move(to:NSPoint(x:35,y:y+31))
        p.line(to:NSPoint(x:49,y:y+31))
        p.lineCapStyle = .round
        p.lineWidth = 1.8
        sub.setStroke()
        p.stroke()
    }
}

// Keep the full segment clickable, while centering the symbol and label as a unit.
private final class TabButton: NSButton {
    override func draw(_ dirtyRect:NSRect) {
        let g = Glass(dark:effectiveAppearance.bestMatch(from:[.aqua,.darkAqua]) == .darkAqua)
        let tint = contentTintColor == .labelColor ? g.ink : g.sub
        let attrs: [NSAttributedString.Key:Any] = [
            .font:font ?? NSFont.systemFont(ofSize:13), .foregroundColor:tint]
        let size = (title as NSString).size(withAttributes:attrs)
        let x = (bounds.width-size.width-23)/2
        if isHighlighted { g.highlight(bounds) }
        g.symbol(["display","wifi","gearshape"][tag],NSRect(x:x,y:bounds.midY-8,width:16,height:16),tint)
        (title as NSString).draw(at:NSPoint(x:x+23,y:bounds.midY-size.height/2),withAttributes:attrs)
    }
}

final class SettingsTabs: NSView {
    var onSelect: ((Int) -> Void)?
    private var timer: Timer?
    private var items: [NSButton] = []
    private var position: CGFloat = 0
    private var hover = -1
    private var area: NSTrackingArea?
    private(set) var selected = 0
    private var glass: Glass { Glass(dark: effectiveAppearance.bestMatch(from:[.aqua,.darkAqua]) == .darkAqua) }
    override var acceptsFirstResponder: Bool { true }

    init(selected: Int) {
        super.init(frame:.zero)
        for (i,title) in ["显示器","局域网联动","通用与诊断"].enumerated() {
            let button = TabButton(title:title,target:self,action:#selector(pick(_:)))
            button.isBordered = false
            button.tag = i
            button.setAccessibilityLabel(title)
            items.append(button)
            addSubview(button)
        }
        select(selected,animate:false)
    }
    required init?(coder:NSCoder) { fatalError() }
    deinit { timer?.invalidate() }
    @objc private func pick(_ sender:NSButton) { onSelect?(sender.tag) }
    override func keyDown(with event:NSEvent) {
        if event.keyCode==123 || event.keyCode==124 {
            onSelect?((selected+(event.keyCode==123 ? 2 : 1))%3)
        } else { super.keyDown(with:event) }
    }
    private func segment(_ index:CGFloat) -> NSRect {
        let width = max(0,(bounds.width-8)/3)
        return NSRect(x:4+index*width,y:4,width:width,height:max(0,bounds.height-8))
    }
    override func layout() {
        super.layout()
        for (i,button) in items.enumerated() { button.frame = segment(CGFloat(i)) }
    }
    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let area { removeTrackingArea(area) }
        let a = NSTrackingArea(rect:bounds,options:[.inVisibleRect,.activeAlways,.mouseMoved,.mouseEnteredAndExited],owner:self,userInfo:nil)
        area = a
        addTrackingArea(a)
    }
    override func mouseMoved(with event:NSEvent) {
        let pt = convert(event.locationInWindow,from:nil)
        let next = items.firstIndex { $0.frame.contains(pt) } ?? -1
        if next != hover { hover = next; needsDisplay = true }
    }
    override func mouseExited(with event:NSEvent) { hover = -1; needsDisplay = true }
    func select(_ index:Int,animate:Bool = true) {
        selected = index
        for (i,button) in items.enumerated() {
            button.font = .systemFont(ofSize:13,weight:index == i ? .semibold : .regular)
            button.contentTintColor = index == i ? .labelColor : .secondaryLabelColor
            button.setAccessibilityValue(index == i ? 1 : 0)
            button.needsDisplay = true
        }
        timer?.invalidate()
        if !animate || !glass.motion || position == CGFloat(index) {
            position = CGFloat(index)
            needsDisplay = true
            return
        }
        let t = Timer(timeInterval:1/60,repeats:true) { [weak self] timer in
            guard let self else { timer.invalidate(); return }
            let distance = CGFloat(self.selected)-self.position
            self.position += distance*0.32
            if abs(distance)<0.012 { self.position = CGFloat(self.selected); timer.invalidate() }
            self.needsDisplay = true
        }
        timer = t
        RunLoop.main.add(t,forMode:.common)
    }
    override func draw(_ dirtyRect:NSRect) {
        let g = glass
        g.track(bounds)
        if hover>=0 && hover != selected { g.highlight(segment(CGFloat(hover))) }
        g.slider(segment(position))
    }
}

final class PanelView: NSView {
    var model: PanelModel
    let drawScale: CGFloat
    override var isOpaque: Bool { false }
    var surface: NSRect { bounds.insetBy(dx: PopupSizing.gutter, dy: PopupSizing.gutter) }
    static func windowSize(_ model: PanelModel, scale: CGFloat) -> NSSize {
        let pad = 2 * PopupSizing.gutter
        return NSSize(width: (L.width * scale).rounded() + pad,
                      height: (PanelModel.height(for: model) * scale).rounded() + pad)
    }
    // Drawing and all mouse events use the same logical coordinates.
    func logicalPoint(_ p: NSPoint) -> NSPoint {
        NSPoint(x: (p.x - surface.minX) / drawScale, y: (p.y - surface.minY) / drawScale)
    }
    private func pointerLocation(_ event: NSEvent) -> NSPoint {
        logicalPoint(convert(event.locationInWindow, from: nil))
    }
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
    private var slide: CGFloat = 0
    private var monitorPosition: CGFloat
    private var timer: Timer?
    private var pressed = false
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event:NSEvent?) -> Bool { true }

    init(model: PanelModel, enlarged: Bool = false) {
        self.model = model
        drawScale = enlarged ? 400 / L.width : 1
        monitorPosition = CGFloat(model.monIndex)
        mirrorAmount = model.isMirrored ? 1 : 0
        super.init(frame: NSRect(origin: .zero, size: Self.windowSize(model, scale: drawScale)))
        wantsLayer = true
        layer?.isOpaque = false
        layer?.backgroundColor = NSColor.clear.cgColor
        layerContentsRedrawPolicy = .onSetNeedsDisplay
    }
    required init?(coder:NSCoder) { fatalError() }
    deinit { timer?.invalidate() }
    func stopMotion() { timer?.invalidate(); timer = nil }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window != nil { slide = glass.motion ? -6 : 0; animate() } else { stopMotion() }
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
        if Int(monitorPosition) >= model.monitors.count { monitorPosition = CGFloat(model.monIndex) }
        if let w = window {
            var frame = w.frame
            let height = Self.windowSize(model, scale: drawScale).height
            frame.origin.y += frame.height - height
            frame.size.height = height
            w.setFrame(frame, display: true)
        }
        needsDisplay = true
        animate()
    }
    private func tile(_ i:Int) -> NSRect {
        let wide = i%2==0 && i==model.inputs.count-1
        return NSRect(x:18+CGFloat(i%2)*170,y:model.gridY+CGFloat(i/2)*57,width:wide ? 332 : 162,height:49)
    }
    private func chip(_ i:Int) -> NSRect {
        let w = 324/CGFloat(max(1,model.monitors.count))
        return NSRect(x:22+CGFloat(i)*w,y:56,width:w,height:28)
    }
    private func footer(_ i:Int) -> NSRect { NSRect(x:i==0 ? 14 : 276,y:model.footerY,width:78,height:34) }
    private var statusPill: NSRect { NSRect(x:257,y:12,width:96,height:28) }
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
        slide = ease(slide,0)
        monitorPosition = ease(monitorPosition,CGFloat(model.monIndex))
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
        let scale = drawScale * (window?.backingScaleFactor ?? 1)
        let originX = (x * scale).rounded() / scale
        let originY = ((y + (h-height)/2) * scale).rounded() / scale
        (title as NSString).draw(in:NSRect(x:originX,y:originY,width:w,height:height+1),withAttributes:attrs)
    }
    override func draw(_ dirtyRect:NSRect) {
        let g = glass
        NSGraphicsContext.saveGraphicsState()
        defer { NSGraphicsContext.restoreGraphicsState() }
        guard let context = NSGraphicsContext.current?.cgContext else { return }
        context.clear(bounds)
        let radius = (L.radius * drawScale).rounded()
        let opaque = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency
        g.floatingSurface(surface, radius: radius,
                          fill: g.color(g.dark ? 0x202125 : 0xf5f5f7, opaque ? 1 : 0.97),
                          edge: g.color(g.dark ? 0xffffff : 0x101014, g.dark ? 0.14 : 0.09))
        NSBezierPath(roundedRect: surface, xRadius: radius, yRadius: radius).addClip()
        context.translateBy(x: surface.minX, y: surface.minY)
        context.scaleBy(x: drawScale, y: drawScale)
        let translation = NSAffineTransform()
        translation.translateX(by:0,yBy:slide)
        translation.concat()
        g.brand(NSRect(x:13,y:10,width:32,height:32))
        text("MonitorInput",48,9,170,34,15,g.ink,.semibold)
        let online = !model.peerIp.isEmpty
        if statusPill.contains(pointer) { g.highlight(statusPill) }
        g.color(online ? (g.dark ? 0x4cedb7 : 0x009872) : (model.shared ? 0xf39d39 : 0x8498b5)).setFill()
        NSBezierPath(ovalIn:NSRect(x:277,y:23,width:6,height:6)).fill()
        text(online ? "对端在线" : (model.shared ? "对端离线" : "本机独用"),290,12,64,28,12,g.sub)
        if model.monitors.count>1 {
            g.track(NSRect(x:18,y:52,width:332,height:36))
            let first = chip(0)
            g.slider(first.offsetBy(dx:first.width*monitorPosition,dy:0))
            for i in model.monitors.indices {
                let r = chip(i), selected = i==model.monIndex
                if !selected && r.contains(pointer) { g.highlight(r) }
                text(model.monitors[i],r.minX+5,r.minY,r.width-10,28,12,selected ? g.ink : g.sub,selected ? .semibold : .regular,.center)
            }
        }
        let y = model.heroY
        g.monitor(y+19)
        let caption = model.monitors.count==1 ? model.headerTitle : "当前输入"
        text(focus==nil ? caption : "按回车键切换",76,y+10,272,19,12,g.sub)
        text(model.currentLabel,75,y+27,273,31,model.currentLabel.count>16 ? 16 : 20,g.ink,.semibold)
        for i in model.inputs.indices {
            let item = model.inputs[i], active = model.selectedSeg==i
            var r = tile(i).offsetBy(dx:0,dy:-1.1*lifts[i])
            if pressed && r.contains(pointer) { r = r.insetBy(dx:1.5,dy:1.5) }
            if active { g.flat(r,11,g.color(g.dark ? 0x233754 : 0xe4efff),g.color(g.dark ? 0x487ab8 : 0x9bc2f5)) }
            else { g.control(r,11,lifts[i]) }
            let tint:NSColor = active ? g.accent : g.sub
            let x = r.minX, y = r.minY-2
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
            text(item.short,x+46,y+(hint.isEmpty ? 2 : 5),available,hint.isEmpty ? 49 : 24,13.5,active ? g.accent : g.ink,.semibold)
            text(hint,x+46,y+27,available,18,11.5,active ? g.accent : g.sub)
            if active { g.symbol("checkmark",NSRect(x:r.maxX-30,y:y+18,width:16,height:16),g.accent) }
        }
        if let focus {
            var r = tile(focus)
            r.origin = focusPoint
            let p = NSBezierPath(roundedRect:r.insetBy(dx:-2,dy:-2),xRadius:13,yRadius:13)
            g.accent.setStroke();p.lineWidth = 1.8;p.stroke()
        }
        let fy = model.footerY
        g.color(g.dark ? 0xffffff : 0x38587a,0.14).setFill()
        NSRect(x:21,y:fy-8,width:326,height:1).fill()
        for (i,kind) in RowKind.allCases.enumerated() {
            let r = footer(i)
            let hot = r.contains(pointer)
            if hot { g.highlight(r) }
            let c = hot ? (i==1 ? NSColor.systemRed : g.ink) : g.sub
            g.symbol(kind.symbol,NSRect(x:r.minX+10,y:fy+8,width:18,height:18),c)
            text(i==0 ? "设置" : "退出",r.minX+36,fy,40,34,13,c)
        }
        if model.canMirror {
            if mirror.contains(pointer) { g.highlight(mirror) }
            text("镜像到内建屏",114,fy,102,34,12,g.ink)
            let track = NSRect(x:218,y:fy+7,width:36,height:20)
            g.flat(track,10,model.isMirrored ? g.color(0x2472d9) : g.sub.withAlphaComponent(0.48))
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
    override func mouseMoved(with event:NSEvent) { pointer = pointerLocation(event);animate() }
    override func mouseExited(with event:NSEvent) { pointer = NSPoint(x:-1,y:-1);animate() }
    private var start = NSPoint.zero
    override func mouseDown(with event:NSEvent) {
        start = pointerLocation(event)
        let hitShape = NSBezierPath(roundedRect: NSRect(x: 0, y: 0, width: L.width, height: PanelModel.height(for: model)),
                                    xRadius: L.radius, yRadius: L.radius)
        guard hitShape.contains(start) else { window?.resignKey(); return }
        pointer = start
        pressed = true
        needsDisplay = true
    }
    override func mouseUp(with event:NSEvent) {
        pressed = false
        needsDisplay = true
        let end = pointerLocation(event)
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
