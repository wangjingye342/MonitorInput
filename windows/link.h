// link.h — 局域网联动（UDP 广播）
//
// 报文（纯文本，方便抓包调试，向后兼容旧版）：
//   MONITORINPUT/1 RESTORE <型号码或-> <目标输入源代码>     我要切到这一路了，你把对应屏恢复出来
//   MONITORINPUT/1 SWITCH <型号码或-> <目标输入源代码>      请对端把指定型号的屏切到目标输入源
//   MONITORINPUT/1 HELLO <本机所在端口> [版本号]            配对用：我在这，你记一下
//   MONITORINPUT/1 SYNC_INPUT <型号码或-> <端口> <全名|短名> 同步输入源自定义名称
//   MONITORINPUT/1 SYNC_MON <型号码> <名称>                 同步显示器自定义名称
//
// 端口默认 47823，两端要一致。
#pragma once
#include <windows.h>

// verb: "RESTORE" / "SWITCH" / "HELLO" / "SYNC_INPUT" / "SYNC_MON"
// fromIp: 来源地址；monKey: 目标显示器型号码（如 "LHC907D"，空串表示未指定）
// port: RESTORE/SWITCH/SYNC_INPUT 是目标端口，HELLO 是对方的 self 端口
// payload: SYNC_INPUT 为 "全名|短名"，SYNC_MON 为显示器名称，其它为空串
typedef void (*LinkCallback)(const char *verb, const char *fromIp, const char *monKey,
                             unsigned int port, const char *payload);

BOOL Link_Start(int port, LinkCallback cb);
void Link_Stop(void);

// 本机接在哪一路（HELLO 报文里带上，配对后对方就能在滑块上标出来）
void Link_SetSelfPort(unsigned int port);

// 广播一条 HELLO，请对方回一条
BOOL Link_SendHello(void);

// 广播一条 RESTORE（带上目标显示器型号码）
BOOL Link_SendRestore(const char *monKey, unsigned int targetPort);

// 广播一条 SWITCH：请对端把指定型号的显示器切到 targetPort（自己够不着的时候用）
BOOL Link_SendSwitch(const char *monKey, unsigned int targetPort);

// 广播名称同步：输入源名称 / 显示器名称
BOOL Link_SendSyncInput(const char *monKey, unsigned int port, const char *title, const char *shortName);
BOOL Link_SendSyncMon(const char *monKey, const char *name);

// 已配对设备的 IP（未配对返回空串）
const char *Link_PeerIp(void);
void Link_SetPeerIp(const char *ip);

// 本机版本号，会带在 HELLO 报文里（方便对面确认装的是哪一版）
void Link_SetVersion(const char *v);

// 对端报过来的版本号（没收到过就是空串）
const char *Link_PeerVersion(void);

// 本机在局域网里的地址，取不到返回 "0.0.0.0"
const char *Link_LocalIp(void);

// 会往哪些地址广播（每个网段一个定向广播），调试用
const char *Link_BroadcastTargets(void);

#define LINK_DEFAULT_PORT 47823
