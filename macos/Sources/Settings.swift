// Settings.swift — 现代 macOS 分页卡片式设置窗口
//
// 三个标签页，结构清晰、无冗长滚动：
//   1. 显示器       显示器改名 / 本机端口 / 切走收拢桌面（含即时切换） / 输入源命名
//   2. 局域网联动   启用联动 / 配对状态与搜索 / 本机地址与端口
//   3. 通用与诊断   开机自启 / 配置文件 / 检查更新与关于 / 运行日志

import Cocoa
import QuartzCore

private final class SettingsBackdrop: NSView {
    override var isFlipped: Bool { true }
    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        needsDisplay = true
    }
    override func draw(_ dirtyRect: NSRect) {
        let g = Glass(dark: effectiveAppearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua)
        g.background(bounds, 0)
        g.brand(NSRect(x: 24, y: 12, width: 30, height: 30))
        ("MonitorInput 设置" as NSString).draw(at: NSPoint(x: 65, y: 15), withAttributes: [
            .font: NSFont.systemFont(ofSize: 17, weight: .bold), .foregroundColor: g.ink])
    }
}

// MARK: - 通用 UI 组件

final class FlippedView: NSView {
    override var isFlipped: Bool { true }
}

/// 分组圆角卡片容器（贴近 macOS 系统设置风格）
final class CardView: NSView {
    private let stack = NSStackView()

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.cornerRadius = 17
        layer?.cornerCurve = .continuous
        layer?.borderWidth = 1

        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 0
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)

        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 2),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -2),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor)
        ])
        updateColors()
    }

    required init?(coder: NSCoder) { fatalError() }

    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        updateColors()
    }

    private func updateColors() {
        let dark = effectiveAppearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua
        layer?.backgroundColor = NSColor(white: 1, alpha: dark ? 0.075 : 0.52).cgColor
        layer?.borderColor = NSColor(white: 1, alpha: dark ? 0.17 : 0.85).cgColor
    }

    func addRow(_ row: NSView, divider: Bool = true) {
        if divider && !stack.arrangedSubviews.isEmpty {
            let sep = NSBox()
            sep.boxType = .separator
            sep.translatesAutoresizingMaskIntoConstraints = false
            stack.addArrangedSubview(sep)
            NSLayoutConstraint.activate([
                sep.leadingAnchor.constraint(equalTo: stack.leadingAnchor, constant: 14),
                sep.trailingAnchor.constraint(equalTo: stack.trailingAnchor, constant: -14)
            ])
        }
        row.translatesAutoresizingMaskIntoConstraints = false
        stack.addArrangedSubview(row)
        row.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
    }
}

final class ClosureField: NSTextField, NSTextFieldDelegate {
    var onCommit: ((String) -> Void)?

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        delegate = self
        isBezeled = true
        bezelStyle = .roundedBezel
        font = NSFont.systemFont(ofSize: 12.5)
        usesSingleLineMode = true
        setContentHuggingPriority(.defaultLow, for: .horizontal)
        setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        delegate = self
    }

    func controlTextDidEndEditing(_ obj: Notification) {
        onCommit?(stringValue)
    }
}

/// 原生 macOS 拨动开关（NSSwitch）
final class ClosureToggle: NSSwitch {
    var onToggle: ((Bool) -> Void)?

    init(on: Bool) {
        super.init(frame: .zero)
        controlSize = .small
        state = on ? .on : .off
        target = self
        action = #selector(fired)
    }

    required init?(coder: NSCoder) { super.init(coder: coder) }

    @objc private func fired() { onToggle?(state == .on) }
}

final class ClosurePopUp: NSPopUpButton {
    var onSelect: ((Int) -> Void)?

    init(items: [String], selected: Int) {
        super.init(frame: .zero, pullsDown: false)
        font = NSFont.systemFont(ofSize: 12.5)
        controlSize = .regular
        addItems(withTitles: items)
        if selected >= 0 && selected < numberOfItems { selectItem(at: selected) }
        target = self
        action = #selector(fired)
    }

    required init?(coder: NSCoder) { super.init(coder: coder) }

    @objc private func fired() { onSelect?(indexOfSelectedItem) }
}

/// 状态小圆点（绿 = 正常/已连接，琥珀 = 镜像中，灰 = 未连接）
final class StatusDotView: NSView {
    var color: NSColor { didSet { needsDisplay = true } }

    init(color: NSColor) {
        self.color = color
        super.init(frame: NSRect(x: 0, y: 0, width: 8, height: 8))
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            widthAnchor.constraint(equalToConstant: 8),
            heightAnchor.constraint(equalToConstant: 8)
        ])
    }

    required init?(coder: NSCoder) { fatalError() }

    override func draw(_ dirtyRect: NSRect) {
        color.setFill()
        NSBezierPath(ovalIn: bounds).fill()
    }
}

