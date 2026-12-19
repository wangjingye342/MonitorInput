// renamebox.c - 自绘重命名小窗
//   为什么不用 UpdateLayeredWindow 自绘输入框：中文名要能输入，必须靠真实 EDIT 控件走 IME，
//   所以这里用普通窗口 + 子控件，背景/边框/按钮自己画，外观和弹出面板保持一致。
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <stdio.h>
#include <string.h>
#include "renamebox.h"
#include "popup.h"

#define RB_CLASS   L"MIRenameBoxWnd"
#define IDC_EDIT   101
#define IDC_OK     102
#define IDC_CANCEL 103

// DWM 属性（避免依赖新版 SDK 头文件）
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

typedef HRESULT (WINAPI *PFN_DwmSet)(HWND, DWORD, LPCVOID, DWORD);

typedef struct {
    UiTheme th;
    HFONT   fTitle, fText, fBtn;
    HWND    edit, ok, cancel;
    WNDPROC oldEdit;
    WCHAR   title[64];
    WCHAR   hint[128];
    WCHAR   result[64];
    BOOL    accepted;
    BOOL    done;
    int     w, h;         // DIP 尺寸
    float   scale;
    HBRUSH  brField;
} RB;

static RB g_rb;

static int DIP(float v) { return (int)(v * g_rb.scale + 0.5f); }

// ---------------- 布局 ----------------
static void LayoutChildren(void) {
    int pad  = DIP(18);
    int editY = DIP(66), editH = DIP(34);
    int btnH = DIP(32), btnY = g_rb.h - DIP(18) - btnH;
    int okW  = DIP(84), caW = DIP(84);

    int w = g_rb.w;
    MoveWindow(g_rb.edit, pad, editY, w - pad * 2, editH, TRUE);
    MoveWindow(g_rb.ok, w - pad - okW, btnY, okW, btnH, TRUE);
    MoveWindow(g_rb.cancel, w - pad - okW - DIP(8) - caW, btnY, caW, btnH, TRUE);
}

static void Finish(BOOL accept) {
    if (g_rb.done) return;
    if (accept) {
        GetWindowTextW(g_rb.edit, g_rb.result, 64);
        // 去掉首尾空白
        WCHAR *s = g_rb.result;
        while (*s == L' ' || *s == L'\t') s++;
        WCHAR *e = s + wcslen(s);
        while (e > s && (e[-1] == L' ' || e[-1] == L'\t')) *--e = 0;
        if (!s[0]) return;                  // 空名字不接受
        if (s != g_rb.result) memmove(g_rb.result, s, (wcslen(s) + 1) * sizeof(WCHAR));
        g_rb.accepted = TRUE;
    }
    g_rb.done = TRUE;
    DestroyWindow(GetParent(g_rb.edit));
}

// ---------------- 子类化输入框：回车确定 / Esc 取消 / Tab 换焦点 ----------------
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN) {
        if (wp == VK_RETURN) { Finish(TRUE);  return 0; }
        if (wp == VK_ESCAPE) { Finish(FALSE); return 0; }
        if (wp == VK_TAB)    { SetFocus(g_rb.ok); return 0; }
    }
    if (m == WM_CHAR && (wp == VK_RETURN || wp == 27)) return 0;   // 别响提示音
    return CallWindowProcW(g_rb.oldEdit, h, m, wp, lp);
}

