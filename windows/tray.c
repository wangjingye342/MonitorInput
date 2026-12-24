// ============================================================
//  MonitorInputSwitcher - 显示器输入源切换托盘工具
//  纯 Win32 / DDC-CI (VCP 0x60)，无运行时依赖，单文件 exe
//  编译: gcc -O2 -s -mwindows -o MonitorInput.exe tray.c -luser32 -lshell32 -lgdi32 -ladvapi32
// ============================================================
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include "popup.h"
#include "renamebox.h"
#include "display.h"
#include "hdr.h"
#include "link.h"
#include "imageclip.h"
#include "cliphud.h"
#include "../shared/wire.h"
#include "update.h"
#include "settings.h"

#define APP_TITLE       L"MonitorInput"
#define APP_VERSION     "2.6.2"  // 联动报文里互报，方便确认对面装的是哪版
#define APP_REG_NAME    L"MonitorInputSwitcher"
#define WM_TRAY         (WM_APP + 1)
#define WM_DONE         (WM_APP + 2)
#define WM_SETTLED      (WM_APP + 3)
// 外部触发：向本程序窗口 PostMessage(WM_SWITCH_REQ, 输入源代码, 0) 即可切换
#define WM_SWITCH_REQ        (WM_APP + 5)
#define WM_UPDATE_READY      (WM_APP + 6)   // 发现同目录下有待替换的新版本
#define WM_CMD               (WM_APP + 7)   // 外部按 id 触发一个菜单动作（--cmd）
#define WM_ONLINE_CHECK_DONE (WM_APP + 8)   // 联网检查更新完成 (wp=1成功/0失败)
#define WM_ONLINE_DL_DONE    (WM_APP + 9)   // 联网下载更新完成 (wp=1成功/0失败)
#define WM_SYNC_APPLY        (WM_APP + 10)  // 收到对端名称同步，切回主线程写配置并刷新
#define WM_SHOW_EXISTING     (WM_APP + 11)  // 重复点击程序图标时唤醒已有实例并补回托盘图标
#define TIMER_TRAY_RETRY     1

typedef struct {
    int   isMon;          // 1 = SYNC_MON, 0 = SYNC_INPUT
    WCHAR monKey[32];
    DWORD port;
    WCHAR title[64];
    WCHAR shortName[32];
} SYNC_OP;
static SYNC_OP g_syncQ[8];
static int     g_syncCount = 0;

#define ID_INPUT_BASE   1000
#define ID_PREV         2001
#define ID_RESCAN       2002
#define ID_AUTOSTART    2003
#define ID_ABOUT        2004


// 设置窗口里的动作 id
#define SID_RENAME_MON   100   // + 显示器下标
#define SID_SELF         200   // + 显示器下标
#define SID_AUTOSTART    400
#define SID_SHARED 410
#define SID_HIDE 412
#define SID_RESET 413
#define SID_IMAGE_SYNC 415
#define SID_CLIP_LIMIT 416
#define SID_TEXT_SYNC  417
#define SID_FILES_SYNC 418
#define SID_LINK         401
#define SID_EDITCFG      403
#define SID_UPDATE       404
#define SID_ABOUT        405
#define SID_LOG          406   // 打开调试日志
#define SID_RENAME_ITEM  500

// ---------------- DDC/CI ----------------
typedef struct { HANDLE h; WCHAR desc[128]; } PHYSICAL_MONITOR;

typedef BOOL (WINAPI *PFN_GetNumMons)(HMONITOR, LPDWORD);
typedef BOOL (WINAPI *PFN_GetMons)(HMONITOR, DWORD, PHYSICAL_MONITOR*);
typedef BOOL (WINAPI *PFN_DestroyMons)(DWORD, PHYSICAL_MONITOR*);
typedef BOOL (WINAPI *PFN_GetVCP)(HANDLE, BYTE, LPDWORD, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_SetVCP)(HANDLE, BYTE, DWORD);

static PFN_GetNumMons  pGetNumMons;
static PFN_GetMons     pGetMons;
static PFN_DestroyMons pDestroyMons;
static PFN_GetVCP      pGetVCP;
static PFN_SetVCP      pSetVCP;

static PHYSICAL_MONITOR g_pms[8];
static DWORD  g_pmsCount = 0;
static HANDLE g_hMon = NULL;
static int    g_hMonIdx = -1;          // g_hMon 对应 g_mons 的下标

// ---------------- 显示器列表与配置 ----------------
typedef struct { DWORD code; WCHAR label[48]; WCHAR shortName[24]; } INPUT_ITEM;

typedef struct {
    WCHAR key[32];      // 型号码：DeviceID "MONITOR\XXXX\{...}\0000" 里的 XXXX
    WCHAR name[64];     // 面板上显示的名字
    WCHAR devName[64];  // \\.\DISPLAYn，显示拓扑操作用
    HMONITOR hmon;
    RECT  rc;
    BOOL  isHidden;     // TRUE = 已挂起或当前未激活（画面在别的设备上），通过联动代切
} MON_INFO;

typedef struct {
    WCHAR key[32];      // 配置段名
    WCHAR name[64];     // 段里的 name=
    DWORD selfPort;     // 段里的 self=：本机接在哪路输入
    BOOL  hasSelf;
    INPUT_ITEM items[8];
    int itemCount;
} MON_CFG;

static MON_INFO g_mons[8];
static int      g_monTotal = 0;
static int      g_monSel   = 0;        // 当前操作的显示器

static INPUT_ITEM g_defItems[8];       // [*] 段的默认输入源
static int        g_defCount = 0;
static MON_CFG    g_cfgs[8];           // 每台显示器各自的段
static int        g_cfgCount = 0;

static WCHAR  g_monDesc[128] = L"";
static WCHAR  g_devName[64] = L"";
static WCHAR  g_monitorMatch[64] = L"";

static POINT  g_anchor = {0, 0};       // 面板锚点（首次点击时的光标位置）
static BOOL   g_hasAnchor = FALSE;     // 为 TRUE 时重开面板沿用 g_anchor

static BOOL   g_autoHide = TRUE;       // 是否在对端占用时临时复制桌面
static int    g_linkPort = LINK_DEFAULT_PORT;   // 联动 UDP 端口
static DWORD  g_defSelf = 0;           // [*] 段的 self=
static BOOL   g_hasDefSelf = FALSE;
static DWORD  g_peerSelfPort = 0;      // 配对设备接在哪一路（0 = 未知）
static BOOL   g_linkOn = TRUE;         // 联动开关
static WCHAR  g_updateSkip[MAX_PATH] = L"";   // 用户已经拒绝过的新版，不再重复问
static DWORD  g_hiddenSelfPort = 0;    // 挂起时本机端口，联动恢复时用来判断对方是否切回了本机
static WCHAR  g_hiddenKey[32] = L"";   // 挂起的那台显示器的型号码（多显示器下精准匹配）
static WCHAR  g_pendingKey[32] = L"";  // 定向切换目标型号码（空串表示本地操作 g_monSel）
static BOOL   g_pendingIsRemote = FALSE;

// 在线自动更新状态：0=空闲 1=检查中 2=发现新版 3=下载中
static int              g_onlineState = 0;
static BOOL             g_onlineManual = FALSE;
static UpdateOnlineInfo g_onlineInfo;
static WCHAR            g_onlineDlPath[MAX_PATH] = L"";
static char             g_onlineSkipVer[32] = "";

static HWND   g_hwnd;
static HICON  g_icon;
static UINT   g_msgTaskbarCreated = 0;
static HINSTANCE g_hinst;
static HANDLE g_evtWork;
static CRITICAL_SECTION g_cs;
static volatile LONG g_pending = -1;   // -1 = 无待处理请求
static volatile LONG g_rescan  = 0;

static DWORD g_cur = 0;
static BOOL  g_curOk = FALSE;
static int   g_curMon = -1;    // g_cur 是哪台显示器的读数（切换显示器时不能混用）
static WCHAR g_curDev[64] = L"";   // 上面那个下标对应的输出名，摘屏后下标会错位，用它才稳
static DWORD g_prev = 0;
static BOOL  g_hasPrev = FALSE;
static int   g_prevMon = -1;
static WCHAR g_prevDev[64] = L"";
static int   g_darkTicks = 0;      // 连续确认对端占用的次数，负值用于失败后退避

static WCHAR sharedKey[32];
static char pairingCode[21], autoIdentity[65], peerPin[65];
static volatile LONG peerActive, restoreRequest, pauseHide, g_idleReports;
static volatile LONG peerGeneration;
static volatile LONG awaiting, awaitingAt;
static WCHAR popupKey[32];
static DWORD popupCodes[8];
#define WM_NOTICE (WM_APP+12)
static void notice(const WCHAR *msg) {
    if(g_hwnd) PostMessageW(g_hwnd,WM_NOTICE,0,(LPARAM)msg);

}

static WCHAR g_exePath[MAX_PATH];

// ---------------- 可选调试日志（同目录放一个 debug.on 文件即开启） ----------------
static BOOL  g_logOn = FALSE;
static char  g_logPath[MAX_PATH];

static void dbglog(const char *fmt, ...) {
    if (!g_logOn) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    FILE *fp = fopen(g_logPath, "a");
    if (!fp) return;
    fprintf(fp, "[%8lu] %s\n", GetTickCount(), buf);
    fclose(fp);
}

static int itemsFor(int monIdx, INPUT_ITEM **out);   // 前置声明，定义在下面
static int findMonitorByKey(const WCHAR *key);
static void saveSelfPort(const WCHAR *key, DWORD port);
static BOOL loadSelfPort(const WCHAR *key, DWORD *out);
static void loadConfig(void);
static void nameMonitors(void);
static void showMenu(void);
static void refreshSettings(void);
static void onSettingsAction(int id, int index);
static void showAbout(void);
static void openDebugLog(void);
static void checkUpdateQuietly(void);
static void promptUpdate(void);
static BOOL addTrayIcon(void);
static void ensureTrayIcon(void);

static const WCHAR *labelOf(DWORD code) {
    INPUT_ITEM *its = NULL;
    int n = itemsFor(g_monSel, &its);
    for (int i = 0; i < n; i++) if (its[i].code == code) return its[i].label;
    static WCHAR tmp[32];
    swprintf(tmp, 32, L"0x%02lX", code);
    return tmp;
}

// ---------------- 显示器枚举与句柄管理 ----------------

// 从 DeviceID 里抠出型号码：MONITOR\LHC907D\{4d36...}\0008 -> LHC907D
static void keyFromDeviceId(const WCHAR *devId, WCHAR *out, int cap) {
    out[0] = 0;
    const WCHAR *p1 = wcschr(devId, L'\\');
    if (!p1) return;
    p1++;
    const WCHAR *p2 = wcschr(p1, L'\\');
    size_t len = p2 ? (size_t)(p2 - p1) : wcslen(p1);
    if (len == 0) return;
    if (len > (size_t)cap - 1) len = (size_t)cap - 1;
    wcsncpy(out, p1, len);
    out[len] = 0;
}

static BOOL CALLBACK monScanCB(HMONITOR h, HDC dc, LPRECT r, LPARAM p) {
    (void)dc; (void)r; (void)p;
    if (g_monTotal >= 8) return TRUE;

    MON_INFO *m = &g_mons[g_monTotal];
    ZeroMemory(m, sizeof(*m));
    m->hmon = h;

    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(h, (LPMONITORINFO)&mi)) {
        m->rc = mi.rcMonitor;
        wcsncpy(m->devName, mi.szDevice, 63);
        m->devName[63] = 0;
        DISPLAY_DEVICEW dd;
        dd.cb = sizeof(dd);
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0))
            keyFromDeviceId(dd.DeviceID, m->key, 32);
        // A clone exposes one logical monitor. Device index 0 may be the
        // shared sink even though the desktop belongs to the independent one.
        Disp_CloneLocal(mi.szDevice,m->key);
    }
    g_monTotal++;
    return TRUE;
}

// 按屏幕位置排序：先左后上，保证"显示器 1"始终是同一个，不会因为枚举顺序变化而乱
static void sortMonitors(void) {
    for (int i = 0; i < g_monTotal; i++) {
        for (int j = i + 1; j < g_monTotal; j++) {
            BOOL swap = (g_mons[j].rc.left < g_mons[i].rc.left) ||
                        (g_mons[j].rc.left == g_mons[i].rc.left &&
                         g_mons[j].rc.top  < g_mons[i].rc.top);
            if (swap) { MON_INFO t = g_mons[i]; g_mons[i] = g_mons[j]; g_mons[j] = t; }
        }
    }
}

static MON_CFG *findCfg(const WCHAR *key) {
    if (!key || !key[0]) return NULL;
    for (int i = 0; i < g_cfgCount; i++)
        if (!_wcsicmp(g_cfgs[i].key, key)) return &g_cfgs[i];
    return NULL;
}

static void nameMonitors(void) {
    for (int i = 0; i < g_monTotal; i++) {
        MON_CFG *c = findCfg(g_mons[i].key);
        if (c && c->name[0]) {
            wcsncpy(g_mons[i].name, c->name, 63);
            g_mons[i].name[63] = 0;
        } else {
            swprintf(g_mons[i].name, 64, L"显示器 %d", i + 1);
        }
    }
}

static void scanMonitors(void) {
    // Repeat after hotplug: the first enumeration during logon can be partial.
    Disp_Reconcile();
    if(!Disp_Pending()) {
        g_hiddenKey[0]=0;
        g_hiddenSelfPort=0;
    } else Disp_ReadHiddenKey(g_hiddenKey);
    EnterCriticalSection(&g_cs);
    WCHAR prevKey[32] = L"";
    if (g_monSel >= 0 && g_monSel < g_monTotal && g_mons[g_monSel].key[0]) {
        wcsncpy(prevKey, g_mons[g_monSel].key, 31);
        prevKey[31] = 0;
    }
    g_monTotal = 0;
    EnumDisplayMonitors(NULL, NULL, monScanCB, 0);
    sortMonitors();

    // 把物理已连接但当前未激活/已挂起（画面在 Mac 等对端设备上）的显示器也保留进列表，
    // 这样在 Windows 上仍能点选它，并通过局域网联动让对端切回 Windows。
    WCHAR attached[8][32];
    int an = Disp_ListAttachedKeys(attached, 8);
    for (int i = 0; i < an && g_monTotal < 8; i++) {
        if (!attached[i][0] || findMonitorByKey(attached[i]) >= 0) continue;
        MON_INFO *m = &g_mons[g_monTotal++];
        ZeroMemory(m, sizeof(*m));
        wcsncpy(m->key, attached[i], 31);
        m->key[31] = 0;
        m->isHidden = TRUE;
    }
    if (g_hiddenKey[0] && findMonitorByKey(g_hiddenKey) < 0 && g_monTotal < 8) {
        MON_INFO *m = &g_mons[g_monTotal++];
        ZeroMemory(m, sizeof(*m));
        wcsncpy(m->key, g_hiddenKey, 31);
        m->key[31] = 0;
        m->isHidden = TRUE;
    }

    if(Disp_IsClone()) {
        int idx=findMonitorByKey(g_hiddenKey);
        if(idx>=0)g_mons[idx].isHidden=TRUE;
    }
    nameMonitors();
    if (prevKey[0]) {
        int idx = findMonitorByKey(prevKey);
        if (idx >= 0) g_monSel = idx;
    }
    if (g_monSel >= g_monTotal) g_monSel = 0;
    LeaveCriticalSection(&g_cs);
}

// 每台显示器各自的输入源列表；没单独配置就用 [*] 默认段
static int itemsFor(int monIdx, INPUT_ITEM **out) {
    if (monIdx >= 0 && monIdx < g_monTotal) {
        MON_CFG *c = findCfg(g_mons[monIdx].key);
        if (c && c->itemCount > 0) { *out = c->items; return c->itemCount; }
    }
    *out = g_defItems;
    return g_defCount;
}

// 端口名里是否含某个词（大小写不敏感）
static BOOL labelHas(int monIdx, DWORD code, const WCHAR *needle) {
    INPUT_ITEM *its = NULL;
    int n = itemsFor(monIdx, &its);
    for (int i = 0; i < n; i++) {
        if (its[i].code != code) continue;
        const WCHAR *p = its[i].label;
        size_t nl = wcslen(needle);
        for (; *p; p++) if (_wcsnicmp(p, needle, nl) == 0) return TRUE;
        return FALSE;
    }
    return FALSE;
}

