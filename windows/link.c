// link.c — 局域网联动（UDP 监听）
//
// 报文格式（纯文本，方便调试）：
//   MONITORINPUT/1 RESTORE <显示器型号码> <目标输入源代码>
// 例：MONITORINPUT/1 RESTORE LHC907D 10
//
// Windows 端只做监听：收到 RESTORE 就把挂起的屏幕恢复。
// 不校验来源，因为报文只在本机局域网内，且动作是"恢复"这种安全操作。

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "link.h"

static HANDLE        g_thread = NULL;
static volatile LONG g_run = 0;
static SOCKET        g_sock = INVALID_SOCKET;
static LinkCallback  g_cb = NULL;

static DWORD WINAPI linkThread(LPVOID param) {
    (void)param;
    char buf[512];

    while (InterlockedCompareExchange(&g_run, 1, 1)) {
        int fromLen = sizeof(struct sockaddr_in);
        struct sockaddr_in from;
        int n = recvfrom(g_sock, buf, (int)sizeof(buf) - 1, 0,
                         (struct sockaddr *)&from, &fromLen);
        if (n == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEINTR || err == WSAENOTSOCK) break;
            if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) continue;
            Sleep(200);
            continue;
        }
        buf[n] = 0;

        // 只认 RESTORE 指令，末尾的端口用来判断"对方是不是切回了本机"
        if (strncmp(buf, "MONITORINPUT/1 RESTORE", 22) == 0) {
            unsigned int port = 0;
            char *sp = strrchr(buf, ' ');
            if (sp && sp[1]) port = (unsigned int)strtoul(sp + 1, NULL, 16);
            if (g_cb) g_cb(port);
        }
    }
    return 0;
}

BOOL Link_Start(int port, LinkCallback onRestore) {
    if (g_thread) return TRUE;
    if (port <= 0 || port > 65535) port = LINK_DEFAULT_PORT;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return FALSE;

    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { WSACleanup(); return FALSE; }

    // 允许端口复用，避免重启时 bind 失败
    BOOL yes = TRUE;
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));

    // 收不到包时 500ms 返回一次，便于线程退出
    DWORD timeout = 500;
    setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));

    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((u_short)port);

    if (bind(g_sock, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
        WSACleanup();
        return FALSE;
    }

    g_cb = onRestore;
    InterlockedExchange(&g_run, 1);
    g_thread = CreateThread(NULL, 0, linkThread, NULL, 0, NULL);
    if (!g_thread) {
        InterlockedExchange(&g_run, 0);
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
        WSACleanup();
        return FALSE;
    }
    return TRUE;
}

void Link_Stop(void) {
    InterlockedExchange(&g_run, 0);
    if (g_sock != INVALID_SOCKET) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
    }
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    WSACleanup();
}
