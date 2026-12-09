// settings.cpp — 分页卡片式设置窗口（与 macOS 端统一）
//
// 三个标签页，结构与 macOS 端一致：
//   0. 显示器       显示器改名 / 本机端口 / 重命名输入源
//   1. 局域网联动   启用联动 / 配对状态与搜索 / 本机地址 / 名称同步说明
//   2. 通用与诊断   开机自启 / 配置文件 / 检查更新 / 关于 / 对端版本 / 调试日志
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
static const int SET_W      = 460;
static const int TITLE_H    = 44;
static const int TAB_BAR_H  = 44;
static const int HEAD_H     = TITLE_H + TAB_BAR_H;  // 88
static const int H_GROUP    = 24;
static const int H_ROW      = 40;
static const int H_SEP      = 10;
static const int PAD_X      = 18;
static const int PAD_TOP    = 12;
static const int PAD_BOT    = 18;
static const int CARD_GAP   = 14;
static const int TAB_COUNT  = 3;
static const int MAX_ROWS   = 48;

static const WCHAR *TAB_NAMES[TAB_COUNT] = {
    L"显示器",
    L"局域网联动",
    L"通用与诊断"
};

typedef struct {
    BOOL   used;
    SetRow rows[MAX_ROWS];
    int    n;
    int    tab;            // 当前选中的标签页 0..2
    SetActionFn cb;
    UiTheme th;
    float  scale;
    int    w, h;           // 像素
    int    hover;          // 当前悬停的 rows 下标，-1 = 无
    int    hoverTab;       // 当前悬停的 tab 下标，-1 = 无
    BOOL   hoverClose;
    BOOL   tracking;
    RECT   rowDip[MAX_ROWS]; // 当前 tab 下每一行的 DIP 区域
    BOOL   rowVis[MAX_ROWS];
} SET;

static SET g_set;
static BOOL g_setClassReady = FALSE;
static BOOL g_pickClassReady = FALSE;

static int S(float v) { return (int)(v * g_set.scale + 0.5f); }

static void computeSize(void);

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

