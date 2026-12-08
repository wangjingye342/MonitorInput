// settings.c — 独立的设置窗口
//
// 为什么单独开窗口：主面板要一眼看完、点一下就切走，塞十几个设置项会挤成一团。
// 这里用普通窗口（不是分层窗口），因为要能弹输入框、下拉列表，还要能一直开着。
// 外观仍然跟主面板一套：同一份主题色、同样的圆角和行高。
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <math.h>
#include <stdio.h>
#include "settings.h"
#include "popup.h"     // UiTheme / PopupGetTheme

using namespace Gdiplus;

#define SET_CLASS  L"MISettingsWnd"
#define PICK_CLASS L"MIPickBoxWnd"

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
typedef HRESULT (WINAPI *PFN_DwmSet2)(HWND, DWORD, LPCVOID, DWORD);

// ---------------- 布局常量（DIP） ----------------
static const int SET_W     = 420;
static const int HEAD_H    = 54;
static const int H_GROUP   = 30;
static const int H_ROW     = 36;
static const int H_SEP     = 10;
static const int PAD_X     = 18;
static const int PAD_BOT   = 14;
static const int RADIUS    = 12;

typedef struct {
    BOOL  used;
    SetRow rows[40];
    int    n;
    SetActionFn cb;
    UiTheme th;
    float  scale;
    int    w, h;          // 像素
    int    hover;
    RECT   rcClose;
    RECT   rc[40];
    int    order[40];     // 行下标（画的时候用）
    BOOL   inited;
} SET;

static SET g_set;
static BOOL g_setClassReady = FALSE;
static BOOL g_pickClassReady = FALSE;

static int S(float v) { return (int)(v * g_set.scale + 0.5f); }

static void computeSize(void);

// 某个监视器自己的 DPI。不要用 owner 窗口的 DPI——弹出窗口可能开在另一块屏上，
// 两块屏缩放不同就会算错尺寸（150% 的屏上开出 100% 大小的窗）。
static int dpiOfMon(HMONITOR hm) {
    int d = 96;
    if (hm) {
        HMODULE s = LoadLibraryW(L"shcore.dll");
        if (s) {
            typedef HRESULT (WINAPI *PFN)(HMONITOR, int, UINT*, UINT*);
            PFN f = (PFN)GetProcAddress(s, "GetDpiForMonitor");
            if (f) {
                UINT x = 96, y = 96;
                if (SUCCEEDED(f(hm, 0, &x, &y)) && x > 0) d = (int)x;
            }
            FreeLibrary(s);
        }
    }
    return d;
}

static int dpiOfWindow(HWND h) {
    if (!h) return 96;
    HMONITOR hm = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    int d = dpiOfMon(hm);
    if (d <= 0) {
        d = (int)GetDpiForWindow(h);
        if (d <= 0) d = 96;
    }
    return d;
}

