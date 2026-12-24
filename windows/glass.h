#pragma once
// Logical units throughout. All geometry is scaled once at the window boundary.
#include <gdiplus.h>
#include <cmath>
namespace Glass {
using namespace Gdiplus;
// Only unscaled low-height ultrawide desktops need a readability boost.
// rcMonitor is the full screen, independent of taskbar position.
inline bool compactUltrawide(const RECT &screen,UINT dpi) {
    LONG width=screen.right-screen.left,height=screen.bottom-screen.top;
    return dpi==96 && height>=900 && height<=1200 && width>=2*height;
}
inline Color rgb(unsigned value, BYTE alpha=255) {
    return Color(alpha,(BYTE)(value>>16),(BYTE)(value>>8),(BYTE)value);
}
inline BOOL motion() {
    BOOL enabled=TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&enabled,0);
    return enabled;
}
inline bool transparent() {
    DWORD value=1,size=sizeof value;
    RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"EnableTransparency",RRF_RT_REG_DWORD,NULL,&value,&size);
    HIGHCONTRASTW contrast={sizeof contrast};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof contrast,&contrast,0);
    return value && !(contrast.dwFlags&HCF_HIGHCONTRASTON);
}
inline void outline(GraphicsPath &p,RectF r,float radius) {
    float d=radius*2;
    if(d>r.Width)d=r.Width;
    if(d>r.Height)d=r.Height;
    p.AddArc(r.X,r.Y,d,d,180,90);
    p.AddArc(r.GetRight()-d,r.Y,d,d,270,90);
    p.AddArc(r.GetRight()-d,r.GetBottom()-d,d,d,0,90);
    p.AddArc(r.X,r.GetBottom()-d,d,d,90,90);
    p.CloseFigure();
}
inline void flat(Graphics &g,RectF r,float radius,Color fill,Color edge=Color(0,0,0,0)) {
    GraphicsPath p; outline(p,r,radius);
    SolidBrush brush(fill); g.FillPath(&brush,&p);
    if(edge.GetA()){ Pen pen(edge,1);g.DrawPath(&pen,&p); }
}
inline Color muted(bool dark) { return rgb(dark?0xb1b3bb:0x646870); }
inline Color accent(bool dark) { return rgb(dark?0x86baff:0x145cb6); }
inline void background(Graphics &g,RectF r,float radius,bool dark,bool translucent) {
    flat(g,r,radius,rgb(dark?0x202125:0xf5f5f7,translucent?248:255),
         rgb(dark?0xffffff:0x101014,dark?37:24));
}
inline void glass(Graphics &g,RectF r,float rad,bool dark,float hover=0) {
    flat(g,r,rad,rgb(0xffffff,dark?15+(int)(hover*14):255),
         rgb(dark?0xffffff:0x17181a,dark?13:19));
    if(!dark && hover>0) flat(g,r,rad,rgb(0x13151a,(BYTE)(hover*12)));
}
inline void track(Graphics &g,RectF r,bool dark) {
    flat(g,r,10,rgb(dark?0x16171a:0xe7e8ec));
}
inline void slider(Graphics &g,RectF r,bool dark) {
    flat(g,r,7,rgb(dark?0x3c3d42:0xffffff),rgb(0x101014,14));
}
inline void cobalt(Graphics &g,RectF r,float rad) {
    flat(g,r,rad,rgb(0x2472d9));
}
inline void mark(Graphics &g,float x,float y,float size) {
    auto state=g.Save();g.TranslateTransform(x,y);g.ScaleTransform(size/30,size/30);
    Pen p(rgb(0x4385dc),2.4f);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    p.SetLineJoin(LineJoinRound);
    PointF a[]={{7,11},{22,11},{18,7}},b[]={{23,19},{8,19},{12,23}};
    g.DrawLines(&p,a,3);g.DrawLines(&p,b,3);g.Restore(state);
}
inline void display(Graphics &g,float x,float y,Color c) {
    auto state=g.Save();g.TranslateTransform(x,y);
    Pen p(c,1.8f);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    GraphicsPath screen;outline(screen,RectF(0,0,38,25),3.5f);g.DrawPath(&p,&screen);
    g.DrawLine(&p,19,25,19,31);g.DrawLine(&p,12,31,26,31);
    g.Restore(state);
}
}