static void applyDpi(HWND h, int dpi) {
    if (dpi <= 0) dpi = 96;
    g_set.scale = dpi / 96.0f;
    int oldH = g_set.h;
    int oldW = g_set.w;
    computeSize();
    RECT r;
    GetWindowRect(h, &r);
    if (g_set.h != oldH || g_set.w != oldW) {
        SetWindowPos(h, NULL, r.left, r.top, g_set.w, g_set.h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(h, NULL, FALSE);
}

static COLORREF blend(COLORREF a, COLORREF b, float t) {
    int r = (int)(GetRValue(a) * (1 - t) + GetRValue(b) * t);
    int g = (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t);
    int bl = (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t);
    return RGB(r, g, bl);
}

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

// ---------------- 分页布局计算 ----------------
static RectF tabTrackDip(void) {
    return RectF((REAL)PAD_X, (REAL)(TITLE_H + 4), (REAL)(SET_W - PAD_X * 2), 32.0f);
}

static RectF tabItemDip(int t) {
    RectF tr = tabTrackDip();
    float pad = 3.0f;
    float gap = 3.0f;
    float w = (tr.Width - pad * 2 - gap * (TAB_COUNT - 1)) / TAB_COUNT;
    return RectF(tr.X + pad + t * (w + gap), tr.Y + pad, w, tr.Height - pad * 2);
}

static RectF closeBtnDip(void) {
    return RectF((REAL)(SET_W - PAD_X - 24), (REAL)(TITLE_H / 2.0f - 12), 24.0f, 24.0f);
}

static void computeSize(void) {
    int y = HEAD_H + PAD_TOP;
    BOOL anyBefore = FALSE;
    BOOL inCard = FALSE;

    for (int i = 0; i < g_set.n; i++) {
        g_set.rowVis[i] = FALSE;
        ZeroMemory(&g_set.rowDip[i], sizeof(RECT));
        if (g_set.rows[i].tab != g_set.tab) continue;

        int kind = g_set.rows[i].kind;
        if (kind == SR_SEP) {
            if (inCard) { inCard = FALSE; }
            y += H_SEP;
            continue;
        }
        if (kind == SR_GROUP) {
            if (anyBefore) y += CARD_GAP;
            inCard = FALSE;
            g_set.rowVis[i] = TRUE;
            g_set.rowDip[i].left = PAD_X;
            g_set.rowDip[i].top = y;
            g_set.rowDip[i].right = SET_W - PAD_X;
            g_set.rowDip[i].bottom = y + H_GROUP;
            y += H_GROUP + 4;
            anyBefore = TRUE;
            continue;
        }

        // SR_ROW / SR_SWITCH
        inCard = TRUE;
        g_set.rowVis[i] = TRUE;
        g_set.rowDip[i].left = PAD_X;
        g_set.rowDip[i].top = y;
        g_set.rowDip[i].right = SET_W - PAD_X;
        g_set.rowDip[i].bottom = y + H_ROW;
        y += H_ROW;
        anyBefore = TRUE;
    }

    int hgt = y + PAD_BOT;
    if (hgt < 260) hgt = 260;
    g_set.h = S((float)hgt);
    g_set.w = S((float)SET_W);
}

// ---------------- 绘制 ----------------
static void drawSwitch(Graphics &g, RECT r, BOOL on) {
    float w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    RectF track((REAL)r.left, (REAL)r.top, w, h);
    GraphicsPath p;
    RoundRectPath(&p, track, h / 2.0f);

    Color trackC = on ? C(g_set.th.accent)
                      : (g_set.th.dark ? Color(255, 76, 78, 88) : Color(255, 200, 203, 210));
    SolidBrush tb(trackC);
    g.FillPath(&tb, &p);

    float pad = 2.5f;
    float knob = h - pad * 2;
    float kx = on ? (track.X + w - knob - pad) : (track.X + pad);
    SolidBrush kb(Color(255, 255, 255, 255));
    g.FillEllipse(&kb, kx, track.Y + pad, knob, knob);
}

static void drawCard(Graphics &g, int topY, int botY) {
    if (botY <= topY) return;
    RectF card((REAL)PAD_X, (REAL)topY, (REAL)(SET_W - PAD_X * 2), (REAL)(botY - topY));
    GraphicsPath p;
    RoundRectPath(&p, card, 10.0f);

    COLORREF fillRef = g_set.th.dark
        ? blend(g_set.th.panel, RGB(255, 255, 255), 0.055f)
        : blend(g_set.th.panel, RGB(255, 255, 255), 0.65f);
    if (!g_set.th.dark && fillRef == g_set.th.panel)
        fillRef = blend(g_set.th.panel, RGB(0, 0, 0), 0.028f);

    SolidBrush cb(C(fillRef));
    g.FillPath(&cb, &p);

    Pen border(g_set.th.dark ? Color(26, 255, 255, 255) : Color(22, 0, 0, 0), 1.0f);
    g.DrawPath(&border, &p);
}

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

        SolidBrush bg(C(g_set.th.panel));
        g.FillRectangle(&bg, 0, 0, W, H);

        g.ScaleTransform(sc, sc);

        const WCHAR *fam = L"Microsoft YaHei UI";
        { FontFamily ff(fam); if (!ff.IsAvailable()) fam = L"Segoe UI"; }
        FontFamily ff(fam);

        Font fTitle(&ff, 14.0f, FontStyleBold, UnitPixel);
        Font fTab(&ff, 12.0f, FontStyleRegular, UnitPixel);
        Font fTabSel(&ff, 12.0f, FontStyleBold, UnitPixel);
        Font fGroup(&ff, 11.5f, FontStyleBold, UnitPixel);
        Font fRow(&ff, 13.0f, FontStyleRegular, UnitPixel);
        Font fVal(&ff, 12.0f, FontStyleRegular, UnitPixel);

        // ---- 标题栏 ----
        Text2(g, L"MonitorInput 设置", &fTitle, RectF((REAL)PAD_X, 0, 260, (REAL)TITLE_H),
              C(g_set.th.textMain), StringAlignmentNear);

        // 关闭按钮
        {
            RectF crClose = closeBtnDip();
            if (g_set.hoverClose) {
                GraphicsPath cp;
                RoundRectPath(&cp, crClose, 6.0f);
                SolidBrush hb(C(blend(g_set.th.panel,
                    g_set.th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), 0.08f)));
                g.FillPath(&hb, &cp);
            }
            float cx = crClose.X + crClose.Width / 2.0f;
            float cy = crClose.Y + crClose.Height / 2.0f;
            Pen pen(C(g_set.hoverClose ? g_set.th.textMain : g_set.th.textSub), 1.4f);
            pen.SetStartCap(LineCapRound);
            pen.SetEndCap(LineCapRound);
            g.DrawLine(&pen, (REAL)(cx - 4), (REAL)(cy - 4), (REAL)(cx + 4), (REAL)(cy + 4));
            g.DrawLine(&pen, (REAL)(cx + 4), (REAL)(cy - 4), (REAL)(cx - 4), (REAL)(cy + 4));
        }

        // ---- 顶部分段标签栏（显示器 | 局域网联动 | 通用与诊断） ----
        {
            RectF tr = tabTrackDip();
            GraphicsPath tp;
            RoundRectPath(&tp, tr, 8.0f);
            COLORREF trackRef = blend(g_set.th.panel,
                g_set.th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0),
                g_set.th.dark ? 0.065f : 0.055f);
            SolidBrush tb(C(trackRef));
            g.FillPath(&tb, &tp);

            for (int t = 0; t < TAB_COUNT; t++) {
                RectF ir = tabItemDip(t);
                BOOL sel = (t == g_set.tab);
                BOOL hov = (t == g_set.hoverTab) && !sel;
                if (sel) {
                    GraphicsPath sp;
                    RoundRectPath(&sp, ir, 6.0f);
                    COLORREF pillRef = g_set.th.dark
                        ? blend(g_set.th.panel, RGB(255, 255, 255), 0.16f)
                        : RGB(255, 255, 255);
                    SolidBrush sb(C(pillRef));
                    g.FillPath(&sb, &sp);
                    Pen bp(g_set.th.dark ? Color(32, 255, 255, 255) : Color(22, 0, 0, 0), 1.0f);
                    g.DrawPath(&bp, &sp);
                } else if (hov) {
                    GraphicsPath hp;
                    RoundRectPath(&hp, ir, 6.0f);
                    SolidBrush hb(C(blend(trackRef,
                        g_set.th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), 0.06f)));
                    g.FillPath(&hb, &hp);
                }

                Text2(g, TAB_NAMES[t], sel ? &fTabSel : &fTab, ir,
                      C(sel ? g_set.th.textMain : g_set.th.textSub), StringAlignmentCenter);
            }
        }

        // 顶部分割线
        {
            Pen p(g_set.th.dark ? Color(24, 255, 255, 255) : Color(18, 0, 0, 0), 1.0f);
            g.DrawLine(&p, 0.0f, (REAL)(HEAD_H - 0.5f), (REAL)SET_W, (REAL)(HEAD_H - 0.5f));
        }

        // ---- 先画每组连续行的圆角卡片背景 ----
        {
            int i = 0;
            while (i < g_set.n) {
                if (!g_set.rowVis[i] ||
                    (g_set.rows[i].kind != SR_ROW && g_set.rows[i].kind != SR_SWITCH)) {
                    i++;
                    continue;
                }
                int start = i;
                int topY = g_set.rowDip[i].top;
                int botY = g_set.rowDip[i].bottom;
                while (i + 1 < g_set.n && g_set.rowVis[i + 1] &&
                       (g_set.rows[i + 1].kind == SR_ROW || g_set.rows[i + 1].kind == SR_SWITCH)) {
                    i++;
                    botY = g_set.rowDip[i].bottom;
                }
                drawCard(g, topY, botY);

                // 卡片内行间细分割线
                Pen sep(g_set.th.dark ? Color(20, 255, 255, 255) : Color(16, 0, 0, 0), 1.0f);
                for (int k = start + 1; k <= i; k++) {
                    float ly = (float)g_set.rowDip[k].top + 0.5f;
                    g.DrawLine(&sep, (REAL)(PAD_X + 14), ly, (REAL)(SET_W - PAD_X - 14), ly);
                }
                i++;
            }
        }

        // ---- 画各行文字、开关与悬停态 ----
        for (int i = 0; i < g_set.n; i++) {
            if (!g_set.rowVis[i]) continue;
            SetRow *r = &g_set.rows[i];
            RECT rd = g_set.rowDip[i];
            int y = rd.top;
            int rh = rd.bottom - rd.top;

            if (r->kind == SR_GROUP) {
                Text2(g, r->label, &fGroup,
                      RectF((REAL)(PAD_X + 4), (REAL)y, (REAL)(SET_W - PAD_X * 2 - 8), (REAL)rh),
                      C(g_set.th.textSub), StringAlignmentNear);
                continue;
            }

            BOOL hov = (i == g_set.hover) && r->enabled;
            if (hov) {
                GraphicsPath hp;
                RoundRectPath(&hp, RectF((REAL)(PAD_X + 4), (REAL)(y + 3),
                                         (REAL)(SET_W - PAD_X * 2 - 8), (REAL)(rh - 6)), 7.0f);
                SolidBrush hb(C(blend(g_set.th.panel,
                    g_set.th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0),
                    g_set.th.dark ? 0.11f : 0.055f)));
                g.FillPath(&hb, &hp);
            }

            Color lc = C(r->enabled ? g_set.th.textMain : g_set.th.textSub);
            float textL = (REAL)(PAD_X + 14);
            float textR = (REAL)(SET_W - PAD_X - 14);

            if (r->kind == SR_SWITCH) {
                Text2(g, r->label, &fRow, RectF(textL, (REAL)y, textR - textL - 52, (REAL)rh),
                      lc, StringAlignmentNear);
                RECT sw;
                sw.left = (int)(textR - 38);
                sw.right = (int)textR;
                sw.top = (int)(y + (rh - 22) / 2.0f);
                sw.bottom = (int)(y + (rh + 22) / 2.0f);
                drawSwitch(g, sw, r->on);
            } else {
                float valRight = r->enabled ? (textR - 14) : textR;
                Text2(g, r->label, &fRow, RectF(textL, (REAL)y, 175, (REAL)rh),
                      lc, StringAlignmentNear);
                if (r->value[0]) {
                    Text2(g, r->value, &fVal,
                          RectF(textL + 135, (REAL)y, valRight - (textL + 135), (REAL)rh),
                          C(g_set.th.textSub), StringAlignmentFar);
                }
                if (r->enabled) {
                    // 右侧轻提示箭头 ›
                    float cx = textR - 5.0f;
                    float cy = y + rh / 2.0f;
                    Pen cp(C(g_set.th.textSub), 1.3f);
                    cp.SetStartCap(LineCapRound);
                    cp.SetEndCap(LineCapRound);
                    g.DrawLine(&cp, cx - 3.0f, cy - 4.0f, cx + 1.0f, cy);
                    g.DrawLine(&cp, cx + 1.0f, cy, cx - 3.0f, cy + 4.0f);
                }
            }
        }
    }

    BitBlt(dc0, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

// ---------------- 命中 ----------------
static int hitTab(HWND h, int x, int y) {
    float sc = scOf(h);
    if (sc <= 0) sc = 1.0f;
    float dx = x / sc, dy = y / sc;
    for (int t = 0; t < TAB_COUNT; t++) {
        RectF r = tabItemDip(t);
        if (dx >= r.X && dx < r.X + r.Width && dy >= r.Y && dy < r.Y + r.Height) return t;
    }
    return -1;
}

static BOOL hitClose(HWND h, int x, int y) {
    float sc = scOf(h);
    if (sc <= 0) sc = 1.0f;
    float dx = x / sc, dy = y / sc;
    RectF r = closeBtnDip();
    return dx >= r.X && dx < r.X + r.Width && dy >= r.Y && dy < r.Y + r.Height;
}

static int hitRow(HWND h, int x, int y) {
    float sc = scOf(h);
    if (sc <= 0) sc = 1.0f;
    float dx = x / sc, dy = y / sc;
    for (int i = 0; i < g_set.n; i++) {
        if (!g_set.rowVis[i]) continue;
        if (g_set.rows[i].kind != SR_ROW && g_set.rows[i].kind != SR_SWITCH) continue;
        RECT r = g_set.rowDip[i];
        if (dx >= r.left && dx < r.right && dy >= r.top && dy < r.bottom) return i;
    }
    return -1;
}

static void switchTab(HWND h, int tab) {
    if (tab < 0 || tab >= TAB_COUNT || tab == g_set.tab) return;
    g_set.tab = tab;
    g_set.hover = -1;
    int oldH = g_set.h;
    computeSize();
    if (g_set.h != oldH) {
        RECT r;
        GetWindowRect(h, &r);
        SetWindowPos(h, NULL, r.left, r.top, g_set.w, g_set.h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(h, NULL, FALSE);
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
        if (!g_set.tracking) {
            TRACKMOUSEEVENT tme;
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            tme.dwHoverTime = 0;
            TrackMouseEvent(&tme);
            g_set.tracking = TRUE;
        }
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int i = hitRow(h, x, y);
        int t = hitTab(h, x, y);
        BOOL cl = hitClose(h, x, y);
        if (i != g_set.hover || t != g_set.hoverTab || cl != g_set.hoverClose) {
            g_set.hover = i;
            g_set.hoverTab = t;
            g_set.hoverClose = cl;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_set.tracking = FALSE;
        if (g_set.hover != -1 || g_set.hoverTab != -1 || g_set.hoverClose) {
            g_set.hover = -1;
            g_set.hoverTab = -1;
            g_set.hoverClose = FALSE;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        float sc = scOf(h);
        if (sc > 0 && y < (int)(TITLE_H * sc) && !hitClose(h, x, y)) {
            ReleaseCapture();
            SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (hitClose(h, x, y)) { SettingsDismiss(); return 0; }
        int t = hitTab(h, x, y);
        if (t >= 0) { switchTab(h, t); return 0; }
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
    int prevTab = g_set.tab;
    if (g_set.used) SettingsDismiss();

    ZeroMemory(&g_set, sizeof(g_set));
    g_set.used = TRUE;
    g_set.cb = fn;
    g_set.tab = (prevTab >= 0 && prevTab < TAB_COUNT) ? prevTab : STAB_DISPLAY;
    g_set.n = (n > MAX_ROWS) ? MAX_ROWS : n;
    for (int i = 0; i < g_set.n; i++) g_set.rows[i] = rows[i];
    g_set.hover = -1;
    g_set.hoverTab = -1;

    PopupGetTheme(&g_set.th);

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

    g_set.n = (n > MAX_ROWS) ? MAX_ROWS : n;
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

        SolidBrush bg(C(g_pick.th.panel));
        g.FillRectangle(&bg, 0, 0, W, H);
        g.ScaleTransform(sc, sc);

        const WCHAR *fam = L"Microsoft YaHei UI";
        { FontFamily ff(fam); if (!ff.IsAvailable()) fam = L"Segoe UI"; }
        FontFamily ff(fam);
        Font fTitle(&ff, 13.5f, FontStyleBold, UnitPixel);
        Font fRow(&ff, 13.0f, FontStyleRegular, UnitPixel);

        Text2(g, g_pick.title, &fTitle, RectF(18, 0, 260, 46), C(g_pick.th.textMain),
              StringAlignmentNear);

        for (int i = 0; i < g_pick.n; i++) {
            float y = (float)(46 + i * 34);
            if (i == g_pick.hover) {
                GraphicsPath hp;
                RoundRectPath(&hp, RectF(6, y + 1, 300 - 12, 32), 8);
                SolidBrush hb(C(blend(g_pick.th.panel,
                    g_pick.th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), 0.07f)));
                g.FillPath(&hb, &hp);
            }
            BOOL on = (i == g_pick.sel);
            Text2(g, g_pick.items[i], &fRow, RectF(20, y, 240, 34),
                  C(on ? g_pick.th.textMain : g_pick.th.textSub), StringAlignmentNear);
            if (on) {
                SolidBrush db(C(g_pick.th.accent));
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