// 按名字找一路端口，优先小编码（HDMI 1 在 HDMI 2 前面）
static DWORD portByName(int monIdx, const WCHAR *needle) {
    INPUT_ITEM *its = NULL;
    int n = itemsFor(monIdx, &its);
    DWORD best = 0;
    for (int i = 0; i < n; i++) {
        const WCHAR *p = its[i].label;
        size_t nl = wcslen(needle);
        BOOL hit = FALSE;
        for (; *p; p++) if (_wcsnicmp(p, needle, nl) == 0) { hit = TRUE; break; }
        if (!hit) continue;
        if (best && best != its[i].code) return 0;
        best = its[i].code;
    }
    return best;
}

static int outputTechFor(int monIdx) {
    if (monIdx < 0 || monIdx >= g_monTotal) return -1;
    int tech = g_mons[monIdx].devName[0] ? Disp_OutputTech(g_mons[monIdx].devName) : -1;
    if (tech < 0 && g_mons[monIdx].key[0]) tech = Disp_OutputTechByKey(g_mons[monIdx].key);
    return tech;
}

// 这台屏在 Windows 上是插在哪种接口上。
// 只问系统拓扑，不碰 DDC——所以屏幕被切到别的设备之后照样查得到。
// 返回 0 表示判断不出来。
static DWORD techPortHint(int monIdx) {
    if (monIdx < 0 || monIdx >= g_monTotal) return 0;
    int tech = outputTechFor(monIdx);
    if (tech < 0) return 0;

    if (tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL ||
        tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED) {
        DWORD p = portByName(monIdx, L"DisplayPort");
        if (!p) p = portByName(monIdx, L"DP");
        return p;
    }
    if (tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI) {
        DWORD p = portByName(monIdx, L"HDMI");
        return p;
    }
    return 0;
}

// 存下来的本机端口和实际插的线对不对得上。
// 只在"明显矛盾"时返回 FALSE，别把用户自己填的值误判掉：
//   DP 线却记成 HDMI，或者 HDMI 线却记成 DP / USB-C。
static BOOL portMatchesTech(int monIdx, DWORD port) {
    if (!port) return FALSE;
    int tech = outputTechFor(monIdx);
    if (tech < 0) return TRUE;                 // 查不到就不下结论

    if (tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI)
        return !(labelHas(monIdx, port, L"DP") || labelHas(monIdx, port, L"DisplayPort") ||
                 labelHas(monIdx, port, L"USB-C") || labelHas(monIdx, port, L"Type-C"));

    if (tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL ||
        tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED)
        return !labelHas(monIdx, port, L"HDMI");

    return TRUE;
}

// 本机接在哪一路输入：配置 self= > 自动识别的注册表值 > 接口类型推断 > 挂起记录 > [*] 的 self=
static DWORD selfPortFor(int monIdx) {
    if (monIdx >= 0 && monIdx < g_monTotal) {
        MON_CFG *c = findCfg(g_mons[monIdx].key);
        if (c && c->hasSelf) return c->selfPort;   // 手动指定，最高优先级

        DWORD v = 0;
        BOOL have = loadSelfPort(g_mons[monIdx].key, &v) && v != 0;
        if (have && !portMatchesTech(monIdx, v)) {
            // 记的和实际插的线对不上——多半是以前 DDC 读不到时留下的旧值
            dbglog("本机端口 0x%02lX 与接口类型矛盾，改用拓扑推断", v);
            have = FALSE;
        }
        if (have) return v;

        DWORD hint = techPortHint(monIdx);
        if (hint) return hint;

        if (g_hiddenSelfPort && g_hiddenKey[0] && !_wcsicmp(g_hiddenKey, g_mons[monIdx].key))
            return g_hiddenSelfPort;
    }
    return g_hasDefSelf ? g_defSelf : 0;
}

static void releaseMonitor(void) {
    if (g_pmsCount > 0 && pDestroyMons) pDestroyMons(g_pmsCount, g_pms);
    g_pmsCount = 0;
    g_hMon = NULL;
    g_hMonIdx = -1;
}

// 按型号码（如 LHC907D）在当前活动显示器里查找下标，未找到返回 -1
static int findMonitorByKey(const WCHAR *key) {
    if (!key || !key[0]) return -1;
    for (int i = 0; i < g_monTotal; i++) {
        if (g_mons[i].key[0] && !_wcsicmp(g_mons[i].key, key)) return i;
    }
    return -1;
}

// 打开指定下标显示器的 DDC 句柄。只挑能读 VCP 0x60 的那一路，
// 避免拿到显卡上一个"哑"物理显示器。
static BOOL openMonitorAt(int idx) {
    if (g_hMon && g_hMonIdx == idx) return TRUE;
    releaseMonitor();

    if (!pGetVCP || idx < 0 || idx >= g_monTotal || g_mons[idx].isHidden || !g_mons[idx].hmon) return FALSE;

    HMONITOR hm = g_mons[idx].hmon;
    DWORD n = 0;
    if (!pGetNumMons(hm, &n) || n != 1) return FALSE;

    PHYSICAL_MONITOR tmp[8];
    DWORD cnt = n > 8 ? 8 : n;
    if (!pGetMons(hm, cnt, tmp)) return FALSE;

    DWORD pick = (DWORD)-1;
    for (DWORD k = 0; k < cnt; k++) {
        DWORD cur = 0, maxv = 0, type = 0;
        if (!pGetVCP(tmp[k].h, 0x60, &type, &cur, &maxv)) continue;
        pick = k;
        break;
    }
    if (pick == (DWORD)-1) { pDestroyMons(cnt, tmp); return FALSE; }

    memcpy(g_pms, tmp, sizeof(PHYSICAL_MONITOR) * cnt);
    g_pmsCount = cnt;
    g_hMon = tmp[pick].h;
    g_hMonIdx = idx;
    wcsncpy(g_monDesc, tmp[pick].desc, 127); g_monDesc[127] = 0;
    wcsncpy(g_devName, g_mons[idx].key, 63); g_devName[63] = 0;
    return TRUE;
}

static BOOL openSelected(void) {
    return openMonitorAt(g_monSel);
}

// 读当前选中显示器的输入源，带短重试
static BOOL readSelected(DWORD *out) {
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt) Sleep(350);
        if (!openSelected()) continue;
        DWORD maxv = 0, type = 0, cur = 0;
        if (pGetVCP(g_hMon, 0x60, &type, &cur, &maxv)) { *out = cur; return TRUE; }
        releaseMonitor();      // 句柄失效，重建后再试
    }
    return FALSE;
}

// ---------------- 工作线程 ----------------
static void updateTooltip(void) {
    if (!g_hwnd) return;
    WCHAR tip[128];
    EnterCriticalSection(&g_cs);
    BOOL ok = g_curOk; DWORD cur = g_cur;
    LeaveCriticalSection(&g_cs);

    if (ok) swprintf(tip, 128, L"%s：%s", APP_TITLE, labelOf(cur));
    else    swprintf(tip, 128, L"%s：显示器未响应", APP_TITLE);

    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    wcsncpy(nid.szTip, tip, 127);
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        // 托盘图标丢失（如 Explorer 重启或显示拓扑切换后）时自动补注册
        if (addTrayIcon()) {
            KillTimer(g_hwnd, TIMER_TRAY_RETRY);
            Shell_NotifyIconW(NIM_MODIFY, &nid);
            dbglog("托盘图标丢失，已自动重建");
        }
    }
}

static int uniqueMonitor(const WCHAR *key) {
    int i=findMonitorByKey(key);
    if(i<0)return -1;
    for(int j=i+1;j<g_monTotal;j++)if(!_wcsicmp(key,g_mons[j].key))return -1;
    return i;
}

static BOOL knownInput(int i,DWORD code) {
    INPUT_ITEM *items=NULL;
    int n=itemsFor(i,&items);
    for(int j=0;j<n;j++) if(code && items[j].code==code)return TRUE;
    return FALSE;
}

static BOOL sharedAt(int i) {
    return g_linkOn && i>=0 && i==uniqueMonitor(sharedKey);
}

static BOOL peerInput(int i,DWORD value) {
    return value && sharedAt(i) && Link_Online() && peerActive && value==g_peerSelfPort;
}

static void pauseClipboard(void);

static void configureLink(void) {
    pauseClipboard();
    char key[64]="";
    if(g_linkOn) WideCharToMultiByte(CP_UTF8,0,sharedKey,-1,key,64,NULL,NULL);
    Link_Configure(pairingCode,key);
    InterlockedExchange(&peerActive,0);
    InterlockedExchange(&g_idleReports,0);
    InterlockedExchange(&awaiting,0);
    g_peerSelfPort=0;
    int i=uniqueMonitor(sharedKey);
    Link_SetSelfPort(i<0?0:selfPortFor(i));
    Link_SendHello();
}

// A known peer port is not a safe value to learn, even while its owner
// is starting up and not yet advertising an active input.
static BOOL peerPortValue(int i,DWORD value) {
    return value && sharedAt(i) && value==g_peerSelfPort;
}

static BOOL restoreDesktop(void) {
    releaseMonitor();
    if(Disp_Pending() && !Disp_Restore() && (Disp_IsClone() || !Disp_RecoverIfNeeded()))return FALSE;
    if(*g_hiddenKey) Hdr_Tick(g_hiddenKey,HDR_RETURNING);
    g_hiddenSelfPort=0;
    g_hiddenKey[0]=0;
    g_darkTicks=0;
    InterlockedExchange(&g_idleReports,0);
    InterlockedExchange(&g_rescan,0);
    scanMonitors();
    return TRUE;
}

// A fresh read is the first choice. Re-enumerate if the display driver is
// still waking up. The original index is not a safe identity after a rescan.
static BOOL readForSwitch(const WCHAR *key,int *idx,DWORD *before) {
    for(int attempt=0;attempt<3;attempt++) {
        releaseMonitor();
        if(attempt) {
            Sleep(300);
            InterlockedExchange(&g_rescan,0);
            scanMonitors();
        }
        *idx=uniqueMonitor(key);
        if(*idx<0)return FALSE;
        if(g_mons[*idx].isHidden) {
            if(Disp_IsClone())return FALSE;
            continue; // The display may not have been enumerated after wake.
        }
        DWORD max=0,type=0;
        if(openMonitorAt(*idx) && pGetVCP(g_hMon,0x60,&type,before,&max) && *before && !g_rescan)
            return TRUE;
    }
    releaseMonitor();
    return FALSE;
}

static void requestInput(const WCHAR *key,DWORD want,BOOL remote,BOOL *didSwitch) {
    int i=uniqueMonitor(key);
    if(i<0 || !knownInput(i,want)) {
        if(!remote)notice(L"目标显示器或输入源无法唯一确定，请重新选择。");
        return;
    }
    BOOL shared=sharedAt(i);
    DWORD self=selfPortFor(i);
    if(remote && (!shared || !Link_Online() || want!=g_peerSelfPort || self==want))return;
    char model[64]="";
    WideCharToMultiByte(CP_UTF8,0,key,-1,model,64,NULL,NULL);
    BOOL returning=shared && self && want==self && want!=g_peerSelfPort;
    BOOL ownedClone=shared && Disp_IsClone() && !_wcsicmp(key,g_hiddenKey);
    // Two physical outputs share a single handle in clone mode. Recover
    // only our own snapshot, then locate the exact monitor again.
    if(ownedClone && !(returning && peerInput(i,g_peerSelfPort))) {
        if(!restoreDesktop()) {
            if(!remote)notice(L"无法解除临时复制，请在 Windows 显示设置中恢复扩展。");
            return;
        }
        Sleep(350);
    }
    DWORD before=0;
    BOOL readable=readForSwitch(key,&i,&before);
    if(i<0 || !knownInput(i,want) || (shared && !sharedAt(i))) {
        if(!remote)notice(L"显示器连接发生变化，请重新选择。");
        return;
    }
    self=selfPortFor(i);
    returning=shared && self && want==self && want!=g_peerSelfPort;
    if(remote && (!Link_Online() || want!=g_peerSelfPort || self==want))return;

    if(readable && before==want) {
        if(remote) Link_SendRestore(model,want);
        return;
    }
    if(!readable || (returning && peerInput(i,before))) {
        if(remote)return; // never bounce a request back to its sender
        if(returning && peerInput(i,g_peerSelfPort)) {
            if(Link_SendSwitch(model,want)) {
                Hdr_Tick(key,HDR_RETURNING);
                InterlockedExchange(&awaitingAt,(LONG)GetTickCount());
                InterlockedExchange(&awaiting,want);
                dbglog("Requested return %s to %02lX from active peer",model,want);
            } else notice(L"对端正在使用共享屏，但切回请求发送失败。");
        } else if(returning && !Link_Online()) {
            notice(L"本机无法读取共享屏，且对端当前离线。");
        } else if(!self && shared) {
            notice(L"无法读取共享屏，请在显示器设置中指定本机端口。");
        } else {
            notice(L"本机无法读取此屏的 DDC/CI，请检查显示器连接或重新扫描。");
        }
        return;
    }
    if(!self && knownInput(i,before) && !peerPortValue(i,before) &&
       !(findCfg(key) && findCfg(key)->hasSelf)) {
        self=before;
        saveSelfPort(key,self);
    }
    if(shared && self && before==self) Hdr_Tick(key,HDR_LEAVING);
    if(g_rescan || uniqueMonitor(key)!=i || (shared && !sharedAt(i))) {
        if(!remote)notice(L"显示器连接发生变化，请重新选择。");
        return;
    }
    BOOL wrote=pSetVCP(g_hMon,0x60,want);
    Sleep(1200);
    DWORD after=0,maximum=0,type=0;
    BOOL ok=pGetVCP(g_hMon,0x60,&type,&after,&maximum);
    *didSwitch=(ok && after==want) || (wrote && !ok);
    dbglog("DDC %s from=%02lX to=%02lX write=%d read=%d after=%02lX",model,before,want,wrote,ok,after);
    if(!*didSwitch)notice(L"本机已读取显示器，但未能切换输入源。");
    if(*didSwitch && shared && sharedAt(i)) {
        Hdr_Tick(key,want==self ? HDR_RETURNING : HDR_AWAY);
        Link_SetActive(FALSE);
        Link_SendRestore(model,want);
        Link_SendHello();
    }
    releaseMonitor();
}

