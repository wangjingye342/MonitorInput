// ============================================================
//  MonitorInputSwitcher - 显示器输入源切换托盘工具
//  纯 Win32 / DDC-CI (VCP 0x60)，无运行时依赖，单文件 exe
//  编译: gcc -O2 -s -mwindows -o MonitorInput.exe tray.c -luser32 -lshell32 -lgdi32 -ladvapi32
// ============================================================
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include "popup.h"

#define APP_TITLE       L"显示器输入源切换"
#define APP_REG_NAME    L"MonitorInputSwitcher"
#define WM_TRAY         (WM_APP + 1)
#define WM_DONE         (WM_APP + 2)
#define WM_SETTLED      (WM_APP + 3)
// 外部触发：向本程序窗口 PostMessage(WM_SWITCH_REQ, 输入源代码, 0) 即可切换
#define WM_SWITCH_REQ   (WM_APP + 5)

#define ID_INPUT_BASE   1000
#define ID_PREV         2001
#define ID_RESCAN       2002
#define ID_AUTOSTART    2003
#define ID_ABOUT        2004
#define ID_EXIT         2005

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
static WCHAR  g_monDesc[128] = L"";
static WCHAR  g_devName[64] = L"";

// ---------------- 状态 ----------------
typedef struct { DWORD code; WCHAR label[48]; WCHAR shortName[24]; } INPUT_ITEM;
static INPUT_ITEM g_items[16];
static int  g_itemCount = 0;
static WCHAR g_monitorMatch[64] = L"";

static HWND   g_hwnd;
static HICON  g_icon;
static HINSTANCE g_hinst;
static HANDLE g_evtWork;
static CRITICAL_SECTION g_cs;
static volatile LONG g_pending = -1;   // -1 = 无待处理请求
static volatile LONG g_rescan  = 0;

static DWORD g_cur = 0;
static BOOL  g_curOk = FALSE;
static DWORD g_prev = 0;
static BOOL  g_hasPrev = FALSE;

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

// ---------------- 小工具 ----------------
static BOOL wcsContainsCI(const WCHAR *hay, const WCHAR *needle) {
    if (!needle || !*needle) return TRUE;
    WCHAR a[256], b[64];
    wcsncpy(a, hay, 255); a[255] = 0;
    wcsncpy(b, needle, 63); b[63] = 0;
    CharLowerW(a); CharLowerW(b);
    return wcsstr(a, b) != NULL;
}

static const WCHAR *labelOf(DWORD code) {
    for (int i = 0; i < g_itemCount; i++) if (g_items[i].code == code) return g_items[i].label;
    static WCHAR tmp[32];
    swprintf(tmp, 32, L"0x%02lX", code);
    return tmp;
}

// ---------------- 显示器句柄管理（只在工作线程里调用） ----------------
// EnumDisplayMonitors 回调：把 HMONITOR 收集到全局临时数组
static HMONITOR g_monBuf[16];
static int g_monCount = 0;
static BOOL CALLBACK monCB(HMONITOR h, HDC dc, LPRECT r, LPARAM p) {
    (void)dc; (void)r; (void)p;
    if (g_monCount < 16) g_monBuf[g_monCount++] = h;
    return TRUE;
}

static void releaseMonitor(void) {
    if (g_pmsCount > 0 && pDestroyMons) pDestroyMons(g_pmsCount, g_pms);
    g_pmsCount = 0;
    g_hMon = NULL;
}