// MARK: - 设置窗口

final class SettingsWindowController: NSObject, NSWindowDelegate {

    var displayCount: () -> Int = { 0 }
    var displayKey: (Int) -> String = { _ in "" }
    var inputList: () -> [InputSource] = { [] }
    var onChanged: () -> Void = {}
    var onToggleMirrorNow: (() -> Void)?
    var onAbout: () -> Void = {}

    private var window: NSWindow?
    private var tabControl: NSSegmentedControl?
    private var contentHolder: NSView?
    private var selectedTab: Int = 0

    // 动态刷新引用
    private var peerDot: StatusDotView?
    private var peerLabel: NSTextField?
    private var peerDetailLabel: NSTextField?
    private var mirrorStatusLabel: NSTextField?
    private var mirrorBtn: NSButton?
    private var pairTimer: Timer?
    private let pairing = mi_pair_new()
    private var lastPairState: Int = -1
    private var linkWasOnline = false
    private var pairState: Int { Int(mi_pair_state(pairing)) }
    private var now: Double { ProcessInfo.processInfo.systemUptime }
    private var canPair: Bool {
        guard window != nil, selectedTab == 1, Store.linkEnabled, !Store.shared.isEmpty, !Link.online else { return false }
        return (0..<displayCount()).filter { self.displayKey($0)==Store.shared }.count == 1
    }
    deinit { pairTimer?.invalidate(); mi_pair_free(pairing) }

    private func sendPair(_ ready: Int32) {
        guard ready>0 else { return }
        let target = String(cString:mi_pair_target(pairing))
        let data = Data(String(cString:mi_pair_packet(pairing)).utf8)
        Link.transmit(data,broadcast:target.isEmpty,destination:target)
    }
    private func abandonPairing() {
        sendPair(mi_pair_cancel(pairing))
        mi_pair_reset(pairing)
    }
    private func handlePairing() {
        let before = pairState
        let active = canPair
        if !active && before != MI_DONE && before != MI_FINISH && before != MI_IDLE { abandonPairing() }
        let screen = active || before == MI_FINISH ? Store.shared : ""
        let time = now
        for _ in 0..<32 {
            let ready = mi_pair_poll(pairing,screen,time)
            if ready < 0 { break }
            sendPair(ready)
        }
        sendPair(mi_pair_step(pairing,time))
        if before != MI_DONE && pairState == MI_DONE && !screen.isEmpty && Store.linkEnabled {
            Store.code = String(cString:mi_pair_key(pairing))
            Link.reset()
            onChanged()
        }
        if window != nil && selectedTab == 1 && (pairState != lastPairState || linkWasOnline != Link.online) {
            switchTab(1)
        }
    }
    private var diagView: NSTextView?
    private var verLabel: NSTextField?

    func reloadForExternalSync() {
        guard window != nil else { return }
        if selectedTab == 0 {
            switchTab(0)
        } else {
            refreshDynamicLabels()
        }
    }