// Keep the physical handle and desktop operations on this thread.
static DWORD WINAPI workerProc(LPVOID unused) {
    (void)unused;
    int ticks = 0;
    for (;;) {
        WaitForSingleObject(g_evtWork, 4000);
        BOOL requested=InterlockedExchange(&restoreRequest,0);
        // Fall back to fresh peer heartbeats if the RESTORE datagram was lost.
        BOOL idle=Link_Online() && !peerActive && g_idleReports>=3;
        BOOL releaseClone=Disp_IsClone() && (idle || !g_linkOn || !g_autoHide || _wcsicmp(sharedKey,g_hiddenKey));
        static DWORD failedRestoreAt=0;
        if(requested || (releaseClone && (!failedRestoreAt || GetTickCount()-failedRestoreAt>60000))) {
            g_darkTicks=0;InterlockedExchange(&peerActive,0);
            if(restoreDesktop()) {
                failedRestoreAt=0;
            } else {
                if(!failedRestoreAt || requested)notice(L"无法恢复原布局，请在 Windows 显示设置中选择扩展。");
                failedRestoreAt=GetTickCount();
            }
        }
        if(awaiting && GetTickCount()-(DWORD)awaitingAt > 15000) {
            InterlockedExchange(&awaiting,0);
            notice(L"未确认切换，请检查共享屏、对端和本机端口。");
        }

        if (InterlockedExchange(&g_rescan, 0)) {
            g_darkTicks=0;
            releaseMonitor();
            scanMonitors();
            Link_SetActive(FALSE);
        }

        LONG pend = -1;
        WCHAR pendKey[32] = L"";
        BOOL pendRemote = FALSE;
        EnterCriticalSection(&g_cs);
        if (g_pending >= 0) {
            pend = g_pending;
            g_pending = -1;
            wcsncpy(pendKey, g_pendingKey, 31);
            pendKey[31] = 0;
            g_pendingKey[0] = 0;
            pendRemote = g_pendingIsRemote;
            g_pendingIsRemote = FALSE;
        }
        LeaveCriticalSection(&g_cs);

        BOOL didSwitch=FALSE;
        if(pend>=0 && *pendKey) {
            EnterCriticalSection(&g_cs);
            if(g_curOk && uniqueMonitor(pendKey)==g_monSel) {
                g_prev=g_cur;g_hasPrev=TRUE;
                g_prevMon=g_curMon;
                wcsncpy(g_prevDev,g_curDev,63);g_prevDev[63]=0;
            }
            LeaveCriticalSection(&g_cs);
            requestInput(pendKey,(DWORD)pend,pendRemote,&didSwitch);
        }
        DWORD cur = 0;
        int reading=g_monSel;
        BOOL ok = readSelected(&cur);
        if(reading!=g_monSel || g_rescan) {releaseMonitor();continue;}

        if (didSwitch && uniqueMonitor(pendKey)==g_monSel) dbglog("切换后回读 ok=%d 值=0x%02lX", ok, cur);

        // Some panels expose the active input over DDC on both cables.
        // Never learn the remote port as our own while the peer owns it.
        if (ok && !didSwitch && !peerPortValue(reading,cur) && knownInput(reading,cur) &&
            g_monSel >= 0 && g_monSel < g_monTotal && g_mons[g_monSel].key[0]) {
            MON_CFG *c = findCfg(g_mons[g_monSel].key);
            DWORD known = 0;
            BOOL have = loadSelfPort(g_mons[g_monSel].key, &known);
            // On startup the first peer heartbeat can arrive after a DDC
            // read. Keep a known local port while waiting for that heartbeat.
            BOOL keepLocalPort=sharedAt(reading) && have && known && !peerPortValue(reading,known);
            if (!keepLocalPort && !(c && c->hasSelf) && (!have || known != cur)) {
                saveSelfPort(g_mons[g_monSel].key, cur);
                dbglog("识别本机端口 0x%02lX（显示器 %d，原记录 0x%02lX）",
                       cur, g_monSel + 1, have ? known : 0);
            }
        }

        // Probe the binding independently, even while the user views a private screen.
        int si=uniqueMonitor(sharedKey);
        BOOL accessible=FALSE;
        DWORD input=0;
        if(si>=0 && g_linkOn) {
            if(reading==si) {accessible=ok;input=cur;}
            else if(!g_mons[si].isHidden && openMonitorAt(si)) {
                DWORD type=0,maxv=0;
                accessible=pGetVCP(g_hMon,0x60,&type,&input,&maxv);
                releaseMonitor();
            }
            DWORD local=selfPortFor(si);
            if(accessible && !didSwitch && !peerPortValue(si,input) && knownInput(si,input) && !local) {
                saveSelfPort(g_mons[si].key,input);
                local=input;
            }
            Link_SetSelfPort(local);
            BOOL here=accessible && local && input==local;
            Link_SetActive(here);
            BOOL away=peerInput(si,g_peerSelfPort) || Disp_IsClone();
            Hdr_Tick(g_mons[si].key,here && !Disp_IsClone() ? HDR_LOCAL :
                     (away ? HDR_AWAY : HDR_UNKNOWN));
            if(accessible && input==local)InterlockedExchange(&pauseHide,0);
            if(accessible && input && input==(DWORD)awaiting) {
                InterlockedExchange(&awaiting,0);
                notice(L"已确认共享屏切回本机。");
            }
            if(!g_autoHide || !peerInput(si,g_peerSelfPort) || awaiting || pauseHide ||
               (accessible && input!=g_peerSelfPort) || g_mons[si].isHidden || !local || local==g_peerSelfPort)
                g_darkTicks=0;
            else if(g_darkTicks<100)g_darkTicks++;
            if(g_darkTicks>=2 && Disp_Pending() && !Disp_IsClone()) {
                // A stale legacy file may outlive a partial logon enumeration.
                Disp_Reconcile();
                if(!Disp_Pending()) g_hiddenKey[0]=0;
            }
            if(g_monTotal>1 && g_darkTicks>=2 && !didSwitch && !Disp_Pending()) {
                WCHAR dev[64],key[32];
                wcscpy(dev,g_mons[si].devName);
                wcscpy(key,g_mons[si].key);
                releaseMonitor();
                if(!dev[0] || !sharedAt(si) || !peerInput(si,g_peerSelfPort) || !g_autoHide || g_rescan)continue;
                if(Disp_Clone(dev,key)) {
                    dbglog("已复制共享屏，保留本机屏幕模式");
                    wcscpy(g_hiddenKey,key);
                    g_hiddenSelfPort=local;
                    scanMonitors();
                    ok=FALSE;
                } else {
                    dbglog("复制共享屏失败，Windows 错误 %ld",Disp_LastError());
                    notice(L"未能复制共享屏，请检查两块屏幕的显示设置。");
                    g_darkTicks=-12; // do not repeatedly reconfigure an incompatible layout
                }
            }
        } else {
            g_darkTicks=0;
            Link_SetActive(FALSE);
        }

        EnterCriticalSection(&g_cs);
        g_curOk = ok && reading==g_monSel && !g_rescan;
        if (g_curOk) {
            g_cur = cur;
            g_curMon = g_monSel;
            if (g_monSel >= 0 && g_monSel < g_monTotal) {
                wcsncpy(g_curDev, g_mons[g_monSel].devName, 63);
                g_curDev[63] = 0;
            }
        }
        LeaveCriticalSection(&g_cs);

        // 每 6 次（约 30 秒）看一眼同目录有没有丢进来的新版本
        if (++ticks % 6 == 0) checkUpdateQuietly();

        if (g_hwnd) PostMessageW(g_hwnd, WM_DONE, 0, 0);
    }
    return 0;
}

// ---------------- 图标（用字形生成，自动适配深浅色任务栏） ----------------
static BOOL taskbarIsLight(void) {
    HKEY k;
    DWORD v = 1, sz = sizeof(v), t = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"SystemUsesLightTheme", NULL, &t, (LPBYTE)&v, &sz) != ERROR_SUCCESS)
            v = 1;
        RegCloseKey(k);
    }
    return v != 0;
}

static HICON buildIcon(int size) {
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC hdc = CreateCompatibleDC(NULL);
    void *bits = NULL;
    HBITMAP hbm = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm) { DeleteDC(hdc); return NULL; }
    HGDIOBJ oldBm = SelectObject(hdc, hbm);

    RECT r = {-4, -4, size + 4, size + 4};
    FillRect(hdc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(0, 0, 0));

    LOGFONTW lf;
    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = -(int)(size * 1.10);
    lf.lfWeight = FW_BOLD;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    wcscpy(lf.lfFaceName, L"Segoe UI Symbol");
    HFONT f = CreateFontIndirectW(&lf);
    HGDIOBJ oldF = SelectObject(hdc, f);

    // U+21C4 双向箭头
    DrawTextW(hdc, L"\x21C4", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(hdc, oldF);
    DeleteObject(f);
    GdiFlush();

    // 亮度 -> 预乘 alpha
    BOOL white = !taskbarIsLight();   // 深色任务栏用白色字形
    BYTE *px = (BYTE *)bits;
    for (int i = 0; i < size * size; i++) {
        int lum = (px[i*4] * 29 + px[i*4+1] * 150 + px[i*4+2] * 77) >> 8;
        int a = 255 - lum;
        if (a < 0) a = 0;
        BYTE c = white ? (BYTE)a : 0;
        px[i*4] = c; px[i*4+1] = c; px[i*4+2] = c; px[i*4+3] = (BYTE)a;
    }

    HBITMAP hMask = CreateBitmap(size, size, 1, 1, NULL);
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = hbm;
    ii.hbmMask = hMask;
    HICON ic = CreateIconIndirect(&ii);

    DeleteObject(hMask);
    SelectObject(hdc, oldBm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    return ic;
}

static BOOL addTrayIcon(void) {
    if (!g_hwnd) return FALSE;
    if (!g_icon) g_icon = buildIcon(32);
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_icon;
    swprintf(nid.szTip, 128, L"%s", APP_TITLE);
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) return FALSE;
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    return TRUE;
}

static void ensureTrayIcon(void) {
    if (!g_hwnd) return;
    if (!g_icon) g_icon = buildIcon(32);
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON;
    nid.hIcon = g_icon;
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        if (addTrayIcon()) {
            KillTimer(g_hwnd, TIMER_TRAY_RETRY);
            dbglog("托盘图标已重新注册");
        } else {
            SetTimer(g_hwnd, TIMER_TRAY_RETRY, 2000, NULL);
        }
    }
}

static void refreshIcon(void) {
    HICON ni = buildIcon(32);
    if (!ni) return;
    HICON old = g_icon;
    g_icon = ni;
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON;
    nid.hIcon = g_icon;
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        addTrayIcon();
    }
    if (old) DestroyIcon(old);
}

// ---------------- 开机自启 ----------------
static BOOL autostartEnabled(void) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return FALSE;
    WCHAR val[MAX_PATH * 2] = L"";
    DWORD sz = sizeof(val), t = 0;
    BOOL on = (RegQueryValueExW(k, APP_REG_NAME, NULL, &t, (LPBYTE)val, &sz) == ERROR_SUCCESS);
    RegCloseKey(k);
    return on;
}

static void setAutostart(BOOL on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        WCHAR cmd[MAX_PATH + 8];
        swprintf(cmd, MAX_PATH + 8, L"\"%s\"", g_exePath);
        RegSetValueExW(k, APP_REG_NAME, 0, REG_SZ, (const BYTE *)cmd,
                       (DWORD)((wcslen(cmd) + 1) * sizeof(WCHAR)));
    } else {
        RegDeleteValueW(k, APP_REG_NAME);
    }
    RegCloseKey(k);
}

// ---------------- 配置 ----------------
// 标准 MCCS 编码：多数显示器适用
static const char *STD_BODY =
    "0F=DisplayPort|DP\r\n"
    "11=HDMI 1|HDMI1\r\n"
    "12=HDMI 2|HDMI2\r\n"
    "10=DisplayPort 2|DP2\r\n";

// 实测过的机型，覆盖标准值
static const struct { const WCHAR *key; const char *body; } g_known[] = {
    { L"LHC907D",
      "10=DisplayPort|DP\r\n"
      "11=HDMI 1|HDMI1\r\n"
      "12=HDMI 2|HDMI2\r\n"
      "0F=USB-C|USB-C\r\n" },
};

static const char *bodyFor(const char *key) {
    for (int i = 0; i < (int)(sizeof(g_known) / sizeof(g_known[0])); i++) {
        char k[64] = "";
        WideCharToMultiByte(CP_UTF8, 0, g_known[i].key, -1, k, 64, NULL, NULL);
        if (!_stricmp(k, key)) return g_known[i].body;
    }
    return STD_BODY;
}

// 解析 "10=DisplayPort|DP" 这样的一行
static BOOL parseItemLine(const char *k, const char *v, INPUT_ITEM *dst) {
    if (!k || !v || !v[0]) return FALSE;
    char *endp = NULL;
    unsigned long code = strtoul(k, &endp, 16);
    if (!endp || *endp || endp == k || !code || code > 0xFF) return FALSE;
    ZeroMemory(dst,sizeof *dst);

    char buf[128];
    strncpy(buf, v, 127);
    buf[127] = 0;
    char *bar = strchr(buf, '|');
    const char *sh = NULL;
    if (bar) { *bar = 0; sh = bar + 1; }

    MultiByteToWideChar(CP_UTF8, 0, buf, -1, dst->label, 48);
    dst->label[47] = 0;
    if (sh && sh[0]) {
        MultiByteToWideChar(CP_UTF8, 0, sh, -1, dst->shortName, 24);
        dst->shortName[23] = 0;
    } else {
        wcsncpy(dst->shortName, dst->label, 23);
        dst->shortName[23] = 0;
    }
    dst->code = (DWORD)code;
    return TRUE;
}

// 把一段纯 "code=name|short" 文本解析进数组
static int parseBody(const char *text, INPUT_ITEM *dst, int cap) {
    int n = 0;
    char buf[1024];
    strncpy(buf, text, 1023);
    buf[1023] = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = 0;
            if (n < cap && parseItemLine(line, eq + 1, &dst[n])) n++;
        }
        if (!nl) break;
        line = nl + 1;
    }
    return n;
}

static void setDefaultItems(void) {
    g_defCount = parseBody(STD_BODY, g_defItems, 8);
}

static void writeDefaultConfig(const WCHAR *path) {
    char out[4096];
    out[0] = 0;
    strcat(out,
        "; MonitorInput —— 显示器输入源配置\r\n"
        ";\r\n"
        "; [*] 是所有显示器的默认值；每台显示器还可以有自己的段，段名是\r\n"
        "; DeviceID 里 MONITOR\\XXXX 的 XXXX（本文件已按检测结果生成好）。\r\n"
        ";\r\n"
        "; 每行格式：输入源代码(十六进制)=全名|短名\r\n"
        ";   全名用在面板顶部，短名显示在输入源按钮上（建议不超过 5 个字符）\r\n"
        ";   例如把 10 改成 10=Windows 主机|Win，切换时点「Win」就行，不用记端口\r\n"
        ";\r\n"
        "; name=   给显示器起个名字，会出现在面板的显示器选择条上\r\n"
        ";         （也可以直接在面板里点「重命名显示器」改）\r\n"
        "; self=   本机接在这块屏的哪一路输入（十六进制）。切到别的输入时，\r\n"
        ";         程序会让共享屏复制本机桌面，避免窗口跑到看不见的地方\r\n"
        ";         留空时会自动识别本机端口\r\n"
        ";\r\n"
        "; autohide=1  切走后自动复制桌面（默认 1）；0 = 关闭此行为\r\n"
        "; port=47823  局域网联动端口，需与 Mac 端一致\r\n"
        ";             联动：Mac 切回本机端口前会广播一个 UDP 包，\r\n"
        ";             本程序收到后恢复原来的扩展布局\r\n"
        ";             收不到就检查 Windows 防火墙有没有放通 UDP 47823\r\n"
        ";\r\n"
        "; 想改端口名（比如把 10 显示成「Windows 主机」）：\r\n"
        ";   设置里点「输入源名称」，或者直接右键面板上的端口\r\n"
        ";   也可以手改下面的 10=全名|短名，短名是按钮上显示的字\r\n"
        ";\r\n"
        "; 改完保存后重启本程序即可生效。\r\n"
        "\r\n[*]\r\n"
        "; self=10\r\n"
        "; autohide=1\r\n"
        "; port=47823\r\n");
    strcat(out, STD_BODY);

    for (int i = 0; i < g_monTotal; i++) {
        char key[64] = "";
        WideCharToMultiByte(CP_UTF8, 0, g_mons[i].key, -1, key, 64, NULL, NULL);
        long w = (long)(g_mons[i].rc.right - g_mons[i].rc.left);
        long h = (long)(g_mons[i].rc.bottom - g_mons[i].rc.top);

        char head[512];
        sprintf(head, "\r\n; ===== 显示器 %d：%ldx%ld %s =====\r\n[%s]\r\nname=显示器 %d\r\n",
                i + 1, w, h, key[0] ? key : "(未识别型号)",
                key[0] ? key : "UNKNOWN", i + 1);
        strcat(out, head);
        strcat(out, bodyFor(key));
    }

    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, out, (DWORD)strlen(out), &wr, NULL);
    CloseHandle(h);
}

