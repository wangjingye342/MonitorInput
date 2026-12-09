// link.c — 局域网联动（UDP 广播 + 配对）
//
// 两个设备各自监听同一个 UDP 端口，靠广播报文互相通知：
//   RESTORE  我要切到这一路了 → 对方把摘掉的屏恢复出来
//   HELLO    配对/心跳 → 互相记住 IP 和"本机接在哪一路"
//
// 报文不带认证：RESTORE 最坏结果是把屏多恢复一次，HELLO 只写自己的地址。

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "link.h"

static HANDLE        g_thread = NULL;
static volatile LONG g_run = 0;
static SOCKET        g_sock = INVALID_SOCKET;
static LinkCallback  g_cb = NULL;
static unsigned      g_selfPort = 0;
static int           g_port = LINK_DEFAULT_PORT;
static char          g_peer[64] = "";
static char          g_localIp[64] = "0.0.0.0";
static DWORD         g_lastReply = 0;
static char          g_ver[24] = "";
static char          g_peerVer[24] = "";

// 本机在局域网里的各个网段（ip 是主机序）
#define LINK_MAX_NET 8
static DWORD g_netIp[LINK_MAX_NET];
static int   g_netBits[LINK_MAX_NET];
static int   g_netCount = 0;

// 本机所有 IPv4 的点分字符串。广播绕回来、或者从另一张网卡发回自己时，
// 来源地址会是其中之一，必须全部跳过 —— 只比对"最像局域网的那个"不够，
// 实测会把 198.18.0.1（Meta 虚拟网卡）当成对端记下来。
#define LINK_MAX_LOCAL 8
static char  g_localAll[LINK_MAX_LOCAL][20];
static int   g_localAllCount = 0;

static BOOL isSelfAddr(const char *ip) {
    if (!ip || !ip[0]) return TRUE;
    if (!strncmp(ip, "127.", 4)) return TRUE;
    for (int i = 0; i < g_localAllCount; i++)
        if (!strcmp(ip, g_localAll[i])) return TRUE;
    return FALSE;
}

static void sendRaw(const char *msg, DWORD ipHostOrder) {
    struct sockaddr_in to;
    ZeroMemory(&to, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((u_short)g_port);
    to.sin_addr.s_addr = htonl(ipHostOrder);
    sendto(g_sock, msg, (int)strlen(msg), 0, (struct sockaddr *)&to, sizeof(to));
}

// 广播目标
static void broadcast(const char *msg) {
    if (g_sock == INVALID_SOCKET) return;

    // 只发 255.255.255.255 是不够的：这个地址按路由表选出口，本机要是插着
    // 跃点数更低的虚拟网卡（Meta/Quest 的 198.18.0.x 就是 0，WLAN 是 35），
    // 包会从那张网卡出去，永远到不了家里的局域网 —— 表现就是"配对永远失败、
    // 联动永远收不到"。所以每个网段单独算一个定向广播地址各发一遍。
    for (int i = 0; i < g_netCount; i++) {
        int bits = g_netBits[i];
        DWORD mask = (bits <= 0) ? 0u : (bits >= 32 ? 0xFFFFFFFFu : (0xFFFFFFFFu << (32 - bits)));
        sendRaw(msg, (g_netIp[i] & mask) | ~mask);
    }

    sendRaw(msg, (DWORD)INADDR_BROADCAST);   // 兜底

    // 已经配对过就直接单播，最可靠，也不怕交换机隔离广播
    if (g_peer[0]) {
        struct in_addr ia;
        ia.s_addr = inet_addr(g_peer);
        if (ia.s_addr != INADDR_NONE && ia.s_addr != 0) sendRaw(msg, ntohl(ia.s_addr));
    }

    sendRaw(msg, 0x7F000001u);               // 回环：同机双系统/虚拟机
}

BOOL Link_SendHello(void) {
    char msg[128];
    // 后面多带一个版本号：对面在日志里能直接看出装的是哪一版，
    // 排查"功能没生效"时先排除掉"版本不对"这一条。
    snprintf(msg, sizeof(msg), "MONITORINPUT/1 HELLO %02X %s",
             g_selfPort & 0xFF, g_ver[0] ? g_ver : "?");
    broadcast(msg);
    return TRUE;
}

const char *Link_PeerVersion(void) { return g_peerVer; }

void Link_SetVersion(const char *v) {
    if (!v) { g_ver[0] = 0; return; }
    strncpy(g_ver, v, sizeof(g_ver) - 1);
    g_ver[sizeof(g_ver) - 1] = 0;
}

BOOL Link_SendRestore(const char *monKey, unsigned int targetPort) {
    char msg[128];
    const char *k = (monKey && monKey[0]) ? monKey : "-";
    snprintf(msg, sizeof(msg), "MONITORINPUT/1 RESTORE %s %02X", k, targetPort & 0xFF);
    broadcast(msg);
    return TRUE;
}

// 请对端把指定显示器切到 targetPort（带上型号码，多显示器下绝不误触其它屏幕）。
BOOL Link_SendSwitch(const char *monKey, unsigned int targetPort) {
    char msg[128];
    if (monKey && monKey[0]) {
        snprintf(msg, sizeof(msg), "MONITORINPUT/1 SWITCH %s %02X", monKey, targetPort & 0xFF);
    } else {
        snprintf(msg, sizeof(msg), "MONITORINPUT/1 SWITCH %02X", targetPort & 0xFF);
    }
    broadcast(msg);
    return TRUE;
}

static void sanitizeField(const char *src, char *dst, size_t cap, BOOL stripPipe) {
    size_t j = 0;
    if (!src || cap == 0) { if (cap) dst[0] = 0; return; }
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        char c = src[i];
        if (c == '\r' || c == '\n') continue;
        if (stripPipe && c == '|') c = ' ';
        dst[j++] = c;
    }
    dst[j] = 0;
}