static BOOL takeFromHmon(HMONITOR hm, BOOL requireName, BOOL *got) {
    DWORD n = 0;
    if (!pGetNumMons(hm, &n) || n == 0) return FALSE;
    PHYSICAL_MONITOR tmp[8];
    DWORD cnt = n > 8 ? 8 : n;
    if (!pGetMons(hm, cnt, tmp)) return FALSE;

    // 取输出名(\\.\DISPLAYn)与硬件 ID(MONITOR\XXX0000)，用于多屏时定位目标显示器
    WCHAR devName[64] = L"";
    WCHAR devId[256] = L"";
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, (LPMONITORINFO)&mi)) {
        wcsncpy(devName, mi.szDevice, 63);
        DISPLAY_DEVICEW dd;
        dd.cb = sizeof(dd);
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) wcsncpy(devId, dd.DeviceID, 255);
    }

    DWORD pick = (DWORD)-1;
    for (DWORD k = 0; k < cnt; k++) {
        DWORD cur = 0, maxv = 0, type = 0;
        if (!pGetVCP(tmp[k].h, 0x60, &type, &cur, &maxv)) continue;
        if (requireName) {
            BOOL hit = wcsContainsCI(tmp[k].desc, g_monitorMatch)
                    || wcsContainsCI(devName, g_monitorMatch)
                    || wcsContainsCI(devId, g_monitorMatch);
            if (!hit) continue;
        }
        pick = k;
        break;
    }
    if (pick == (DWORD)-1) { pDestroyMons(cnt, tmp); return FALSE; }

    memcpy(g_pms, tmp, sizeof(PHYSICAL_MONITOR) * cnt);
    g_pmsCount = cnt;
    g_hMon = tmp[pick].h;
    wcsncpy(g_monDesc, tmp[pick].desc, 127); g_monDesc[127] = 0;
    wcsncpy(g_devName, devName, 63); g_devName[63] = 0;
    *got = TRUE;
    return TRUE;
}

static BOOL acquireMonitor(void) {
    if (g_hMon) return TRUE;
    if (!pGetVCP) return FALSE;

    g_monCount = 0;
    EnumDisplayMonitors(NULL, NULL, monCB, 0);

    BOOL got = FALSE;
    if (g_monitorMatch[0]) {
        for (int i = 0; i < g_monCount && !got; i++) takeFromHmon(g_monBuf[i], TRUE, &got);
    }
    if (!got) {
        for (int i = 0; i < g_monCount && !got; i++) takeFromHmon(g_monBuf[i], FALSE, &got);
    }
    return got;
}