static void loadConfig(void) {
    setDefaultItems();

    WCHAR path[MAX_PATH];
    wcsncpy(path, g_exePath, MAX_PATH - 1);
    WCHAR *slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else wcscat(path, L"\\");
    wcscat(path, L"inputs.ini");

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        // 没有配置文件就先写一份，然后照样读进来 —— 否则首次运行会退化成内置默认值
        writeDefaultConfig(path);
        h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return;
    }

    char buf[8192];
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL);
    CloseHandle(h);
    buf[rd] = 0;

    g_cfgCount = 0;
    g_defCount=0;
    g_hasDefSelf=FALSE;
    MON_CFG *cur = NULL;          // NULL = [*] 默认段

    char *line = buf;
    while (line && *line) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;

        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s);
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;

        if (*s && *s != ';' && *s != '#') {
            if (*s == '[') {
                char *rb = strchr(s, ']');
                if (rb) *rb = 0;
                char *nm = s + 1;
                while (*nm == ' ' || *nm == '\t') nm++;
                char *ne = nm + strlen(nm);
                while (ne > nm && (ne[-1] == ' ' || ne[-1] == '\t')) *--ne = 0;

                if (!nm[0] || !strcmp(nm, "*")) {
                    cur = NULL;
                } else {
                    WCHAR wkey[40] = L"";
                    MultiByteToWideChar(CP_UTF8, 0, nm, -1, wkey, 40);
                    cur = NULL;
                    for (int i = 0; i < g_cfgCount; i++)
                        if (!_wcsicmp(g_cfgs[i].key, wkey)) { cur = &g_cfgs[i]; break; }
                    if (!cur && g_cfgCount < 8) {
                        cur = &g_cfgs[g_cfgCount++];
                        ZeroMemory(cur, sizeof(*cur));
                        wcsncpy(cur->key, wkey, 31);
                        cur->key[31] = 0;
                    }
                }
            } else {
                char *eq = strchr(s, '=');
                if (eq) {
                    *eq = 0;
                    char *k = s;
                    char *v = eq + 1;
                    while (*v == ' ' || *v == '\t') v++;
                    char *e2 = v + strlen(v);
                    while (e2 > v && (e2[-1] == ' ' || e2[-1] == '\t')) *--e2 = 0;
                    char *ke = k + strlen(k);
                    while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;

                    if (!_stricmp(k, "name")) {
                        if (cur) {
                            MultiByteToWideChar(CP_UTF8, 0, v, -1, cur->name, 64);
                            cur->name[63] = 0;
                        }
                    } else if (!_stricmp(k, "self")) {
                        // 本机接在哪一路输入。切走时据此判断"是不是离开本机了"
                        char *endp = NULL;
                        unsigned long c = strtoul(v, &endp, 16);
                        if (endp && endp != v && c <= 0xFF) {
                            if (cur) { cur->selfPort = (DWORD)c; cur->hasSelf = TRUE; }
                            else     { g_defSelf = (DWORD)c; g_hasDefSelf = TRUE; }
                        }
                    } else if (!_stricmp(k, "autohide")) {
                        g_autoHide = !(v[0] == '0' || !_stricmp(v, "off") || !_stricmp(v, "false"));
                    } else if (!_stricmp(k, "port")) {
                        int p = atoi(v);
                        if (p > 0 && p <= 65535) g_linkPort = p;
                    } else if (!_stricmp(k, "monitor")) {
                        // 旧版写法，保留兼容：指定优先选中的型号关键字
                        MultiByteToWideChar(CP_UTF8, 0, v, -1, g_monitorMatch, 64);
                    } else {
                        INPUT_ITEM it;
                        if (parseItemLine(k, v, &it)) {
                            if (!cur) {
                                if (g_defCount < 8) g_defItems[g_defCount++] = it;
                            } else if (cur->itemCount < 8) {
                                cur->items[cur->itemCount++] = it;
                            }
                        }
                    }
                }
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
    if(!g_defCount)setDefaultItems();
    for(int i=0;i<g_monTotal && g_cfgCount<8;i++) {
        if(!g_mons[i].key[0] || findCfg(g_mons[i].key))continue;
        char key[64]="";
        WideCharToMultiByte(CP_UTF8,0,g_mons[i].key,-1,key,64,NULL,NULL);
        if(bodyFor(key)==STD_BODY)continue;
        MON_CFG *cfg=&g_cfgs[g_cfgCount++];
        ZeroMemory(cfg,sizeof *cfg);
        wcscpy(cfg->key,g_mons[i].key);
        cfg->itemCount=parseBody(bodyFor(key),cfg->items,8);
    }
}

// ---------------- 菜单 ----------------
static void doSet(DWORD code) {
    EnterCriticalSection(&g_cs);
    if(g_monSel<0 || g_monSel>=g_monTotal || uniqueMonitor(g_mons[g_monSel].key)!=g_monSel || g_pending>=0) {
        LeaveCriticalSection(&g_cs);
        notice(L"显示器不明确或操作仍在进行，请稍后重试。");
        return;
    }
    wcscpy(g_pendingKey,g_mons[g_monSel].key);
    g_pendingIsRemote = FALSE;
    g_pending = (LONG)code;
    LeaveCriticalSection(&g_cs);
    SetEvent(g_evtWork);
}

// ---------------- 就地改配置（改名用，注释与其它行原样保留） ----------------
typedef struct { char *data; int len; int cap; } INIBUF;

static BOOL iniReserve(INIBUF *b, int need) {
    if (need <= b->cap) return TRUE;
    int cap = b->cap ? b->cap : 512;
    while (cap < need) cap *= 2;
    char *p = (char *)realloc(b->data, cap);
    if (!p) return FALSE;
    b->data = p; b->cap = cap;
    return TRUE;
}

static BOOL iniLoad(INIBUF *b) {
    ZeroMemory(b, sizeof(*b));
    WCHAR path[MAX_PATH];
    wcsncpy(path, g_exePath, MAX_PATH - 1);
    path[MAX_PATH - 1] = 0;
    WCHAR *slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else wcscat(path, L"\\");
    wcscat(path, L"inputs.ini");

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz > 512 * 1024) { CloseHandle(h); return FALSE; }
    if (!iniReserve(b, (int)sz + 1)) { CloseHandle(h); return FALSE; }
    DWORD rd = 0;
    ReadFile(h, b->data, sz, &rd, NULL);
    CloseHandle(h);
    b->len = (int)rd;
    b->data[b->len] = 0;
    return TRUE;
}

static BOOL iniSave(INIBUF *b) {
    WCHAR path[MAX_PATH];
    wcsncpy(path, g_exePath, MAX_PATH - 1);
    path[MAX_PATH - 1] = 0;
    WCHAR *slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else wcscat(path, L"\\");
    wcscat(path, L"inputs.ini");

    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, b->data, (DWORD)b->len, &wr, NULL) && (int)wr == b->len;
    CloseHandle(h);
    return ok;
}

static void iniFree(INIBUF *b) { if (b->data) free(b->data); b->data = NULL; b->len = b->cap = 0; }

static int iniLineEnd(const char *d, int len, int pos) {
    while (pos < len && d[pos] != '\r' && d[pos] != '\n') pos++;
    return pos;
}

static int iniNextLine(const char *d, int len, int pos) {
    pos = iniLineEnd(d, len, pos);
    while (pos < len && (d[pos] == '\r' || d[pos] == '\n')) pos++;
    return pos;
}

// 找 [key] 段：*bodyStart 是段头下一行的起点，*bodyEnd 是下一个段头（或文件尾）
static BOOL iniFindSection(const INIBUF *b, const char *key, int *bodyStart, int *bodyEnd) {
    int klen = (int)strlen(key);
    int pos = 0, found = 0;
    *bodyStart = *bodyEnd = -1;
    while (pos < b->len) {
        int le = iniLineEnd(b->data, b->len, pos);
        int p = pos;
        while (p < le && (b->data[p] == ' ' || b->data[p] == '\t')) p++;
        if (p < le && b->data[p] == '[') {
            if (found) { *bodyEnd = pos; return TRUE; }
            int ns = p + 1, ne = le;
            while (ne > ns && (b->data[ne - 1] == ' ' || b->data[ne - 1] == '\t' ||
                               b->data[ne - 1] == ']')) ne--;
            if (ne - ns == klen && !_strnicmp(b->data + ns, key, klen)) {
                found = 1;
                *bodyStart = iniNextLine(b->data, b->len, pos);
            }
        }
        pos = iniNextLine(b->data, b->len, pos);
    }
    if (found) { *bodyEnd = b->len; return TRUE; }
    return FALSE;
}

// 用 text 替换 [from, to)
static BOOL iniReplace(INIBUF *b, int from, int to, const char *text) {
    int tl = (int)strlen(text);
    int newLen = b->len - (to - from) + tl;
    if (!iniReserve(b, newLen + 1)) return FALSE;
    memmove(b->data + from + tl, b->data + to, b->len - to);
    memcpy(b->data + from, text, tl);
    b->len = newLen;
    b->data[b->len] = 0;
    return TRUE;
}

// 把段里以 prefix 开头的行整行换成 newLine；段里没有就插在段头后面
static BOOL iniSetInSection(INIBUF *b, const char *key, const char *prefix, const char *newLine) {
    int s, e;
    if (!iniFindSection(b, key, &s, &e)) {
        char section[512];
        snprintf(section,sizeof section,"\r\n[%s]\r\n%s\r\n%s",key,newLine,bodyFor(key));
        return iniReplace(b,b->len,b->len,section);
    }
    int plen = (int)strlen(prefix);
    int pos = s;
    while (pos < e) {
        int le = iniLineEnd(b->data, b->len, pos);
        int p = pos;
        while (p < le && (b->data[p] == ' ' || b->data[p] == '\t')) p++;
        if (le - p >= plen && !_strnicmp(b->data + p, prefix, plen))
            return iniReplace(b, pos, le, newLine);
        pos = iniNextLine(b->data, b->len, pos);
    }
    char ins[512];
    snprintf(ins, sizeof(ins), "%s\r\n", newLine);
    return iniReplace(b, s, s, ins);
}

// 给显示器写 name=
static BOOL cfgSetName(const WCHAR *key, const WCHAR *name) {
    if (!key || !key[0] || !name || !name[0]) return FALSE;
    char k[64] = "", v[192] = "", line[256];
    WideCharToMultiByte(CP_UTF8, 0, key, -1, k, 64, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, name, -1, v, 192, NULL, NULL);
    snprintf(line, sizeof(line), "name=%s", v);

    INIBUF b;
    if (!iniLoad(&b)) return FALSE;
    BOOL ok = iniSetInSection(&b, k, "name=", line) && iniSave(&b);
    iniFree(&b);
    return ok;
}

// 给某一路输入写 code=全名|短名（段里原本没有这一行时，把整份列表补进去）
static BOOL cfgSetItemFull(const WCHAR *key, const INPUT_ITEM *items, int n,
                           DWORD code, const WCHAR *label, const WCHAR *shortName) {
    if (!key || !key[0] || !label || !label[0]) return FALSE;
    const WCHAR *sh = (shortName && shortName[0]) ? shortName : label;
    char k[64] = "", lv[192] = "", sv[96] = "";
    WideCharToMultiByte(CP_UTF8, 0, key, -1, k, 64, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, label, -1, lv, 192, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, sh, -1, sv, 96, NULL, NULL);

    char prefix[8], line[320];
    snprintf(prefix, sizeof(prefix), "%02lX=", (unsigned long)code);
    snprintf(line, sizeof(line), "%s%s|%s", prefix, lv, sv);

    INIBUF b;
    if (!iniLoad(&b)) return FALSE;
    BOOL ok = FALSE;

    int s, e;
    if(!iniFindSection(&b,k,&s,&e)){
        char section[512];
        snprintf(section,sizeof section,"\r\n[%s]\r\n%s",k,bodyFor(k));
        if(!iniReplace(&b,b.len,b.len,section)){iniFree(&b);return FALSE;}
    }
    if (iniFindSection(&b, k, &s, &e)) {
        BOOL hit = FALSE;
        int pos = s;
        while (pos < e) {
            int le = iniLineEnd(b.data, b.len, pos);
            int p = pos;
            while (p < le && (b.data[p] == ' ' || b.data[p] == '\t')) p++;
            if (le - p >= (int)strlen(prefix) && !_strnicmp(b.data + p, prefix, (int)strlen(prefix))) {
                hit = iniReplace(&b, pos, le, line);
                break;
            }
            pos = iniNextLine(b.data, b.len, pos);
        }
        if (!hit) {
            if (items && n > 0 && e == s) {
                char block[1536];
                block[0] = 0;
                int cnt = 0;
                BOOL wroteTarget = FALSE;
                for (int i = 0; i < n && i < 8; i++) {
                    char one[256];
                    char ilv[128] = "", isv[64] = "";
                    if (items[i].code == code) {
                        strncpy(ilv, lv, sizeof(ilv) - 1);
                        strncpy(isv, sv, sizeof(isv) - 1);
                        wroteTarget = TRUE;
                    } else {
                        WideCharToMultiByte(CP_UTF8, 0, items[i].label, -1, ilv, sizeof(ilv) - 1, NULL, NULL);
                        WideCharToMultiByte(CP_UTF8, 0, items[i].shortName, -1, isv, sizeof(isv) - 1, NULL, NULL);
                    }
                    snprintf(one, sizeof(one), "%02lX=%s|%s\r\n", (unsigned long)items[i].code, ilv, isv);
                    if (cnt + (int)strlen(one) < (int)sizeof(block) - 1) { strcat(block, one); cnt += (int)strlen(one); }
                }
                if (!wroteTarget) {
                    char one[256];
                    snprintf(one, sizeof(one), "%s\r\n", line);
                    if (cnt + (int)strlen(one) < (int)sizeof(block) - 1) strcat(block, one);
                }
                ok = iniReplace(&b, s, s, block);
            } else {
                char ins[352];
                snprintf(ins, sizeof(ins), "%s\r\n", line);
                ok = iniReplace(&b, s, s, ins);
            }
        } else {
            ok = TRUE;
        }
        if (ok) ok = iniSave(&b);
    }
    iniFree(&b);
    return ok;
}

static BOOL cfgSetItem(const WCHAR *key, const INPUT_ITEM *items, int n, int idx, const WCHAR *name) {
    if (!items || idx < 0 || idx >= n) return FALSE;
    return cfgSetItemFull(key, items, n, items[idx].code, name, name);
}

static void broadcastInputRename(const WCHAR *monKey, DWORD code, const WCHAR *label, const WCHAR *shortName) {
    if (!g_linkOn || !label || !label[0]) return;
    char k[64] = "", lv[192] = "", sv[96] = "";
    if (monKey && monKey[0]) WideCharToMultiByte(CP_UTF8, 0, monKey, -1, k, 64, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, label, -1, lv, 192, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, (shortName && shortName[0]) ? shortName : label, -1, sv, 96, NULL, NULL);
    Link_SendSyncInput(k, (unsigned int)code, lv, sv);
}

static void broadcastMonRename(const WCHAR *monKey, const WCHAR *name) {
    if (!g_linkOn || !monKey || !monKey[0] || !name || !name[0]) return;
    char k[64] = "", nv[192] = "";
    WideCharToMultiByte(CP_UTF8, 0, monKey, -1, k, 64, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, name, -1, nv, 192, NULL, NULL);
    Link_SendSyncMon(k, nv);
}

static void refreshAfterRename(void) {
    loadConfig();
    nameMonitors();
    refreshIcon();
}

static void doRenameInput(int idx) {
    INPUT_ITEM *its = NULL;
    int n = itemsFor(g_monSel, &its);
    if (idx < 0 || idx >= n) return;
    if (!g_mons[g_monSel].key[0]) {
        MessageBoxW(g_hwnd, L"这块屏没识别出型号，配置里没有它的段，暂时改不了名。",
                    APP_TITLE, MB_ICONINFORMATION);
        return;
    }
    DWORD code = its[idx].code;
    WCHAR out[24];
    if (!RenameBox(g_hwnd, L"重命名输入源",
                   L"同时用于标题和按钮，改名后自动同步到对端（建议 6 字以内）",
                   its[idx].shortName, out, 24)) return;
    if (cfgSetItem(g_mons[g_monSel].key, its, n, idx, out)) {
        broadcastInputRename(g_mons[g_monSel].key, code, out, out);
        refreshAfterRename();
        showMenu();
    } else {
        MessageBoxW(g_hwnd, L"写 inputs.ini 失败，可能文件被占用或是只读。",
                    APP_TITLE, MB_ICONWARNING);
    }
}

// 用记事本打开 inputs.ini（改名、改端口、设 self 都在这里）
static void openConfigFile(void) {
    WCHAR path[MAX_PATH];
    wcsncpy(path, g_exePath, MAX_PATH - 1);
    path[MAX_PATH - 1] = 0;
    WCHAR *slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else wcscat(path, L"\\");
    wcscat(path, L"inputs.ini");

    ShellExecuteW(NULL, L"open", L"notepad.exe", path, NULL, SW_SHOWNORMAL);
}

// 手动应急恢复，不触发远端写入。
static void doRestore(void) {
    // Explicit local recovery remains available without a peer.
    InterlockedExchange(&restoreRequest,1);
    SetEvent(g_evtWork);
}

