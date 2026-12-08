# MonitorInput

用鼠标点一下，切换显示器输入源。Windows 托盘 / macOS 菜单栏各一个版本，加起来不到 3000 行代码，**不装驱动、不装服务、不联网**。

![preview](docs/preview.png)

原理是显示器通用的 **DDC/CI** 协议（VCP 代码 `0x60` = Input Source）——显示器在出厂时就支持这条指令，只是没人把它做成一个按钮。

## 下载

到 [Releases](https://github.com/wangjingye342/MonitorInput/releases/latest) 取现成产物，不用编译：

| 文件 | 平台 |
|---|---|
| `MonitorInput.exe` | Windows 10/11 x64，双击即用 |
| `MonitorInput-<版本>.dmg` | macOS 12+ / Apple Silicon（M1–M4）：打开后把图标拖进 Applications |

两端产物同名，都叫 **MonitorInput**，只是扩展名不同。以后每个版本也都叫这个名字，更新时直接覆盖旧的就行。

macOS 首次打开会被 Gatekeeper 拦（未签名），去 **系统设置 → 隐私与安全性 → 仍要打开** 即可，只需一次。若提示「已损坏」，终端跑一行：

```bash
xattr -dr com.apple.quarantine /Applications/MonitorInput.app
```


---

| 平台 | 形态 | 体积 | 依赖 |
|---|---|---|---|
| Windows 10/11 | 任务栏托盘 | ~126 KB | 无（系统自带 GDI+） |
| macOS 12+ (Apple Silicon) | 菜单栏图标 | ~200 KB | 无（IOKit） |

---

## Windows

下载 `MonitorInput.exe` 双击运行，任务栏出现 **⇄** 图标（Win11 可能收在 `^` 溢出区里，拖出来固定即可）。

- 左键/右键点击 → 面板弹出 → 点滑块上的输入源，立即切换
- 接了两台以上显示器时，滑块上方会多一行显示器选择，点一下就换到那台
- 当前输入带实心高亮块；滑块只在点击时滑过去，不跟随鼠标
- **本机接的那一路端口右上角有个小圆点**，一眼看出"这台电脑在哪"；配对了 Mac 的话，
  对端接的那一路会是空心点
- 键盘：`←` `→` 切换、`Enter` 确认、`Esc` 关闭
- 面板跟随系统深浅色主题与强调色，带淡入和缓动动画
- 选中的是哪台显示器记在注册表里，重启后仍是上次那台

**面板上只放日常用的两件事**（切输入源、选显示器），其余全部收进「设置…」里——
重命名显示器 / 重命名输入源 / 指定本机端口 / 局域网配对 / 开机自启 / 编辑配置 / 检查更新 / 关于。
设置是一个独立的对话框，可以一直开着，改完即时生效，不会挤在托盘小窗里。

### 设置窗口

| 项 | 说明 |
| --- | --- |
| 重命名（每台屏一行） | 改成「主屏」「竖屏」这类好认的名字，出现在选择条上 |
| 本机端口（每台屏一行） | 这台电脑插在哪一路。默认自动识别，也可以手动指定 |
| 重命名输入源… | 先选哪一路，再改名字。也可以直接右键滑块上的端口 |
| 启用联动 | 局域网联动的总开关 |
| 配对的电脑 | **点一下就行**：广播一次，对端应答后显示对方 IP |
| 本机地址 | 本机的 `IP:端口`，方便确认两台机器在同一网段 |
| 开机自动启动 | 写注册表 Run 项 |
| 编辑配置文件 / 检查更新 / 关于 | 常规 |

**本机端口是怎么认出来的**：DDC 只有"显示器当前正显示的那一路"能读通，
所以只要读到了，读到的就是本机端口。但显示器切到别的设备之后 DDC 就断了，
这时改用 Windows 显示拓扑里的**接口类型**（`outputTechnology`）来判断——
DP 线就找 `DisplayPort` 那一路，HDMI 线就找 `HDMI` 那一路。
这样即使屏幕正被 Mac 占着，面板上也不会把 DP 错写成 HDMI。

### 切走之后自动关掉那块屏

显示器切到别的端口后，Windows 仍然认为它连着，桌面继续往那边扩展——窗口和光标就跑进看不见的地方了，这是双机共用一台显示器最烦的地方。

开启自动挂起后（默认开），切到**不是本机**的端口时，程序会用 `SetDisplayConfig` 把那块屏从显示拓扑里摘掉，等于"关掉这块屏"：

- 摘之前把完整的路径和模式存一份快照（分辨率、位置、旋转、刷新率、主屏关系），恢复时一个不差
- 快照同时落盘到 exe 同目录的 `hidden.dat`，程序崩了 / 被强杀 / 重启，下次启动自动补回来
- 面板里会多出一行「恢复屏幕」，随时手动恢复
- 不知道本机接在哪一路？切过一次之后程序会自己记住，不用配置

### 跨设备联动（Windows ⇄ Mac）

问题来了：屏幕被 Windows 摘掉之后，Mac 用完想把显示器切回 Windows，Windows 那边却没法自己恢复——因为这时候显示器根本不在它手上，DDC 都读不到。

所以两台机器在同一局域网时，由 **Mac 主动喊一声**：

```
MONITORINPUT/1 RESTORE <型号占位> <目标输入源代码>      UDP 47823，局域网广播
```

Windows 收到后先看端口是不是自己的：是就按快照恢复（含两块屏的排布），不是就忽略——免得你切到 HDMI 2 接游戏机时，Windows 反而把屏恢复出来。

- 报文是纯文本，端口在 `inputs.ini` 的 `port=` 里改，两端要一致
- 不需要密码：这个动作最坏的结果就是把屏多恢复一次
- **配对只是为了让滑块上能标出对端接在哪一路**，不配对也不影响自动恢复
- 配对方法：两端都能发起。Windows「设置 → 配对的电脑」，或 Mac「设置 → 搜索另一台电脑」，另一边自动应答
- **第一次可能被 Windows 防火墙拦**。收不到就放通一下（管理员 PowerShell）：

  ```powershell
  New-NetFirewallRule -DisplayName "MonitorInput 联动" -Direction Inbound `
    -Protocol UDP -LocalPort 47823 -Action Allow
  ```

#### 远程代切（`SWITCH`）

DDC 有个死结：**你只能控制"当前正显示的那一路"**。显示器接在 DP 上时，Mac 那侧
USB-C 的 DDC 通道是断的 —— 它想让显示器切到 USB-C，指令根本送不进去。

所以加了一条代切报文：

```
MONITORINPUT/1 SWITCH <目标输入源代码>        UDP 47823
```

- Mac 点 USB-C → 本机写 DDC 失败 → 发 `SWITCH 0F` → Windows 收到后代为切换，
  切完自己那一路没信号了，顺手把屏从桌面摘掉
- 反过来也成立：Windows 够不着显示器时（屏在 Mac 那路），会发 `SWITCH` 让 Mac 代切
- 两边都加了个 5 秒冷却，防止"你托我、我托你"互相推

#### 只发 `255.255.255.255` 是发不出去的

这一条坑了很久：`sendto(255.255.255.255)` 没有明确出口，走的是**默认路由**。
只要机器上插着跃点数更低的网卡——比如 Meta Quest 的虚拟网卡（`198.18.0.x`，
跃点数 0，而 WLAN 是 35）——这个包就从那张网卡出去了，局域网里谁也收不到。

表现就是：配对永远失败、Mac 切回 DP 时 Windows 永远不恢复。

所以两端都改成**按每张网卡算出定向广播地址**（`192.168.1.15/24` → `192.168.1.255`）
各发一份，再补一份受限广播、一份已配对单播。定向广播有明确的 connected 路由，
路由表没得挑。

Windows 端可以在 `debug.log` 里直接看到算出来的目标：

```
联动监听已启动，端口 47823，本机 192.168.1.15，广播目标 192.168.1.255
```

#### 顺序也很重要

Mac 是**切完输入源再发通知**，而且连发 4 次（约 4 秒）。反过来"先喊后切"的话，
Windows 会在显示器还没切到 DP 的时候就去恢复——那时 DP 那头根本没信号，
恢复出来是一块黑屏。多发几次是因为对面恢复成功后会忽略重复，没成功还能再赶上。

### 重命名

不用改配置文件，面板里就能改：

- **重命名显示器** → 比如把「显示器 2」改成「竖屏」，会出现在显示器选择条上
- **重命名输入源** → 面板里点这一行，再点要改的那个端口；或者**直接右键滑块上的端口**
- 把 `0x10` 改成「Windows 主机」、`0x0F` 改成「Mac」之后，切换就是点设备名，不用记端口

改名只动 `inputs.ini` 里对应的那一行，注释和其它内容原样保留。

### 更新 / 替换旧版

名字固定不变，所以更新就是**覆盖**，不会出现 v1.3、v1.4 两个程序并排的情况。

**Windows**：不用先去托盘退出。把新下载的 exe 丢进程序所在目录（叫 `MonitorInput.new.exe`，或者浏览器自动命名的 `MonitorInput (1).exe` 都认），30 秒内会弹窗问一句，点「是」就自动替换并重启。替换后旧文件被覆盖，`inputs.ini`、显示快照、开机自启都原样保留。

面板里的「检查更新」会打开下载页。

**macOS**：双击 `MonitorInput.dmg`，把 `MonitorInput.app` 拖进「应用程序」，系统问「已存在，是否替换」时选**替换**即可。开机自启项如果因为换过应用名字而指向旧路径，启动时会自动修好。

> 每次都要去「隐私与安全性 → 仍要打开」点一下？这是 Gatekeeper 对"浏览器下载的东西"的
> 隔离标记（`com.apple.quarantine`）。应用是 ad-hoc 签名的，每次编译 cdhash 都变，
> 所以这个拦截永远绕不过去。
>
> 解决办法是用**应用内的「设置 → 检查更新」**：文件由应用自己通过 URLSession 下载，
> 不带隔离标记，装出来就不用再授权。手动下载的 dmg 想省事也可以跑一句：
>
> ```bash
> xattr -dr com.apple.quarantine /Applications/MonitorInput.app
> ```

> 从 v1.3 及更早版本升级的话，旧的应用叫 `MonitorInputMac.app`，装完新的之后把旧的删掉就行（`MonitorInput.app` 不会自动顶替它）。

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
- `self=` 本机接在这块屏的哪一路输入（十六进制）。不填也行，程序会自己记住
- `autohide=1` 切走后自动摘掉屏幕（默认 1），`0` 关闭
- `port=47823` 局域网联动端口，要和 Mac 端一致
- 每行 `代码=全名|短名`，短名显示在滑块上，可省略

**为什么必须按显示器分开**：输入源编码是厂商自己定的，不统一。同一台机器上，A 屏的 `0x0F` 可能是 USB-C，B 屏的 `0x0F` 却是 DisplayPort。用一张表控制两台屏，标签就会张冠李戴。

命令行也能用：

```bat
MonitorInput.exe --set 11                     :: 切到 HDMI 1
MonitorInput.exe --hide \\.\DISPLAY12         :: 把这块屏从桌面摘掉
MonitorInput.exe --show                       :: 恢复
MonitorInput.exe --cmd 2011                   :: 打开设置窗口（按动作 id 触发，方便接热键工具）
```

## macOS

不想装 Xcode 就直接用 [Releases](https://github.com/wangjingye342/MonitorInput/releases/latest) 里的 `MonitorInput.dmg`。自己编译的话：

```bash
cd macos
./build.sh        # 需要 Xcode 命令行工具，产出 MonitorInput.app
./make-dmg.sh     # 可选，打成 DMG（仅 macOS 可用）
```

产物 `MonitorInput.app` 拖进「应用程序」即可。菜单栏出现 ⇄ 图标，点开是**和 Windows 版同一套自绘面板**（不是原生菜单）：

- 输入源做成滑块分段控件，选中块实心强调色，280ms 缓动滑动
- 面板 130ms 淡入，跟随系统深浅色
- 顶部显示当前输入（读 VCP `0x60`，失败显示"未响应"）
- 接了多台外接屏时，滑块上方多一行显示器选择，点了就地换屏，面板不关闭也不移位
- **镜像到内建屏幕**：解决 USB-C 抢屏，桌面不再扩展出去（见下文）
- **切换时向局域网广播联动通知**，Windows 收到会把之前摘掉的屏恢复回原样
- **「设置…」是独立窗口**，和 Windows 版功能对齐：显示器改名、输入源改名（全名 + 滑块短名）、
  本机端口、联动端口、查找对端、开机自动启动、镜像开关、关于
- 开机自动启动：写入 `~/Library/LaunchAgents/cn.monitorinput.switcher.plist`
- 键盘：`←` `→` 选择、`Enter` 确认、`Esc` 关闭

首次运行若被 Gatekeeper 拦下：系统设置 → 隐私与安全性 → **仍要打开**。

想自定义输入源名称，可新建 `~/Library/Application Support/MonitorInput/inputs.conf`。
竖线后是滑块上的短名（分段只有 ~63pt 宽，放不下全名时用得上）：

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

## 一个必须知道的行为

**显示器切到别的接口后，原接口的 DDC 通道就断了。**

这不是 bug，是 DDC/CI 的设计：显示器只服务当前活动输入。所以切到一个没接设备的接口，屏幕会黑，此时软件也读不到显示器（界面显示"未响应"），只能用显示器上的按键切回来。

任何软件都绕不过这条硬件限制——**跨设备联动就是专门为了绕开它才做的**：既然 Windows 读不到显示器，那就让 Mac 替它喊一声。

### 所以"哪个接口接着信号"能查到什么程度

能确定的两件事：

| 想知道 | 靠什么 | 准不准 |
| --- | --- | --- |
| 显示器**此刻**在显示哪一路 | DDC 读 VCP `0x60` | 准，但只在当前活动的那一路上读得到 |
| 本机（这台电脑）插在**哪一路** | 先看 DDC 读数，读不到就用显示拓扑的接口类型推 | 准 |

查不到的是：**那些没被选中的口上到底插没插设备**。DDC 只有活动的那一路能通，
其余口在协议层面根本问不到——显示器不会回答"我 HDMI 2 上有没有信号"。

所以面板上给的是这两个点：

- **实心点** = 这台电脑接在哪一路（从拓扑推出来，屏幕被别的设备占着时也照样准）
- **空心点** = 配对的那台 Mac 接在哪一路（由 Mac 自己报过来）

"现在有信号的是哪一路"看面板顶部的「当前输入」——那就是显示器正在显示的那一路。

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
- 摘屏/恢复：`QueryDisplayConfig(QDC_ALL_PATHS)` 只取 `DISPLAYCONFIG_PATH_ACTIVE` 的路径，剔除目标后 `SetDisplayConfig(SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES)`；失败兜底 `SDC_TOPOLOGY_EXTEND`
  - 别把 `QDC_ALL_PATHS` 返回的未激活路径一起塞进去，会 `ERROR_INVALID_PARAMETER`
  - `SDC_TOPOLOGY_EXTEND` 和 `SDC_SAVE_TO_DATABASE` 同时给也会返回 87
- 重命名小窗是普通窗口 + 子控件（不用分层窗口），因为中文名必须靠真实 `EDIT` 控件走 IME；背景/边框/按钮自己画，配色复用面板的
- 设置窗口是**普通窗口 + GDI+ 双缓冲**（不是分层窗口），因为要能一直开着、还要能弹单选列表；
  缩放不缓存，每次绘制按 `客户区宽度 / 设计宽度` 现算，配合内嵌的 `PerMonitorV2` 清单，
  150% / 200% 缩放下不会画歪
- 本机端口判断：DDC 读得到就直接采信；读不到（屏被别的设备占着）就用 `QueryDisplayConfig` +
  `DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME` 取 `outputTechnology`，DP 线找 `DisplayPort` 那一路、
  HDMI 线找 `HDMI` 那一路。存下来的旧值若和实际插的线矛盾就作废重推
- 每次读到的值都带上是哪台屏的（`g_curMon`），否则切换显示器时会把 A 屏的端口记到 B 屏头上
- 联动监听：UDP `47823` 起一个收包线程，`SO_REUSEADDR` + 500ms 收包超时便于退出
- 本机地址用 `GetAdaptersAddresses` 挑：优先 192.168/10/172.16-31，跳过 TUN（198.18/15）和自动私有地址。
  直接 `connect(8.8.8.8)` 再 `getsockname` 在装了代理的机器上会拿到假地址，配对永远失败
- 自替换：Windows 不允许覆盖正在运行的 exe，但允许**改名**。所以新版本以 `--apply-update <旧PID> <目标路径>` 起一个助手进程，等旧进程退出后把「自己」`MoveFile` 到目标位置再重启——这样用户不必先手动退出

**macOS**

- `IOServiceMatching("DCPAVServiceProxy")` 找外接屏，`Location == "External"` 过滤
- `IOAVServiceCreateWithService` 拿到服务，通过 `IOAVServiceReadI2C` / `WriteI2C` 走 I2C（chip `0x37`，offset `0x51`）
- 自己拼 DDC/CI 报文（`0x82` 读 / `0x84` 写，校验位异或 `0x6E`）
- 菜单栏用 `NSStatusItem`，`LSUIElement` 隐藏 Dock 图标
- 镜像开关走 `CGBeginDisplayConfiguration` → `CGConfigureDisplayMirrorOfDisplay` → `CGCompleteDisplayConfiguration`（`.permanently`，重启后仍生效）
- 联动广播走 `SO_BROADCAST` 的 UDP `sendto`，同时补发一份到 `127.0.0.1`（Windows 装在虚拟机里也能收到）
- 配对是**被动应答**：后台线程 `bind` 同一端口收 HELLO，收到就单播回一条自己的，Windows 据此记下 IP

---

## License

MIT