BOOL Link_SendSyncInput(const char *monKey, unsigned int port, const char *title, const char *shortName) {
    if (!title || !title[0]) return FALSE;
    char t[128], s[64], msg[320];
    sanitizeField(title, t, sizeof(t), TRUE);
    sanitizeField((shortName && shortName[0]) ? shortName : title, s, sizeof(s), TRUE);
    const char *k = (monKey && monKey[0]) ? monKey : "-";
    snprintf(msg, sizeof(msg), "MONITORINPUT/1 SYNC_INPUT %s %02X %s|%s",
             k, port & 0xFF, t, s);
    broadcast(msg);
    return TRUE;
}

BOOL Link_SendSyncMon(const char *monKey, const char *name) {
    if (!monKey || !monKey[0] || !name || !name[0]) return FALSE;
    char n[128], msg[256];
    sanitizeField(name, n, sizeof(n), FALSE);
    snprintf(msg, sizeof(msg), "MONITORINPUT/1 SYNC_MON %s %s", monKey, n);
    broadcast(msg);
    return TRUE;
}

void Link_SetSelfPort(unsigned int port) { g_selfPort = port & 0xFF; }

// 把算出来的广播目标拼成一行文本，供调试日志用。
// 只发 255.255.255.255 会走默认路由，虚拟网卡抢了默认路由就发不到局域网，
// 所以这里能看见每个网段的定向广播地址，出问题一眼就知道该查什么。
const char *Link_BroadcastTargets(void) {
    static char out[256];
    out[0] = 0;
    for (int i = 0; i < g_netCount; i++) {
        int bits = g_netBits[i];
        DWORD mask = (bits <= 0) ? 0u : (bits >= 32 ? 0xFFFFFFFFu : (0xFFFFFFFFu << (32 - bits)));
        DWORD bc = (g_netIp[i] & mask) | ~mask;
        char one[48];
        snprintf(one, sizeof(one), "%u.%u.%u.%u ",
                 (unsigned)(bc >> 24) & 0xFF, (unsigned)(bc >> 16) & 0xFF,
                 (unsigned)(bc >> 8) & 0xFF, (unsigned)bc & 0xFF);
        strncat(out, one, sizeof(out) - strlen(out) - 1);
    }
    if (!out[0]) strcpy(out, "(没有可用的局域网网段)");
    return out;
}

const char *Link_PeerIp(void) { return g_peer; }

void Link_SetPeerIp(const char *ip) {
    if (!ip) { g_peer[0] = 0; return; }
    strncpy(g_peer, ip, sizeof(g_peer) - 1);
    g_peer[sizeof(g_peer) - 1] = 0;
}

const char *Link_LocalIp(void) { return g_localIp; }

// 取本机在局域网里的地址：UDP connect 不发包，但内核会选好出口网卡
// 这个地址有多像"家里那种局域网地址"。分越高越优先。
//
// 为什么不直接 connect(8.8.8.8) 再 getsockname：装了代理/VPN 的机器上
// 那个路由会走到 TUN 网卡，拿回来的是 198.18.x.x 这种假地址，
// 广播发不出去，配对永远找不到对方。
static int ipScore(DWORD ip) {
    unsigned char a = (unsigned char)(ip >> 24), b = (unsigned char)(ip >> 16);
    if (a == 192 && b == 168) return 100;
    if (a == 10)              return 90;
    if (a == 172 && b >= 16 && b <= 31) return 80;
    if (a == 198 && (b == 18 || b == 19)) return 0;    // TUN 常用网段
    if (a == 169 && b == 254) return 0;                // 自动私有地址
    if (a == 127)             return 0;
    return 20;
}

