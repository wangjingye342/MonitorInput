# MonitorInput

用鼠标点一下，切换显示器输入源。Windows 托盘 / macOS 菜单栏各一个版本，加起来不到 2000 行代码，**不装驱动、不装服务、不联网**。

![preview](docs/preview.png)

原理是显示器通用的 **DDC/CI** 协议（VCP 代码 `0x60` = Input Source）——显示器在出厂时就支持这条指令，只是没人把它做成一个按钮。

## 下载

到 [Releases](https://github.com/wangjingye342/MonitorInput/releases/latest) 取现成产物，不用编译：

| 文件 | 平台 |
|---|---|
| `MonitorInput.exe` | Windows 10/11 x64，双击即用 |
| `MonitorInputMac-arm64.dmg` | macOS 12+ / Apple Silicon（M1–M4），**推荐**：打开后把图标拖进 Applications |
| `MonitorInputMac-arm64.zip` | 同上，解压后拖进「应用程序」（备用，DMG 打不开时用） |

macOS 首次打开会被 Gatekeeper 拦（未签名），去 **系统设置 → 隐私与安全性 → 仍要打开** 即可，只需一次。若提示「已损坏」，终端跑一行：

```bash
xattr -dr com.apple.quarantine /Applications/MonitorInputMac.app
```


---

| 平台 | 形态 | 体积 | 依赖 |
|---|---|---|---|
| Windows 10/11 | 任务栏托盘 | ~72 KB | 无（系统自带 GDI+） |
| macOS 12+ (Apple Silicon) | 菜单栏图标 | ~200 KB | 无（IOKit） |

---

## Windows

下载 `MonitorInput.exe` 双击运行，任务栏出现 **⇄** 图标（Win11 可能收在 `^` 溢出区里，拖出来固定即可）。

- 左键/右键点击 → 面板弹出 → 点滑块上的输入源，立即切换
- 接了两台以上显示器时，滑块上方会多一行显示器选择，点一下就换到那台
- 当前输入带实心高亮块；滑块只在点击时滑过去，不跟随鼠标
- 键盘：`←` `→` 切换、`Enter` 确认、`Esc` 关闭
- 面板跟随系统深浅色主题与强调色，带淡入和缓动动画
- 选中的是哪台显示器记在注册表里，重启后仍是上次那台

### 配置文件

`inputs.ini` 和 exe 同目录，首次运行会按实际检测到的显示器自动生成：

```ini
[*]
0F=DisplayPort|DP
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
- 每行 `代码=全名|短名`，短名显示在滑块上，可省略

**为什么必须按显示器分开**：输入源编码是厂商自己定的，不统一。同一台机器上，A 屏的 `0x0F` 可能是 USB-C，B 屏的 `0x0F` 却是 DisplayPort。用一张表控制两台屏，标签就会张冠李戴。

命令行也能用：

```bat
MonitorInput.exe --set 11    :: 切到 HDMI 1
```

## macOS

不想装 Xcode 就直接用 [Releases](https://github.com/wangjingye342/MonitorInput/releases/latest) 里的 `MonitorInputMac-arm64.dmg`（或 `.zip`）。自己编译的话：

```bash
cd macos
./build.sh        # 需要 Xcode 命令行工具，产出 MonitorInputMac.app
./make-dmg.sh     # 可选，打成 DMG（仅 macOS 可用）
```

产物 `MonitorInputMac.app` 拖进「应用程序」即可。菜单栏出现 ⇄ 图标，点开是**和 Windows 版同一套自绘面板**（不是原生菜单）：

- 输入源做成滑块分段控件，选中块实心强调色，280ms 缓动滑动
- 面板 130ms 淡入，跟随系统深浅色
- 顶部显示当前输入（读 VCP `0x60`，失败显示"未响应"）
- 接了多台外接屏时，滑块上方多一行显示器选择，点了就地换屏，面板不关闭也不移位
- **镜像到内建屏幕**：解决 USB-C 抢屏，桌面不再扩展出去（见下文）
- 开机自动启动：写入 `~/Library/LaunchAgents/cn.monitorinput.switcher.plist`
- 键盘：`←` `→` 选择、`Enter` 确认、`Esc` 关闭

首次运行若被 Gatekeeper 拦下：系统设置 → 隐私与安全性 → **仍要打开**。

想自定义输入源名称，可新建 `~/Library/Application Support/MonitorInput/inputs.conf`。
竖线后是滑块上的短名（分段只有 ~63pt 宽，放不下全名时用得上）：

```
10=DisplayPort|DP
11=HDMI 1|HDMI1
12=HDMI 2|HDMI2
0F=USB-C|USB-C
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

## 一个必须知道的行为

**显示器切到别的接口后，原接口的 DDC 通道就断了。**

这不是 bug，是 DDC/CI 的设计：显示器只服务当前活动输入。所以切到一个没接设备的接口，屏幕会黑，此时软件也读不到显示器（界面显示"未响应"），只能用显示器上的按键切回来。

任何软件都绕不过这条硬件限制。

### 顺带：Mac 的 USB-C 为什么会"抢"屏幕

如果你的显示器同时插着 Windows（DP）和 MacBook（USB-C），会发现 Mac 也把桌面扩展到了这块屏——即使显示器正在显示 DP。

原因是 **DP Alt Mode**：只要 USB-C 线插着，显示器的 USB-C 口就会向 Mac 回复热插拔信号和 EDID，Mac 便认为接了第二块屏。这条链路和"当前显示哪个输入"是两条独立通路，切输入源断不掉。

几个应对办法，按省事程度排序：

1. **换一根纯充电线**（不支持 DP Alt Mode 的 USB-C 线）——最彻底，Mac 根本不会看到这块屏。缺点是没法用 Mac 的 DDC 切输入源了
2. **macOS 版内置的「镜像到内建屏幕」**——菜单栏里点一下，桌面不再扩展出去，窗口和光标不会丢。想恢复扩展再点一下即可
3. 显示器 OSD 里若有 "USB-C 仅充电" / "Type-C 充电模式"，直接打开
4. Mac 上装 [BetterDisplay](https://github.com/waydabber/BetterDisplay)，可以把这块屏彻底"断开"（还能设快捷键）

第 2 条是纯软件方案，也是本项目的默认建议：镜像之后 Mac 仍然认这块屏，DDC 指令照样能发，只是桌面不会被分出去。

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

## 技术实现

**Windows**

- 枚举显示器 `EnumDisplayMonitors` → `GetPhysicalMonitorsFromHMONITOR`（`dxva2.dll`，动态加载）
- 多屏靠 `DeviceID` 里的型号码（`MONITOR\XXXX`）区分，配置按型号码分段；显示器列表按屏幕坐标排序，保证"显示器 1"始终是同一台
- 每台屏只挑"能读通 VCP `0x60`"的那一路物理句柄，避免拿到显卡上的哑设备
- 读 `GetVCPFeatureAndVCPFeatureReply`，写 `SetVCPFeature`
- 所有 DDC 调用在独立工作线程，失败重试；每 5 秒轮询刷新状态
- 面板是自绘分层窗口：GDI+ 画到 32bpp 预乘 alpha 位图，`UpdateLayeredWindow` 贴屏，所以圆角阴影都是抗锯齿的
- 菜单宿主必须是真正的顶层窗口（`WS_EX_TOOLWINDOW`）。用 message-only 窗口时 `SetForegroundWindow` 会失败，弹出面板收不到点击——这个坑踩过

**macOS**

- `IOServiceMatching("DCPAVServiceProxy")` 找外接屏，`Location == "External"` 过滤
- `IOAVServiceCreateWithService` 拿到服务，通过 `IOAVServiceReadI2C` / `WriteI2C` 走 I2C（chip `0x37`，offset `0x51`）
- 自己拼 DDC/CI 报文（`0x82` 读 / `0x84` 写，校验位异或 `0x6E`）
- 菜单栏用 `NSStatusItem` + `NSMenu`，`LSUIElement` 隐藏 Dock 图标
- 镜像开关走 `CGBeginDisplayConfiguration` → `CGConfigureDisplayMirrorOfDisplay` → `CGCompleteDisplayConfiguration`（`.permanently`，重启后仍生效）

---

## License

MIT
