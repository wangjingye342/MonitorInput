// popup.cpp - 自绘弹出面板 v2
//   布局：标题行 + 输入源滑块(分段控件) + 开机自启 + 关于/退出
//   动效：面板淡入、滑块缓动滑动、悬停高亮
//   实现：GDI+ 画到 32bpp PARGB 位图 → UpdateLayeredWindow 贴屏
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <math.h>
#include <stdio.h>
#include "popup.h"

using namespace Gdiplus;

#define ID_AUTOSTART  2003
#define ID_ABOUT      2004
#define ID_EXIT       2005

// ---------------- 主题 ----------------
struct Theme {
    Color panelTop, panelBottom, border, topLight;
    Color textMain, textSub, textFaint;
    Color hover, sep;
    Color accent, accentText, onAccent, track, segActive;
    BOOL  dark;
};

static Theme g_theme;
static BOOL  g_inited = FALSE;

static void LoadTheme(void) {
    HKEY k;
    DWORD light = 0, sz = sizeof(light), t = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &k) == ERROR_SUCCESS) {
        RegQueryValueExW(k, L"SystemUsesLightTheme", NULL, &t, (LPBYTE)&light, &sz);
        RegCloseKey(k);
    }
    BOOL dark = (light == 0);

    BYTE ar = 76, ag = 194, ab = 255;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                      0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD acc = 0; sz = sizeof(acc);
        if (RegQueryValueExW(k, L"AccentColor", NULL, &t, (LPBYTE)&acc, &sz) == ERROR_SUCCESS && acc != 0) {
            ab = (BYTE)(acc & 0xFF);
            ag = (BYTE)((acc >> 8) & 0xFF);
            ar = (BYTE)((acc >> 16) & 0xFF);
        }
        RegCloseKey(k);
    }
    // 强调色：原始值用于填充，按主题提亮/压暗后用于文字与滑块
    BYTE tr = ar, tg = ag, tb = ab;
    if (dark) {
        tr = (BYTE)(ar + (255 - ar) * 0.42);
        tg = (BYTE)(ag + (255 - ag) * 0.42);
        tb = (BYTE)(ab + (255 - ab) * 0.42);
    } else {
        tr = (BYTE)(ar * 0.82);
        tg = (BYTE)(ag * 0.82);
        tb = (BYTE)(ab * 0.82);
    }
    int lum = (tr * 299 + tg * 587 + tb * 114) / 1000;
    BYTE onR = (lum > 140) ? 24 : 255;
    BYTE onG = (lum > 140) ? 24 : 255;
    BYTE onB = (lum > 140) ? 28 : 255;

    g_theme.dark = dark;
    g_theme.accent = Color(255, ar, ag, ab);
    g_theme.accentText = Color(255, tr, tg, tb);
    g_theme.onAccent = Color(255, onR, onG, onB);
    g_theme.segActive = g_theme.accentText;
    if (dark) {
        g_theme.panelTop    = Color(253, 39, 40, 46);
        g_theme.panelBottom = Color(253, 27, 28, 33);
        g_theme.border      = Color(34, 255, 255, 255);
        g_theme.topLight    = Color(20, 255, 255, 255);
        g_theme.textMain    = Color(255, 247, 247, 249);
        g_theme.textSub     = Color(200, 228, 228, 234);
        g_theme.textFaint   = Color(115, 228, 228, 234);
        g_theme.hover       = Color(18, 255, 255, 255);
        g_theme.sep         = Color(24, 255, 255, 255);
        g_theme.track       = Color(18, 255, 255, 255);
    } else {
        g_theme.panelTop    = Color(253, 252, 252, 253);
        g_theme.panelBottom = Color(253, 245, 245, 248);
        g_theme.border      = Color(26, 0, 0, 0);
        g_theme.topLight    = Color(110, 255, 255, 255);
        g_theme.textMain    = Color(255, 24, 24, 28);
        g_theme.textSub     = Color(200, 58, 58, 64);
        g_theme.textFaint   = Color(120, 58, 58, 64);
        g_theme.hover       = Color(14, 0, 0, 0);
        g_theme.sep         = Color(20, 0, 0, 0);
        g_theme.track       = Color(14, 0, 0, 0);
    }
}