// ---------------- 工作线程 ----------------
static void updateTooltip(void) {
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
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static DWORD WINAPI workerProc(LPVOID unused) {
    (void)unused;
    for (;;) {
        WaitForSingleObject(g_evtWork, 5000);

        if (InterlockedExchange(&g_rescan, 0)) releaseMonitor();

        LONG pend = InterlockedExchange(&g_pending, -1);
        DWORD want = 0;
        BOOL didSwitch = FALSE;

        if (pend >= 0) {
            want = (DWORD)pend;
            EnterCriticalSection(&g_cs);
            if (g_curOk) { g_prev = g_cur; g_hasPrev = TRUE; }
            LeaveCriticalSection(&g_cs);
            if (acquireMonitor()) {
                SetLastError(0);
                BOOL r = pSetVCP(g_hMon, 0x60, want);
                dbglog("切换请求 -> 0x%02lX, SetVCPFeature=%s, err=%lu",
                     want, r ? "TRUE" : "FALSE", GetLastError());
                Sleep(1300);   // 等显示器切换稳定
                didSwitch = TRUE;
            } else {
                dbglog("切换请求 -> 0x%02lX 失败: 找不到可用的显示器句柄", want);
            }
        }

        // 读取当前输入源。注意：显示器切到别的接口后，本接口的 DDC 通道就断了，
        // 读不到属于正常现象（说明指令已经生效），所以只做短重试，不误报。
        BOOL ok = FALSE;
        DWORD cur = 0;
        int  attempts = didSwitch ? 3 : 3;
        int  gap      = 350;
        for (int attempt = 0; attempt < attempts && !ok; attempt++) {
            if (attempt) Sleep(gap);
            if (!acquireMonitor()) continue;
            DWORD maxv = 0, type = 0;
            cur = 0;
            ok = pGetVCP(g_hMon, 0x60, &type, &cur, &maxv);
            if (!ok) releaseMonitor();   // 句柄失效，重建后再试
        }

        if (didSwitch) dbglog("切换后回读 ok=%d 值=0x%02lX", ok, cur);

        EnterCriticalSection(&g_cs);
        g_curOk = ok;
        if (ok) g_cur = cur;
        LeaveCriticalSection(&g_cs);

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
    Shell_NotifyIconW(NIM_MODIFY, &nid);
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
static void writeDefaultConfig(const WCHAR *path) {
    const char *def =
        "; 泰坦军团 P275MV PLUS 增强版 —— 输入源配置\r\n"
        "; 格式: 输入源代码(十六进制)=全名|短名\r\n"
        ";       短名用于面板上的滑块，可省略；若某个名称对不上，把两行的值互换即可\r\n"
        ";       改完保存后重启本程序\r\n"
        ";\r\n"
        "; monitor: 多显示器时用于指定控制哪一台，可填型号关键字或输出名\r\n"
        ";          例如 monitor=P275  或  monitor=DISPLAY2 ；留空 = 自动选第一台支持 DDC 的\r\n"
        "monitor=\r\n"
        "10=DisplayPort|DP\r\n"
        "11=HDMI 1|HDMI1\r\n"
        "12=HDMI 2|HDMI2\r\n"
        "0F=USB-C|USB-C\r\n";
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(h, def, (DWORD)strlen(def), &w, NULL);
    CloseHandle(h);
}

static void setDefaultItems(void) {
    static const struct { DWORD c; const WCHAR *l; const WCHAR *s; } d[] = {
        {0x10, L"DisplayPort", L"DP"},
        {0x11, L"HDMI 1",      L"HDMI1"},
        {0x12, L"HDMI 2",      L"HDMI2"},
        {0x0F, L"USB-C",       L"USB-C"}
    };
    g_itemCount = 0;
    for (int i = 0; i < 4; i++) {
        g_items[g_itemCount].code = d[i].c;
        wcsncpy(g_items[g_itemCount].label, d[i].l, 47);
        wcsncpy(g_items[g_itemCount].shortName, d[i].s, 23);
        g_itemCount++;
    }
}

static void loadConfig(void) {
    setDefaultItems();

    WCHAR path[MAX_PATH];
    wcsncpy(path, g_exePath, MAX_PATH - 1);
    WCHAR *slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else wcscat(path, L"\\");
    wcscat(path, L"inputs.ini");

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { writeDefaultConfig(path); return; }

    char buf[8192];
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL);
    CloseHandle(h);
    buf[rd] = 0;

    int count = 0;
    INPUT_ITEM parsed[16];
    WCHAR match[64] = L"";

    char *line = buf;
    while (line && *line) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;

        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s);
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;

        if (*s && *s != ';' && *s != '#') {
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

                if (!_stricmp(k, "monitor")) {
                    MultiByteToWideChar(CP_UTF8, 0, v, -1, match, 64);
                } else if (count < 16) {
                    char *endp = NULL;
                    unsigned long code = strtoul(k, &endp, 16);
                    if (endp && endp != k && code <= 0xFF && v[0]) {
                        // 支持 "全名|短名"
                        char *bar = strchr(v, '|');
                        char *shortName = NULL;
                        if (bar) { *bar = 0; shortName = bar + 1; }

                        parsed[count].code = (DWORD)code;
                        MultiByteToWideChar(CP_UTF8, 0, v, -1, parsed[count].label, 48);
                        if (shortName && shortName[0])
                            MultiByteToWideChar(CP_UTF8, 0, shortName, -1, parsed[count].shortName, 24);
                        else
                            wcsncpy(parsed[count].shortName, parsed[count].label, 23);
                        parsed[count].shortName[23] = 0;
                        count++;
                    }
                }
            }
        }
        if (!nl) break;
        line = nl + 1;
    }

    if (count > 0) {
        g_itemCount = count;
        memcpy(g_items, parsed, sizeof(INPUT_ITEM) * count);
    }
    if (match[0]) { wcsncpy(g_monitorMatch, match, 63); g_monitorMatch[63] = 0; }
}

