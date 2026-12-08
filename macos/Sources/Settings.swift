// Settings.swift — 设置窗口
//
// Windows 版把重命名显示器/输入源、本机端口、联动配对、开机自启、关于
// 全塞进了一个独立窗口，主面板只留「切哪一路」。Mac 这边对齐同样的分工。
//
// 用系统控件而不是自绘：设置页里全是输入框和下拉，自绘等于重新实现一遍
// 文本编辑、焦点、输入法、无障碍，收益为零。

import Cocoa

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
    /// 关于 / 编辑配置交给 AppDelegate 做
    var onAbout: () -> Void = {}

    private var window: NSWindow?

    func show() {
        if let w = window {
            NSApp.activate(ignoringOtherApps: true)
            w.makeKeyAndOrderFront(nil)
            return
        }

        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 560, height: 620),
                         styleMask: [.titled, .closable, .resizable],
                         backing: .buffered,
                         defer: false)
        w.title = "MonitorInput 设置"
        w.isReleasedWhenClosed = false
        w.delegate = self
        w.contentView = buildContent()
        w.center()
        w.minSize = NSSize(width: 480, height: 380)
        window = w

        NSApp.activate(ignoringOtherApps: true)
        w.makeKeyAndOrderFront(nil)
    }

    func windowWillClose(_ notification: Notification) {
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

        // ---- 显示器名称 ----
        addSection(stack, "显示器")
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

        // ---- 输入源名称 ----
        addSection(stack, "输入源名称")
        addNote(stack, "短名显示在滑块上，建议不超过 5 个字符。")
        for src in inputs {
            let title = ClosureField(frame: .zero)
            title.stringValue = src.title
            title.onCommit = { v in
                let cur = Config.inputs.first { $0.code == src.code }
                Store.setInput(src.code, title: v, short: cur?.short ?? "")
                self.onChanged()
            }

            let short = ClosureField(frame: .zero)
            short.stringValue = src.short
            short.placeholderString = "短名"
            short.onCommit = { v in
                let cur = Config.inputs.first { $0.code == src.code }
                Store.setInput(src.code, title: cur?.title ?? "", short: v)
                self.onChanged()
            }

            let code = NSTextField(labelWithString: String(format: "0x%02X", Int(src.code)))
            code.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
            code.textColor = .tertiaryLabelColor
            code.translatesAutoresizingMaskIntoConstraints = false
            code.widthAnchor.constraint(equalToConstant: 42).isActive = true

            let r = NSStackView(views: [code, title, short])
            r.orientation = .horizontal
            r.spacing = 8
            r.alignment = .centerY
            r.distribution = .fill
            title.translatesAutoresizingMaskIntoConstraints = false
            short.translatesAutoresizingMaskIntoConstraints = false
            title.widthAnchor.constraint(equalTo: r.widthAnchor, multiplier: 0.55).isActive = true
            addArranged(stack, r)
        }

        // ---- 本机端口 ----
        addSection(stack, "本机接在哪一路")
        addNote(stack, "切到别的输入后，这块屏会从桌面摘掉，避免窗口跑到看不见的地方。")
        for i in 0..<n {
            var titles = ["自动识别"]
            for s in inputs { titles.append("\(s.title)（\(String(format: "0x%02X", Int(s.code)))）") }
            let cur = Store.selfPort(i)
            var sel = 0
            if cur != 0, let idx = inputs.firstIndex(where: { $0.code == cur }) { sel = idx + 1 }
            let p = ClosurePopUp(items: titles, selected: sel)
            p.onSelect = { idx in
                Store.setSelfPort(idx == 0 ? 0 : inputs[idx - 1].code, i)
                self.onChanged()
            }
            addRow(stack, "显示器 \(i + 1)", p)
        }

        // ---- 局域网联动 ----
        addSection(stack, "局域网联动")
        let portField = ClosureField(frame: .zero)
        portField.stringValue = String(Store.linkPort)
        portField.placeholderString = "47823"
        portField.onCommit = { v in
            if let p = UInt16(v.trimmingCharacters(in: .whitespaces)), p > 0 { Store.linkPort = p }
        }
        addRow(stack, "UDP 端口", portField)

        let peer = NSTextField(labelWithString: Link.peerIp.isEmpty ? "尚未配对" : Link.peerIp)
        peer.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        peer.textColor = Link.peerIp.isEmpty ? .secondaryLabelColor : .labelColor

        let pairBtn = NSButton(title: "查找对端", target: self, action: #selector(doPair))
        pairBtn.bezelStyle = .rounded
        pairBtn.controlSize = .small

        let peerRow = NSStackView(views: [peer, pairBtn])
        peerRow.orientation = .horizontal
        peerRow.spacing = 8
        peerRow.alignment = .centerY
        addRow(stack, "已配对", peerRow)

        addNote(stack, "Windows 端切走时会把屏摘掉。这里切回 DP 之前会先广播一条通知，"
                     + "Windows 收到就把屏恢复成原来的排布。两端端口必须一致。")

        // ---- 常规 ----
        addSection(stack, "常规")
        let auto = ClosureSwitch(title: "开机自动启动", on: Autostart.isEnabled)
        auto.onToggle = { on in
            Autostart.set(on)
            self.onChanged()
        }
        addArranged(stack, auto)

        let mirror = ClosureSwitch(title: "镜像到内建屏幕", on: DisplayMirror.isMirrored)
        mirror.onToggle = { on in
            _ = DisplayMirror.set(on)
            self.onChanged()
        }
        addArranged(stack, mirror)

        // ---- 底部按钮 ----
        let about = NSButton(title: "关于", target: self, action: #selector(doAbout))
        about.bezelStyle = .rounded
        let cfg = NSButton(title: "打开配置目录", target: self, action: #selector(openConfigDir))
        cfg.bezelStyle = .rounded
        let done = NSButton(title: "完成", target: self, action: #selector(doClose))
        done.bezelStyle = .rounded
        done.keyEquivalent = "\r"

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let buttons = NSStackView(views: [about, cfg, spacer, done])
        buttons.orientation = .horizontal
        buttons.spacing = 8
        buttons.alignment = .centerY
        addArranged(stack, buttons)

        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.documentView = stack

        let root = NSView()
        root.addSubview(scroll)
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: root.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: root.bottomAnchor),
            stack.topAnchor.constraint(equalTo: scroll.contentView.topAnchor, constant: 18),
            stack.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor, constant: 20),
            stack.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor, constant: -20)
        ])
        return root
    }

    private func addSection(_ stack: NSStackView, _ title: String) {
        let l = NSTextField(labelWithString: title)
        l.font = NSFont.systemFont(ofSize: 11, weight: .semibold)
        l.textColor = .secondaryLabelColor
        if !stack.arrangedSubviews.isEmpty {
            stack.setCustomSpacing(16, after: stack.arrangedSubviews.last!)
        }
        addArranged(stack, l)
    }

    private func addNote(_ stack: NSStackView, _ text: String) {
        let l = NSTextField(wrappingLabelWithString: text)
        l.font = NSFont.systemFont(ofSize: 11)
        l.textColor = .tertiaryLabelColor
        l.preferredMaxLayoutWidth = 480
        addArranged(stack, l)
    }

    private func addRow(_ stack: NSStackView, _ title: String, _ control: NSView) {
        let t = NSTextField(labelWithString: title)
        t.font = NSFont.systemFont(ofSize: 12)
        t.setContentHuggingPriority(.defaultHigh, for: .horizontal)
        t.translatesAutoresizingMaskIntoConstraints = false
        t.widthAnchor.constraint(equalToConstant: 92).isActive = true

        let r = NSStackView(views: [t, control])
        r.orientation = .horizontal
        r.spacing = 8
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
        Link.pair()
    }

    @objc private func doAbout() {
        onAbout()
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
