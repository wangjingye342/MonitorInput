// Settings.swift — 设置窗口
//
// 结构、分区、文案都要和 Windows 版逐条对齐：两端打开设置看到的是同一套东西，
// 顺序也一样。改一边就得改另一边，别让它俩长歪。
//
// 分区：
//   显示器与输入源   显示器改名 / 本机端口 / 输入源改名 / 圆点说明
//   局域网联动       启用联动 / 配对的电脑 / 本机地址
//   其它             开机自启 / 编辑配置文件 / 检查更新 / 关于
//   诊断             本机与对端版本 / 最近日志 / 打开日志
//
// 用系统控件而不是自绘：设置页里全是输入框和下拉，自绘等于重新实现一遍
// 文本编辑、焦点、输入法、无障碍，收益为零。

import Cocoa

// MARK: - 翻过来的容器
//
// NSView 默认 isFlipped = false，坐标原点在左下角。把 NSStackView 直接当
// documentView 时，内容不足一屏就会被摆到底部，上面空一大块、下面挤出去。
// 包一层 flipped 的容器，原点回到左上角，跟网页里的文档流一个感觉。

final class FlippedView: NSView {
    override var isFlipped: Bool { true }
}

// MARK: - 带闭包回调的控件

final class ClosureField: NSTextField, NSTextFieldDelegate {
    var onCommit: ((String) -> Void)?

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        delegate = self
        isBezeled = true
        bezelStyle = .roundedBezel
        font = NSFont.systemFont(ofSize: 12)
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

final class ClosureSwitch: NSButton {
    var onToggle: ((Bool) -> Void)?

    init(title: String, on: Bool) {
        super.init(frame: .zero)
        setButtonType(.switch)
        self.title = title
        font = NSFont.systemFont(ofSize: 12)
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
        font = NSFont.systemFont(ofSize: 12)
        addItems(withTitles: items)
        if selected >= 0 && selected < numberOfItems { selectItem(at: selected) }
        target = self
        action = #selector(fired)
    }

    required init?(coder: NSCoder) { super.init(coder: coder) }

    @objc private func fired() { onSelect?(indexOfSelectedItem) }
}

// MARK: - 设置窗口

final class SettingsWindowController: NSObject, NSWindowDelegate {

    /// 现在扫到几块屏
    var displayCount: () -> Int = { 0 }
    /// 当前的输入源表（已合并过改名）
    var inputList: () -> [InputSource] = { [] }
    /// 改完通知外面刷面板
    var onChanged: () -> Void = {}
    /// 关于交给 AppDelegate 做
    var onAbout: () -> Void = {}

    private var window: NSWindow?
    private var peerLabel: NSTextField?
    private var pairTimer: Timer?
    private var diagView: NSTextView?
    private var verLabel: NSTextField?
    private var selfPortLabel: NSTextField?

    private let padX: CGFloat = 22
    private let padY: CGFloat = 20

    func show() {
        if let w = window {
            NSApp.activate(ignoringOtherApps: true)
            w.makeKeyAndOrderFront(nil)
            return
        }

        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 580, height: 680),
                         styleMask: [.titled, .closable, .resizable],
                         backing: .buffered,
                         defer: false)
        w.title = "MonitorInput 设置"
        w.isReleasedWhenClosed = false
        w.delegate = self
        w.contentView = buildContent()
        w.center()
        w.minSize = NSSize(width: 500, height: 420)
        window = w