// ---------------- 行模型 ----------------
enum { RK_HEADER, RK_SEP, RK_MONS, RK_SEG, RK_FOOTER };

struct Row {
    int   kind;
    int   id;
    WCHAR text[64];
    WCHAR glyph[8];
    BOOL  enabled;
    BOOL  current;
    RectF rc;
};

static Row   g_rows[16];
static int   g_rowCount = 0;
static int   g_hoverRow = -1;

static PopupItem g_segs[4];
static int       g_segCount = 0;
static WCHAR     g_curName[64] = L"未响应";

// 多显示器选择（只在 monCount > 1 时出现）
static PopupItem g_mons[4];
static int       g_monCount = 0;
static BOOL      g_restorePending = FALSE;
static BOOL      g_pickMode = FALSE;   // TRUE = 只挑端口（用于改名），不切换
static DWORD     g_selfCode = 0;       // 本机端口，滑块上标个小圆点
static int       g_monSel = 0;
static int       g_monHover = -1;
static RectF     g_chipRc[4];
static BOOL      g_showMons = FALSE;   // 本帧是否真的画了显示器选择条

static HWND  g_popup = NULL;
static HWND  g_owner = NULL;
static float g_scale = 1.0f;
static int   g_panelW = 0, g_panelH = 0;
static const int MARGIN = 18;

static const int PAD_V    = 7;
static const int HEADER_H = 46;
static const int SEP_H    = 9;
static const int MON_H    = 42;
static const int SEG_H    = 64;
static const int ROW_H    = 36;
static const int ROW_H2   = 34;
static const int PANEL_W  = 300;
static const int RADIUS   = 13;

// 滑块几何（DIP，相对面板）
static RectF g_track;
static float g_segW = 0;
static int   g_selSeg = -1;
static const int SEG_GAP = 4;

// 动画
static float g_indX = 0, g_indFrom = 0, g_indTo = 0;
static float g_fade = 1.0f;
static DWORD g_animStart = 0, g_animDur = 0, g_fadeStart = 0, g_fadeDur = 0;
static BOOL  g_indAnim = FALSE, g_fadeAnim = FALSE;
// 点击后等待滑块滑到位再提交的段索引（-1 表示没有待提交的点击）
static int   g_pendingSeg = -1;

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

static void DrawText2(Graphics &g, const WCHAR *s, Font *f, RectF rc, Color c, StringAlignment al) {
    SolidBrush br(c);
    StringFormat sf;
    sf.SetAlignment(al);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g.DrawString(s, -1, f, rc, &sf, &br);
}

static float SegX(int idx) {
    return g_track.X + SEG_GAP + idx * (g_segW + SEG_GAP);
}

// ---------------- 构建 ----------------
static void BuildRows(BOOL autostart) {
    g_rowCount = 0;
    Row *r;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_HEADER; r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_SEP;

    // 改名模式：只给端口滑块，别的都不要
    if (g_pickMode) {
        r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
        r->kind = RK_SEG; r->enabled = TRUE;
        return;
    }

    if (g_monCount > 1) {
        r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
        r->kind = RK_MONS; r->enabled = TRUE;
    }

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_SEG; r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_SEP;

    // 之前把某块屏摘掉了，给一个手动恢复入口
    if (g_restorePending) {
        r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
        r->kind = RK_FOOTER; r->id = ID_RESTORE;
        wcscpy(r->text, L"恢复屏幕");
        wcscpy(r->glyph, L"\xE7E8");
        r->enabled = TRUE;

        r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
        r->kind = RK_SEP;
    }

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_AUTOSTART;
    wcscpy(r->text, L"开机自动启动");
    wcscpy(r->glyph, L"\xE7E8");
    r->enabled = TRUE;
    r->current = autostart;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_SEP;

    // 改名：显示器名一个入口，端口名一个入口
    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_RENAME_MON;
    wcscpy(r->text, L"重命名显示器");
    wcscpy(r->glyph, L"\xE8AC");
    r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_RENAME_IN;
    wcscpy(r->text, L"重命名输入源");
    wcscpy(r->glyph, L"\xE8AC");
    r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_SEP;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_EDITCFG;
    wcscpy(r->text, L"编辑配置文件");
    wcscpy(r->glyph, L"\xE70F");
    r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_UPDATE;
    wcscpy(r->text, L"检查更新");
    wcscpy(r->glyph, L"\xE72C");
    r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_ABOUT;
    wcscpy(r->text, L"关于");
    wcscpy(r->glyph, L"\xE946");
    r->enabled = TRUE;

    r = &g_rows[g_rowCount++]; ZeroMemory(r, sizeof(*r));
    r->kind = RK_FOOTER; r->id = ID_EXIT;
    wcscpy(r->text, L"退出");
    wcscpy(r->glyph, L"\xE711");
    r->enabled = TRUE;
}