// ---------------- 绘制 ----------------
static void DrawBtn(HDC dc, RECT rc, const WCHAR *text, BOOL primary, BOOL hot) {
    HBRUSH br;
    COLORREF bg, fg;
    if (primary) {
        bg = hot ? RGB((GetRValue(g_rb.th.accent) * 88) / 100,
                       (GetGValue(g_rb.th.accent) * 88) / 100,
                       (GetBValue(g_rb.th.accent) * 88) / 100)
                 : g_rb.th.accent;
        fg = g_rb.th.onAccent;
    } else {
        bg = hot ? (g_rb.th.dark ? RGB(54, 76, 112) : RGB(232, 232, 236))
                 : (g_rb.th.dark ? RGB(40, 56, 84) : RGB(240, 240, 244));
        fg = g_rb.th.textMain;
    }
    br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, primary ? bg : g_rb.th.fieldBorder);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, DIP(24), DIP(24));
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    HGDIOBJ of = SelectObject(dc, g_rb.fBtn);
    DrawTextW(dc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

static void Paint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);

    RECT cr;
    GetClientRect(h, &cr);

    HBRUSH bg = CreateSolidBrush(g_rb.th.panel);
    FillRect(dc, &cr, bg);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);

    // 标题
    SetTextColor(dc, g_rb.th.textMain);
    HGDIOBJ of = SelectObject(dc, g_rb.fTitle);
    RECT tr = { DIP(18), DIP(16), g_rb.w - DIP(18), DIP(40) };
    DrawTextW(dc, g_rb.title, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // 说明
    if (g_rb.hint[0]) {
        SetTextColor(dc, g_rb.th.textSub);
        SelectObject(dc, g_rb.fText);
        RECT hr = { DIP(18), DIP(41), g_rb.w - DIP(18), DIP(61) };
        DrawTextW(dc, g_rb.hint, -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, of);

    // 输入框描边（EDIT 自己填背景，这里只补一圈边框，让白底不那么突兀）
    RECT er = { DIP(18) - 1, DIP(66) - 1, g_rb.w - DIP(18) + 1, DIP(66) + DIP(34) + 1 };
    HPEN fp = CreatePen(PS_SOLID, 1, g_rb.th.fieldBorder);
    HGDIOBJ op = SelectObject(dc, fp);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, er.left, er.top, er.right, er.bottom, DIP(16), DIP(16));
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(fp);

    // 按钮
    RECT r;
    GetWindowRect(g_rb.ok, &r);
    MapWindowPoints(NULL, h, (POINT *)&r, 2);
    DrawBtn(dc, r, L"确定", TRUE, FALSE);

    GetWindowRect(g_rb.cancel, &r);
    MapWindowPoints(NULL, h, (POINT *)&r, 2);
    DrawBtn(dc, r, L"取消", FALSE, FALSE);

    EndPaint(h, &ps);
}

// ---------------- 窗口过程 ----------------
static LRESULT CALLBACK rbProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: {
        int dpi = GetDpiForWindow(h);
        if (dpi <= 0) dpi = 96;
        g_rb.scale = dpi / 96.0f;

        PopupGetTheme(&g_rb.th);

        NONCLIENTMETRICSW ncm;
        ZeroMemory(&ncm, sizeof(ncm));
        ncm.cbSize = sizeof(ncm);
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);

        LOGFONTW lf = ncm.lfMessageFont;
        lf.lfHeight = -DIP(13);
        wcscpy(lf.lfFaceName, L"Microsoft YaHei UI");
        g_rb.fText = CreateFontIndirectW(&lf);
        lf.lfHeight = -DIP(14);
        lf.lfWeight = FW_SEMIBOLD;
        g_rb.fTitle = CreateFontIndirectW(&lf);
        lf.lfHeight = -DIP(13);
        lf.lfWeight = FW_NORMAL;
        g_rb.fBtn = CreateFontIndirectW(&lf);

        g_rb.brField = CreateSolidBrush(g_rb.th.field);

        g_rb.edit = CreateWindowExW(0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 10, 10, h, (HMENU)IDC_EDIT, GetModuleHandleW(NULL), NULL);
        SendMessageW(g_rb.edit, WM_SETFONT, (WPARAM)g_rb.fText, TRUE);
        SendMessageW(g_rb.edit, EM_SETLIMITTEXT, 40, 0);
        SendMessageW(g_rb.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELONG(DIP(8), DIP(8)));
        SetWindowTheme(g_rb.edit, g_rb.th.dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        g_rb.oldEdit = (WNDPROC)SetWindowLongPtrW(g_rb.edit, GWLP_WNDPROC, (LONG_PTR)EditProc);

        g_rb.ok = CreateWindowExW(0, L"BUTTON", L"确定",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, h, (HMENU)IDC_OK, GetModuleHandleW(NULL), NULL);
        g_rb.cancel = CreateWindowExW(0, L"BUTTON", L"取消",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, h, (HMENU)IDC_CANCEL, GetModuleHandleW(NULL), NULL);

        LayoutChildren();
        return 0;
    }
    case WM_PAINT:
        Paint(h);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
        if (di->CtlID == IDC_OK || di->CtlID == IDC_CANCEL) {
            DrawBtn(di->hDC, di->rcItem, di->CtlID == IDC_OK ? L"确定" : L"取消",
                    di->CtlID == IDC_OK, (di->itemState & ODS_SELECTED) != 0);
            return TRUE;
        }
        return FALSE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, g_rb.th.textMain);
        SetBkColor(dc, g_rb.th.field);
        return (LRESULT)g_rb.brField;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_OK)     { Finish(TRUE);  return 0; }
        if (id == IDC_CANCEL) { Finish(FALSE); return 0; }
        return 0;
    }
    case WM_CLOSE:
        Finish(FALSE);
        return 0;
    case WM_DESTROY:
        g_rb.done = TRUE;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------- 对外接口 ----------------