static void resolveLocalIp(void) {
    // ---- 首选：枚举网卡，挑一个最像局域网地址的 ----
    ULONG sz = 16 * 1024;
    IP_ADAPTER_ADDRESSES *buf = NULL;
    for (int tries = 0; tries < 3; tries++) {
        buf = (IP_ADAPTER_ADDRESSES *)malloc(sz);
        if (!buf) break;
        ULONG r = GetAdaptersAddresses(AF_INET,
                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                    NULL, buf, &sz);
        if (r == ERROR_SUCCESS) break;
        free(buf);
        buf = NULL;
        if (r != ERROR_BUFFER_OVERFLOW) break;
    }

    int best = -1;
    DWORD bestIp = 0;
    g_netCount = 0;
    g_localAllCount = 0;
    for (IP_ADAPTER_ADDRESSES *a = buf; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        int bonus = (a->IfType == IF_TYPE_ETHERNET_CSMACD ||
                     a->IfType == IF_TYPE_IEEE80211) ? 15 : 0;

        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr) continue;
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            DWORD ip = ntohl(((struct sockaddr_in *)u->Address.lpSockaddr)->sin_addr.s_addr);
            int sc = ipScore(ip) + bonus;
            if (sc > best) { best = sc; bestIp = ip; }

            // 记下所有本机地址，收包时用来判断"这是不是我自己发的"
            if (g_localAllCount < LINK_MAX_LOCAL) {
                snprintf(g_localAll[g_localAllCount], 20, "%u.%u.%u.%u",
                         (unsigned)(ip >> 24) & 0xFF, (unsigned)(ip >> 16) & 0xFF,
                         (unsigned)(ip >> 8) & 0xFF, (unsigned)ip & 0xFF);
                g_localAllCount++;
            }

            // 顺便记下网段，广播时要按网段各发一份
            if (sc > 0 && g_netCount < LINK_MAX_NET) {
                int bits = u->OnLinkPrefixLength;
                if (bits <= 0 || bits > 32) bits = 24;
                g_netIp[g_netCount] = ip;
                g_netBits[g_netCount] = bits;
                g_netCount++;
            }
        }
    }
    if (buf) free(buf);

    if (best > 0) {
        struct in_addr ia;
        ia.s_addr = htonl(bestIp);
        const char *p = inet_ntoa(ia);
        if (p) {
            strncpy(g_localIp, p, sizeof(g_localIp) - 1);
            g_localIp[sizeof(g_localIp) - 1] = 0;
            return;
        }
    }

    // ---- 兜底：老办法 ----
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return;

    struct sockaddr_in a;
    ZeroMemory(&a, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    a.sin_addr.s_addr = inet_addr("8.8.8.8");

    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
        struct sockaddr_in b;
        int bl = sizeof(b);
        if (getsockname(s, (struct sockaddr *)&b, &bl) == 0) {
            const char *p = inet_ntoa(b.sin_addr);
            if (p) {
                strncpy(g_localIp, p, sizeof(g_localIp) - 1);
                g_localIp[sizeof(g_localIp) - 1] = 0;
            }
        }
    }
    closesocket(s);
}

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

        char fromIp[64] = "";
        {
            const char *p = inet_ntoa(from.sin_addr);
            if (p) {
                strncpy(fromIp, p, sizeof(fromIp) - 1);
                fromIp[sizeof(fromIp) - 1] = 0;
            }
        }

        // 自己发的广播也会回到自己这里，跳过。必须按"所有本机地址"判断：
        // 只比对最像局域网的那个，会把从 Meta 网卡发回来的包当成对端。
        if (isSelfAddr(fromIp)) continue;

        if (strncmp(buf, "MONITORINPUT/1 RESTORE", 22) == 0) {
            // RESTORE <key|-> <portHex>
            char monKey[64] = "";
            unsigned int port = 0;
            char *p = buf + 22;
            while (*p == ' ') p++;
            char *tok1 = p;
            while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
            size_t l1 = (size_t)(p - tok1);
            while (*p == ' ') p++;
            if (*p && *p != '\r' && *p != '\n') {
                if (l1 > 0 && l1 < sizeof(monKey) && !(l1 == 1 && tok1[0] == '-')) {
                    memcpy(monKey, tok1, l1);
                    monKey[l1] = 0;
                }
                port = (unsigned int)strtoul(p, NULL, 16);
            } else if (l1 > 0) {
                port = (unsigned int)strtoul(tok1, NULL, 16);
            }
            if (g_cb) g_cb("RESTORE", fromIp, monKey, port, "");
        } else if (strncmp(buf, "MONITORINPUT/1 SWITCH", 21) == 0) {
            // SWITCH <portHex> 或 SWITCH <key|-> <portHex>
            char monKey[64] = "";
            unsigned int port = 0;
            char *p = buf + 21;
            while (*p == ' ') p++;
            char *tok1 = p;
            while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
            size_t l1 = (size_t)(p - tok1);
            while (*p == ' ') p++;
            if (*p && *p != '\r' && *p != '\n') {
                if (l1 > 0 && l1 < sizeof(monKey) && !(l1 == 1 && tok1[0] == '-')) {
                    memcpy(monKey, tok1, l1);
                    monKey[l1] = 0;
                }
                port = (unsigned int)strtoul(p, NULL, 16);
            } else if (l1 > 0) {
                port = (unsigned int)strtoul(tok1, NULL, 16);
            }
            if (g_cb) g_cb("SWITCH", fromIp, monKey, port, "");
        } else if (strncmp(buf, "MONITORINPUT/1 SYNC_INPUT", 25) == 0) {
            // SYNC_INPUT <key|-> <portHex> <title>|<short>
            char monKey[64] = "";
            char payload[256] = "";
            unsigned int port = 0;
            char *p = buf + 25;
            while (*p == ' ') p++;
            char *tok1 = p;
            while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
            size_t l1 = (size_t)(p - tok1);
            if (l1 > 0 && l1 < sizeof(monKey) && !(l1 == 1 && tok1[0] == '-')) {
                memcpy(monKey, tok1, l1);
                monKey[l1] = 0;
            }
            while (*p == ' ') p++;
            port = (unsigned int)strtoul(p, NULL, 16);
            while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
            while (*p == ' ') p++;
            char *pe = p;
            while (*pe && *pe != '\r' && *pe != '\n') pe++;
            size_t pl = (size_t)(pe - p);
            if (pl > 0 && pl < sizeof(payload)) {
                memcpy(payload, p, pl);
                payload[pl] = 0;
            }
            if (port && payload[0] && g_cb) g_cb("SYNC_INPUT", fromIp, monKey, port, payload);
        } else if (strncmp(buf, "MONITORINPUT/1 SYNC_MON", 23) == 0) {
            // SYNC_MON <key> <name>
            char monKey[64] = "";
            char payload[128] = "";
            char *p = buf + 23;
            while (*p == ' ') p++;
            char *tok1 = p;
            while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
            size_t l1 = (size_t)(p - tok1);
            if (l1 > 0 && l1 < sizeof(monKey) && !(l1 == 1 && tok1[0] == '-')) {
                memcpy(monKey, tok1, l1);
                monKey[l1] = 0;
            }
            while (*p == ' ') p++;
            char *pe = p;
            while (*pe && *pe != '\r' && *pe != '\n') pe++;
            size_t pl = (size_t)(pe - p);
            if (pl > 0 && pl < sizeof(payload)) {
                memcpy(payload, p, pl);
                payload[pl] = 0;
            }
            if (monKey[0] && payload[0] && g_cb) g_cb("SYNC_MON", fromIp, monKey, 0, payload);
        } else if (strncmp(buf, "MONITORINPUT/1 HELLO", 20) == 0) {
            // HELLO <端口> [版本]
            unsigned int port = 0;
            char *p2 = buf + 20;
            while (*p2 == ' ') p2++;
            port = (unsigned int)strtoul(p2, NULL, 16);

            char *p3 = p2;
            while (*p3 && *p3 != ' ') p3++;
            while (*p3 == ' ') p3++;
            char *pe = p3;
            while (*pe && *pe != ' ' && *pe != '\r' && *pe != '\n') pe++;
            size_t vn = (size_t)(pe - p3);
            if (vn > 0 && vn < sizeof(g_peerVer)) {
                memcpy(g_peerVer, p3, vn);
                g_peerVer[vn] = 0;
            } else {
                g_peerVer[0] = 0;
            }

            if (g_cb) g_cb("HELLO", fromIp, "", port, "");

            // 回一条，让对方也能记住我（2 秒内只回一次，避免两边互相刷）
            DWORD now = GetTickCount();
            if (now - g_lastReply > 2000) {
                g_lastReply = now;
                Sleep(60);
                Link_SendHello();
            }
        }
    }
    return 0;
}

BOOL Link_Start(int port, LinkCallback cb) {
    if (g_thread) return TRUE;
    if (port <= 0 || port > 65535) port = LINK_DEFAULT_PORT;
    g_port = port;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return FALSE;

    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { WSACleanup(); return FALSE; }

    BOOL yes = TRUE;
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, (const char *)&yes, sizeof(yes));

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

    resolveLocalIp();

    g_cb = cb;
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