static void Layout(void) {
    g_showMons = FALSE;
    for (int k = 0; k < 4; k++) g_chipRc[k] = RectF(0, 0, 0, 0);
    float y = (float)PAD_V;
    for (int i = 0; i < g_rowCount; i++) {
        Row *r = &g_rows[i];
        float h = (r->kind == RK_SEP)    ? (float)SEP_H
                : (r->kind == RK_HEADER) ? (float)HEADER_H
                : (r->kind == RK_MONS)   ? (float)MON_H
                : (r->kind == RK_SEG)    ? (float)SEG_H
                : (r->id == ID_ABOUT || r->id == ID_EXIT) ? (float)ROW_H2
                : (float)ROW_H;
        r->rc.X = (float)PAD_V + 3;
        r->rc.Y = y;
        r->rc.Width = (float)PANEL_W - (PAD_V + 3) * 2;
        r->rc.Height = h;
        y += h;
        if (r->kind == RK_MONS && g_monCount > 0) {
            g_showMons = TRUE;
            const float chipH = 30, gap = 6;
            float cw = (r->rc.Width - gap * (g_monCount - 1)) / g_monCount;
            float y0 = r->rc.Y + (r->rc.Height - chipH) / 2;
            for (int k = 0; k < g_monCount; k++)
                g_chipRc[k] = RectF(r->rc.X + k * (cw + gap), y0, cw, chipH);
        }
        if (r->kind == RK_SEG) {
            float trackH = 44;
            g_track = RectF(r->rc.X, r->rc.Y + (r->rc.Height - trackH) / 2,
                            r->rc.Width, trackH);
            g_segW = (g_track.Width - SEG_GAP * (g_segCount + 1)) / (g_segCount > 0 ? g_segCount : 1);
        }
    }
    g_panelH = (int)(y + PAD_V);
    g_panelW = PANEL_W;
}