BOOL RenameBox(HWND owner, const WCHAR *title, const WCHAR *hint,
               const WCHAR *init, WCHAR *out, int cch) {
    if (!out || cch <= 1) return FALSE;

    static BOOL clsReady = FALSE;
    HINSTANCE hi = GetModuleHandleW(NULL);
    if (!clsReady) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = rbProc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = RB_CLASS;
        wc.style = CS_DROPSHADOW;
        RegisterClassExW(&wc);
        clsReady = TRUE;
    }

    ZeroMemory(&g_rb, sizeof(g_rb));
    wcsncpy(g_rb.title, title ? title : L"重命名", 63);
    g_rb.title[63] = 0;
    if (hint) { wcsncpy(g_rb.hint, hint, 127); g_rb.hint[127] = 0; }

    int dpi = 96;
    if (owner && IsWindow(owner)) dpi = GetDpiForWindow(owner);
    if (dpi <= 0) dpi = 96;
    g_rb.scale = dpi / 96.0f;
    g_rb.w = DIP(348);
    g_rb.h = DIP(172);

    // 开在鼠标处：用户刚在面板上点完那一行，光标就在原地，弹窗出现在手边最自然
    POINT p;
    GetCursorPos(&p);
    int x = p.x - g_rb.w / 2;
    int y = p.y - g_rb.h / 2;
    HMONITOR hm = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, &mi)) {
        if (x + g_rb.w > mi.rcWork.right)  x = mi.rcWork.right - g_rb.w - DIP(16);
        if (y + g_rb.h > mi.rcWork.bottom) y = mi.rcWork.bottom - g_rb.h - DIP(16);
        if (x < mi.rcWork.left) x = mi.rcWork.left + DIP(16);
        if (y < mi.rcWork.top)  y = mi.rcWork.top + DIP(16);
    }

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, RB_CLASS, L"",
                             WS_POPUP | WS_CLIPCHILDREN,
                             x, y, g_rb.w, g_rb.h, owner, NULL, hi, NULL);
    if (!h) return FALSE;

    // Win11：圆角 + 深色，输入框的滚动条/光标才跟着主题走
    {
        HMODULE dw = LoadLibraryW(L"dwmapi.dll");
        if (dw) {
            PFN_DwmSet set = (PFN_DwmSet)GetProcAddress(dw, "DwmSetWindowAttribute");
            if (set) {
                DWORD corner = 2;   // DWMWCP_ROUND
                set(h, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
                BOOL dk = g_rb.th.dark;
                set(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dk, sizeof(dk));
            }
            FreeLibrary(dw);
        }
    }

    SetWindowTextW(g_rb.edit, init ? init : L"");
    SendMessageW(g_rb.edit, EM_SETSEL, 0, -1);

    ShowWindow(h, SW_SHOWNOACTIVATE);
    SetForegroundWindow(h);
    SetFocus(g_rb.edit);

    // 模态循环：只等这个小窗结束，期间托盘的其它消息照常处理
    MSG msg;
    while (!g_rb.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (IsWindow(h)) DestroyWindow(h);

    if (g_rb.accepted) {
        wcsncpy(out, g_rb.result, cch - 1);
        out[cch - 1] = 0;
    }
    if (g_rb.fText)  DeleteObject(g_rb.fText);
    if (g_rb.fTitle) DeleteObject(g_rb.fTitle);
    if (g_rb.fBtn)   DeleteObject(g_rb.fBtn);
    if (g_rb.brField) DeleteObject(g_rb.brField);
    return g_rb.accepted;
}
