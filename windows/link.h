// link.h — 局域网联动：Mac 切回本机端口前广播一个 UDP 包，
//          Windows 收到后把之前摘掉的屏幕恢复回来。
#pragma once
#include <windows.h>

typedef void (*LinkCallback)(unsigned int targetPort);

// 启动 UDP 监听（非阻塞线程）。port 传 0 用默认 47823
BOOL Link_Start(int port, LinkCallback onRestore);
void Link_Stop(void);

// 默认端口
#define LINK_DEFAULT_PORT 47823