        NSApp.activate(ignoringOtherApps: true)
        w.makeKeyAndOrderFront(nil)
    }

    func windowWillClose(_ notification: Notification) {
        pairTimer?.invalidate()
        pairTimer = nil
        window = nil
    }

    // MARK: 组装

    private func buildContent() -> NSView {
        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 9
        stack.translatesAutoresizingMaskIntoConstraints = false

        let n = displayCount()
        let inputs = inputList()

        // ================= 显示器与输入源 =================
        addSection(stack, "显示器与输入源")

        if n == 0 {
            addNote(stack, "没有检测到外接显示器。")
        } else {
            for i in 0..<n {
                let f = ClosureField(frame: .zero)
                f.stringValue = Store.displayName(i)
                f.placeholderString = "显示器 \(i + 1)"
                f.onCommit = { v in
                    Store.setDisplayName(v, i)
                    self.onChanged()
                }
                addRow(stack, "显示器 \(i + 1)", f)
            }
        }

        for i in 0..<n {
            var titles = ["自动识别"]
            for s in inputs { titles.append("\(s.title)（\(String(format: "0x%02X", Int(s.code)))）") }
            let cur = Store.selfPort(i)
            var sel = 0
            if cur != 0, let idx = inputs.firstIndex(where: { $0.code == cur }) { sel = idx + 1 }
            let p = ClosurePopUp(items: titles, selected: sel)
            p.translatesAutoresizingMaskIntoConstraints = false
            p.widthAnchor.constraint(equalToConstant: 240).isActive = true
            p.onSelect = { idx in
                Store.setSelfPort(idx == 0 ? 0 : inputs[idx - 1].code, i)
                Link.selfPort = Store.effectiveSelfPort(i)
                self.selfPortLabel?.stringValue = self.selfPortText()
                self.onChanged()
            }
            addRow(stack, "显示器 \(i + 1) 本机端口", p)
        }

        // 重命名输入源：先选哪一路，再改名字（和 Windows 的流程一致）
        if !inputs.isEmpty {
            let pick = ClosurePopUp(items: inputs.map {
                "\($0.title)（\(String(format: "0x%02X", Int($0.code)))）"
            }, selected: 0)
            pick.translatesAutoresizingMaskIntoConstraints = false
            pick.widthAnchor.constraint(equalToConstant: 170).isActive = true

            let nameField = ClosureField(frame: .zero)
            nameField.placeholderString = "全名"
            nameField.stringValue = inputs[0].title
            nameField.translatesAutoresizingMaskIntoConstraints = false

            let shortField = ClosureField(frame: .zero)
            shortField.placeholderString = "短名"
            shortField.stringValue = inputs[0].short
            shortField.translatesAutoresizingMaskIntoConstraints = false
            shortField.widthAnchor.constraint(equalToConstant: 72).isActive = true

            var selCode = inputs[0].code

            pick.onSelect = { idx in
                guard idx >= 0, idx < inputs.count else { return }
                selCode = inputs[idx].code
                let src = Config.inputs.first { $0.code == selCode }
                nameField.stringValue = src?.title ?? ""
                shortField.stringValue = src?.short ?? ""
            }
            nameField.onCommit = { v in
                Store.setInput(selCode, title: v, short: shortField.stringValue)
                self.onChanged()
            }
            shortField.onCommit = { v in
                Store.setInput(selCode, title: nameField.stringValue, short: v)
                self.onChanged()
            }

            let r = NSStackView(views: [pick, nameField, shortField])
            r.orientation = .horizontal
            r.spacing = 8
            r.alignment = .centerY
            r.distribution = .fill
            addRow(stack, "重命名输入源", r)
        }

        let legend = NSTextField(labelWithString: "实心 = 本机　空心 = 另一台")
        legend.font = NSFont.systemFont(ofSize: 12)
        legend.textColor = .secondaryLabelColor
        addRow(stack, "滑块上的圆点", legend)

        // 和 Windows 那行「本机端口」对齐：一眼看出这台机器现在站在哪个输入口上
        let selfLabel = NSTextField(labelWithString: selfPortText())
        selfLabel.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        selfLabel.textColor = .secondaryLabelColor
        selfPortLabel = selfLabel
        addRow(stack, "本机端口", selfLabel)

        // 默认关：这个动作会改用户的显示器布局，必须用户自己点开
        let collapse = ClosureSwitch(title: "切走后把桌面收拢到内建屏", on: Store.collapseDesktop)
        collapse.onToggle = { on in
            Store.collapseDesktop = on
            self.onChanged()
        }
        addArranged(stack, collapse)

        addNote(stack, "打开后，切到别的设备时会把外接屏镜像到内建屏，窗口不会跑到"
                     + "看不见的地方。默认关闭 —— 它只应该在点了切换之后发生一次，"
                     + "不应该因为读不到显示器就反复动你的布局。")

        // ================= 局域网联动 =================
        addSection(stack, "局域网联动")

        let enable = ClosureSwitch(title: "启用联动", on: Store.linkEnabled)
        enable.onToggle = { on in
            Store.linkEnabled = on
        }
        addArranged(stack, enable)

        let peer = NSTextField(labelWithString: Link.peerIp.isEmpty ? "还没有配对" : Link.peerIp)
        peer.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        peer.textColor = Link.peerIp.isEmpty ? .secondaryLabelColor : .labelColor
        peerLabel = peer

        let pairBtn = NSButton(title: "搜索另一台电脑", target: self, action: #selector(doPair))
        pairBtn.bezelStyle = .rounded
        pairBtn.controlSize = .small

        let peerRow = NSStackView(views: [peer, pairBtn])
        peerRow.orientation = .horizontal
        peerRow.spacing = 10
        peerRow.alignment = .centerY
        addRow(stack, "配对的电脑", peerRow)

        let addr = NSTextField(labelWithString: "\(Link.localAddress()):\(Store.linkPort)")
        addr.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        addr.textColor = .secondaryLabelColor
        addRow(stack, "本机地址", addr)

        addNote(stack, "两台电脑都开着 MonitorInput，点「搜索另一台电脑」，对面会自动应答，"
                     + "哪边点都行。「本机地址」应该和对面的地址在同一网段（前三段一样）。")

        // ================= 其它 =================
        addSection(stack, "其它")

        let auto = ClosureSwitch(title: "开机自动启动", on: Autostart.isEnabled)
        auto.onToggle = { on in
            Autostart.set(on)
            self.onChanged()
        }
        addArranged(stack, auto)

        let cfg = NSButton(title: "打开配置目录", target: self, action: #selector(openConfigDir))
        cfg.bezelStyle = .rounded
        cfg.controlSize = .small
        addRow(stack, "编辑配置文件", cfg)

        let upd = NSButton(title: "检查更新", target: self, action: #selector(doUpdate))
        upd.bezelStyle = .rounded
        upd.controlSize = .small
        addRow(stack, "检查更新", upd)

        let about = NSButton(title: "关于", target: self, action: #selector(doAbout))
        about.bezelStyle = .rounded
        about.controlSize = .small
        addRow(stack, "关于", about)

        // ================= 诊断 =================
        addSection(stack, "诊断")

        let verRow = NSTextField(labelWithString: versionText())
        verRow.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
        verRow.textColor = .secondaryLabelColor
        addArranged(stack, verRow)
        verLabel = verRow

        // 必须给个初始 frame 并打开纵向自适应，否则 documentView 是零尺寸、文字不显示
        let diag = NSTextView(frame: NSRect(x: 0, y: 0, width: 500, height: 132))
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
        diag.font = NSFont.monospacedSystemFont(ofSize: 10, weight: .regular)
        diag.textColor = .secondaryLabelColor
        diag.string = Log.tail(24)
        diag.textContainerInset = NSSize(width: 4, height: 4)
        diagView = diag

        let diagScroll = NSScrollView()
        diagScroll.hasVerticalScroller = true
        diagScroll.drawsBackground = false
        diagScroll.borderType = .bezelBorder
        diagScroll.documentView = diag
        diagScroll.translatesAutoresizingMaskIntoConstraints = false
        diagScroll.heightAnchor.constraint(equalToConstant: 132).isActive = true
        addArranged(stack, diagScroll)

        let refresh = NSButton(title: "刷新", target: self, action: #selector(doRefreshDiag))
        refresh.bezelStyle = .rounded
        refresh.controlSize = .small
        let openLog = NSButton(title: "打开日志文件", target: self, action: #selector(openLogFile))
        openLog.bezelStyle = .rounded
        openLog.controlSize = .small

        let diagBar = NSStackView(views: [refresh, openLog])
        diagBar.orientation = .horizontal
        diagBar.spacing = 8
        diagBar.alignment = .centerY
        addArranged(stack, diagBar)

        // 底部：完成
        let done = NSButton(title: "完成", target: self, action: #selector(doClose))
        done.bezelStyle = .rounded
        done.keyEquivalent = "\r"
        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let bottom = NSStackView(views: [spacer, done])
        bottom.orientation = .horizontal
        bottom.spacing = 8
        bottom.alignment = .centerY
        addArranged(stack, bottom)

        // 外面再包一层 flipped 的容器当 documentView，否则内容会被摆到底部
        let doc = FlippedView()
        doc.translatesAutoresizingMaskIntoConstraints = false
        doc.addSubview(stack)

        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.drawsBackground = false
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.documentView = doc

        let root = NSView()
        root.addSubview(scroll)

        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: root.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: root.bottomAnchor),

            // 文档宽度跟可视区一致（不需要横向滚动），高度由内容撑开
            doc.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor),
            doc.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor),
            doc.topAnchor.constraint(equalTo: scroll.contentView.topAnchor),

            stack.topAnchor.constraint(equalTo: doc.topAnchor, constant: padY),
            stack.leadingAnchor.constraint(equalTo: doc.leadingAnchor, constant: padX),
            stack.trailingAnchor.constraint(equalTo: doc.trailingAnchor, constant: -padX),
            doc.bottomAnchor.constraint(equalTo: stack.bottomAnchor, constant: padY)
        ])
        return root
    }

    private func versionText() -> String {
        "本机 v\(Link.version)　对端 "
            + (Link.lastPeerVersion.isEmpty ? "未报版本" : "v" + Link.lastPeerVersion)
    }

    private func addSection(_ stack: NSStackView, _ title: String) {
        let l = NSTextField(labelWithString: title)
        l.font = NSFont.systemFont(ofSize: 11, weight: .semibold)
        l.textColor = .secondaryLabelColor
        if !stack.arrangedSubviews.isEmpty {
            stack.setCustomSpacing(18, after: stack.arrangedSubviews.last!)
        }
        addArranged(stack, l)
    }

    private func addNote(_ stack: NSStackView, _ text: String) {
        let l = NSTextField(wrappingLabelWithString: text)
        l.font = NSFont.systemFont(ofSize: 11)
        l.textColor = .tertiaryLabelColor
        l.isSelectable = false
        l.translatesAutoresizingMaskIntoConstraints = false
        stack.addArrangedSubview(l)
        l.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
        l.preferredMaxLayoutWidth = 520
    }

    private func addRow(_ stack: NSStackView, _ title: String, _ control: NSView) {
        let t = NSTextField(labelWithString: title)
        t.font = NSFont.systemFont(ofSize: 12)
        t.setContentHuggingPriority(.defaultHigh, for: .horizontal)
        t.translatesAutoresizingMaskIntoConstraints = false
        t.widthAnchor.constraint(equalToConstant: 132).isActive = true

        let r = NSStackView(views: [t, control])
        r.orientation = .horizontal
        r.spacing = 10
        r.alignment = .centerY
        r.distribution = .fill
        addArranged(stack, r)
    }

    /// 加进来并钉成和 stack 同宽（竖向 stack 用 .leading 对齐时子视图不会自动撑满）
    private func addArranged(_ stack: NSStackView, _ v: NSView) {
        v.translatesAutoresizingMaskIntoConstraints = false
        stack.addArrangedSubview(v)
        v.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
    }

    // MARK: 动作

    @objc private func doPair() {
        guard Store.linkEnabled else {
            peerLabel?.stringValue = "联动已关闭"
            return
        }
        Link.pair()
        peerLabel?.textColor = .secondaryLabelColor
        peerLabel?.stringValue = "正在搜索…"

        pairTimer?.invalidate()
        var ticks = 0
        pairTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] t in
            guard let self else { t.invalidate(); return }
            ticks += 1
            if !Link.peerIp.isEmpty {
                self.peerLabel?.stringValue = Link.peerIp
                self.peerLabel?.textColor = .labelColor
                t.invalidate()
                return
            }
            if ticks >= 14 {
                self.peerLabel?.stringValue = "没找到，检查对面是否也开着"
                t.invalidate()
            }
        }
    }

    @objc private func doAbout() {
        onAbout()
    }

    /// 在应用内下载并替换自己。走这条路装出来的新版本不带 quarantine 标记，
    /// 不会再被 Gatekeeper 拦一次。
    @objc private func doUpdate() {
        NSApp.activate(ignoringOtherApps: true)
        Update.check { [weak self] info in
            DispatchQueue.main.async {
                guard let self else { return }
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
        diagView?.string = Log.tail(24)
        verLabel?.stringValue = versionText()
        selfPortLabel?.stringValue = selfPortText()
    }

    /// 本机端口：和 Windows 设置里那行同名同义
    private func selfPortText() -> String {
        let p = Link.selfPort
        guard p != 0 else { return "未识别" }
        if let name = Config.inputs.first(where: { $0.code == p })?.title {
            return String(format: "0x%02X  ", Int(p)) + name
        }
        return String(format: "0x%02X", Int(p))
    }

    @objc private func openLogFile() {
        NSWorkspace.shared.open(URL(fileURLWithPath: Log.path))
    }

    @objc private func openConfigDir() {
        let dir = ("~/Library/Application Support/MonitorInput" as NSString).expandingTildeInPath
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        NSWorkspace.shared.open(URL(fileURLWithPath: dir))
    }

    @objc private func doClose() {
        window?.close()
    }
}