// ---------------- 绘制 ----------------
static void Render(void) {
    if (!g_popup) return;

    int dpi = GetDpiForWindow(g_popup);
    if (dpi <= 0) dpi = 96;
    g_scale = dpi / 96.0f;

    int wpx = (int)((g_panelW + MARGIN * 2) * g_scale);
    int hpx = (int)((g_panelH + MARGIN * 2) * g_scale);
    if (wpx <= 0 || hpx <= 0) return;

    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = wpx;
    bi.bmiHeader.biHeight = -hpx;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(NULL);
    void *bits = NULL;
    HBITMAP hbm = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm) { ReleaseDC(NULL, screen); return; }

    {
        Bitmap bmp(wpx, hpx, wpx * 4, PixelFormat32bppPARGB, (BYTE *)bits);
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        g.Clear(Color(0, 0, 0, 0));

        g.ScaleTransform(g_scale, g_scale);
        g.TranslateTransform((float)MARGIN, (float)MARGIN);

        RectF panel(0, 0, (float)g_panelW, (float)g_panelH);

        // 投影
        for (int i = 11; i >= 1; i--) {
            GraphicsPath sp;
            RectF r = panel;
            r.X -= i * 0.85f;
            r.Y -= i * 0.55f;
            r.Width += i * 1.7f;
            r.Height += i * 1.7f;
            RoundRectPath(&sp, r, RADIUS + i * 0.55f);
            int a = (int)(5.0f * (1.0f - i / 12.0f) + 2);
            Pen pen(Color(a, 0, 0, 0), 2.0f);
            g.DrawPath(&pen, &sp);
        }

        // 面板
        {
            GraphicsPath pp;
            RoundRectPath(&pp, panel, RADIUS);
            LinearGradientBrush lb(PointF(0, 0), PointF(0, (float)g_panelH),
                                   g_theme.panelTop, g_theme.panelBottom);
            g.FillPath(&lb, &pp);
            Pen bp(g_theme.border, 1.0f);
            g.DrawPath(&bp, &pp);
            Pen hl(g_theme.topLight, 1.0f);
            g.DrawLine(&hl, panel.X + RADIUS, panel.Y + 1.2f,
                       panel.X + panel.Width - RADIUS, panel.Y + 1.2f);
        }

        // 字体
        const WCHAR *famText = L"Microsoft YaHei UI";
        { FontFamily p(famText); if (!p.IsAvailable()) famText = L"Segoe UI"; }
        const WCHAR *famIcon = L"Segoe Fluent Icons";
        { FontFamily p(famIcon); if (!p.IsAvailable()) famIcon = L"Segoe MDL2 Assets"; }
        FontFamily ff(famText);
        FontFamily fi(famIcon);
        BOOL icons = fi.IsAvailable();

        Font fLabel(&ff, 11.5f, FontStyleRegular, UnitPixel);
        Font fValue(&ff, 13.0f, FontStyleBold, UnitPixel);
        Font fSeg(&ff, 11.5f, FontStyleRegular, UnitPixel);
        Font fSegOn(&ff, 11.5f, FontStyleBold, UnitPixel);
        Font fFoot(&ff, 12.0f, FontStyleRegular, UnitPixel);
        Font fIcon(&fi, 14.0f, FontStyleRegular, UnitPixel);
        Font fCheck(&fi, 12.0f, FontStyleRegular, UnitPixel);
        Font fMon(&ff, 11.5f, FontStyleRegular, UnitPixel);
        Font fMonOn(&ff, 11.5f, FontStyleBold, UnitPixel);

        // 分割线
        for (int i = 0; i < g_rowCount; i++) {
            Row *r = &g_rows[i];
            if (r->kind != RK_SEP) continue;
            float y = r->rc.Y + r->rc.Height / 2;
            Pen p(g_theme.sep, 1.0f);
            g.DrawLine(&p, r->rc.X + 4, y, r->rc.X + r->rc.Width - 4, y);
        }

        // 标题行
        for (int i = 0; i < g_rowCount; i++) {
            Row *r = &g_rows[i];
            if (r->kind != RK_HEADER) continue;
            RectF rc = r->rc;

            if (g_pickMode) {
                DrawText2(g, L"给哪个端口改名？", &fLabel, RectF(rc.X + 10, rc.Y, 140, rc.Height),
                          g_theme.textFaint, StringAlignmentNear);
                DrawText2(g, (g_monCount > 0 && g_monSel < g_monCount) ? g_mons[g_monSel].shortName : L"",
                          &fValue, RectF(rc.X, rc.Y, rc.Width - 12, rc.Height),
                          g_theme.textMain, StringAlignmentFar);
                break;
            }

            DrawText2(g, L"当前输入", &fLabel, RectF(rc.X + 10, rc.Y, 90, rc.Height),
                      g_theme.textFaint, StringAlignmentNear);

            DrawText2(g, g_curName, &fValue, RectF(rc.X, rc.Y, rc.Width - 12, rc.Height),
                      g_theme.textMain, StringAlignmentFar);

            RectF bound;
            g.MeasureString(g_curName, -1, &fValue, PointF(0, 0), &bound);
            float dotX = rc.X + rc.Width - 12 - bound.Width - 10;
            SolidBrush db(g_theme.accentText);
            g.FillEllipse(&db, (REAL)dotX, (REAL)(rc.Y + rc.Height / 2 - 3), (REAL)6, (REAL)6);
            break;
        }

        // 显示器选择（多屏时）
        if (g_showMons) {
            Color ac = g_theme.accentText;
            for (int k = 0; k < g_monCount; k++) {
                BOOL on = (k == g_monSel);
                GraphicsPath cp;
                RoundRectPath(&cp, g_chipRc[k], 9);
                if (on) {
                    SolidBrush cb(Color(40, ac.GetR(), ac.GetG(), ac.GetB()));
                    g.FillPath(&cb, &cp);
                    Pen cp2(Color(130, ac.GetR(), ac.GetG(), ac.GetB()), 1.0f);
                    g.DrawPath(&cp2, &cp);
                } else if (k == g_monHover) {
                    SolidBrush hb(g_theme.hover);
                    g.FillPath(&hb, &cp);
                }
                DrawText2(g, g_mons[k].shortName[0] ? g_mons[k].shortName : g_mons[k].label,
                          on ? &fMonOn : &fMon, g_chipRc[k],
                          on ? g_theme.textMain : g_theme.textFaint, StringAlignmentCenter);
            }
        }

        // 滑块底槽
        {
            GraphicsPath tp;
            RoundRectPath(&tp, g_track, 11);
            SolidBrush tb(g_theme.track);
            g.FillPath(&tb, &tp);
            Pen tpen(g_theme.dark ? Color(16, 255, 255, 255) : Color(10, 0, 0, 0), 1.0f);
            g.DrawPath(&tpen, &tp);
        }

        // 指示器（实心强调色滑块，缓动位置）
        if (g_segCount > 0) {
            RectF ind(g_indX, g_track.Y + 4, g_segW, g_track.Height - 8);
            GraphicsPath ip;
            RoundRectPath(&ip, ind, 8);
            SolidBrush ib(g_theme.segActive);
            g.FillPath(&ib, &ip);

            // 段文字
            for (int i = 0; i < g_segCount; i++) {
                RectF sr(SegX(i), g_track.Y, g_segW, g_track.Height);
                BOOL on = (i == g_selSeg);
                DrawText2(g, g_segs[i].shortName[0] ? g_segs[i].shortName : g_segs[i].label,
                          on ? &fSegOn : &fSeg, sr,
                          on ? g_theme.onAccent : g_theme.textSub, StringAlignmentCenter);

                // 本机接的那一路：右上角点一个点，一眼看出"这台电脑在哪"
                if (g_selfCode && g_segs[i].code == g_selfCode) {
                    Color dc = on ? g_theme.onAccent : g_theme.accentText;
                    SolidBrush db(dc);
                    float dx = SegX(i) + g_segW - 9;
                    float dy = g_track.Y + 9;
                    g.FillEllipse(&db, (REAL)dx, (REAL)dy, (REAL)5, (REAL)5);
                }
            }
        }

        // 底部功能行
        for (int i = 0; i < g_rowCount; i++) {
            Row *r = &g_rows[i];
            if (r->kind != RK_FOOTER) continue;
            RectF rc = r->rc;

            if (i == g_hoverRow) {
                GraphicsPath hp;
                RoundRectPath(&hp, RectF(rc.X, rc.Y + 1, rc.Width, rc.Height - 2), 8);
                SolidBrush hb(g_theme.hover);
                g.FillPath(&hb, &hp);
            }

            if (icons && r->glyph[0])
                DrawText2(g, r->glyph, &fIcon, RectF(rc.X + 12, rc.Y, 18, rc.Height),
                          g_theme.textSub, StringAlignmentNear);

            DrawText2(g, r->text, &fFoot, RectF(rc.X + 38, rc.Y, rc.Width - 52, rc.Height),
                      g_theme.textSub, StringAlignmentNear);

            if (r->id == ID_AUTOSTART && r->current)
                DrawText2(g, L"\xE73E", &fCheck, RectF(rc.X, rc.Y, rc.Width - 12, rc.Height),
                          g_theme.accentText, StringAlignmentFar);
        }
    }

    // 淡入：整体 alpha 缩放（预乘格式，RGB 一起缩）
    if (g_fade < 0.999f) {
        BYTE *px = (BYTE *)bits;
        int total = wpx * hpx;
        for (int i = 0; i < total; i++) {
            px[i*4]     = (BYTE)(px[i*4]     * g_fade);
            px[i*4 + 1] = (BYTE)(px[i*4 + 1] * g_fade);
            px[i*4 + 2] = (BYTE)(px[i*4 + 2] * g_fade);
            px[i*4 + 3] = (BYTE)(px[i*4 + 3] * g_fade);
        }
    }

    HDC mdc = CreateCompatibleDC(screen);
    HGDIOBJ old = SelectObject(mdc, hbm);

    POINT src = {0, 0};
    SIZE  size = {wpx, hpx};
    BLENDFUNCTION bf;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    RECT wr;
    GetWindowRect(g_popup, &wr);
    POINT dst = {wr.left, wr.top};
    UpdateLayeredWindow(g_popup, screen, &dst, &size, mdc, &src, 0, &bf, ULW_ALPHA);

    SelectObject(mdc, old);
    DeleteDC(mdc);
    DeleteObject(hbm);
    ReleaseDC(NULL, screen);
}

