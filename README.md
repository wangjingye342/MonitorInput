# MonitorInput

在 Windows 托盘或 Mac 菜单栏里，点一下就能切换显示器输入源。两台电脑各用一根视频线连接同一台支持 DDC/CI 的显示器。如果本机无法访问这块屏，MonitorInput 可以委托正在显示画面的电脑代切。

**v2.2 支持 Windows ↔ Windows、Windows ↔ Mac、Mac ↔ Mac 三种组合。** 每组由两台电脑和一块共享屏组成，Windows 可以同时使用其他独立显示器。硬件仍需支持通过 VCP `0x60` 读写输入源。

[下载最新版本](https://github.com/wangjingye342/MonitorInput/releases/latest) · [报告问题](https://github.com/wangjingye342/MonitorInput/issues)

| 平台 | 安装包 |
|---|---|
| Windows 10/11 x64 | `MonitorInput-Setup-版本.exe` |
| macOS 12+，Apple Silicon | `MonitorInput-版本.dmg`，将应用拖进“应用程序” |
| 已安装旧版 | 两台电脑分别打开“设置 → 通用与诊断 → 检查更新”。ZIP 供 Mac 内置更新器使用 |

Mac 版使用临时签名，未做 Apple 公证。首次打开前请核对来源，发布页含 SHA256SUMS.txt。

## 快捷面板

<p>
  <img src="docs/v2-windows.png" width="390" alt="Windows 深色双屏面板，当前使用本机 DisplayPort">
  <img src="docs/v2-mac.png" width="355" alt="Mac 浅色面板，当前使用本机 USB-C">
</p>

先选显示器，再点要切换的输入源。蓝色勾选显示当前输入，“本机”和“对端”标出两台电脑连接的端口。读数未确认时不显示勾选。右上角的状态按钮可直接进入联动设置。

- **键盘**　左右选相邻端口，上下跨行预选。按回车执行，Esc 收起。焦点框移动时不会发送切换命令。
- **外观**　支持深浅色、悬停、按压和焦点移动动画。系统启用减少动态效果后，控件直接切换状态。
- **端口名称**　在“设置 → 显示器 → 输入源名称”修改。Windows 还可以右键单个输入源按钮。快捷面板最多展示 8 路输入。

[Windows 联动设置](docs/v2-settings.png) · [Mac 显示器设置](docs/v2-mac-settings.png) · [Windows 浅色面板](docs/v2-light.png) · [Mac 深色面板](docs/v2-mac-dark.png)

## 首次连接两台电脑

**两台电脑都更新至 v2.2.0 或更高，连接同一个可信局域网并运行 MonitorInput。** 联动默认开启。无需打开设置、搜索、输入配对码或确认。已关闭联动的电脑需先重新开启。

- **自动选屏**　有保存的共享屏就只找这一型号。未选时，程序会在两台电脑的显示器中找出唯一共同型号并记住它。例如 Windows 接了两块屏，Mac 只接其中一块，只有共同的那一块参与联动。
- **检查连接**　在快捷面板选中共享屏，右上角显示“对端在线”就可以切换。点击状态可查看对端 IP。若端口识别不准，在“设置 → 显示器”指定本机端口，并检查显示器是否已开启 DDC/CI。
- **换电脑**　“忘记此电脑”会清除连接并关闭联动。旧电脑离开后重新开启即可。临时停用只需关掉联动，原连接会保留。
- **多台候选**　匹配到多台电脑或多块共同型号的屏幕时会暂停。关闭无关电脑的联动，或在“共享显示器”里指定目标屏，程序会继续尝试。

首次连接会自动信任唯一匹配的设备。型号相同并不能证明使用的是同一块物理屏幕，公共网络和多人共用的网络请关闭联动。升级前已能互通的旧版连接可继续使用。仍在 v2.1 的电脑不能参加新版自动发现。

[查看 Mac 联动设置](docs/v2-mac-pairing.png) · [查看 Windows 联动设置](docs/v2-settings.png)

## 双屏与桌面

- Windows 按型号绑定共享屏。界面选中独用屏时，来自对端的请求依然指向绑定屏。找不到目标或型号重复时拒绝代切。
- Windows 开启“切走后挂起共享屏”后，需要对端报告正在使用且本机连续读不到共享屏，才尝试摘掉它。保留至少一条可用桌面路径。快照存放在程序目录的 `hidden.dat`。收到匹配的切回通知后恢复，重启时不会立即覆盖当前布局。
- 若电脑挂起期间更换了显卡、线材或其他显示器，旧快照可能无法恢复。可用“仅恢复本机桌面”或 Windows 显示设置手动启用扩展。仅恢复桌面不会切换物理输入。
- Mac 可将外接屏临时镜像至内建屏，切回后自动撤销应用建立的镜像。无内建屏时跳过。当前仅支持 Mac 端单外接屏参与联动，多外接屏的 DDC 通道无法可靠一一对应时暂停代切。
- 联动只支持双方识别到相同的 7 位型号键。两台同型号屏、无法读取型号的扩展坞和部分 KVM 可能无法自动匹配。两端都不能访问 DDC 时，需用显示器按键切换。

## 排查连接

- 两台电脑使用同一局域网和 UDP 端口，默认 47823。允许应用在可信专用网络接收 UDP 和本地网络访问。访客网络隔离、VPN、阻止广播或两台电脑时钟相差超过一分钟都可能造成离线。
- 双方每约 4 秒发送一次带认证的发现消息，约 16 秒未刷新则标记离线。切换、恢复和名称同步使用单播。程序对报文做 HMAC-SHA256 校验和近期重复过滤，内容不加密。连接凭据保存在当前用户的注册表或偏好设置中。避免在公共网络使用。
- 显示在线只表示两端能交换消息。若切换未确认，核对两端的端口编码、线材和显示器设置。显示器可能只允许当前输入端读写 DDC。部分显示器要求目标端先有信号，此时可先手动恢复本机桌面或关闭自动挂起。
- Windows 启动时会向 GitHub 检查更新。两端均可手动检查更新，日常切换无需互联网。

## Windows 配置

`inputs.ini` 和 exe 同目录，首次运行会按实际检测到的显示器自动生成：

```ini
[*]
0F=DisplayPort|DP
10=DisplayPort 2|DP2
11=HDMI 1|HDMI1
12=HDMI 2|HDMI2

[LHC907D]
name=显示器 1
10=DisplayPort|DP
11=HDMI 1|HDMI1
12=HDMI 2|HDMI2
0F=USB-C|USB-C
```

- `[*]` 是所有显示器的默认值，没单独配置的显示器用它
- 段名是 `DeviceID` 里 `MONITOR\XXXX` 的 `XXXX`，每台显示器可以有自己的编码表
- `name=` 决定它在面板选择条上叫什么
- `self=` 本机接在这块屏的哪一路输入（十六进制）。不填也行，程序会自己记住
- `autohide=1` 切走后自动摘掉屏幕（默认 1），`0` 关闭，图形设置优先
- `port=47823` 局域网联动端口，两端要一致
- 每行 `代码=全名|短名`，短名显示在输入源按钮上，可省略

**为什么必须按显示器分开**：输入源编码是厂商自己定的，不统一。同一台机器上，A 屏的 `0x0F` 可能是 USB-C，B 屏的 `0x0F` 却是 DisplayPort。用一张表控制两台屏，标签就会张冠李戴。

命令行也能用：

```bat
MonitorInput.exe --set 11                     :: 切到 HDMI 1
MonitorInput.exe --hide \\.\DISPLAY12         :: 把这块屏从桌面摘掉
MonitorInput.exe --show                       :: 恢复
MonitorInput.exe --cmd 2011                   :: 打开设置窗口（按动作 id 触发，方便接热键工具）
```

## macOS 配置

想自定义输入源名称，可新建 `~/Library/Application Support/MonitorInput/inputs.conf`。
竖线后是按钮上的短名，建议控制在 5 个字符以内。

```
10=Windows 主机|Win
0F=Mac|Mac
port=47823
```

---

## 输入源编码

DDC/CI 用 VCP `0x60` 选择输入，值是厂商按 MCCS 标准分配的。泰坦军团 P275MV PLUS 增强版实测结果：
| 值 | 含义 | 验证 |
|---|---|---|
| `0x10` | DisplayPort | 实测（DP 连接时读到的就是它） |
| `0x11` | HDMI 1 | 实测（写入后显示器切走） |
| `0x12` | HDMI 2 | 实测（同上） |
| `0x0F` | USB-C | 实测（`0x13` 被静默忽略，只能是它） |

换别的显示器时，值可能不同。通用取值参考：`0x0F` DP1、`0x10` DP2、`0x11` HDMI1、`0x12` HDMI2、`0x01`~`0x04` 老接口。改配置文件里对应显示器的段即可，不用重新编译。

---

## 编译

### Windows

需要 MinGW-w64（gcc / g++ / windres）：

```bat
cd windows
build.bat
```

### macOS

需要 Xcode 命令行工具（`xcode-select --install`）：

```bash
cd macos
./build.sh
```

### CI

`.github/workflows/build.yml` 会在 macOS 和 Windows 上分别构建，打 tag 时自动发布产物。

---

## 开发与验证

- `shared/wire.c` 是两个平台共用的消息封装代码。Windows 使用 BCrypt，macOS 使用 CommonCrypto。每个包包含时间、随机数、显示器型号和消息正文。控制命令使用单播，必须明确指向已配置的屏幕。
- `shared/pair.c` 在离线时每两秒广播显示器型号、公钥和本轮随机挑战，用单播回应。采用 [Monocypher 4.0.3](https://monocypher.org/download/) 的 X25519 和 BLAKE2b 生成连接凭据，验证响应并记住对端公钥。发现消息本身无法触发显示器控制。
- `tests/pair.c` 覆盖延迟启动、单向广播、丢包重试、候选冲突、对端身份和双屏隔离。
- `tests/wire.c` 和 `tests/check_wire.py` 在两端验证消息认证、篡改、错误凭据及重复包。Windows 另有 `python tests/routing.py`，以模拟设备验证真实工作线程的目标路由和挂起判定，不会操作真实显示器。
- CI 不能覆盖显示器固件行为。实机验收需分别检查双向代切、重启和延迟联网、睡眠唤醒、撤销配对以及独用屏的分辨率和位置。

## License

MIT。随源码提供的 Monocypher 4.0.3 适用其[上游许可](shared/monocypher/LICENCE.md)。