static void onLinkEvent(const char *verb, const char *fromIp, const char *monKey,
                        unsigned int port, const char *payload) {
    if(!g_linkOn || !sharedKey[0] || !verb)return;
    if(!strcmp(verb,"HELLO")) {
        // A sleep/resume can span the entire offline interval between UI
        // ticks. Reset the clipboard baseline even if the peer IP is unchanged.
        static ULONGLONG lastHello;
        ULONGLONG now=GetTickCount64();
        if(!lastHello || now-lastHello>=16000)InterlockedIncrement(&peerGeneration);
        lastHello=now;
        Link_SetPeerIp(fromIp);
        g_peerSelfPort=port;
        LONG active=payload && payload[0]=='1';
        LONG old=InterlockedExchange(&peerActive,active);
        if(active || !port)InterlockedExchange(&g_idleReports,0);
        else if(g_idleReports<3 && InterlockedIncrement(&g_idleReports)==3 && g_evtWork)
            SetEvent(g_evtWork);
        if(old!=active && g_evtWork)SetEvent(g_evtWork);
        if(g_hwnd)PostMessageW(g_hwnd,WM_DONE,0,0);
        return;
    }
    WCHAR wkey[32]=L"";
    if(!monKey || !MultiByteToWideChar(CP_UTF8,0,monKey,-1,wkey,32) || _wcsicmp(wkey,sharedKey))return;
    int idx=uniqueMonitor(wkey);
    if(idx<0)return;
    if (verb && (!strcmp(verb, "SYNC_INPUT") || !strcmp(verb, "SYNC_MON"))) {
        if (!payload || !payload[0] || (!strcmp(verb,"SYNC_INPUT") && !knownInput(idx,port))) return;
        SYNC_OP op;
        ZeroMemory(&op, sizeof(op));
        op.isMon = !strcmp(verb, "SYNC_MON");
        op.port = (DWORD)port;
        if (monKey && monKey[0]) {
            MultiByteToWideChar(CP_UTF8, 0, monKey, -1, op.monKey, 32);
            op.monKey[31] = 0;
        }
        if (op.isMon) {
            MultiByteToWideChar(CP_UTF8, 0, payload, -1, op.title, 64);
            op.title[63] = 0;
        } else {
            char buf[256];
            strncpy(buf, payload, sizeof(buf) - 1);
            buf[sizeof(buf) - 1] = 0;
            char *bar = strchr(buf, '|');
            const char *sh = NULL;
            if (bar) { *bar = 0; sh = bar + 1; }
            MultiByteToWideChar(CP_UTF8, 0, buf, -1, op.title, 64);
            op.title[63] = 0;
            if (sh && sh[0]) {
                MultiByteToWideChar(CP_UTF8, 0, sh, -1, op.shortName, 32);
                op.shortName[31] = 0;
            } else {
                wcsncpy(op.shortName, op.title, 31);
                op.shortName[31] = 0;
            }
        }
        EnterCriticalSection(&g_cs);
        if (g_syncCount < 8) g_syncQ[g_syncCount++] = op;
        LeaveCriticalSection(&g_cs);
        if (g_hwnd) PostMessageW(g_hwnd, WM_SYNC_APPLY, 0, 0);
        return;
    }

    if(!knownInput(idx,port))return;
    DWORD self=selfPortFor(idx);
    if(!strcmp(verb,"RESTORE")) {
        if(((self && port==self) || (!self && awaiting==(LONG)port)) && Disp_Pending() && !_wcsicmp(g_hiddenKey,wkey))doRestore();
        return;
    }
    if(strcmp(verb,"SWITCH") || !Link_Online() || !g_peerSelfPort || port!=g_peerSelfPort ||
       (self && port==self))return;
    if(g_mons[idx].isHidden && (!Disp_IsClone() || _wcsicmp(wkey,g_hiddenKey) || peerActive))return;
    EnterCriticalSection(&g_cs);
    if(g_pending<0) {
        wcscpy(g_pendingKey,wkey);
        g_pendingIsRemote=TRUE;
        g_pending=(LONG)port;
        SetEvent(g_evtWork);
    }
    LeaveCriticalSection(&g_cs);
}

// ---------------- 版本替换 ----------------
//
// 同目录下出现 MonitorInput.new.exe（或浏览器另存的 "MonitorInput (1).exe"）时，
// 问一句就交给助手进程替换并重启，用户不用先去托盘退出。

static void promptUpdate(void) {
    WCHAR newPath[MAX_PATH];
    if (!Update_FindNew(newPath, MAX_PATH)) return;
    if (g_updateSkip[0] && !_wcsicmp(g_updateSkip, newPath)) return;

    const WCHAR *name = wcsrchr(newPath, L'\\');
    name = name ? name + 1 : newPath;

    WCHAR msg[768];
    swprintf(msg, 768,
        L"发现新版本：%s\n\n"
        L"现在替换当前的 MonitorInput 并重启吗？\n\n"
        L"旧版本会被直接覆盖，inputs.ini 和显示设置都保留。",
        name);

    PopupDismiss();       // 别让面板挡着
    int r = MessageBoxW(g_hwnd, msg, APP_TITLE,
                        MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
    if (r != IDYES) {
        wcsncpy(g_updateSkip, newPath, MAX_PATH - 1);
        g_updateSkip[MAX_PATH - 1] = 0;
        dbglog("用户暂不替换");
        return;
    }
    if (!Update_Launch(newPath)) {
        MessageBoxW(g_hwnd,
                    L"启动替换进程失败。\n\n"
                    L"可以手动退出程序，再把新下载的 exe 改名成 MonitorInput.exe 覆盖。",
                    APP_TITLE, MB_ICONERROR);
        wcsncpy(g_updateSkip, newPath, MAX_PATH - 1);
        g_updateSkip[MAX_PATH - 1] = 0;
        return;
    }
    dbglog("已启动替换进程，本进程退出");
    DestroyWindow(g_hwnd);
}

static void checkUpdateQuietly(void) {
    WCHAR newPath[MAX_PATH];
    if (!Update_FindNew(newPath, MAX_PATH)) return;
    if (g_updateSkip[0] && !_wcsicmp(g_updateSkip, newPath)) return;
    if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_READY, 0, 0);
}

static DWORD WINAPI onlineCheckThread(LPVOID param) {
    BOOL isStartup = (BOOL)(INT_PTR)param;
    if (isStartup) Sleep(4000);
    UpdateOnlineInfo info;
    BOOL ok = Update_CheckOnline(APP_VERSION, &info);
    if (ok) {
        EnterCriticalSection(&g_cs);
        g_onlineInfo = info;
        LeaveCriticalSection(&g_cs);
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_ONLINE_CHECK_DONE, ok ? 1 : 0, 0);
    return 0;
}

static DWORD WINAPI onlineDownloadThread(LPVOID unused) {
    (void)unused;
    UpdateOnlineInfo info;
    EnterCriticalSection(&g_cs);
    info = g_onlineInfo;
    LeaveCriticalSection(&g_cs);
    WCHAR path[MAX_PATH] = L"";
    BOOL ok = Update_Download(&info, path, MAX_PATH);
    if (ok) {
        EnterCriticalSection(&g_cs);
        wcsncpy(g_onlineDlPath, path, MAX_PATH - 1);
        g_onlineDlPath[MAX_PATH - 1] = 0;
        LeaveCriticalSection(&g_cs);
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_ONLINE_DL_DONE, ok ? 1 : 0, 0);
    return 0;
}

static void startOnlineCheck(BOOL manual, BOOL isStartup) {
    if (g_onlineState == 1) {
        // A manual click during the startup check still deserves a result.
        if (manual) g_onlineManual = TRUE;
        return;
    }
    if (g_onlineState == 3) return;
    g_onlineState = 1;
    g_onlineManual = manual;
    refreshSettings();
    HANDLE ht = CreateThread(NULL, 0, onlineCheckThread, (LPVOID)(INT_PTR)isStartup, 0, NULL);
    if (ht) CloseHandle(ht);
    else PostMessageW(g_hwnd, WM_ONLINE_CHECK_DONE, FALSE, 0);
}

static void promptOnlineUpdate(void) {
    UpdateOnlineInfo info;
    EnterCriticalSection(&g_cs);
    info = g_onlineInfo;
    LeaveCriticalSection(&g_cs);
    if (!info.hasUpdate) return;

    WCHAR wver[32] = L"", wcur[32] = L"";
    MultiByteToWideChar(CP_UTF8, 0, info.version, -1, wver, 32);
    MultiByteToWideChar(CP_UTF8, 0, APP_VERSION, -1, wcur, 32);

    WCHAR msg[512];
    swprintf(msg, 512,
        L"发现新版本 v%s（当前 v%s）。\n\n"
        L"现在下载并自动更新吗？\n\n"
        L"更新完成后程序会自动重启，配置和设置都会保留。",
        wver, wcur);

    PopupDismiss();
    int r = MessageBoxW(g_hwnd, msg, APP_TITLE,
                        MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
    if (r != IDYES) {
        strncpy(g_onlineSkipVer, info.version, sizeof(g_onlineSkipVer) - 1);
        g_onlineSkipVer[sizeof(g_onlineSkipVer) - 1] = 0;
        return;
    }
    g_onlineState = 3;
    refreshSettings();
    HANDLE ht = CreateThread(NULL, 0, onlineDownloadThread, NULL, 0, NULL);
    if (ht) CloseHandle(ht);
    else PostMessageW(g_hwnd, WM_ONLINE_DL_DONE, FALSE, 0);
}

// ---------------- 剪贴板同步（仅主线程维护授权与剪贴板序号） ----------------
typedef struct {
    int id,kind;
    const char *key;
    const WCHAR *label,*hint;
    char binding[33];
} ClipOption;

// The 2.4 grant applies to images only. Never copy it to a new content type.
static ClipOption clipOptions[]={
    {SID_IMAGE_SYNC,MI_CLIP_IMAGE,"ImageBinding",L"同步图片",L"仅同步开启后新复制的图片",""},
    {SID_TEXT_SYNC,MI_CLIP_TEXT,"TextBinding",L"同步文本",L"仅纯文本，最多 1 MB，可能包含密码和验证码",""},
    {SID_FILES_SYNC,MI_CLIP_FILES,"FilesBinding",L"同步文件",L"合计 50 MB 以内自动发送，超出需确认。暂存 24 小时。",""}
};
#define CLIP_OPTION_COUNT (sizeof clipOptions / sizeof clipOptions[0])
static DWORD clipLimitMB=30;
static char clipPeerIP[16];
static int clipActive;
static BOOL clipListenerFailed;
static uint64_t clipSequence;
static LONG clipGeneration;

static ClipOption *clipOption(int id) {
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++)
        if(clipOptions[i].id==id)return &clipOptions[i];
    return NULL;
}

static int clipMask(const char *binding) {
    int mask=0;
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++)
        if(*clipOptions[i].binding && !strcmp(clipOptions[i].binding,binding))
            mask|=clipOptions[i].kind;
    return mask;
}

static void pauseClipboard(void) {
    clipListenerFailed=FALSE;
    if(!clipActive)return;
    clipActive=0;
    mi_clip_disable();
    ClipHud_Reset();
    ImageClip_Close();
}

// Received files must still expire after syncing has been turned off.
static void clipCleanupDue(ULONGLONG now) {
    static ULONGLONG next;
    if(now<next)return;
    next=now+15*60*1000;
    ImageClip_Cleanup();
}

static BOOL clipPeerReady(char binding[33]) {
    mi_clip_binding(binding,peerPin,pairingCode);
    return *binding && g_linkOn && *sharedKey && Link_Online() && *Link_PeerIp();
}

static void clipTick(void) {
    char binding[33];
    int enabled=clipPeerReady(binding) ? clipMask(binding) : 0;
    if(!enabled) {
        pauseClipboard();
        return;
    }
    char ip[16];
    int size=snprintf(ip,sizeof ip,"%s",Link_PeerIp());
    if(size<=0 || size>=(int)sizeof ip) {
        pauseClipboard();
        return;
    }
    LONG generation=InterlockedCompareExchange(&peerGeneration,0,0);
    if(enabled!=clipActive || generation!=clipGeneration || strcmp(clipPeerIP,ip)) {
        pauseClipboard();
        if(!ImageClip_Init(g_hwnd)) {
            clipListenerFailed=TRUE;
            return;
        }
        // Also discard queued notifications on a type change, e.g. a password
        // copied while only image transfer was enabled.
        clipSequence=ImageClip_Sequence();
        strcpy(clipPeerIP,ip);
        clipGeneration=generation;
        clipActive=enabled;
    }
    mi_clip_configure_content(pairingCode,clipPeerIP,g_linkPort,(int)clipLimitMB,enabled,
                              ImageClip_Sequence,ImageClip_ReadAny,ImageClip_WriteAny);
}

static void clipChanged(void) {
    if(!clipActive)return;
    if(!g_linkOn || !Link_Online() || clipGeneration!=InterlockedCompareExchange(&peerGeneration,0,0) ||
       strcmp(clipPeerIP,Link_PeerIp())) {
        pauseClipboard();
        return;
    }
    uint64_t seq=ImageClip_Sequence();
    if(!seq || seq==clipSequence)return;
    clipSequence=seq;
    mi_clip_changed(seq);
}

static const WCHAR *clipStatus(BOOL ready,int enabled) {
    if(!g_linkOn)return L"请先启用局域网联动";
    if(!ready)return enabled ? L"等待对端上线" : L"请先连接另一台电脑";
    if(!enabled)return L"已关闭";
    if(clipListenerFailed)return L"无法监听剪贴板，正在重试";
    if(!clipActive)return L"正在连接剪贴板";
    switch(mi_clip_status()) {
    case MI_CLIP_READY:          return L"等待复制内容";
    case MI_CLIP_SENT:           return L"已发送图片";
    case MI_CLIP_RECEIVED:       return L"已接收图片";
    case MI_CLIP_SENT_TEXT:      return L"已发送文本";
    case MI_CLIP_RECEIVED_TEXT:  return L"已接收文本";
    case MI_CLIP_SENT_FILES:     return L"已发送文件";
    case MI_CLIP_RECEIVED_FILES: return L"已接收文件";
    case MI_CLIP_RECOVERED:      return L"已恢复为可粘贴的图片";
    case MI_CLIP_REPLACED:       return L"接收后剪贴板已被替换";
    case MI_CLIP_LIMIT:          return L"超出大小上限";
    case MI_CLIP_UNREACHABLE:    return L"请检查对端的同步设置";
    case MI_CLIP_UNSUPPORTED:    return L"不支持此内容";
    case MI_CLIP_DECLINED:       return L"对端未开启此类型";
    case MI_CLIP_PORT:           return L"同步端口不可用";
    case MI_CLIP_SKIPPED:        return L"已跳过本次同步";
    case MI_CLIP_CANCELLED:      return L"已取消文件发送";
    case MI_CLIP_NO_SPACE:       return L"接收端暂存空间不足";
    case MI_CLIP_UPDATE_REQUIRED:return L"请更新对端软件";
    case MI_CLIP_FILE_UNAVAILABLE:return L"请确认文件已下载且可读";
    case MI_CLIP_BATCH_LIMIT:    return L"单次最多 32 个文件、2 GB";
    default:                     return L"正在连接";
    }
}