// ---------------- 交互 ----------------
static int HitRow(int x, int y) {
    float px = x / g_scale - MARGIN;
    float py = y / g_scale - MARGIN;
    for (int i = 0; i < g_rowCount; i++) {
        Row *r = &g_rows[i];
        if (r->kind != RK_FOOTER) continue;
        if (px >= r->rc.X && px <= r->rc.X + r->rc.Width &&
            py >= r->rc.Y && py <= r->rc.Y + r->rc.Height) return i;
    }
    return -1;
}

static int HitSeg(int x, int y) {
    float px = x / g_scale - MARGIN;
    float py = y / g_scale - MARGIN;
    if (px < g_track.X || px > g_track.X + g_track.Width) return -1;
    if (py < g_track.Y || py > g_track.Y + g_track.Height) return -1;
    for (int i = 0; i < g_segCount; i++) {
        float sx = SegX(i);
        if (px >= sx && px <= sx + g_segW) return i;
    }
    return -1;
}

static int HitMon(int x, int y) {
    if (g_monCount <= 1) return -1;
    float px = x / g_scale - MARGIN;
    float py = y / g_scale - MARGIN;
    for (int k = 0; k < g_monCount; k++) {
        const RectF &c = g_chipRc[k];
        if (px >= c.X && px <= c.X + c.Width &&
            py >= c.Y && py <= c.Y + c.Height) return k;
    }
    return -1;
}