// WM_DPICHANGED：把窗口挪到新 DPI 的屏上时，重新按新缩放排版。
// 不做这一步的话，拖到另一块屏上会变成半大不小的样子。
static void applyDpi(HWND h, int dpi) {
    if (dpi <= 0) dpi = 96;
    g_set.scale = dpi / 96.0f;
    int oldH = g_set.h;
    computeSize();
    RECT r;
    GetWindowRect(h, &r);
    if (g_set.h != oldH) {
        SetWindowPos(h, NULL, r.left, r.top, g_set.w, g_set.h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    g_set.rcClose.left = (int)((SET_W - PAD_X - 16) * g_set.scale);
    g_set.rcClose.right = (int)((SET_W - PAD_X + 8) * g_set.scale);
    g_set.rcClose.top = (int)((HEAD_H / 2.0f - 12) * g_set.scale);
    g_set.rcClose.bottom = (int)((HEAD_H / 2.0f + 12) * g_set.scale);
    InvalidateRect(h, NULL, FALSE);
}

static COLORREF blend(COLORREF a, COLORREF b, float t) {
    int r = (int)(GetRValue(a) * (1 - t) + GetRValue(b) * t);
    int g = (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t);
    int bl = (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t);
    return RGB(r, g, bl);
}

// COLORREF -> GDI+ Color（必须显式补上 alpha，否则默认 alpha=0，画出来是全透明）
static Color C(COLORREF c) { return Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

static void RoundRectPath(GraphicsPath *p, RectF r, float rad) {
    float d = rad * 2;
    if (d > r.Width) d = r.Width;
    if (d > r.Height) d = r.Height;
    p->AddArc(r.X, r.Y, d, d, 180, 90);
    p->AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p->AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p->AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p->CloseFigure();
}

static void Text2(Graphics &g, const WCHAR *s, Font *f, RectF rc, Color c, StringAlignment al) {
    SolidBrush br(c);
    StringFormat sf;
    sf.SetAlignment(al);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g.DrawString(s, -1, f, rc, &sf, &br);
}

// ---------------- 高度 ----------------
static int rowHeight(int kind) {
    if (kind == SR_GROUP) return H_GROUP;
    if (kind == SR_SEP)   return H_SEP;
    return H_ROW;
}

static void computeSize(void) {
    int hgt = HEAD_H + PAD_BOT;
    for (int i = 0; i < g_set.n; i++) hgt += rowHeight(g_set.rows[i].kind);
    g_set.h = S(hgt);
    g_set.w = S(SET_W);
}

// ---------------- 绘制 ----------------
static void drawSwitch(Graphics &g, RECT r, BOOL on) {
    float w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    RectF track((REAL)r.left, (REAL)r.top, w, h);
    GraphicsPath p;
    RoundRectPath(&p, track, h / 2);

    Color trackC = on ? Color(255, GetRValue(g_set.th.accent), GetGValue(g_set.th.accent),
                              GetBValue(g_set.th.accent))
                      : (g_set.th.dark ? Color(255, 78, 80, 90) : Color(255, 205, 207, 214));
    SolidBrush tb(trackC);
    g.FillPath(&tb, &p);

    float knob = h - 6;
    float kx = on ? (track.X + w - knob - 3) : (track.X + 3);
    SolidBrush kb(Color(255, 255, 255, 255));
    g.FillEllipse(&kb, kx, track.Y + 3, knob, knob);
}

// 实际缩放：永远按"客户区宽度 / 设计宽度"现算。
// 不缓存 g_set.scale —— 窗口可能被系统按 DPI 调整过大小，缓存值会和实际对不上，
// 画出来就只有左上角一块。
static float scOf(HWND h) {
    RECT cr;
    if (!h || !GetClientRect(h, &cr) || cr.right <= 0) return g_set.scale;
    return (float)cr.right / (float)SET_W;
}

static void paint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc0 = BeginPaint(h, &ps);

    RECT cr;
    GetClientRect(h, &cr);
    int W = cr.right > 0 ? cr.right : g_set.w;
    int H = cr.bottom > 0 ? cr.bottom : g_set.h;
    float sc = (float)W / (float)SET_W;

    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bmp = CreateCompatibleBitmap(dc0, W, H);
    HGDIOBJ old = SelectObject(dc, bmp);

    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        // 背景
        SolidBrush bg(Color(255, GetRValue(g_set.th.panel), GetGValue(g_set.th.panel),
                            GetBValue(g_set.th.panel)));
        g.FillRectangle(&bg, 0, 0, W, H);

        g.ScaleTransform(sc, sc);

        const WCHAR *fam = L"Microsoft YaHei UI";
        { FontFamily ff(fam); if (!ff.IsAvailable()) fam = L"Segoe UI"; }
        FontFamily ff(fam);

        Font fTitle(&ff, 14.0f, FontStyleBold, UnitPixel);
        Font fGroup(&ff, 11.0f, FontStyleRegular, UnitPixel);
        Font fRow(&ff, 13.0f, FontStyleRegular, UnitPixel);
        Font fVal(&ff, 12.0f, FontStyleRegular, UnitPixel);

        // 标题
        Text2(g, L"设置", &fTitle, RectF(PAD_X, 0, 200, HEAD_H), C(g_set.th.textMain),
              StringAlignmentNear);

        // 关闭按钮
        {
            float cx = SET_W - PAD_X - 9, cy = HEAD_H / 2.0f;
            Color xc = C(g_set.th.textSub);
            Pen pen(xc, 1.4f);
            pen.SetStartCap(LineCapRound);
            pen.SetEndCap(LineCapRound);
            g.DrawLine(&pen, (REAL)(cx - 4), (REAL)(cy - 4), (REAL)(cx + 4), (REAL)(cy + 4));
            g.DrawLine(&pen, (REAL)(cx + 4), (REAL)(cy - 4), (REAL)(cx - 4), (REAL)(cy + 4));
        }

        // 顶部细分割
        {
            Pen p(Color(g_set.th.dark ? 22 : 16, 0, 0, 0), 1.0f);
            g.DrawLine(&p, (REAL)PAD_X, (REAL)(HEAD_H - 0.5f), (REAL)(SET_W - PAD_X), (REAL)(HEAD_H - 0.5f));
        }

        int y = HEAD_H;
        for (int i = 0; i < g_set.n; i++) {
            SetRow *r = &g_set.rows[i];
            int rh = rowHeight(r->kind);

            if (r->kind == SR_SEP) {
                Pen p(g_set.th.dark ? Color(24, 255, 255, 255) : Color(20, 0, 0, 0), 1.0f);
                float ly = y + rh / 2.0f;
                g.DrawLine(&p, (REAL)PAD_X, (REAL)ly, (REAL)(SET_W - PAD_X), (REAL)ly);
                y += rh;
                continue;
            }

            if (r->kind == SR_GROUP) {
                Text2(g, r->label, &fGroup, RectF(PAD_X, (float)y, SET_W - PAD_X * 2, (float)rh),
                      Color(255, GetRValue(g_set.th.textSub), GetGValue(g_set.th.textSub),
                            GetBValue(g_set.th.textSub)),
                      StringAlignmentNear);
                y += rh;
                continue;
            }

            // 普通行 / 开关行
            BOOL hov = (i == g_set.hover) && r->enabled;
            if (hov) {
                GraphicsPath hp;
                RoundRectPath(&hp, RectF(6, (float)y + 2, SET_W - 12, (float)rh - 4), 8);
                SolidBrush hb(Color(255,
                    GetRValue(blend(g_set.th.panel, g_set.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f)),
                    GetGValue(blend(g_set.th.panel, g_set.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f)),
                    GetBValue(blend(g_set.th.panel, g_set.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f))));
                g.FillPath(&hb, &hp);
            }

            Color lc = C(r->enabled ? g_set.th.textMain : g_set.th.textSub);

            if (r->kind == SR_SWITCH) {
                Text2(g, r->label, &fRow, RectF(PAD_X, (float)y, SET_W - PAD_X * 2 - 60, (float)rh),
                      lc, StringAlignmentNear);
                // 注意：这里已经在 ScaleTransform 之后，坐标要用 DIP，
                // 不能再乘一遍 scale，否则 150% 缩放下开关会被画到窗口外面。
                RECT sw;
                sw.left = SET_W - PAD_X - 44;
                sw.right = SET_W - PAD_X;
                sw.top = (int)(y + (rh - 24) / 2.0f);
                sw.bottom = (int)(y + (rh + 24) / 2.0f);
                drawSwitch(g, sw, r->on);
            } else {
                Text2(g, r->label, &fRow, RectF(PAD_X, (float)y, SET_W - PAD_X * 2 - 130, (float)rh),
                      lc, StringAlignmentNear);
                if (r->value[0])
                    Text2(g, r->value, &fVal, RectF(PAD_X + 120, (float)y, SET_W - PAD_X * 2 - 120, (float)rh),
                          Color(255, GetRValue(g_set.th.textSub), GetGValue(g_set.th.textSub),
                                GetBValue(g_set.th.textSub)),
                          StringAlignmentFar);
            }

            y += rh;
        }
    }

    BitBlt(dc0, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

// ---------------- 命中 ----------------
static int hitRow(HWND h, int x, int y) {
    (void)x;
    float sc = scOf(h);
    if (sc <= 0) sc = 1.0f;
    int yy = HEAD_H;
    for (int i = 0; i < g_set.n; i++) {
        int rh = rowHeight(g_set.rows[i].kind);
        int top = (int)(yy * sc), bot = (int)((yy + rh) * sc);
        if (y >= top && y < bot) {
            if (g_set.rows[i].kind == SR_ROW || g_set.rows[i].kind == SR_SWITCH) return i;
            return -1;
        }
        yy += rh;
    }
    return -1;
}

// ---------------- 窗口过程 ----------------
static LRESULT CALLBACK setProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT:
        paint(h);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        int i = hitRow(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i != g_set.hover) { g_set.hover = i; InvalidateRect(h, NULL, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        // 关闭按钮的热区按当前实际缩放现算
        float sc = scOf(h);
        RECT rc;
        rc.left = (int)((SET_W - PAD_X - 16) * sc);
        rc.right = (int)((SET_W - PAD_X + 8) * sc);
        rc.top = (int)((HEAD_H / 2.0f - 12) * sc);
        rc.bottom = (int)((HEAD_H / 2.0f + 12) * sc);
        POINT pt = { x, y };
        if (PtInRect(&rc, pt)) { SettingsDismiss(); return 0; }
        int i = hitRow(h, x, y);
        if (i >= 0 && g_set.rows[i].enabled && g_set.cb) {
            g_set.cb(g_set.rows[i].id, g_set.rows[i].index);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { SettingsDismiss(); return 0; }
        return 0;
    case WM_DPICHANGED:
        applyDpi(h, HIWORD(wp));
        return 0;
    case WM_CLOSE:
        SettingsDismiss();
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void ensureClass(void) {
    if (g_setClassReady) return;
    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, NULL);

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = setProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = SET_CLASS;
    wc.style = CS_DROPSHADOW;
    RegisterClassExW(&wc);
    g_setClassReady = TRUE;
}

// ---------------- 对外接口 ----------------
void SettingsShow(HWND owner, const SetRow *rows, int n, SetActionFn fn) {
    ensureClass();
    if (g_set.used) SettingsDismiss();

    ZeroMemory(&g_set, sizeof(g_set));
    g_set.used = TRUE;
    g_set.cb = fn;
    g_set.n = (n > 40) ? 40 : n;
    for (int i = 0; i < g_set.n; i++) g_set.rows[i] = rows[i];
    g_set.hover = -1;

    PopupGetTheme(&g_set.th);

    // 先把窗口该落在哪块屏定下来，再按那块屏的 DPI 算尺寸
    int x, y;
    HMONITOR target = NULL;
    if (owner && IsWindow(owner)) {
        RECT r;
        GetWindowRect(owner, &r);
        POINT pt = { (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
        target = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    } else {
        POINT p;
        GetCursorPos(&p);
        target = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    }

    int dpi = dpiOfMon(target);
    if (dpi <= 0) dpi = 96;
    g_set.scale = dpi / 96.0f;
    computeSize();

    // 关闭按钮热区
    g_set.rcClose.left = (int)((SET_W - PAD_X - 16) * g_set.scale);
    g_set.rcClose.right = (int)((SET_W - PAD_X + 8) * g_set.scale);
    g_set.rcClose.top = (int)((HEAD_H / 2.0f - 12) * g_set.scale);
    g_set.rcClose.bottom = (int)((HEAD_H / 2.0f + 12) * g_set.scale);

    if (target) {
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(target, &mi);
        x = (mi.rcWork.left + mi.rcWork.right - g_set.w) / 2;
        y = (mi.rcWork.top + mi.rcWork.bottom - g_set.h) / 2;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
    } else {
        POINT p;
        GetCursorPos(&p);
        x = p.x - g_set.w / 2;
        y = p.y - g_set.h / 2;
    }

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, SET_CLASS, L"MonitorInput 设置",
                             WS_POPUP | WS_CLIPCHILDREN,
                             x, y, g_set.w, g_set.h, owner, NULL,
                             GetModuleHandleW(NULL), NULL);
    if (!h) { g_set.used = FALSE; return; }

    {
        HMODULE dw = LoadLibraryW(L"dwmapi.dll");
        if (dw) {
            PFN_DwmSet2 set = (PFN_DwmSet2)GetProcAddress(dw, "DwmSetWindowAttribute");
            if (set) {
                DWORD corner = 2;
                set(h, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
                BOOL dk = g_set.th.dark;
                set(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dk, sizeof(dk));
            }
            FreeLibrary(dw);
        }
    }

    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(h);
}

void SettingsUpdate(const SetRow *rows, int n) {
    if (!g_set.used) return;
    HWND h = FindWindowW(SET_CLASS, NULL);
    if (!h) return;

    g_set.n = (n > 40) ? 40 : n;
    for (int i = 0; i < g_set.n; i++) g_set.rows[i] = rows[i];
    if (g_set.hover >= g_set.n) g_set.hover = -1;

    int oldH = g_set.h;
    computeSize();
    if (g_set.h != oldH) {
        RECT r;
        GetWindowRect(h, &r);
        SetWindowPos(h, NULL, r.left, r.top, g_set.w, g_set.h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(h, NULL, FALSE);
}

void SettingsDismiss(void) {
    HWND h = FindWindowW(SET_CLASS, NULL);
    if (h) DestroyWindow(h);
    g_set.used = FALSE;
}

BOOL SettingsIsOpen(void) {
    return g_set.used && FindWindowW(SET_CLASS, NULL) != NULL;
}

// ============================================================
//  PickBox：通用单选列表
// ============================================================
typedef struct {
    BOOL  used;
    WCHAR title[64];
    const WCHAR *const *items;
    int   n;
    int   sel;
    int   hover;
    BOOL  done;
    UiTheme th;
    float scale;
    int   w, h;
    int   rowTop;
} PICK;

static PICK g_pick;

#define PICK_W 300

static int P(float v) { return (int)(v * g_pick.scale + 0.5f); }

// 同 scOf：按客户区宽度现算缩放
static float psc(HWND h) {
    RECT cr;
    if (!h || !GetClientRect(h, &cr) || cr.right <= 0) return g_pick.scale;
    return (float)cr.right / (float)PICK_W;
}

static void pickPaint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc0 = BeginPaint(h, &ps);

    RECT cr;
    GetClientRect(h, &cr);
    int W = cr.right > 0 ? cr.right : g_pick.w;
    int H = cr.bottom > 0 ? cr.bottom : g_pick.h;
    float sc = (float)W / (float)PICK_W;

    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bmp = CreateCompatibleBitmap(dc0, W, H);
    HGDIOBJ old = SelectObject(dc, bmp);

    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        SolidBrush bg(Color(255, GetRValue(g_pick.th.panel), GetGValue(g_pick.th.panel),
                            GetBValue(g_pick.th.panel)));
        g.FillRectangle(&bg, 0, 0, W, H);
        g.ScaleTransform(sc, sc);

        const WCHAR *fam = L"Microsoft YaHei UI";
        { FontFamily ff(fam); if (!ff.IsAvailable()) fam = L"Segoe UI"; }
        FontFamily ff(fam);
        Font fTitle(&ff, 13.5f, FontStyleBold, UnitPixel);
        Font fRow(&ff, 13.0f, FontStyleRegular, UnitPixel);
        Font fMark(&ff, 12.0f, FontStyleBold, UnitPixel);

        Text2(g, g_pick.title, &fTitle, RectF(18, 0, 260, 46), C(g_pick.th.textMain),
              StringAlignmentNear);

        for (int i = 0; i < g_pick.n; i++) {
            float y = (float)(46 + i * 34);
            if (i == g_pick.hover) {
                GraphicsPath hp;
                RoundRectPath(&hp, RectF(6, y + 1, 300 - 12, 32), 8);
                SolidBrush hb(Color(255,
                    GetRValue(blend(g_pick.th.panel, g_pick.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f)),
                    GetGValue(blend(g_pick.th.panel, g_pick.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f)),
                    GetBValue(blend(g_pick.th.panel, g_pick.th.dark ? RGB(255,255,255) : RGB(0,0,0), 0.07f))));
                g.FillPath(&hb, &hp);
            }
            BOOL on = (i == g_pick.sel);
            Text2(g, g_pick.items[i], &fRow, RectF(20, y, 240, 34),
                  C(on ? g_pick.th.textMain : g_pick.th.textSub), StringAlignmentNear);
            if (on) {
                SolidBrush db(Color(255, GetRValue(g_pick.th.accent), GetGValue(g_pick.th.accent),
                                    GetBValue(g_pick.th.accent)));
                g.FillEllipse(&db, (REAL)(300 - 26), (REAL)(y + 13), (REAL)8, (REAL)8);
            }
        }
    }

    BitBlt(dc0, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

static LRESULT CALLBACK pickProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: pickPaint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: {
        int y = GET_Y_LPARAM(lp);
        float sc = psc(h);
        if (sc <= 0) sc = 1.0f;
        int i = (int)((y - 46 * sc) / (34 * sc));
        if (i < 0 || i >= g_pick.n) i = -1;
        if (i != g_pick.hover) { g_pick.hover = i; InvalidateRect(h, NULL, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int y = GET_Y_LPARAM(lp);
        float sc = psc(h);
        if (sc <= 0) sc = 1.0f;
        int i = (int)((y - 46 * sc) / (34 * sc));
        if (i >= 0 && i < g_pick.n) {
            g_pick.sel = i;
            g_pick.done = TRUE;
            DestroyWindow(h);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { g_pick.done = TRUE; DestroyWindow(h); }
        return 0;
    case WM_CLOSE:
        g_pick.done = TRUE;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int PickBox(HWND owner, const WCHAR *title, const WCHAR *const *items, int n, int sel) {
    if (!g_pickClassReady) {
        GdiplusStartupInput gsi;
        ULONG_PTR token = 0;
        GdiplusStartup(&token, &gsi, NULL);
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = pickProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = PICK_CLASS;
        wc.style = CS_DROPSHADOW;
        RegisterClassExW(&wc);
        g_pickClassReady = TRUE;
    }
    if (n <= 0) return -1;

    ZeroMemory(&g_pick, sizeof(g_pick));
    g_pick.used = TRUE;
    wcsncpy(g_pick.title, title ? title : L"请选择", 63);
    g_pick.items = items;
    g_pick.n = n;
    g_pick.sel = sel;
    g_pick.hover = -1;
    PopupGetTheme(&g_pick.th);

    // 弹窗跟着鼠标走，所以 DPI 要按鼠标所在的那块屏算
    POINT p;
    GetCursorPos(&p);
    HMONITOR hm = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);

    int dpi = dpiOfMon(hm);
    if (dpi <= 0) dpi = 96;
    g_pick.scale = dpi / 96.0f;
    g_pick.w = P(PICK_W);
    g_pick.h = P(46 + n * 34 + 14);

    int x = p.x - g_pick.w / 2;
    int y = p.y - g_pick.h / 2;
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, &mi)) {
        if (x + g_pick.w > mi.rcWork.right)  x = mi.rcWork.right - g_pick.w - P(16);
        if (y + g_pick.h > mi.rcWork.bottom) y = mi.rcWork.bottom - g_pick.h - P(16);
        if (x < mi.rcWork.left) x = mi.rcWork.left + P(16);
        if (y < mi.rcWork.top)  y = mi.rcWork.top + P(16);
    }

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, PICK_CLASS, L"",
                             WS_POPUP, x, y, g_pick.w, g_pick.h,
                             owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!h) return -1;

    {
        HMODULE dw = LoadLibraryW(L"dwmapi.dll");
        if (dw) {
            PFN_DwmSet2 set = (PFN_DwmSet2)GetProcAddress(dw, "DwmSetWindowAttribute");
            if (set) {
                DWORD corner = 2;
                set(h, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
                BOOL dk = g_pick.th.dark;
                set(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dk, sizeof(dk));
            }
            FreeLibrary(dw);
        }
    }

    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);

    MSG msg;
    while (!g_pick.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (IsWindow(h)) DestroyWindow(h);

    int r = g_pick.sel;
    g_pick.used = FALSE;
    return r;
}