// ---------------- 菜单 ----------------
static void doSet(DWORD code) {
    InterlockedExchange(&g_pending, (LONG)code);
    SetEvent(g_evtWork);
}

static void showAbout(void) {
    WCHAR msg[512];
    EnterCriticalSection(&g_cs);
    DWORD cur = g_cur; BOOL ok = g_curOk;
    LeaveCriticalSection(&g_cs);

    swprintf(msg, 512,
        L"%s\n\n"
        L"显示器：%s %s\n"
        L"当前输入：%s\n"
        L"配置：inputs.ini（与本程序同目录）\n\n"
        L"通过 DDC/CI 协议（VCP 0x60）直接控制显示器，\n"
        L"无需安装任何运行时，不驻留服务，内存占用约 2 MB。",
        APP_TITLE,
        g_monDesc[0] ? g_monDesc : L"（未识别）",
        g_devName[0] ? g_devName : L"",
        ok ? labelOf(cur) : L"读取失败");

    MessageBoxW(g_hwnd, msg, APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

static void showMenu(void) {
    EnterCriticalSection(&g_cs);
    DWORD cur = g_cur; BOOL ok = g_curOk;
    LeaveCriticalSection(&g_cs);

    PopupItem items[16];
    int n = g_itemCount > 16 ? 16 : g_itemCount;
    for (int i = 0; i < n; i++) {
        items[i].code = g_items[i].code;
        wcsncpy(items[i].label, g_items[i].label, 47);
        items[i].label[47] = 0;
        wcsncpy(items[i].shortName, g_items[i].shortName, 23);
        items[i].shortName[23] = 0;
    }

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    PopupShow(g_hwnd, pt, items, n, cur, ok, autostartEnabled());
}

static void handleCommand(int id) {
    dbglog("命令 id=%d", id);
    if (id >= ID_INPUT_BASE && id < ID_INPUT_BASE + g_itemCount) {
        doSet(g_items[id - ID_INPUT_BASE].code);
    } else if (id == ID_PREV) {
        EnterCriticalSection(&g_cs);
        DWORD prev = g_prev;
        LeaveCriticalSection(&g_cs);
        doSet(prev);
    } else if (id == ID_RESCAN) {
        InterlockedExchange(&g_rescan, 1);
        SetEvent(g_evtWork);
    } else if (id == ID_AUTOSTART) {
        setAutostart(!autostartEnabled());
    } else if (id == ID_ABOUT) {
        showAbout();
    } else if (id == ID_EXIT) {
        DestroyWindow(g_hwnd);
    }
}

// ---------------- 窗口过程 ----------------
static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_LBUTTONUP) {
            showMenu();
        }
        return 0;

    case WM_DONE:
        updateTooltip();
        return 0;

    case WM_POPUP_RESULT:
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

    // 命令行：--set 11  （供快捷方式/热键工具调用）
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && !_wcsicmp(argv[1], L"--set")) {
        if (loadDdc() && acquireMonitor()) {
            DWORD v = (DWORD)wcstoul(argv[2], NULL, 16);
            pSetVCP(g_hMon, 0x60, v);
        }
        LocalFree(argv);
        return 0;
    }
    if (argv) LocalFree(argv);

    enableDpi();

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MonitorInputSwitcher_Instance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    if (!loadDdc()) {
        MessageBoxW(NULL, L"无法加载 dxva2.dll，系统可能过旧。", APP_TITLE, MB_ICONERROR);
        return 1;
    }

    InitializeCriticalSection(&g_cs);
    loadConfig();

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

    g_icon = buildIcon(32);

    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_icon;
    swprintf(nid.szTip, 128, L"%s", APP_TITLE);
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);

    g_evtWork = CreateEventW(NULL, FALSE, TRUE, NULL);
    CreateThread(NULL, 0, workerProc, NULL, 0, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_icon) DestroyIcon(g_icon);
    return 0;
}