static void AnimateIndicator(int seg, BOOL instant) {    if (seg < 0 || g_segCount <= 0) return;
    float target = SegX(seg);
    if (instant) {
        g_indX = target;
        g_indFrom = g_indTo = target;
        g_indAnim = FALSE;
        return;
    }
    g_indFrom = g_indX;
    g_indTo = target;
    g_animStart = GetTickCount();
    g_animDur = 170;
    g_indAnim = TRUE;
    SetTimer(g_popup, 1, 12, NULL);
}

static void TickAnim(void) {
    DWORD now = GetTickCount();
    BOOL more = FALSE;

    if (g_fadeAnim) {
        float t = (float)(now - g_fadeStart) / (float)g_fadeDur;
        if (t >= 1.0f) { t = 1.0f; g_fadeAnim = FALSE; } else more = TRUE;
        g_fade = 1.0f - (float)pow(1.0f - t, 2.0f);
    }
    if (g_indAnim) {
        float t = (float)(now - g_animStart) / (float)g_animDur;
        if (t >= 1.0f) { t = 1.0f; g_indAnim = FALSE; } else more = TRUE;
        float e = 1.0f - (float)pow(1.0f - t, 3.0f);
        g_indX = g_indFrom + (g_indTo - g_indFrom) * e;
    }

    Render();
    if (!more) {
        KillTimer(g_popup, 1);
        // 滑块已停稳，这时才提交点击，避免"还没滑过去就切走了"
        if (g_pendingSeg >= 0) {
            int idx = g_pendingSeg;
            g_pendingSeg = -1;
            PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)(ID_INPUT_BASE + idx), 0);
            DestroyWindow(g_popup);
        }
    }
}