    func show(openLink: Bool = false) {
        if openLink { selectedTab = 1 }
        if let w = window {
            if openLink { switchTab(1) }
            refreshDynamicLabels()
            NSApp.activate(ignoringOtherApps: true)
            w.makeKeyAndOrderFront(nil)
            return
        }

        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 570, height: 590),
                         styleMask: [.titled, .closable],
                         backing: .buffered,
                         defer: false)
        w.title = "MonitorInput 设置"
        w.titlebarAppearsTransparent = true
        w.titleVisibility = .hidden
        w.isReleasedWhenClosed = false
        w.delegate = self
        w.contentView = buildRoot()
        w.center()
        window = w
        if pairTimer == nil {
            pairTimer = Timer.scheduledTimer(withTimeInterval: 0.85, repeats: true) { [weak self] _ in
                self?.handlePairing()
            }
        }

        switchTab(selectedTab)
        NSApp.activate(ignoringOtherApps: true)
        w.makeKeyAndOrderFront(nil)
    }

    func windowWillClose(_ notification: Notification) {
        window = nil
        if pairState != MI_DONE && pairState != MI_FINISH { abandonPairing() }
    }

    func refreshDynamicLabels() {
        updateMirrorUI()
        updatePeerUI()
        verLabel?.stringValue = diagSummaryText()
        diagView?.string = Log.tail(32)
    }

    // MARK: 根布局与顶部分段导航

    private func buildRoot() -> NSView {
        let effect = NSVisualEffectView()
        effect.material = .underWindowBackground
        effect.blendingMode = .behindWindow
        effect.state = .active
        let root = SettingsBackdrop(frame: effect.bounds)
        root.autoresizingMask = [.width, .height]
        effect.addSubview(root)

        let seg = NSSegmentedControl(labels: ["显示器", "局域网联动", "通用与诊断"],
                                     trackingMode: .selectOne,
                                     target: self,
                                     action: #selector(tabChanged(_:)))
        seg.segmentStyle = .rounded
        seg.controlSize = .large
        seg.segmentDistribution = .fillEqually
        seg.selectedSegment = selectedTab
        seg.translatesAutoresizingMaskIntoConstraints = false
        if let img0 = NSImage(systemSymbolName: "display", accessibilityDescription: nil) {
            seg.setImage(img0, forSegment: 0)
            seg.setImageScaling(.scaleProportionallyDown, forSegment: 0)
        }
        if let img1 = NSImage(systemSymbolName: "network", accessibilityDescription: nil) {
            seg.setImage(img1, forSegment: 1)
            seg.setImageScaling(.scaleProportionallyDown, forSegment: 1)
        }
        if let img2 = NSImage(systemSymbolName: "gearshape", accessibilityDescription: nil) {
            seg.setImage(img2, forSegment: 2)
            seg.setImageScaling(.scaleProportionallyDown, forSegment: 2)
        }
        tabControl = seg

        let holder = NSView()
        holder.translatesAutoresizingMaskIntoConstraints = false
        holder.wantsLayer = true
        contentHolder = holder
        root.addSubview(seg)
        root.addSubview(holder)
        NSLayoutConstraint.activate([
            seg.topAnchor.constraint(equalTo: root.topAnchor, constant: 56),
            seg.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 22),
            seg.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -22),
            holder.topAnchor.constraint(equalTo: seg.bottomAnchor, constant: 4),
            holder.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            holder.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            holder.bottomAnchor.constraint(equalTo: root.bottomAnchor)
        ])
        return effect
    }

    @objc private func tabChanged(_ sender: NSSegmentedControl) {
        if sender.selectedSegment != selectedTab && !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion {
            let fade = CATransition()
            fade.type = .fade
            fade.duration = 0.17
            contentHolder?.layer?.add(fade, forKey: "tab")
        }
        switchTab(sender.selectedSegment)
    }

    private func switchTab(_ index: Int) {
        if index != 1 && pairState != MI_DONE && pairState != MI_FINISH { abandonPairing() }
        selectedTab = index
        tabControl?.selectedSegment = index
        guard let holder = contentHolder else { return }
        holder.subviews.forEach { $0.removeFromSuperview() }

        let page: NSView
        switch index {
        case 0:  page = buildDisplayTab()
        case 1:  page = buildLinkTab()
        default: page = buildGeneralTab()
        }

        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.drawsBackground = false
        scroll.translatesAutoresizingMaskIntoConstraints = false

        let doc = FlippedView()
        doc.translatesAutoresizingMaskIntoConstraints = false
        page.translatesAutoresizingMaskIntoConstraints = false
        doc.addSubview(page)
        scroll.documentView = doc

        holder.addSubview(scroll)
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: holder.topAnchor),
            scroll.bottomAnchor.constraint(equalTo: holder.bottomAnchor),
            scroll.leadingAnchor.constraint(equalTo: holder.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: holder.trailingAnchor),

            doc.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor),
            doc.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor),
            doc.topAnchor.constraint(equalTo: scroll.contentView.topAnchor),

            page.topAnchor.constraint(equalTo: doc.topAnchor, constant: 18),
            page.leadingAnchor.constraint(equalTo: doc.leadingAnchor, constant: 22),
            page.trailingAnchor.constraint(equalTo: doc.trailingAnchor, constant: -22),
            doc.bottomAnchor.constraint(equalTo: page.bottomAnchor, constant: 20)
        ])
    }

    // MARK: Tab 1 — 显示器与输入源

    private func buildDisplayTab() -> NSView {
        let stack = makePageStack()
        let n = max(displayCount(), 0)
        let inputs = inputList()

        addSectionHeader(stack, "显示器与本机端口")
        let monCard = CardView()
        if n == 0 {
            monCard.addRow(makeInfoRow("当前未检测到外接显示器（切回 Mac 后会自动识别）。"))
        } else {
            for i in 0..<n {
                let nameField = ClosureField(frame: .zero)
                nameField.stringValue = Store.displayName(i)
                nameField.placeholderString = "显示器 \(i + 1)"
                nameField.translatesAutoresizingMaskIntoConstraints = false
                nameField.widthAnchor.constraint(equalToConstant: 210).isActive = true
                nameField.onCommit = { [weak self] v in
                    Store.setDisplayName(v, i)
                    if let self {
                        let k = self.displayKey(i)
                        if !k.isEmpty, !v.trimmingCharacters(in: .whitespaces).isEmpty {
                            Link.sendSyncMon(key: k, name: v)
                        }
                        self.onChanged()
                    }
                }
                monCard.addRow(makeSettingRow(title: n > 1 ? "显示器 \(i + 1) 名称" : "显示器名称", control: nameField))

                var titles = ["自动识别"]
                for s in inputs {
                    titles.append("\(s.title)（\(String(format: "0x%02X", Int(s.code)))）")
                }
                let manual = Store.selfPort(i)
                var sel = 0
                if manual != 0, let idx = inputs.firstIndex(where: { $0.code == manual }) { sel = idx + 1 }
                let pop = ClosurePopUp(items: titles, selected: sel)
                pop.translatesAutoresizingMaskIntoConstraints = false
                pop.widthAnchor.constraint(equalToConstant: 210).isActive = true
                pop.onSelect = { [weak self] idx in
                    Store.setSelfPort(idx == 0 ? 0 : inputs[idx - 1].code, i)
                    Link.selfPort = Store.effectiveSelfPort(i)
                    self?.onChanged()
                }
                let detectedHint = manual == 0 ? "当前识别：\(selfPortText())" : "已手动固定本机所接端口"
                monCard.addRow(makeSettingRow(
                    title: n > 1 ? "显示器 \(i + 1) 本机端口" : "本机连接端口",
                    subtitle: detectedHint,
                    control: pop
                ))
            }
        }
        addFullWidth(stack, monCard)

        if !inputs.isEmpty {
            addSectionHeader(stack, "输入源名称")
            let inputCard = CardView()

            let pick = ClosurePopUp(items: inputs.map {
                "\($0.title)（\(String(format: "0x%02X", Int($0.code)))）"
            }, selected: 0)
            pick.translatesAutoresizingMaskIntoConstraints = false
            pick.widthAnchor.constraint(equalToConstant: 210).isActive = true

            let nameField = ClosureField(frame: .zero)
            nameField.placeholderString = "完整名称（如 DisplayPort）"
            nameField.stringValue = inputs[0].title
            nameField.translatesAutoresizingMaskIntoConstraints = false
            nameField.widthAnchor.constraint(equalToConstant: 210).isActive = true

            let shortField = ClosureField(frame: .zero)
            shortField.placeholderString = "短名（如 DP）"
            shortField.stringValue = inputs[0].short
            shortField.translatesAutoresizingMaskIntoConstraints = false
            shortField.widthAnchor.constraint(equalToConstant: 110).isActive = true

            var selCode = inputs[0].code
            pick.onSelect = { idx in
                guard idx >= 0, idx < inputs.count else { return }
                selCode = inputs[idx].code
                let src = Config.inputs.first { $0.code == selCode }
                nameField.stringValue = src?.title ?? ""
                shortField.stringValue = src?.short ?? ""
            }
            nameField.onCommit = { [weak self, weak shortField] v in
                guard let s = shortField?.stringValue else { return }
                Store.setInput(selCode, title: v, short: s)
                if let self {
                    Link.sendSyncInput(code: selCode, title: v, short: s, key: Store.selectedKey)
                    self.onChanged()
                }
            }
            shortField.onCommit = { [weak self, weak nameField] v in
                guard let t = nameField?.stringValue else { return }
                Store.setInput(selCode, title: t, short: v)
                if let self {
                    Link.sendSyncInput(code: selCode, title: t, short: v, key: Store.selectedKey)
                    self.onChanged()
                }
            }

            inputCard.addRow(makeSettingRow(title: "选择端口", control: pick))
            inputCard.addRow(makeSettingRow(title: "显示全名", subtitle: "显示在当前输入区域", control: nameField))
            inputCard.addRow(makeSettingRow(title: "按钮短名", subtitle: "建议 5 字以内", control: shortField))
            addFullWidth(stack, inputCard)
        }

        addSectionHeader(stack, "桌面与镜像")
        let mirrorCard = CardView()

        let collapseToggle = ClosureToggle(on: Store.collapseDesktop)
        collapseToggle.onToggle = { [weak self] on in
            Store.collapseDesktop = on
            self?.onChanged()
            self?.updateMirrorUI()
        }
        mirrorCard.addRow(makeSettingRow(
            title: "切走后自动收拢桌面到内建屏",
            subtitle: "切走后临时镜像到内建屏，切回本机时恢复扩展桌面。",
            control: collapseToggle
        ))

        let statusLbl = NSTextField(labelWithString: "")
        statusLbl.font = NSFont.systemFont(ofSize: 12)
        statusLbl.textColor = .secondaryLabelColor
        mirrorStatusLabel = statusLbl

        let actionBtn = NSButton(title: "", target: self, action: #selector(doToggleMirror))
        actionBtn.bezelStyle = .rounded
        actionBtn.controlSize = .small
        mirrorBtn = actionBtn

        let mirrorActionBox = NSStackView(views: [statusLbl, actionBtn])
        mirrorActionBox.orientation = .horizontal
        mirrorActionBox.spacing = 10
        mirrorActionBox.alignment = .centerY
        mirrorCard.addRow(makeSettingRow(title: "当前外接屏状态", control: mirrorActionBox))
        addFullWidth(stack, mirrorCard)
        updateMirrorUI()

        return stack
    }

    // MARK: Tab 2 — 局域网联动

    private func buildLinkTab() -> NSView {
        let stack = makePageStack()

        addSectionHeader(stack, "共享与配对")
        let card = CardView()

        let enableToggle = ClosureToggle(on: Store.linkEnabled)
        enableToggle.onToggle = { [weak self] on in
            self?.abandonPairing()
            Store.linkEnabled = on
            Link.reset()
            self?.onChanged()
            self?.switchTab(1)
        }
        card.addRow(makeSettingRow(
            title: "启用局域网联动",
            subtitle: "在两台电脑上选择同一台共享显示器，打开本页。",
            control: enableToggle
        ))

        var keys = (0..<displayCount()).map { self.displayKey($0) }.filter { !$0.isEmpty }
        let all = keys
        keys = keys.filter { k in all.filter { $0 == k }.count == 1 }
        if !Store.shared.isEmpty && !all.contains(Store.shared) { keys.append(Store.shared) }
        let choices = [""] + keys
        let names = choices.map { key -> String in
            if key.isEmpty { return "不共享" }
            if let i = (0..<displayCount()).first(where: { self.displayKey($0) == key }) {
                return Store.displayName(i) + " · " + key
            }
            return key + "（未连接）"
        }
        let select = ClosurePopUp(items: names, selected: choices.firstIndex(of: Store.shared) ?? 0)
        select.onSelect = { [weak self] i in
            guard choices.indices.contains(i) else { return }
            self?.abandonPairing()
            Store.shared = choices[i]
            Link.reset()
            self?.onChanged()
            self?.switchTab(1)
        }
        card.addRow(makeSettingRow(title: "共享显示器", control: select))
        let stage = pairState
        lastPairState = stage
        linkWasOnline = Link.online
        let pending = stage == MI_COMPARE || stage == MI_WAIT || stage == MI_FINISH
        if pending {
            let words = NSTextField(labelWithString: String(cString:mi_pair_words(pairing)))
            words.font = NSFont.systemFont(ofSize:13,weight:.medium)
            card.addRow(makeSettingRow(title:"核对两端词组",control:words))
            let peer = String(cString:mi_pair_peer(pairing))
            let accept = NSButton(title:stage == MI_COMPARE ? "词组相同，确认配对" : (stage == MI_WAIT ? "等待对方确认" : "正在连接"),
                                  target:self,action:#selector(approvePairing))
            accept.isEnabled = stage == MI_COMPARE
            card.addRow(makeSettingRow(title:peer,control:accept))
            if stage != MI_FINISH {
                card.addRow(makeSettingRow(title:"本次配对",control:NSButton(title:"取消",target:self,action:#selector(cancelPairing))))
            }
        } else if !linkWasOnline {
            let searching = stage == MI_SEARCH || stage == MI_OFFER
            let hint = !canPair ? "请启用联动并选择共享显示器" :
                stage == MI_TIMEOUT ? "已超时，请在两端打开本页" :
                stage == MI_DECLINED ? "对方已取消" :
                stage == MI_DONE ? "已配对，正在连接" :
                searching ? "正在搜索同一块共享屏" : "只需在一台电脑上搜索"
            let button = NSButton(title:searching ? "取消搜索" : "搜索附近电脑",target:self,
                                  action:searching ? #selector(cancelPairing) : #selector(doPair))
            button.isEnabled = canPair && stage != MI_DONE
            card.addRow(makeSettingRow(title:"附近电脑",subtitle:hint,control:button))
        }
        addFullWidth(stack, card)

        addSectionHeader(stack, "连接状态")
        let status = CardView()
        let reset = NSButton(title: "忘记已配对的电脑",target: self,action: #selector(resetCode))
        reset.isEnabled = !pending

        let dot = StatusDotView(color: .systemGray)
        peerDot = dot

        let pLbl = NSTextField(labelWithString: "")
        pLbl.font = NSFont.monospacedSystemFont(ofSize: 12.5, weight: .medium)
        peerLabel = pLbl

        let peerRight = NSStackView(views: [dot, pLbl])
        peerRight.orientation = .horizontal
        peerRight.spacing = 8
        peerRight.alignment = .centerY

        let detail = NSTextField(labelWithString: "")
        detail.font = NSFont.systemFont(ofSize: 11)
        detail.textColor = .secondaryLabelColor
        peerDetailLabel = detail

        status.addRow(makeSettingRow(title: "配对的电脑", subtitleView: detail, control: peerRight))

        let addrLbl = NSTextField(labelWithString: "\(Link.localAddress()):\(Link.port)")
        addrLbl.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        addrLbl.textColor = .secondaryLabelColor
        addrLbl.isSelectable = true
        status.addRow(makeSettingRow(
            title: "本机地址与端口",
            subtitle: "两台电脑需连接同一局域网。",
            control: addrLbl
        ))

        status.addRow(makeSettingRow(title: "解除配对", control: reset))
        addFullWidth(stack, status)
        updatePeerUI()

        return stack
    }

    // MARK: Tab 3 — 通用与诊断

    private func buildGeneralTab() -> NSView {
        let stack = makePageStack()

        addSectionHeader(stack, "应用与更新")
        let genCard = CardView()

        let autoToggle = ClosureToggle(on: Autostart.isEnabled)
        autoToggle.onToggle = { [weak self] on in
            Autostart.set(on)
            self?.onChanged()
        }
        genCard.addRow(makeSettingRow(title: "开机自动启动", control: autoToggle))

        let cfgBtn = NSButton(title: "打开配置目录", target: self, action: #selector(openConfigDir))
        cfgBtn.bezelStyle = .rounded
        cfgBtn.controlSize = .small
        genCard.addRow(makeSettingRow(
            title: "配置文件",
            subtitle: "~/Library/Application Support/MonitorInput",
            control: cfgBtn
        ))

        let updBtn = NSButton(title: "检查更新", target: self, action: #selector(doUpdate))
        updBtn.bezelStyle = .rounded
        updBtn.controlSize = .small
        let aboutBtn = NSButton(title: "关于", target: self, action: #selector(doAbout))
        aboutBtn.bezelStyle = .rounded
        aboutBtn.controlSize = .small
        let verRight = NSStackView(views: [updBtn, aboutBtn])
        verRight.orientation = .horizontal
        verRight.spacing = 8
        genCard.addRow(makeSettingRow(title: "当前版本 v\(Link.version)", control: verRight))

        addFullWidth(stack, genCard)

        // ---- 诊断日志 ----
        addSectionHeader(stack, "诊断与日志")
        let diagCard = CardView()

        let summary = NSTextField(labelWithString: diagSummaryText())
        summary.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
        summary.textColor = .secondaryLabelColor
        verLabel = summary

        let refreshBtn = NSButton(title: "刷新", target: self, action: #selector(doRefreshDiag))
        refreshBtn.bezelStyle = .rounded
        refreshBtn.controlSize = .small
        let openLogBtn = NSButton(title: "打开日志文件", target: self, action: #selector(openLogFile))
        openLogBtn.bezelStyle = .rounded
        openLogBtn.controlSize = .small
        let diagBtns = NSStackView(views: [refreshBtn, openLogBtn])
        diagBtns.orientation = .horizontal
        diagBtns.spacing = 6
        diagCard.addRow(makeSettingRow(title: "状态", subtitleView: summary, control: diagBtns))

        let diag = NSTextView(frame: NSRect(x: 0, y: 0, width: 460, height: 150))
        diag.minSize = NSSize(width: 0, height: 0)
        diag.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude,
                              height: CGFloat.greatestFiniteMagnitude)
        diag.isVerticallyResizable = true
        diag.isHorizontallyResizable = false
        diag.autoresizingMask = [.width]
        diag.textContainer?.containerSize = NSSize(width: 0, height: CGFloat.greatestFiniteMagnitude)
        diag.textContainer?.widthTracksTextView = true
        diag.isEditable = false
        diag.isSelectable = true
        diag.drawsBackground = false
        diag.font = NSFont.monospacedSystemFont(ofSize: 10.5, weight: .regular)
        diag.textColor = .secondaryLabelColor
        diag.string = Log.tail(32)
        diag.textContainerInset = NSSize(width: 8, height: 6)
        diagView = diag

        let diagScroll = NSScrollView()
        diagScroll.hasVerticalScroller = true
        diagScroll.drawsBackground = false
        diagScroll.borderType = .noBorder
        diagScroll.documentView = diag
        diagScroll.translatesAutoresizingMaskIntoConstraints = false
        diagScroll.heightAnchor.constraint(equalToConstant: 150).isActive = true

        let logWrap = NSView()
        logWrap.addSubview(diagScroll)
        NSLayoutConstraint.activate([
            diagScroll.topAnchor.constraint(equalTo: logWrap.topAnchor, constant: 4),
            diagScroll.bottomAnchor.constraint(equalTo: logWrap.bottomAnchor, constant: -4),
            diagScroll.leadingAnchor.constraint(equalTo: logWrap.leadingAnchor, constant: 8),
            diagScroll.trailingAnchor.constraint(equalTo: logWrap.trailingAnchor, constant: -8)
        ])
        diagCard.addRow(logWrap)

        addFullWidth(stack, diagCard)
        return stack
    }

    // MARK: 布局辅助

    private func makePageStack() -> NSStackView {
        let s = NSStackView()
        s.orientation = .vertical
        s.alignment = .leading
        s.spacing = 8
        return s
    }

    private func addSectionHeader(_ stack: NSStackView, _ title: String) {
        let l = NSTextField(labelWithString: title)
        l.font = NSFont.systemFont(ofSize: 13, weight: .semibold)
        l.textColor = .labelColor
        if !stack.arrangedSubviews.isEmpty {
            stack.setCustomSpacing(16, after: stack.arrangedSubviews.last!)
        }
        let wrap = NSView()
        l.translatesAutoresizingMaskIntoConstraints = false
        wrap.addSubview(l)
        NSLayoutConstraint.activate([
            l.topAnchor.constraint(equalTo: wrap.topAnchor),
            l.bottomAnchor.constraint(equalTo: wrap.bottomAnchor),
            l.leadingAnchor.constraint(equalTo: wrap.leadingAnchor, constant: 4),
            l.trailingAnchor.constraint(equalTo: wrap.trailingAnchor)
        ])
        addFullWidth(stack, wrap)
    }

    private func addFullWidth(_ stack: NSStackView, _ v: NSView) {
        v.translatesAutoresizingMaskIntoConstraints = false
        stack.addArrangedSubview(v)
        v.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
    }

    private func makeInfoRow(_ text: String) -> NSView {
        let l = NSTextField(wrappingLabelWithString: text)
        l.font = NSFont.systemFont(ofSize: 12)
        l.textColor = .secondaryLabelColor
        l.translatesAutoresizingMaskIntoConstraints = false
        let wrap = NSView()
        wrap.addSubview(l)
        NSLayoutConstraint.activate([
            l.topAnchor.constraint(equalTo: wrap.topAnchor, constant: 12),
            l.bottomAnchor.constraint(equalTo: wrap.bottomAnchor, constant: -12),
            l.leadingAnchor.constraint(equalTo: wrap.leadingAnchor, constant: 14),
            l.trailingAnchor.constraint(equalTo: wrap.trailingAnchor, constant: -14)
        ])
        return wrap
    }

    private func makeSettingRow(title: String, subtitle: String? = nil,
                                subtitleView: NSView? = nil, control: NSView) -> NSView {
        let titleLbl = NSTextField(labelWithString: title)
        titleLbl.font = NSFont.systemFont(ofSize: 13, weight: .regular)
        titleLbl.textColor = .labelColor

        let leftStack = NSStackView()
        leftStack.orientation = .vertical
        leftStack.alignment = .leading
        leftStack.spacing = 2
        leftStack.translatesAutoresizingMaskIntoConstraints = false
        leftStack.addArrangedSubview(titleLbl)

        if let sub = subtitle, !sub.isEmpty {
            let subLbl = NSTextField(wrappingLabelWithString: sub)
            subLbl.font = NSFont.systemFont(ofSize: 11)
            subLbl.textColor = .secondaryLabelColor
            subLbl.preferredMaxLayoutWidth = 280
            leftStack.addArrangedSubview(subLbl)
        } else if let sv = subtitleView {
            leftStack.addArrangedSubview(sv)
        }

        control.translatesAutoresizingMaskIntoConstraints = false
        control.setContentHuggingPriority(.required, for: .horizontal)
        control.setContentCompressionResistancePriority(.required, for: .horizontal)

        let row = NSView()
        row.addSubview(leftStack)
        row.addSubview(control)

        NSLayoutConstraint.activate([
            leftStack.topAnchor.constraint(equalTo: row.topAnchor, constant: 10),
            leftStack.bottomAnchor.constraint(equalTo: row.bottomAnchor, constant: -10),
            leftStack.leadingAnchor.constraint(equalTo: row.leadingAnchor, constant: 14),
            leftStack.trailingAnchor.constraint(lessThanOrEqualTo: control.leadingAnchor, constant: -14),

            control.trailingAnchor.constraint(equalTo: row.trailingAnchor, constant: -14),
            control.centerYAnchor.constraint(equalTo: row.centerYAnchor),
            control.topAnchor.constraint(greaterThanOrEqualTo: row.topAnchor, constant: 8),
            control.bottomAnchor.constraint(lessThanOrEqualTo: row.bottomAnchor, constant: -8)
        ])
        return row
    }

    // MARK: 动态状态更新

    private func updateMirrorUI() {
        let hasPair = (DisplayMirror.external != nil && DisplayMirror.builtin != nil)
        let mirrored = DisplayMirror.isMirrored
        if !hasPair {
            mirrorStatusLabel?.stringValue = "未检测到外接屏"
            mirrorBtn?.title = "收拢外接屏"
            mirrorBtn?.isEnabled = false
        } else if mirrored {
            mirrorStatusLabel?.stringValue = "已镜像到内建屏"
            mirrorBtn?.title = "恢复扩展桌面"
            mirrorBtn?.isEnabled = true
        } else {
            mirrorStatusLabel?.stringValue = "扩展桌面"
            mirrorBtn?.title = "立即收拢"
            mirrorBtn?.isEnabled = true
        }
    }

    private func updatePeerUI() {
        if !Store.linkEnabled {
            peerDot?.color = .systemGray
            peerLabel?.stringValue = "已关闭"
            peerLabel?.textColor = .secondaryLabelColor
            peerDetailLabel?.stringValue = "开启后可与对端互切"
            return
        }
        if !Link.online {
            peerDot?.color = .systemGray
            peerLabel?.stringValue = "离线"
            peerLabel?.textColor = .secondaryLabelColor
            peerDetailLabel?.stringValue = "连接后可直接切换，共享屏以外的显示器不受影响。"
        } else {
            peerDot?.color = .systemGreen
            peerLabel?.stringValue = Link.peerIp
            peerLabel?.textColor = .labelColor
            var parts: [String] = []
            if Link.peerPort != 0 {
                let name = Config.inputs.first { $0.code == Link.peerPort }?.short
                    ?? String(format: "0x%02X", Int(Link.peerPort))
                parts.append("对端端口 \(name)")
            }
            if !Link.lastPeerVersion.isEmpty {
                parts.append("v\(Link.lastPeerVersion)")
            }
            peerDetailLabel?.stringValue = parts.isEmpty ? "已配对" : parts.joined(separator: " · ")
        }
    }

    private func diagSummaryText() -> String {
        "本机 v\(Link.version)（\(selfPortText())）· 对端 "
            + (Link.lastPeerVersion.isEmpty ? "未报版本" : "v" + Link.lastPeerVersion)
    }

    private func selfPortText() -> String {
        let p = Link.selfPort
        guard p != 0 else { return "未识别" }
        if let name = Config.inputs.first(where: { $0.code == p })?.title {
            return "\(name) (\(String(format: "0x%02X", Int(p))))"
        }
        return String(format: "0x%02X", Int(p))
    }

    // MARK: 动作

    @objc private func doToggleMirror() {
        onToggleMirrorNow?()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) { [weak self] in
            self?.updateMirrorUI()
        }
    }

    @objc private func approvePairing() {
        guard canPair && pairState == MI_COMPARE else { return }
        sendPair(mi_pair_accept(pairing,now))
        switchTab(1)
    }
    @objc private func cancelPairing() {
        abandonPairing()
        switchTab(1)
    }
    @objc private func doPair() {
        guard canPair else { return }
        sendPair(mi_pair_start(pairing,Store.shared,now))
        switchTab(1)
    }
    @objc private func resetCode() {
        let a = NSAlert()
        a.messageText = "忘记已配对的电脑？"
        a.informativeText = "再次连接时需要在两端确认。"
        a.addButton(withTitle: "取消")
        a.addButton(withTitle: "忘记")
        if a.runModal() == .alertSecondButtonReturn {
            abandonPairing()
            Store.renewCode()
            Link.reset()
            switchTab(1)
        }
    }

    @objc private func doAbout() {
        onAbout()
    }

    @objc private func doUpdate() {
        NSApp.activate(ignoringOtherApps: true)
        Update.check { [weak self] info in
            DispatchQueue.main.async {
                guard self != nil else { return }
                guard let info else {
                    let a = NSAlert()
                    a.messageText = "已是最新版本"
                    a.informativeText = "当前 \(Update.currentVersion)"
                    a.addButton(withTitle: "好")
                    a.runModal()
                    return
                }

                let a = NSAlert()
                a.messageText = "发现新版本 \(info.version)"
                a.informativeText = "当前 \(Update.currentVersion)。\n\n"
                    + "下载完会自动替换并重启，不用再去隐私设置里授权。"
                a.addButton(withTitle: "下载并安装")
                a.addButton(withTitle: "以后再说")
                guard a.runModal() == .alertFirstButtonReturn else { return }

                Update.install(info) { result in
                    DispatchQueue.main.async {
                        switch result {
                        case .success:
                            NSApp.terminate(nil)
                        case .failure(let err):
                            let e = NSAlert()
                            e.messageText = "更新失败"
                            e.informativeText = err.message
                            e.addButton(withTitle: "好")
                            e.runModal()
                        }
                    }
                }
            }
        }
    }

    @objc private func doRefreshDiag() {
        refreshDynamicLabels()
    }

    @objc private func openLogFile() {
        NSWorkspace.shared.open(URL(fileURLWithPath: Log.path))
    }

    @objc private func openConfigDir() {
        let dir = ("~/Library/Application Support/MonitorInput" as NSString).expandingTildeInPath
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        NSWorkspace.shared.open(URL(fileURLWithPath: dir))
    }
}
