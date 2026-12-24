import Cocoa

// The guide records what it has explained, never a presumed macOS grant.
// All entries run on the main queue. Opening a guide never pauses the link.
enum Permissions {
    enum Pane: String, CaseIterable {
        case network = "Privacy_LocalNetwork"
        case clipboard = "Privacy_Pasteboard"
        case files = "Privacy_FilesAndFolders"
        case disk = "Privacy_AllFiles"

        var title: String {
            switch self {
            case .network: return "本地网络"
            case .clipboard: return "从其他 App 粘贴"
            case .files: return "文件与文件夹"
            case .disk: return "完全磁盘访问权限（可选）"
            }
        }

        var detail: String {
            switch self {
            case .network: return "允许 MonitorInput 发现并连接同一局域网的电脑，才能远程切换输入源或同步剪贴板。"
            case .clipboard: return "同步时需要读取新复制的内容。若系统询问，请选「允许」。只会发送你已开启的类型。"
            case .files: return "发送文件时，请允许读取文件所在的文件夹。只需开启用到的目录，授权后重新拷贝文件。"
            case .disk: return "若微信等应用的受保护文件仍无法读取，建议先另存到可访问的文件夹。只有确需直接读取时才考虑此权限，它允许访问其他应用的私密数据。"
            }
        }

        func open(using launch: (URL) -> Bool) -> Bool {
            // Some system versions only support the parent privacy pane.
            let privacy = "x-apple.systempreferences:com.apple.preference.security"
            for address in [privacy + "?" + rawValue, privacy, "x-apple.systempreferences:"] {
                if let url = URL(string: address), launch(url) { return true }
            }
            return false
        }

        var hasSettings: Bool {
            switch self {
            case .network:
                if #available(macOS 15, *) { return true }
            case .clipboard:
                if #available(macOS 15.4, *) { return true }
            case .files, .disk: return true
            }
            return false
        }
    }

    struct History {
        let defaults: UserDefaults

        func take(_ pane: Pane, denied: Bool = false) -> Set<Pane> {
            let key = "PermissionGuide." + pane.rawValue
            if denied {
                guard !defaults.bool(forKey: key + ".denied") else { return [] }
                defaults.set(true, forKey: key + ".denied")
            } else if defaults.bool(forKey: key) {
                return []
            }
            defaults.set(true, forKey: key)
            if pane == .files {
                if denied { return [.files, .disk] }
                return take(.clipboard).union([.files])
            }
            return [pane]
        }

        var manual: Set<Pane> {
            var panes: Set<Pane> = [.network, .clipboard, .files]
            if defaults.bool(forKey: "PermissionGuide." + Pane.files.rawValue + ".denied") {
                panes.insert(.disk)
            }
            return panes
        }
    }

    private static let history = History(defaults: .standard)
    private static let panel = GuidePanel(contentRect: .zero, styleMask: [.titled, .closable],
                                          backing: .buffered, defer: false)

    static func introduceNetwork() { present(history.take(.network)) }
    static func introduceClipboard(files: Bool) { present(history.take(files ? .files : .clipboard)) }
    static func networkAccessDenied() { present(history.take(.network, denied: true), denied: true) }
    static func clipboardAccessDenied() { present(history.take(.clipboard, denied: true), denied: true) }
    static func fileAccessDenied() { present(history.take(.files, denied: true), denied: true) }
    static func showGuide() { present(history.manual, manual: true) }

    private static func present(_ panes: Set<Pane>, denied: Bool = false, manual: Bool = false) {
        guard !panes.isEmpty else { return }
        panel.show(panes, denied: denied, manual: manual)
    }

    private final class GuidePanel: NSPanel {
        private var visiblePanes = Set<Pane>()
        private var blocked = false

        func show(_ panes: Set<Pane>, denied: Bool, manual: Bool) {
            // An upgraded installation can start several services at once.
            // Merge their first-use hints instead of stacking windows.
            let merge = isVisible && !manual
            visiblePanes = merge ? visiblePanes.union(panes) : panes
            blocked = denied || (merge && blocked)
            isReleasedWhenClosed = false
            hidesOnDeactivate = false
            title = blocked ? "MonitorInput · 请检查访问权限" : "MonitorInput · 权限说明"

            let width: CGFloat = 398
            let stack = NSStackView()
            stack.orientation = .vertical
            stack.alignment = .leading
            stack.edgeInsets = NSEdgeInsets(top: 16, left: 20, bottom: 16, right: 20)
            stack.spacing = 6
            func row(_ view: NSView) {
                view.translatesAutoresizingMaskIntoConstraints = false
                stack.addArrangedSubview(view)
                view.widthAnchor.constraint(equalToConstant: width).isActive = true
            }
            func note(_ text: String) {
                let label = NSTextField(wrappingLabelWithString: text)
                label.font = .systemFont(ofSize: 12)
                label.textColor = .secondaryLabelColor
                label.preferredMaxLayoutWidth = width
                row(label)
                stack.setCustomSpacing(14, after: label)
            }
            for pane in Pane.allCases where visiblePanes.contains(pane) {
                let heading = NSTextField(labelWithString: pane.title)
                heading.font = .systemFont(ofSize: 13, weight: .semibold)
                if pane.hasSettings {
                    let button = NSButton(title: "打开设置", target: self, action: #selector(openPane(_:)))
                    button.identifier = NSUserInterfaceItemIdentifier(pane.rawValue)
                    button.controlSize = .small
                    button.setAccessibilityLabel("打开" + pane.title + "设置")
                    row(NSStackView(views: [heading, NSView(), button]))
                } else {
                    row(heading)
                }
                note(pane.detail)
            }
            let path: String
            if #available(macOS 13, *) { path = "系统设置 → 隐私与安全性" }
            else { path = "系统偏好设置 → 安全性与隐私 → 隐私" }
            note("若已允许，或系统没有该选项，直接关闭即可。稍后可在「\(path)」中查看。")
            let done = NSButton(title: blocked ? "稍后" : "知道了", target: self, action: #selector(dismissGuide))
            done.keyEquivalent = "\r"
            row(NSStackView(views: [NSView(), done]))
            let size = stack.fittingSize
            stack.frame.size = size
            contentView = stack
            setContentSize(size)
            if !merge { center() }
            // Background sync must not steal focus from the user's paste target.
            if manual || NSApp.isActive { makeKeyAndOrderFront(nil) }
            else { orderFrontRegardless() }
        }

        @objc private func openPane(_ sender: NSButton) {
            guard let id = sender.identifier, let pane = Pane(rawValue: id.rawValue) else { return }
            if !pane.open(using: { NSWorkspace.shared.open($0) }) { sender.title = "请手动打开设置" }
        }

        @objc private func dismissGuide() { close() }
    }
}