// ---------------- 配对信息（注册表） ----------------
static const WCHAR *optionsPath=L"Software\\MonitorInputSwitcher";
static void saveOptions(void) {
    // Forgetting, rebinding, or replacing a credential revokes consent.
    // Temporarily disabling the LAN link only pauses the existing grant.
    char binding[33];
    mi_clip_binding(binding,peerPin,pairingCode);
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++)
        if(strcmp(binding,clipOptions[i].binding))clipOptions[i].binding[0]=0;
    if(!g_linkOn || clipMask(binding)!=clipActive)pauseClipboard();
    HKEY k;
    if(RegCreateKeyExW(HKEY_CURRENT_USER,optionsPath,0,NULL,0,KEY_WRITE,NULL,&k,NULL))return;
    RegSetValueExW(k,L"SharedDisplay",0,REG_SZ,(BYTE*)sharedKey,(wcslen(sharedKey)+1)*sizeof(WCHAR));
    RegSetValueExA(k,"AutoIdentity",0,REG_SZ,(BYTE*)autoIdentity,strlen(autoIdentity)+1);
    RegSetValueExA(k,"PeerPin",0,REG_SZ,(BYTE*)peerPin,strlen(peerPin)+1);
    RegSetValueExA(k,"PairingCode",0,REG_SZ,(BYTE*)pairingCode,strlen(pairingCode)+1);
    RegSetValueExW(k,L"LinkEnabled",0,REG_DWORD,(BYTE*)&g_linkOn,sizeof(BOOL));
    RegSetValueExW(k,L"AutoHide",0,REG_DWORD,(BYTE*)&g_autoHide,sizeof(BOOL));
    RegSetValueExW(k,L"ImageLimitMB",0,REG_DWORD,(BYTE*)&clipLimitMB,sizeof clipLimitMB);
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++) {
        ClipOption *option=&clipOptions[i];
        if(*option->binding)
            RegSetValueExA(k,option->key,0,REG_SZ,(BYTE*)option->binding,strlen(option->binding)+1);
        else RegDeleteValueA(k,option->key);
    }
    RegCloseKey(k);
}
static void loadOptions(void) {
    DWORD sz=sizeof sharedKey;
    RegGetValueW(HKEY_CURRENT_USER,optionsPath,L"SharedDisplay",RRF_RT_REG_SZ,NULL,sharedKey,&sz);
    sz=sizeof pairingCode;
    RegGetValueA(HKEY_CURRENT_USER,"Software\\MonitorInputSwitcher","PairingCode",RRF_RT_REG_SZ,NULL,pairingCode,&sz);
    sz=sizeof(BOOL);
    RegGetValueW(HKEY_CURRENT_USER,optionsPath,L"LinkEnabled",RRF_RT_REG_DWORD,NULL,&g_linkOn,&sz);
    sz=sizeof(BOOL);
    RegGetValueW(HKEY_CURRENT_USER,optionsPath,L"AutoHide",RRF_RT_REG_DWORD,NULL,&g_autoHide,&sz);
    sz=sizeof autoIdentity;
    RegGetValueA(HKEY_CURRENT_USER,"Software\\MonitorInputSwitcher","AutoIdentity",RRF_RT_REG_SZ,NULL,autoIdentity,&sz);
    sz=sizeof peerPin;
    RegGetValueA(HKEY_CURRENT_USER,"Software\\MonitorInputSwitcher","PeerPin",RRF_RT_REG_SZ,NULL,peerPin,&sz);
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++) {
        ClipOption *option=&clipOptions[i];
        sz=sizeof option->binding;
        RegGetValueA(HKEY_CURRENT_USER,"Software\\MonitorInputSwitcher",option->key,
                     RRF_RT_REG_SZ|RRF_ZEROONFAILURE,NULL,option->binding,&sz);
    }
    sz=sizeof clipLimitMB;
    RegGetValueW(HKEY_CURRENT_USER,optionsPath,L"ImageLimitMB",RRF_RT_REG_DWORD,NULL,&clipLimitMB,&sz);
    if(clipLimitMB!=10 && clipLimitMB!=30 && clipLimitMB!=50)clipLimitMB=30;
    if(!mi_valid(pairingCode)) mi_generate(pairingCode);
    if(!*autoIdentity) mi_identity(autoIdentity);
    saveOptions();
}

// 指定显示器某一路输入的短名
static const WCHAR *labelOfFor(int monIdx, DWORD code) {
    INPUT_ITEM *its = NULL;
    int n = itemsFor(monIdx, &its);
    for (int i = 0; i < n; i++) if (its[i].code == code) return its[i].shortName;
    static WCHAR tmp[32];
    swprintf(tmp, 32, L"0x%02lX", code);
    return tmp;
}

// 把本机端口写进配置（port = 0 表示改回自动识别）
static BOOL cfgSetSelf(const WCHAR *key, DWORD port) {
    if (!key || !key[0]) return FALSE;
    char k[64] = "";
    WideCharToMultiByte(CP_UTF8, 0, key, -1, k, 64, NULL, NULL);

    char line[32];
    if (port) snprintf(line, sizeof(line), "self=%02lX", (unsigned long)port);
    else      strcpy(line, "; self=");

    INIBUF b;
    if (!iniLoad(&b)) return FALSE;
    BOOL ok = iniSetInSection(&b, k, "self=", line) && iniSave(&b);
    iniFree(&b);
    if (!ok) return FALSE;

    // 同时把注册表里自动识别的值改掉，否则清不掉
    if (port) {
        saveSelfPort(key, port);
    } else {
        HKEY hk;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MonitorInputSwitcher",
                          0, KEY_SET_VALUE, &hk) == ERROR_SUCCESS) {
            WCHAR name[48];
            swprintf(name, 48, L"Self_%s", key);
            RegDeleteValueW(hk, name);
            RegCloseKey(hk);
        }
    }
    return TRUE;
}

// ---------------- 设置窗口 ----------------
static MIPair *pairSession;
static BOOL listening;
static void stopPairing(void) { mi_pair_reset(pairSession); }

// Use the saved display even while Windows has temporarily hidden it.
// Otherwise offer only locally unique models. Never change g_monSel here.
static void discoveryModels(char models[128]) {
    EnterCriticalSection(&g_cs);
    if(*sharedKey) {
        if(findMonitorByKey(sharedKey)<0 || uniqueMonitor(sharedKey)>=0)
            WideCharToMultiByte(CP_UTF8,0,sharedKey,-1,models,128,NULL,NULL);
    } else {
        for(int i=0;i<g_monTotal;i++) {
            char key[8];
            if(uniqueMonitor(g_mons[i].key)!=i ||
               WideCharToMultiByte(CP_UTF8,0,g_mons[i].key,-1,key,sizeof key,NULL,NULL)!=8) continue;
            if(*models) strcat(models,",");
            strcat(models,key);
        }
    }
    LeaveCriticalSection(&g_cs);
}
static void pairingTick(void) {
    if(!g_linkOn || !listening || !pairSession) return;
    if(Link_Online() || !strcmp(peerPin,"legacy")) {
        // Keep working links from versions without an identity pin.
        if(!*peerPin) { strcpy(peerPin,"legacy");saveOptions(); }
        stopPairing();
        return;
    }
    char models[128]="";
    discoveryModels(models);
    int conflict=mi_pair_conflict(pairSession);
    mi_pair_tick(pairSession,autoIdentity,models,peerPin,GetTickCount64()/1000.0);
    const char *packet;
    while((packet=mi_pair_next(pairSession))!=NULL)
        Link_SendDatagram(packet,mi_pair_target(pairSession));
    const char *key=mi_pair_key(pairSession);
    if(key && !Link_Online() && (!*peerPin || strcmp(key,pairingCode))) {
        MultiByteToWideChar(CP_UTF8,0,mi_pair_screen(pairSession),-1,sharedKey,32);
        strcpy(pairingCode,key);
        strcpy(peerPin,mi_pair_pin(pairSession));
        saveOptions();
        configureLink();
        SetEvent(g_evtWork);
        refreshSettings();
    } else if(conflict!=mi_pair_conflict(pairSession)) refreshSettings();
}

static void setRow(SetRow *r, int tab, int kind, int id, int index, const WCHAR *label, const WCHAR *value) {
    ZeroMemory(r, sizeof(*r));
    r->tab = tab;
    r->kind = kind;
    r->id = id;
    r->index = index;
    r->enabled = TRUE;
    if (label) wcsncpy(r->label, label, 63);
    if (value) wcsncpy(r->value, value, 71);
}

static int buildClipboardRows(SetRow *rows) {
    char binding[33];
    BOOL ready=clipPeerReady(binding);
    int enabled=clipMask(binding),n=0;
    setRow(&rows[n++],STAB_LINK,SR_GROUP,0,0,L"剪贴板同步",L"两台电脑都需开启对应类型");
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++) {
        ClipOption *option=&clipOptions[i];
        setRow(&rows[n],STAB_LINK,SR_SWITCH,option->id,0,option->label,option->hint);
        rows[n].on=(enabled & option->kind)!=0;
        rows[n].enabled=rows[n].on || ready;
        n++;
    }
    WCHAR limit[32];
    swprintf(limit,32,L"%lu MB",clipLimitMB);
    setRow(&rows[n++],STAB_LINK,SR_ROW,SID_CLIP_LIMIT,0,L"单张图片上限",limit);
    setRow(&rows[n],STAB_LINK,SR_ROW,0,0,L"同步状态",clipStatus(ready,enabled));
    rows[n++].enabled=FALSE;
    return n;
}

static void buildSettingsRows(SetRow *rows, int *pn) {
    int n = 0;

    // ==================== 标签 0：显示器 ====================
    setRow(&rows[n++], STAB_DISPLAY, SR_GROUP, 0, 0, L"显示器与本机端口", NULL);

    for (int i = 0; i < g_monTotal && i < 4; i++) {
        WCHAR lbl[64];
        if (g_monTotal>1) swprintf(lbl,64,L"显示器 %d 名称",i+1);
        else wcscpy(lbl,L"显示器名称");
        setRow(&rows[n++], STAB_DISPLAY, SR_ROW, SID_RENAME_MON + i, i, lbl, g_mons[i].name);

        DWORD self = selfPortFor(i);
        WCHAR val[72];
        if (self) {
            swprintf(val, 72, L"%.70ls", labelOfFor(i, self));
        } else {
            wcscpy(val, L"未识别");
        }
        if (g_monTotal > 1) swprintf(lbl, 64, L"显示器 %d 本机端口", i+1);
        else wcscpy(lbl, L"本机端口");
        setRow(&rows[n++], STAB_DISPLAY, SR_ROW, SID_SELF + i, i, lbl, val);
    }

    if (g_monTotal==0) {
        setRow(&rows[n++], STAB_DISPLAY, SR_ROW, 0, 0, L"尚未检测到显示器", NULL);
        rows[n-1].enabled=FALSE;
    }
    setRow(&rows[n++], STAB_DISPLAY, SR_GROUP, 0, 0, L"输入源与桌面", NULL);
    if (g_monSel>=0 && g_monSel<g_monTotal)
        setRow(&rows[n++], STAB_DISPLAY, SR_ROW, SID_RENAME_ITEM, 0, L"输入源名称", g_mons[g_monSel].name);
    setRow(&rows[n],STAB_DISPLAY,SR_SWITCH,SID_HIDE,0,L"切走后自动复制桌面",NULL);
    rows[n++].on=g_autoHide;

    setRow(&rows[n++], STAB_LINK, SR_GROUP, 0, 0, L"自动连接", NULL);
    setRow(&rows[n], STAB_LINK, SR_SWITCH, SID_LINK, 0, L"启用局域网联动", NULL);
    rows[n].on = g_linkOn;
    n++;

    int si=uniqueMonitor(sharedKey);
    WCHAR screen[72];
    if(si>=0) swprintf(screen,72,L"%.30ls · %.7ls",g_mons[si].name,sharedKey);
    else wcscpy(screen,sharedKey[0]?L"未连接或型号重复":L"自动识别");
    setRow(&rows[n++],STAB_LINK,SR_ROW,SID_SHARED,0,L"共享显示器",screen);
    setRow(&rows[n++],STAB_LINK,SR_GROUP,0,0,L"连接状态",NULL);
    WCHAR pairVal[96];
    if(!g_linkOn)wcscpy(pairVal,L"已关闭");
    else if(!listening)wcscpy(pairVal,L"无法监听端口，正在重试");
    else if(Link_Online()) {
        WCHAR ip[40]=L"";
        MultiByteToWideChar(CP_UTF8,0,Link_PeerIp(),-1,ip,40);
        swprintf(pairVal,96,L"在线 · %ls",ip);
    } else if(mi_pair_conflict(pairSession)) wcscpy(pairVal,L"匹配到多个设备或屏幕，已暂停");
    else if(!*sharedKey && !g_monTotal) wcscpy(pairVal,L"等待显示器接入");
    else wcscpy(pairVal,*peerPin?L"等待对方重新上线":L"正在自动发现");
    setRow(&rows[n++],STAB_LINK,SR_ROW,0,0,L"对端状态",pairVal);
    rows[n-1].enabled=FALSE;

    WCHAR addr[96];
    MultiByteToWideChar(CP_UTF8, 0, Link_LocalIp(), -1, addr, 96);
    addr[95] = 0;
    WCHAR addrFull[128];
    swprintf(addrFull, 128, L"%s:%d", addr, g_linkPort);
    setRow(&rows[n++], STAB_LINK, SR_ROW, 0, 0, L"本机地址", addrFull);
    rows[n - 1].enabled = FALSE;


    setRow(&rows[n++],STAB_LINK,SR_ROW,SID_RESET,0,L"忘记此电脑",L"同时关闭联动");
    rows[n-1].enabled=*peerPin || Link_Online();

    n+=buildClipboardRows(rows+n);

    // ==================== 标签 2：通用与诊断 ====================

    setRow(&rows[n++], STAB_GENERAL, SR_GROUP, 0, 0, L"应用与更新", NULL);

    setRow(&rows[n], STAB_GENERAL, SR_SWITCH, SID_AUTOSTART, 0, L"开机自动启动", NULL);
    rows[n].on = autostartEnabled();
    n++;

    setRow(&rows[n++], STAB_GENERAL, SR_ROW, SID_EDITCFG, 0, L"编辑配置文件", L"inputs.ini");
    WCHAR updVal[72] = L"检查新版";
    if (g_onlineState == 1) {
        wcscpy(updVal, L"正在检查…");
    } else if (g_onlineState == 3) {
        wcscpy(updVal, L"正在下载并校验…");
    } else if (g_onlineState == 2 && g_onlineInfo.version[0]) {
        WCHAR wv[32] = L"";
        MultiByteToWideChar(CP_UTF8, 0, g_onlineInfo.version, -1, wv, 32);
        swprintf(updVal, 72, L"更新到 v%s", wv);
    }
    setRow(&rows[n++], STAB_GENERAL, SR_ROW, SID_UPDATE, 0, L"检查更新", updVal);
    setRow(&rows[n++], STAB_GENERAL, SR_ROW, SID_ABOUT, 0, L"关于", L"v2.6.2");

    setRow(&rows[n++], STAB_GENERAL, SR_GROUP, 0, 0, L"诊断", NULL);

    WCHAR pv[64];
    if (Link_PeerVersion()[0]) {
        MultiByteToWideChar(CP_UTF8, 0, Link_PeerVersion(), -1, pv, 64);
        pv[63] = 0;
    } else {
        wcscpy(pv, L"未报版本");
    }
    setRow(&rows[n++], STAB_GENERAL, SR_ROW, 0, 0, L"对端版本", pv);
    rows[n - 1].enabled = FALSE;

    setRow(&rows[n++], STAB_GENERAL, SR_ROW, SID_LOG, 0, L"调试日志", L"点击打开");

    *pn = n;
}

static void refreshSettings(void) {
    if (!SettingsIsOpen()) return;
    SetRow rows[48];
    int n = 0;
    buildSettingsRows(rows, &n);
    SettingsUpdate(rows, n);
}

static void openSettings(BOOL openLink) {
    PopupDismiss();
    SetRow rows[48];
    int n = 0;
    buildSettingsRows(rows, &n);
    SettingsShow(g_hwnd, rows, n, onSettingsAction, openLink);
}

