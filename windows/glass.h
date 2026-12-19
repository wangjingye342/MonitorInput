#pragma once
// Logical units throughout. All geometry is scaled once at the window boundary.
#include <gdiplus.h>
#include <cmath>
namespace Glass {
using namespace Gdiplus;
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
inline void surface(Graphics &g,RectF r,float radius,Color a,Color b,Color edge,float width=1) {
    GraphicsPath p;outline(p,r,radius);
    LinearGradientBrush fill(PointF(r.X,r.Y-1),PointF(r.X,r.GetBottom()+1),a,b);
    g.FillPath(&fill,&p);
    if(edge.GetA()){
        LinearGradientBrush rim(PointF(r.X,r.Y-1),PointF(r.X,r.GetBottom()+1),edge,
            Color(edge.GetA()/3,edge.GetR(),edge.GetG(),edge.GetB()));
        Pen pen(&rim,width);g.DrawPath(&pen,&p);
    }
}
inline void glow(Graphics &g,float x,float y,float radius,Color c) {
    GraphicsPath path;
    path.AddEllipse(x-radius,y-radius,radius*2,radius*2);
    PathGradientBrush br(&path);
    br.SetCenterColor(c);
    Color transparentEnd(0,c.GetR(),c.GetG(),c.GetB());
    int count=1;br.SetSurroundColors(&transparentEnd,&count);
    g.FillPath(&br,&path);
}
inline void background(Graphics &g,RectF r,float radius,bool dark,bool translucent) {
    GraphicsPath p;outline(p,r,radius);
    int a=translucent?225:255;
    LinearGradientBrush base(PointF(0,-1),PointF(r.Width,r.Height+1),
        rgb(dark?0x192941:0xdef2ff,a),rgb(dark?0x101625:0xe9eafa,a+((255-a)/2)));
    g.FillPath(&base,&p);
    auto save=g.Save();g.SetClip(&p);
    glow(g,r.Width*.97f,r.Height*.18f,r.Width*.68f,rgb(dark?0x7764ee:0xbbabff,dark?60:92));
    glow(g,r.Width*.06f,r.Height*.16f,r.Width*.61f,rgb(dark?0x1299bb:0x74e5ee,dark?62:82));
    glow(g,r.Width*.48f,r.Height*.99f,r.Width*.67f,rgb(dark?0x18305b:0xffffff,dark?80:180));
    g.Restore(save);
    LinearGradientBrush edge(PointF(0,0),PointF(r.Width,r.Height),
                         rgb(0xffffff,dark?151:255),rgb(dark?0xb1d8ff:0x7a93c5,dark?48:93));
    Pen pen(&edge,1.1f);g.DrawPath(&pen,&p);
}
inline void glass(Graphics &g,RectF r,float rad,bool dark,float hover=0) {
    surface(g,r,rad,rgb(0xffffff,(dark?26:152)+(int)(hover*(dark?25:72))),
        rgb(dark?0xa8caff:0xffffff,(dark?14:88)+(int)(hover*(dark?22:56))),
        rgb(0xffffff,dark?58:240));
}
inline void cobalt(Graphics &g,RectF r,float rad) {
    surface(g,r,rad,rgb(0x367dff),rgb(0x2053dc),rgb(0xcdf4ff,225),1.15f);
    auto state=g.Save();GraphicsPath p;outline(p,r,rad);g.SetClip(&p);
    glow(g,r.X+r.Width*.17f,r.Y-4,r.Width*.45f,rgb(0x7ceffd,85));
    glow(g,r.GetRight(),r.GetBottom(),r.Width*.5f,rgb(0x9674ff,96));
    g.Restore(state);
}
inline void mark(Graphics &g,float x,float y,float size) {
    auto state=g.Save();g.TranslateTransform(x,y);g.ScaleTransform(size/30,size/30);
    cobalt(g,RectF(0,0,30,30),10);
    Pen p(rgb(0xffffff),2.1f);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    p.SetLineJoin(LineJoinRound);
    PointF a[]={{7,11},{22,11},{18,7}},b[]={{23,19},{8,19},{12,23}};
    g.DrawLines(&p,a,3);g.DrawLines(&p,b,3);g.Restore(state);
}
inline void display(Graphics &g,float x,float y,float phase) {
    auto state=g.Save();g.TranslateTransform(x,y);
    surface(g,RectF(43,54,16,12),2,rgb(0x5d748f),rgb(0xc0d3ec),rgb(0xffffff,96));
    surface(g,RectF(32,65,38,3),1.5f,rgb(0xedfaff),rgb(0x8299bc),rgb(0xffffff,95));
    surface(g,RectF(0,0,102,59),7,rgb(0x333d57),rgb(0x101832),rgb(0xe5ffff,202),1.2f);
    GraphicsPath screen;outline(screen,RectF(3,3,96,53),4.5f);g.SetClip(&screen);
    LinearGradientBrush sky(PointF(6,0),PointF(90,50),rgb(0x193fd0),rgb(0xb5a6ff));
    g.FillPath(&sky,&screen);
    glow(g,32,5,54,rgb(0x69faff,242));
    for(int i=0;i<4;i++) {
        float line=11.f+i*10,drift=phase*(4-i);
        GraphicsPath wave;
        wave.AddBezier(-4.f,line+4,36.f,line+48-drift,63.f,line-34+drift,110.f,line-7);
        wave.AddLine(110.f,68.f,-4.f,68.f);wave.CloseFigure();
        unsigned top[]={0xe4fbff,0x63f8ef,0x68bcff,0xb299ff};
        unsigned end[]={0x2967e8,0x1634b6,0x1e1786,0x514ce6};
        LinearGradientBrush fill(PointF(30,line-12),PointF(40,line+19),rgb(top[i]),rgb(end[i]));
        fill.SetWrapMode(WrapModeTileFlipXY);
        g.FillPath(&fill,&wave);Pen rim(rgb(0xffffff,120),.7f);g.DrawPath(&rim,&wave);
    }
    g.Restore(state);
}
}