static void ChooseRow(int idx) {
    if (idx < 0 || idx >= g_rowCount) return;
    Row *r = &g_rows[idx];
    if (!r->enabled) return;
    PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)r->id, 0);
    DestroyWindow(g_popup);
}

static void ChooseSeg(int idx) {
    if (idx < 0 || idx >= g_segCount) return;
    if (g_pickMode) {
        PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)(ID_RENAME_BASE + idx), 0);
        DestroyWindow(g_popup);
        return;
    }
    if (idx == g_selSeg) {
        // 点的是当前输入，没必要动
        PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)(ID_INPUT_BASE + idx), 0);
        DestroyWindow(g_popup);
        return;
    }
    // 先把滑块滑到点中的那一格，滑到位再真正提交，点击才有落点感
    g_selSeg = idx;
    g_pendingSeg = idx;
    AnimateIndicator(idx, FALSE);
}

// ---------------- 窗口过程 ----------------
static LRESULT CALLBACK popupProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_MOUSEMOVE: {
        // 只更新悬停高亮；滑块不跟随鼠标，点了才滑
        int row = HitRow(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        int mon = HitMon(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        BOOL changed = FALSE;
        if (row != g_hoverRow) { g_hoverRow = row; changed = TRUE; }
        if (mon != g_monHover) { g_monHover = mon; changed = TRUE; }
        if (changed) Render();
        return 0;
    }
    case WM_LBUTTONUP: {
        int mon = HitMon(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (mon >= 0) {
            if (mon != g_monSel)
                PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)(ID_MON_BASE + mon), 0);
            DestroyWindow(g_popup);
            return 0;
        }
        int seg = HitSeg(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (seg >= 0) { ChooseSeg(seg); return 0; }
        ChooseRow(HitRow(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
        return 0;
    }
    case WM_RBUTTONUP: {
        // 右键端口 = 给这个端口改名，不用先翻菜单
        int seg = HitSeg(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (seg >= 0) {
            PostMessageW(g_owner, WM_POPUP_RESULT, (WPARAM)(ID_RENAME_BASE + seg), 0);
            DestroyWindow(g_popup);
            return 0;
        }
        DestroyWindow(g_popup);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) TickAnim();
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(h); return 0; }
        if (wp == VK_LEFT || wp == VK_RIGHT) {
            int n = g_segCount;
            if (n > 0) {
                int s = (g_selSeg >= 0) ? g_selSeg : 0;
                s += (wp == VK_RIGHT) ? 1 : -1;
                if (s < 0) s = n - 1;
                if (s >= n) s = 0;
                g_selSeg = s;
                AnimateIndicator(s, FALSE);
            }
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_selSeg >= 0) ChooseSeg(g_selSeg);
            else if (g_hoverRow >= 0) ChooseRow(g_hoverRow);
            return 0;
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        if (g_popup == h) g_popup = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void EnsureClass(void) {
    if (g_inited) return;
    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, NULL);

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = popupProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"MISPopupWnd";
    RegisterClassExW(&wc);
    LoadTheme();
    g_inited = TRUE;
}

// ---------------- 对外接口 ----------------
extern "C" void PopupDismiss(void) {
    if (g_popup) DestroyWindow(g_popup);
}

extern "C" void PopupShow(HWND owner, POINT pt,
                          const PopupItem *mons, int monCount, int monSel,
                          const PopupItem *items, int itemCount,
                          DWORD curCode, BOOL curOk,
                          BOOL autostart, BOOL restorePending, BOOL pickMode,
                          DWORD selfCode) {
    EnsureClass();
    if (g_popup) { DestroyWindow(g_popup); g_popup = NULL; }

    g_owner = owner;
    g_hoverRow = -1;
    g_monHover = -1;
    g_pendingSeg = -1;
    g_restorePending = restorePending;
    g_pickMode = pickMode;
    g_selfCode = selfCode;

    g_monCount = monCount > 4 ? 4 : (monCount < 0 ? 0 : monCount);
    for (int i = 0; i < g_monCount; i++) g_mons[i] = mons[i];
    g_monSel = (monSel >= 0 && monSel < g_monCount) ? monSel : 0;

    g_segCount = itemCount > 4 ? 4 : itemCount;
    for (int i = 0; i < g_segCount; i++) g_segs[i] = items[i];

    g_selSeg = -1;
    wcscpy(g_curName, L"未响应");
    if (curOk) {
        for (int i = 0; i < g_segCount; i++) {
            if (g_segs[i].code == curCode) {
                g_selSeg = i;
                wcsncpy(g_curName, g_segs[i].label, 63);
                g_curName[63] = 0;
                break;
            }
        }
        // 读到了值但配置里没这个编码：直接把原始值显示出来，别谎报"未响应"
        if (g_selSeg < 0) swprintf(g_curName, 64, L"0x%02lX", curCode);
    }

    BuildRows(autostart);
    Layout();

    g_popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED,
                              L"MISPopupWnd", L"", WS_POPUP,
                              0, 0, 10, 10, owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_popup) return;

    int dpi = GetDpiForWindow(g_popup);
    if (dpi <= 0) dpi = 96;
    g_scale = dpi / 96.0f;

    int wpx = (int)((g_panelW + MARGIN * 2) * g_scale);
    int hpx = (int)((g_panelH + MARGIN * 2) * g_scale);

    int x = pt.x - (int)(MARGIN * g_scale);
    int y = pt.y - (int)(MARGIN * g_scale);

    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    GetMonitorInfoW(mon, &mi);

    if (x + wpx > mi.rcWork.right)  x = pt.x - wpx + (int)(MARGIN * g_scale);
    if (y + hpx > mi.rcWork.bottom) y = pt.y - hpx + (int)(MARGIN * g_scale);
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y < mi.rcWork.top)  y = mi.rcWork.top;

    SetWindowPos(g_popup, HWND_TOPMOST, x, y, wpx, hpx, SWP_NOACTIVATE | SWP_SHOWWINDOW);

    // 入场：淡入 + 指示器从第一格滑到当前格
    g_fade = 0.0f;
    g_fadeStart = GetTickCount();
    g_fadeDur = 130;
    g_fadeAnim = TRUE;

    g_indX = SegX(0);
    g_indFrom = g_indX;
    g_indTo = (g_selSeg >= 0) ? SegX(g_selSeg) : SegX(0);
    g_animStart = GetTickCount();
    g_animDur = 280;
    g_indAnim = (fabs(g_indTo - g_indFrom) > 0.5f);

    SetTimer(g_popup, 1, 12, NULL);
    Render();

    SetForegroundWindow(g_popup);
    SetFocus(g_popup);
}

// ---------------- 主题导出（给重命名小窗用） ----------------
extern "C" void PopupGetTheme(UiTheme *t) {
    EnsureClass();
    t->dark = g_theme.dark;
    t->panel       = RGB(g_theme.panelBottom.GetR(), g_theme.panelBottom.GetG(), g_theme.panelBottom.GetB());
    t->border      = RGB(g_theme.dark ? 62 : 205, g_theme.dark ? 63 : 205, g_theme.dark ? 70 : 212);
    t->textMain    = RGB(g_theme.textMain.GetR(), g_theme.textMain.GetG(), g_theme.textMain.GetB());
    t->textSub     = RGB(g_theme.textSub.GetR(), g_theme.textSub.GetG(), g_theme.textSub.GetB());
    t->accent      = RGB(g_theme.segActive.GetR(), g_theme.segActive.GetG(), g_theme.segActive.GetB());
    t->onAccent    = RGB(g_theme.onAccent.GetR(), g_theme.onAccent.GetG(), g_theme.onAccent.GetB());
    t->field       = g_theme.dark ? RGB(32, 33, 39) : RGB(255, 255, 255);
    t->fieldBorder = g_theme.dark ? RGB(74, 75, 84) : RGB(200, 200, 206);
}