// 设置窗口里点了某一行
static void onSettingsAction(int id, int index) {
    // ---- 给显示器改名 ----
    if (id >= SID_RENAME_MON && id < SID_RENAME_MON + 8) {
        int i = id - SID_RENAME_MON;
        if (i < 0 || i >= g_monTotal) return;
        if (!g_mons[i].key[0]) {
            MessageBoxW(g_hwnd, L"这块屏没识别出型号，配置里没有它的段，暂时改不了名。",
                        APP_TITLE, MB_ICONINFORMATION);
            return;
        }
        WCHAR out[64];
        if (!RenameBox(g_hwnd, L"重命名显示器", L"显示在面板顶部，改名后自动同步到对端",
                       g_mons[i].name, out, 64)) return;
        if (cfgSetName(g_mons[i].key, out)) {
            broadcastMonRename(g_mons[i].key, out);
            loadConfig();
            nameMonitors();
            refreshIcon();
        } else {
            MessageBoxW(g_hwnd, L"写 inputs.ini 失败，可能文件被占用或是只读。",
                        APP_TITLE, MB_ICONWARNING);
        }
        refreshSettings();
        return;
    }

    // ---- 指定某台显示器的本机端口 ----
    if (id >= SID_SELF && id < SID_SELF + 8) {
        int i = id - SID_SELF;
        if (i < 0 || i >= g_monTotal) return;
        if (!g_mons[i].key[0]) {
            MessageBoxW(g_hwnd, L"这块屏没识别出型号，配置里没有它的段，暂时改不了。",
                        APP_TITLE, MB_ICONINFORMATION);
            return;
        }

        INPUT_ITEM *its = NULL;
        int cnt = itemsFor(i, &its);
        const WCHAR *items[10];
        items[0] = L"自动识别";
        for (int k = 0; k < cnt && k < 8; k++) items[k + 1] = its[k].label;

        DWORD cur = selfPortFor(i);
        int sel = 0;
        for (int k = 0; k < cnt; k++) if (its[k].code == cur) sel = k + 1;

        int pick = PickBox(g_hwnd, L"这台电脑接在哪一路？", items, cnt + 1, sel);
        if (pick < 0) return;
        DWORD port = (pick == 0) ? 0 : its[pick - 1].code;
        if (!cfgSetSelf(g_mons[i].key, port))
            MessageBoxW(g_hwnd, L"写 inputs.ini 失败，可能文件被占用或是只读。",
                        APP_TITLE, MB_ICONWARNING);
        loadConfig();
        SetEvent(g_evtWork);
        refreshSettings();
        return;
    }

    // ---- 重命名输入源：先选哪一路 ----
    if (id == SID_RENAME_ITEM) {
        if (g_monSel < 0 || g_monSel >= g_monTotal) return;
        if (!g_mons[g_monSel].key[0]) {
            MessageBoxW(g_hwnd, L"这块屏没识别出型号，配置里没有它的段，暂时改不了名。",
                        APP_TITLE, MB_ICONINFORMATION);
            return;
        }
        INPUT_ITEM *its = NULL;
        int cnt = itemsFor(g_monSel, &its);
        if (cnt <= 0) return;

        const WCHAR *items[8];
        for (int k = 0; k < cnt && k < 8; k++) items[k] = its[k].label;
        int pick = PickBox(g_hwnd, L"给哪一路输入改名？", items, cnt, 0);
        if (pick < 0) return;

        DWORD code = its[pick].code;
        WCHAR out[24];
        WCHAR title[96];
        swprintf(title, 96, L"重命名「%s」", its[pick].label);
        if (!RenameBox(g_hwnd, title, L"面板标题和按钮上都会用这个名字，改名后自动同步到对端",
                       its[pick].shortName, out, 24)) return;

        if (cfgSetItem(g_mons[g_monSel].key, its, cnt, pick, out)) {
            broadcastInputRename(g_mons[g_monSel].key, code, out, out);
            loadConfig();
            nameMonitors();
        } else {
            MessageBoxW(g_hwnd, L"写 inputs.ini 失败，可能文件被占用或是只读。",
                        APP_TITLE, MB_ICONWARNING);
        }
        refreshSettings();
        return;
    }

    switch (id) {
    case SID_AUTOSTART:
        setAutostart(!autostartEnabled());
        refreshSettings();
        break;

    case SID_SHARED: {
        const WCHAR *options[9]={L"自动识别"};
        WCHAR names[8][96],keys[8][32];
        int n=0,sel=0;
        for(int i=0;i<g_monTotal && n<8;i++) {
            if(uniqueMonitor(g_mons[i].key)!=i)continue;
            wcscpy(keys[n],g_mons[i].key);
            swprintf(names[n],96,L"%.40ls · %.7ls",g_mons[i].name,keys[n]);
            if(!_wcsicmp(keys[n],sharedKey))sel=n+1;
            options[n+1]=names[n];
            n++;
        }
        int p=PickBox(g_hwnd,L"仅允许此屏参与联动",options,n+1,sel);
        if(p<0)return;
        const WCHAR *key=p?keys[p-1]:L"";
        if(!_wcsicmp(key,sharedKey) || !mi_generate(pairingCode))return;
        stopPairing();
        peerPin[0]=0;
        wcscpy(sharedKey,key);
        saveOptions();configureLink();refreshSettings();SetEvent(g_evtWork);
        return;
    }
    case SID_RESET:
        if(MessageBoxW(g_hwnd,L"忘记此电脑并关闭联动？重新开启后会自动发现附近设备。",APP_TITLE,
                       MB_YESNO|MB_DEFBUTTON2)==IDYES && mi_generate(pairingCode)){
            stopPairing();
            peerPin[0]=0;
            g_linkOn=FALSE;
            saveOptions();configureLink();refreshSettings();
        }
        return;
    case SID_HIDE:
        g_autoHide=!g_autoHide;saveOptions();SetEvent(g_evtWork);refreshSettings();return;
    case SID_LINK:
        stopPairing();
        g_linkOn = !g_linkOn;
        saveOptions();configureLink();SetEvent(g_evtWork);
        refreshSettings();
        break;

    case SID_IMAGE_SYNC:
    case SID_TEXT_SYNC:
    case SID_FILES_SYNC: {
        ClipOption *option=clipOption(id);
        char binding[33];
        if(*option->binding)*option->binding=0;
        else if(clipPeerReady(binding))strcpy(option->binding,binding);
        else return;
        saveOptions();
        clipTick();
        refreshSettings();
        break;
    }
    case SID_CLIP_LIMIT: {
        const WCHAR *choices[]={L"10 MB",L"30 MB",L"50 MB"};
        const DWORD limits[]={10,30,50};
        int selected=clipLimitMB==10?0:clipLimitMB==50?2:1;
        int choice=PickBox(g_hwnd,L"单张图片上限",choices,3,selected);
        if(choice<0 || choice>=3 || choice==selected)return;
        // A new limit cancels the transport. Retire its pending UI events too.
        pauseClipboard();
        clipLimitMB=limits[choice];
        saveOptions();
        clipTick();
        refreshSettings();
        break;
    }

    case SID_EDITCFG:
        openConfigFile();
        break;

    case SID_UPDATE:
        if (g_onlineState == 2 && g_onlineInfo.hasUpdate) {
            promptOnlineUpdate();
        } else {
            startOnlineCheck(TRUE, FALSE);
        }
        break;

    case SID_ABOUT:
        showAbout();
        break;

    case SID_LOG:
        openDebugLog();
        break;
    }
}

// 打开调试日志。日志只在同目录存在 debug.on 时才写，所以先看看有没有
static void openDebugLog(void) {
    WCHAR dir[MAX_PATH];
    GetModuleFileNameW(NULL, dir, MAX_PATH);
    WCHAR *sl = wcsrchr(dir, L'\\');
    if (sl) sl[1] = 0;

    WCHAR log[MAX_PATH];
    swprintf(log, MAX_PATH, L"%sdebug.log", dir);
    if (GetFileAttributesW(log) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(NULL,
            L"还没有生成调试日志。\n\n"
            L"在程序所在目录新建一个空文件 debug.on，重启程序后就会开始记录。",
            APP_TITLE, MB_ICONINFORMATION);
        ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
        return;
    }
    ShellExecuteW(NULL, L"open", log, NULL, NULL, SW_SHOWNORMAL);
}

static void showAbout(void) {
    WCHAR msg[768];
    EnterCriticalSection(&g_cs);
    DWORD cur = g_cur; BOOL ok = g_curOk;
    LeaveCriticalSection(&g_cs);

    swprintf(msg, 768,
        L"%s\n\n"
        L"显示器：%s\n"
        L"型号码：%s\n"
        L"当前输入：%s\n"
        L"检测到 %d 台显示器\n"
        L"配置：inputs.ini（与本程序同目录）\n\n"
        L"通过 DDC/CI 协议（VCP 0x60）直接控制显示器，\n"
        L"无需安装任何运行时，不驻留服务。",
        APP_TITLE,
        (g_monSel >= 0 && g_monSel < g_monTotal) ? g_mons[g_monSel].name : L"（未识别）",
        g_devName[0] ? g_devName : L"",
        ok ? labelOf(cur) : L"读取失败",
        g_monTotal);

    MessageBoxW(g_hwnd, msg, APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

// 记住上次选的是哪台显示器（按型号码记，拔插/换口也不会错）
static void saveSelected(void) {    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MonitorInputSwitcher",
                        0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (g_monSel >= 0 && g_monSel < g_monTotal && g_mons[g_monSel].key[0])
        RegSetValueExW(k, L"MonitorKey", 0, REG_SZ, (const BYTE *)g_mons[g_monSel].key,
                       (DWORD)((wcslen(g_mons[g_monSel].key) + 1) * sizeof(WCHAR)));
    RegCloseKey(k);
}

static void restoreSelected(void) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MonitorInputSwitcher",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return;
    WCHAR key[40] = L"";
    DWORD sz = sizeof(key), t = 0;
    if (RegQueryValueExW(k, L"MonitorKey", NULL, &t, (LPBYTE)key, &sz) == ERROR_SUCCESS && key[0]) {
        for (int i = 0; i < g_monTotal; i++)
            if (!_wcsicmp(g_mons[i].key, key)) { g_monSel = i; break; }
    }
    RegCloseKey(k);
}

// 本机端口自动识别：配置里没写 self= 时，把第一次读到的当前输入记下来，
// 之后就知道"切到别的端口 = 离开了本机"。存在注册表，不污染配置文件。
static void saveSelfPort(const WCHAR *key, DWORD port) {
    if (!key || !key[0]) return;
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MonitorInputSwitcher",
                        0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    WCHAR name[48];
    swprintf(name, 48, L"Self_%s", key);
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&port, sizeof(port));
    RegCloseKey(k);
}

static BOOL loadSelfPort(const WCHAR *key, DWORD *out) {
    if (!key || !key[0]) return FALSE;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MonitorInputSwitcher",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return FALSE;
    WCHAR name[48];
    swprintf(name, 48, L"Self_%s", key);
    DWORD v = 0, sz = sizeof(v), t = 0;
    BOOL ok = RegQueryValueExW(k, name, NULL, &t, (LPBYTE)&v, &sz) == ERROR_SUCCESS;
    RegCloseKey(k);
    if (ok) *out = v;
    return ok;
}

static void showMenu(void) {
    EnterCriticalSection(&g_cs);
    DWORD cur = g_cur;
    BOOL ok = g_curOk && g_curMon==g_monSel && g_monSel<g_monTotal;
    popupKey[0]=0;
    PopupItem mons[4];
    int mn = g_monTotal > 4 ? 4 : g_monTotal;
    for (int i = 0; i < mn; i++) {
        ZeroMemory(&mons[i], sizeof(mons[i]));
        mons[i].code = (DWORD)i;
        wcsncpy(mons[i].label, g_mons[i].name, 47);
        mons[i].label[47] = 0;
        wcsncpy(mons[i].shortName, g_mons[i].name, 23);
        mons[i].shortName[23] = 0;
    }

    // 当前显示器的输入源
    INPUT_ITEM *its = NULL;
    int n = itemsFor(g_monSel, &its);
    if (n > 8) n = 8;
    PopupItem items[8];
    for (int i = 0; i < n; i++) {
        items[i].code = its[i].code;
        wcsncpy(items[i].label, its[i].label, 47);
        items[i].label[47] = 0;
        wcsncpy(items[i].shortName, its[i].shortName, 23);
        items[i].shortName[23] = 0;
    }

    // 锚点只在用户点托盘图标时取一次。换显示器后面板会自动重弹，
    // 那时桌面拓扑刚变过，系统可能已经把光标挪到别的屏上；
    // 若重新取 GetCursorPos，面板就会跟着跑到别的屏幕上。
    POINT pt;
    if (g_hasAnchor) {
        pt = g_anchor;
    } else {
        GetCursorPos(&pt);
        g_anchor = pt;
        g_hasAnchor = TRUE;
    }
    BOOL anyHidden = Disp_Pending() && g_monSel<g_monTotal &&
        (!g_hiddenKey[0] || !_wcsicmp(g_hiddenKey,g_mons[g_monSel].key));
    BOOL linked=sharedAt(g_monSel) && Link_Online();
    if(g_monSel>=0 && g_monSel<g_monTotal){
        wcscpy(popupKey,g_mons[g_monSel].key);
        for(int i=0;i<n;i++)popupCodes[i]=its[i].code;
        ok=ok && g_curDev[0] && !_wcsicmp(g_curDev,g_mons[g_monSel].devName);
    }
    if(!ok && linked && peerActive && g_peerSelfPort){cur=g_peerSelfPort;ok=TRUE;}
    int selected=g_monSel;
    DWORD local=selfPortFor(selected),peer=linked?g_peerSelfPort:0;
    BOOL shared=sharedAt(selected);
    LeaveCriticalSection(&g_cs);
    if(!PopupIsOpen())SetForegroundWindow(g_hwnd);
    PopupShow(g_hwnd,pt,mons,mn,selected,items,n,cur,ok,anyHidden,local,peer,shared,linked);
}

static void handleCommand(int id) {
    dbglog("命令 id=%d", id);

    if (id >= ID_MON_BASE && id < ID_MON_BASE + g_monTotal) {
        int idx = id - ID_MON_BASE;
        if (idx != g_monSel) {
            g_monSel = idx;
            g_curOk=FALSE;
            saveSelected();
            InterlockedExchange(&g_rescan, 1);
            if(PopupIsOpen())showMenu();
            SetEvent(g_evtWork);
        }
        return;
    }

    INPUT_ITEM *its = NULL;
    int n = itemsFor(g_monSel, &its);
    if (id >= ID_INPUT_BASE && id < ID_INPUT_BASE + n) {
        doSet(its[id - ID_INPUT_BASE].code);
    } else if (id == ID_PREV) {
        EnterCriticalSection(&g_cs);
        DWORD prev = g_prev;
        BOOL sameMon = (g_prevMon == g_monSel) &&
                       g_prevDev[0] && g_monSel >= 0 && g_monSel < g_monTotal &&
                       !_wcsicmp(g_prevDev, g_mons[g_monSel].devName);
        LeaveCriticalSection(&g_cs);
        if (sameMon) doSet(prev);
    } else if (id == ID_RESCAN) {
        InterlockedExchange(&g_rescan, 1);
        SetEvent(g_evtWork);
    } else if (id == ID_RESTORE) {
        InterlockedExchange(&pauseHide,1);
        doRestore();
    } else if (id >= ID_RENAME_BASE && id < ID_RENAME_BASE + n) {
        // 右键面板上的端口，直接改名
        doRenameInput(id - ID_RENAME_BASE);
    } else if (id == ID_SETTINGS || id == ID_LINK_SETTINGS) {
        openSettings(id == ID_LINK_SETTINGS);
    } else if (id == ID_EXIT) {
        DestroyWindow(g_hwnd);
    } else if (id >= 100 && id < 1000) {
        // Clipboard consent must come from an explicit settings interaction.
        if(clipOption(id) || id==SID_CLIP_LIMIT)return;
        // 设置窗口里的动作（SID_*）。正常走 setProc 的点击回调，
        // 这里只是让 --cmd 也能触发，方便自动化验证。
        onSettingsAction(id, g_monSel < 0 ? 0 : g_monSel);
    }
}

// ---------------- 窗口过程 ----------------
// Keep feedback on a visible monitor even if the cursor is on a shared
// display whose input is currently switched away. Never wait for a DDC scan.
static HMONITOR hudMonitor(void) {
    POINT pt={0};
    GetCursorPos(&pt);
    HMONITOR preferred=MonitorFromPoint(pt,MONITOR_DEFAULTTONEAREST),fallback=NULL;
    if(!TryEnterCriticalSection(&g_cs))return preferred;
    BOOL remote=peerActive && Link_Online();
    for(int i=0;i<g_monTotal;i++){
        HMONITOR mon=g_mons[i].hmon;
        if(!mon || g_mons[i].isHidden || (remote && sharedAt(i)))continue;
        if(!fallback || mon==preferred)fallback=mon;
    }
    LeaveCriticalSection(&g_cs);
    return fallback ? fallback : preferred;
}

static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_msgTaskbarCreated && msg == g_msgTaskbarCreated) {
        // Explorer 重启或任务栏重建后，重新把托盘图标加回去
        dbglog("收到 TaskbarCreated，重新注册托盘图标");
        if (addTrayIcon()) {
            KillTimer(hwnd, TIMER_TRAY_RETRY);
            updateTooltip();
        } else {
            SetTimer(hwnd, TIMER_TRAY_RETRY, 2000, NULL);
        }
        return 0;
    }

    switch (msg) {
    case WM_CLIPHUD:
        ClipHud_Dispatch();
        return 0;
    case WM_CLIPBOARDUPDATE:
        clipChanged();
        return 0;
    case WM_TIMER:
        if(wp==3){
            static int lastClipStatus=MI_CLIP_OFF;
            clipCleanupDue(GetTickCount64());
            pairingTick();
            clipTick();
            int status=mi_clip_status();
            if(status!=lastClipStatus){lastClipStatus=status;refreshSettings();}
            return 0;
        }
        if(wp==2){
            if(g_linkOn && !listening) listening=Link_Start(g_linkPort,onLinkEvent);
            if(g_linkOn)Link_SendHello();
            refreshSettings();return 0;
        }
        if (wp == TIMER_TRAY_RETRY) {
            if (addTrayIcon()) {
                KillTimer(hwnd, TIMER_TRAY_RETRY);
                updateTooltip();
                dbglog("定时重试注册托盘图标成功");
            }
        }
        return 0;

    case WM_SHOW_EXISTING:
        // 后台已运行，用户再次点击软件图标：补回托盘图标并直接弹出切换面板
        ensureTrayIcon();
        updateTooltip();
        g_hasAnchor = FALSE;
        showMenu();
        return 0;

    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_LBUTTONUP) {
            g_hasAnchor = FALSE;   // 用户主动点图标，重新取光标位置作锚点
            showMenu();
        }
        return 0;

    case WM_UPDATE_READY:
        promptUpdate();
        return 0;

    case WM_ONLINE_CHECK_DONE: {
        BOOL netOk = (wp != 0);
        BOOL manual = g_onlineManual;
        g_onlineManual = FALSE;
        UpdateOnlineInfo info;
        EnterCriticalSection(&g_cs);
        info = g_onlineInfo;
        LeaveCriticalSection(&g_cs);

        if (netOk && info.hasUpdate) {
            g_onlineState = 2;
            refreshSettings();
            if (manual || strcmp(g_onlineSkipVer, info.version) != 0) {
                promptOnlineUpdate();
            }
        } else {
            g_onlineState = 0;
            refreshSettings();
            if (manual) {
                if (netOk) {
                    MessageBoxW(g_hwnd, L"当前已是最新版本。", APP_TITLE, MB_OK | MB_ICONINFORMATION);
                } else {
                    int r = MessageBoxW(g_hwnd,
                        L"暂时无法从 GitHub 接口或发布页获取版本信息，请稍后重试。\n\n"
                        L"要在浏览器中打开 Releases 页面手动查看吗？",
                        APP_TITLE, MB_YESNO | MB_ICONWARNING);
                    if (r == IDYES) {
                        ShellExecuteW(NULL, L"open",
                                      L"https://github.com/wangjingye342/MonitorInput/releases/latest",
                                      NULL, NULL, SW_SHOWNORMAL);
                    }
                }
            }
        }
        return 0;
    }

    case WM_ONLINE_DL_DONE: {
        BOOL ok = (wp != 0);
        if (ok) {
            WCHAR dlPath[MAX_PATH];
            BOOL isSetup;
            EnterCriticalSection(&g_cs);
            wcsncpy(dlPath, g_onlineDlPath, MAX_PATH - 1);
            dlPath[MAX_PATH - 1] = 0;
            isSetup = g_onlineInfo.isSetup;
            LeaveCriticalSection(&g_cs);
            if (Update_RunDownloaded(dlPath, isSetup)) {
                dbglog("已启动更新安装程序，本进程退出");
                DestroyWindow(g_hwnd);
                return 0;
            }
        }
        g_onlineState = 2;
        refreshSettings();
        int r = MessageBoxW(g_hwnd,
            L"更新包下载、校验或启动失败。\n\n要在浏览器中打开 Releases 页面手动下载吗？",
            APP_TITLE, MB_YESNO | MB_ICONWARNING);
        if (r == IDYES) {
            ShellExecuteW(NULL, L"open",
                          L"https://github.com/wangjingye342/MonitorInput/releases/latest",
                          NULL, NULL, SW_SHOWNORMAL);
        }
        return 0;
    }

    case WM_SYNC_APPLY: {
        SYNC_OP ops[8];
        int cnt = 0;
        EnterCriticalSection(&g_cs);
        cnt = g_syncCount;
        if (cnt > 8) cnt = 8;
        for (int i = 0; i < cnt; i++) ops[i] = g_syncQ[i];
        g_syncCount = 0;
        LeaveCriticalSection(&g_cs);

        BOOL changed = FALSE;
        for (int i = 0; i < cnt; i++) {
            SYNC_OP *op = &ops[i];
            if (op->isMon) {
                if (!op->monKey[0] || !op->title[0]) continue;
                if (findMonitorByKey(op->monKey) < 0 && !findCfg(op->monKey)) continue;
                if (cfgSetName(op->monKey, op->title)) {
                    dbglog("已同步对端显示器名称：%ls -> %ls", op->monKey, op->title);
                    changed = TRUE;
                }
            } else {
                if (!op->port || !op->title[0]) continue;
                const WCHAR *targetKey = NULL;
                INPUT_ITEM *its = NULL;
                int n = 0;
                if (op->monKey[0]) {
                    int idx = findMonitorByKey(op->monKey);
                    if (idx >= 0) {
                        targetKey = g_mons[idx].key;
                        n = itemsFor(idx, &its);
                    } else {
                        MON_CFG *c = findCfg(op->monKey);
                        if (c) {
                            targetKey = c->key;
                            its = (c->itemCount > 0) ? c->items : g_defItems;
                            n = (c->itemCount > 0) ? c->itemCount : g_defCount;
                        }
                    }
                } else if (g_monSel >= 0 && g_monSel < g_monTotal && g_mons[g_monSel].key[0]) {
                    targetKey = g_mons[g_monSel].key;
                    n = itemsFor(g_monSel, &its);
                }
                if (targetKey && cfgSetItemFull(targetKey, its, n, op->port, op->title, op->shortName)) {
                    dbglog("已同步对端输入源名称：%ls 0x%02lX -> %ls|%ls",
                           targetKey, op->port, op->title, op->shortName);
                    changed = TRUE;
                }
            }
        }
        if (changed) {
            loadConfig();
            nameMonitors();
            refreshIcon();
            updateTooltip();
            refreshSettings();
        }
        return 0;
    }

    case WM_DONE:
        updateTooltip();
        refreshSettings();
        if(PopupIsOpen())showMenu();
        return 0;

    case WM_NOTICE: {
        NOTIFYICONDATAW nid={0};
        nid.cbSize=sizeof nid;nid.hWnd=hwnd;nid.uID=1;nid.uFlags=NIF_INFO;
        wcscpy(nid.szInfoTitle,APP_TITLE);wcsncpy(nid.szInfo,(WCHAR*)lp,255);
        Shell_NotifyIconW(NIM_MODIFY,&nid);return 0;
    }
    case WM_POWERBROADCAST:
        if(wp==PBT_APMSUSPEND || wp==PBT_APMRESUMEAUTOMATIC)pauseClipboard();
        // Fall through: power and display changes both invalidate DDC handles.
    case WM_DISPLAYCHANGE:
        InterlockedExchange(&g_rescan,1);SetEvent(g_evtWork);return TRUE;
    case WM_POPUP_RESULT:
        if(wp>=ID_INPUT_BASE && wp<ID_INPUT_BASE+8) {
            EnterCriticalSection(&g_cs);
            if(uniqueMonitor(popupKey)==g_monSel)doSet(popupCodes[wp-ID_INPUT_BASE]);
            else notice(L"显示器发生变化，请重新选择。");
            LeaveCriticalSection(&g_cs);
            return 0;
        }
        handleCommand((int)wp);
        return 0;

    case WM_CMD:
        handleCommand((int)wp);
        return 0;

    case WM_SWITCH_REQ:
        doSet((DWORD)wp);
        return 0;

    case WM_SETTINGCHANGE:
        refreshIcon();
        return 0;

    case WM_THEMECHANGED:
        refreshIcon();
        return 0;

    case WM_DESTROY: {
        pauseClipboard();
        ClipHud_Shutdown();
        mi_pair_free(pairSession);pairSession=NULL;
        NOTIFYICONDATAW nid = {0};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- 入口 ----------------
static void enableDpi(void) {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        typedef BOOL (WINAPI *PFN_SetCtx)(HANDLE);
        PFN_SetCtx f = (PFN_SetCtx)GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (f && f((HANDLE)-4)) return;
    }
    SetProcessDPIAware();
}

static BOOL loadDdc(void) {
    HMODULE dx = LoadLibraryA("dxva2.dll");
    if (!dx) return FALSE;
    pGetNumMons  = (PFN_GetNumMons)GetProcAddress(dx, "GetNumberOfPhysicalMonitorsFromHMONITOR");
    pGetMons     = (PFN_GetMons)GetProcAddress(dx, "GetPhysicalMonitorsFromHMONITOR");
    pDestroyMons = (PFN_DestroyMons)GetProcAddress(dx, "DestroyPhysicalMonitors");
    pGetVCP      = (PFN_GetVCP)GetProcAddress(dx, "GetVCPFeatureAndVCPFeatureReply");
    pSetVCP      = (PFN_SetVCP)GetProcAddress(dx, "SetVCPFeature");
    return pGetNumMons && pGetMons && pDestroyMons && pGetVCP && pSetVCP;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmdLine, int nShow) {
    (void)hPrev; (void)cmdLine; (void)nShow;
    g_hinst = hInst;
    GetModuleFileNameW(NULL, g_exePath, MAX_PATH);

    // 调试日志：同目录存在 debug.on 文件时启用，写入 debug.log
    {
        WCHAR dir[MAX_PATH];
        wcsncpy(dir, g_exePath, MAX_PATH - 1);
        dir[MAX_PATH - 1] = 0;
        WCHAR *s = wcsrchr(dir, L'\\');
        if (s) s[1] = 0;
        WCHAR on[MAX_PATH];
        swprintf(on, MAX_PATH, L"%sdebug.on", dir);
        if (GetFileAttributesW(on) != INVALID_FILE_ATTRIBUTES) {
            WideCharToMultiByte(CP_ACP, 0, on, -1, g_logPath, MAX_PATH, NULL, NULL);
            char *dot = strstr(g_logPath, "debug.on");
            if (dot) strcpy(dot, "debug.log");
            g_logOn = TRUE;
            FILE *fp = fopen(g_logPath, "w");
            if (fp) { fprintf(fp, "=== MonitorInput debug ===\n"); fclose(fp); }
        }
    }

    // 命令行：--apply-update <pid> <目标exe>  （自替换助手，见 update.c）
    {
        int ac = 0;
        LPWSTR *av = CommandLineToArgvW(GetCommandLineW(), &ac);
        if (av) {
            if (ac >= 2 && !_wcsicmp(av[1], L"--apply-update")) {
                int rc = Update_ApplySelf(ac, av);
                LocalFree(av);
                return rc;
            }
            LocalFree(av);
        }
    }

    // 命令行：--set 11  （供快捷方式/热键工具调用）
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && !_wcsicmp(argv[1], L"--set")) {
        if (loadDdc()) {
            InitializeCriticalSection(&g_cs);
            scanMonitors();
            restoreSelected();
            if (argc >= 4) g_monSel = (int)wcstoul(argv[3], NULL, 10) - 1;
            if (g_monSel < 0 || g_monSel >= g_monTotal) g_monSel = 0;
            if (openSelected()) {
                DWORD v = (DWORD)wcstoul(argv[2], NULL, 16);
                pSetVCP(g_hMon, 0x60, v);
            }
        }
        LocalFree(argv);
        return 0;
    }
    if (argv) LocalFree(argv);

    // 命令行：--cmd <id>  （按动作 id 触发一次，等价于点面板里的那一行）
    // 给自动化和热键工具用：MonitorInput.exe --cmd 2011 就是打开设置
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && !_wcsicmp(argv[1], L"--cmd")) {
        HWND w = FindWindowW(L"MonitorInputSwitcherWnd", NULL);
        int id = (int)wcstol(argv[2], NULL, 10);
        LocalFree(argv);
        if (w) { PostMessageW(w, WM_CMD, (WPARAM)id, 0); return 0; }
        return 1;
    }
    if (argv) LocalFree(argv);

    // 命令行：--hide \\.\DISPLAY12 / --show  （把某块屏摘掉 / 恢复）
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 2) {
        if (!_wcsicmp(argv[1], L"--hide") && argc >= 3) {
            BOOL ok = Disp_Hide(argv[2],L"");
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (!_wcsicmp(argv[1], L"--show")) {
            BOOL ok = Disp_Restore() || Disp_RecoverIfNeeded();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
    }
    if (argv) LocalFree(argv);

    enableDpi();

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MonitorInputSwitcher_Instance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有实例在后台运行：唤醒它补回托盘图标并直接弹出切换面板
        HWND existing = FindWindowW(L"MonitorInputSwitcherWnd", NULL);
        if (existing) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(existing, WM_SHOW_EXISTING, 0, 0);
        }
        CloseHandle(mutex);
        return 0;
    }

    if (!loadDdc()) {
        MessageBoxW(NULL, L"无法加载 dxva2.dll，系统可能过旧。", APP_TITLE, MB_ICONERROR);
        return 1;
    }

    InitializeCriticalSection(&g_cs);
    // Keep the snapshot until a matching restore or explicit local recovery.
    scanMonitors();      // 先枚举显示器，默认配置文件才能按实际设备生成
    loadConfig();
    nameMonitors();      // 配置里读过 name= 之后再套一次名字（scanMonitors 时配置还没读）
    restoreSelected();
    loadOptions();
    if(Disp_Pending()) {
        Disp_ReadHiddenKey(g_hiddenKey);
        // A 1.6 snapshot did not save its model. Only migrate unambiguous layouts.
        if(!g_hiddenKey[0]){
            int hidden=-1;
            for(int i=0;i<g_monTotal;i++) if(g_mons[i].isHidden) {
                if(hidden>=0){hidden=-1;break;}
                hidden=i;
            }
            if(hidden>=0)wcscpy(g_hiddenKey,g_mons[hidden].key);
        }
    }
    scanMonitors();
    restoreSelected();

    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"MonitorInputSwitcherWnd";
    RegisterClassExW(&wc);

    // 用普通顶层窗口（不显示、不进 Alt+Tab），而不是 message-only 窗口：
    // 只有真正的顶层窗口才能被 SetForegroundWindow 激活，弹出菜单才能正常接收点击。
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"MonitorInputSwitcherWnd", APP_TITLE,
                             WS_POPUP, 0, 0, 0, 0, NULL, NULL, hInst, NULL);
    if (!g_hwnd) return 1;
    ClipHud_Init(g_hwnd,hudMonitor);

    g_icon = buildIcon(32);
    if (!addTrayIcon()) {
        dbglog("启动时注册托盘图标失败，开启定时重试");
        SetTimer(g_hwnd, TIMER_TRAY_RETRY, 2000, NULL);
    }

    g_evtWork = CreateEventW(NULL, FALSE, TRUE, NULL);


    // 局域网联动：Mac 切回本机端口前会广播 RESTORE，收到就把屏幕恢复

    Link_SetVersion(APP_VERSION);

    listening=Link_Start(g_linkPort,onLinkEvent);
    if (!listening)
        dbglog("联动监听启动失败（端口 %d 可能被占用或被防火墙拦截）", g_linkPort);
    else
        dbglog("联动监听已启动，端口 %d，本机 %s，广播目标 %s",
               g_linkPort, Link_LocalIp(), Link_BroadcastTargets());

    // 启动时如果同目录下已经躺着新版本，先问一句；同时后台静默联网检查新版
    configureLink();
    pairSession=mi_pair_new();
    SetTimer(g_hwnd,3,1000,NULL);
    SetTimer(g_hwnd,2,4000,NULL);
    CreateThread(NULL,0,workerProc,NULL,0,NULL);
    promptUpdate();
    startOnlineCheck(FALSE, TRUE);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_icon) DestroyIcon(g_icon);
    return 0;
}
