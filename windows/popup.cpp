// MonitorInput 2 — per-pixel glass quick switcher.
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <stdio.h>
#include "popup.h"
#include "glass.h"
using namespace Gdiplus;
using namespace Glass;

static HWND popup, ownerWindow;
static bool initialized, dark, motionOn, translucency;
static const int W=368, margin=18;
static const int segBase=100,monBase=200,settings=300,quit=301,restore=302,statusPill=303;
struct Panel {
    PopupItem mons[4], inputs[8];
    int count,monCount,mon,active,focus,hot,down,height,heroY,gridY,footerY;
    bool recovery,shared,online;
    DWORD local,peer;
    WCHAR title[64];
    float scale,appear,hover[8],focusX,focusY;
    DWORD started,last;
    RectF rect(int id)const {
        if(id>=segBase && id<segBase+count) {
            int i=id-segBase;
            bool wide=(count%2 && i==count-1);
            return RectF(18+(i%2)*170,gridY+(i/2)*62,wide?332:162,54);
        }
        if(id>=monBase && id<monBase+monCount && monCount>1) {
            float w=324.f/monCount;
            return RectF(22+(id-monBase)*w,60,w,30);
        }
        if(id==statusPill)return RectF(W-111,17,91,26);
        if(id==settings)return RectF(14,footerY,78,34);
        if(id==quit)return RectF(W-92,footerY,78,34);
        if(id==restore && recovery)return RectF(99,footerY,170,34);
        return RectF();
    }
    int hit(int x,int y)const {
        PointF pt(x/scale-margin,y/scale-margin);
        for(int i=0;i<count;i++)if(rect(segBase+i).Contains(pt))return segBase+i;
        for(int i=0;i<monCount;i++)if(rect(monBase+i).Contains(pt))return monBase+i;
        for(int i=settings;i<=statusPill;i++)if(rect(i).Contains(pt))return i;
        return -1;
    }
} ui;
static void readTheme(){
    DWORD value=1,n=sizeof value;
    RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme",RRF_RT_REG_DWORD,NULL,&value,&n);
    dark=!value;motionOn=motion();translucency=transparent();
}
static void label(Graphics &g,const WCHAR *text,RectF r,float size,Color color,
                  bool bold=false,StringAlignment align=StringAlignmentNear,const WCHAR *face=L"Microsoft YaHei UI") {
    Font f(face,size,bold?FontStyleBold:FontStyleRegular,UnitPixel);
    SolidBrush fill(color);StringFormat fmt;
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    fmt.SetAlignment(align);fmt.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(text,-1,&f,r,&fmt,&fill);
}
static void glyph(Graphics &g,const WCHAR *icon,RectF r,float size,Color color) {
    label(g,icon,r,size,color,false,StringAlignmentCenter,L"Segoe MDL2 Assets");
}
static void port(Graphics &g,float x,float y,DWORD code,Color color) {
    auto save=g.Save();g.TranslateTransform(x,y);
    Pen p(color,1.65f);p.SetLineJoin(LineJoinRound);
    if(code==0x11 || code==0x12) {
        PointF path[]={{0,1},{20,1},{20,7},{16,12},{4,12},{0,7}};
        g.DrawPolygon(&p,path,6);g.DrawLine(&p,5,5,15,5);
    } else {
        GraphicsPath plug;outline(plug,RectF(0,1,20,11),code==0x0f?6:2);
        g.DrawPath(&p,&plug);g.DrawLine(&p,5,6,15,6);
    }
    g.Restore(save);
}
static void paintPanel(Graphics &g) {
    const Color ink=rgb(dark?0xf5f9ff:0x122039),sub=rgb(dark?0xb7c9e3:0x465a76);
    const Color blue=rgb(dark?0x8fdcff:0x1354bd);
    const float h=(float)ui.height;
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.TranslateTransform(0,8*(1-ui.appear));
    for(int j=14;j>0;j--){
        GraphicsPath p;outline(p,RectF(-j*.86f,5-j*.75f,W+j*1.72f,h+j*1.5f),28+j*.75f);
        SolidBrush shade(rgb(0x051433,(BYTE)(12-j*.75f)));g.FillPath(&shade,&p);
    }
    background(g,RectF(.6f,.6f,W-1.2f,h-1.2f),27,dark,translucency);
    mark(g,20,17,26);
    label(g,L"MonitorInput",RectF(55,12,170,35),16,ink,true,StringAlignmentNear,L"Segoe UI");
    glass(g,ui.rect(statusPill),13,dark,ui.hot==statusPill?1:0);
    SolidBrush dot(rgb(ui.online?(dark?0x4cedb7:0x009872):(ui.shared?0xf39d39:0x8498b5)));
    g.FillEllipse(&dot,W-98,26,8,8);
    label(g,ui.online?L"对端在线":ui.shared?L"对端离线":L"本机独用",RectF(W-83,16,60,27),11.5f,ink);
    if(ui.monCount>1) {
        surface(g,RectF(18,56,332,38),19,rgb(0x0b1a3b,dark?79:26),rgb(0x182c54,dark?38:18),rgb(0xffffff,48));
        for(int i=0;i<ui.monCount;i++) {
            RectF r=ui.rect(monBase+i);
            bool selected=i==ui.mon;
            if(selected)surface(g,r,15,rgb(0xffffff,dark?60:244),rgb(0xe6faff,dark?25:177),rgb(0xffffff,dark?92:255));
            else if(ui.hot==monBase+i)glass(g,r,15,dark,.2f);
            r.Inflate(-6,0);
            label(g,ui.mons[i].label,r,12,selected?ink:sub,selected,StringAlignmentCenter);
        }
    }
    float y=ui.heroY;
    display(g,23,y+10,1-ui.appear);
    label(g,ui.monCount==1?ui.mons[0].label:L"当前输入",RectF(147,y+6,200,21),12,sub);
    label(g,ui.title,RectF(146,y+25,205,36),wcslen(ui.title)>12?17:23,ink,true);
    const WCHAR *source=L"";
    if(ui.focus>=0)source=L"按回车键切换";
    else if(ui.active>=0){
        DWORD code=ui.inputs[ui.active].code;
        source=code==ui.local?L"本机端口":code==ui.peer?L"对端端口":L"已选择";
    } else source=ui.recovery?L"桌面已挂起":L"尚未确认输入";
    label(g,source,RectF(147,y+59,200,21),12,blue);
    for(int i=0;i<ui.count;i++){
        int id=segBase+i;RectF r=ui.rect(id);
        bool on=i==ui.active;
        r.Y-=ui.hover[i]*1.7f;
        if(ui.down==id)r.Inflate(-2,-2);
        if(on)cobalt(g,r,17);
        else glass(g,r,17,dark,ui.hover[i]);
        Color icon=on?rgb(0xffffff):blue;
        const PopupItem &item=ui.inputs[i];
        port(g,r.X+15,r.Y+20,item.code,icon);
        const WCHAR *hint=item.code==ui.local?L"本机":item.code==ui.peer?L"对端":NULL;
        float available=r.Width-(on?80:58);
        label(g,item.shortName[0]?item.shortName:item.label,
            RectF(r.X+46,r.Y+(hint?5:0),available,hint?24:r.Height),14,on?rgb(0xffffff):ink,true);
        if(hint)label(g,hint,RectF(r.X+46,r.Y+27,available,19),11,on?rgb(0xeff8ff):sub);
        if(on){
            SolidBrush check(rgb(0xffffff));g.FillEllipse(&check,r.GetRight()-32,r.Y+17,19.f,19.f);
            Pen p(rgb(0x2557c9),2);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
            float x=r.GetRight()-27;
            g.DrawLine(&p,x,r.Y+26,x+3,r.Y+29);g.DrawLine(&p,x+3,r.Y+29,x+9,r.Y+23);
        }
    }
    if(ui.focus>=0) {
        RectF focus=ui.rect(segBase+ui.focus);focus.X=ui.focusX;focus.Y=ui.focusY;
        focus.Inflate(2,2);GraphicsPath path;outline(path,focus,19);
        Pen p(blue,1.8f);g.DrawPath(&p,&path);
    }
    Pen divider(rgb(dark?0xffffff:0x38587a,36),1);
    g.DrawLine(&divider,21,ui.footerY-8,W-21,ui.footerY-8);
    for(int id=settings;id<=restore;id++) {
        RectF r=ui.rect(id);if(r.Width==0)continue;
        if(id==ui.hot || id==restore)glass(g,r,17,dark,id==ui.hot?1:0);
        Color c=id==restore?blue:id==ui.hot?(id==quit?rgb(0xf36172):ink):sub;
        glyph(g,id==settings?L"\xE713":id==quit?L"\xE7E8":L"\xE7F4",RectF(r.X+7,r.Y,25,r.Height),15,c);
        label(g,id==settings?L"设置":id==quit?L"退出":L"仅恢复本机桌面",RectF(r.X+36,r.Y,r.Width-40,r.Height),12.5f,c);
    }
}
static void render(){
    int w=(int)ceil((W+2*margin)*ui.scale),h=(int)ceil((ui.height+2*margin)*ui.scale);
    BITMAPINFO bi={};bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=w;bi.bmiHeader.biHeight=-h;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;
    HDC dc=GetDC(NULL);void *bits=NULL;
    HBITMAP bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    if(!bitmap){ReleaseDC(NULL,dc);return;}
    {
        Bitmap canvas(w,h,w*4,PixelFormat32bppPARGB,(BYTE*)bits);
        Graphics g(&canvas);g.Clear(Color(0,0,0,0));
        g.ScaleTransform(ui.scale,ui.scale);g.TranslateTransform(margin,margin);
        paintPanel(g);
    }
    HDC mem=CreateCompatibleDC(dc);HGDIOBJ old=SelectObject(mem,bitmap);
    POINT src={};SIZE size={w,h};RECT rect;GetWindowRect(popup,&rect);POINT pos={rect.left,rect.top};
    BLENDFUNCTION bf={AC_SRC_OVER,0,(BYTE)(ui.appear*255),AC_SRC_ALPHA};
    UpdateLayeredWindow(popup,dc,&pos,&size,mem,&src,0,&bf,ULW_ALPHA);
    SelectObject(mem,old);DeleteDC(mem);DeleteObject(bitmap);ReleaseDC(NULL,dc);
}
static void animate(){
    DWORD now=GetTickCount();
    float t=motionOn?fminf((now-ui.started)/185.f,1):1;
    ui.appear=1-powf(1-t,3);
    float fraction=motionOn?1-expf(-(float)(now-ui.last)/48.f):1;
    ui.last=now;
    bool more=t<1;
    auto approach=[&](float &value,float goal){
        value+=(goal-value)*fraction;
        if(fabsf(goal-value)<.015f)value=goal;else more=true;
    };
    for(int i=0;i<ui.count;i++)approach(ui.hover[i],ui.hot==segBase+i?1:0);
    if(ui.focus>=0) {
        RectF r=ui.rect(segBase+ui.focus);approach(ui.focusX,r.X);approach(ui.focusY,r.Y);
    }
    render();
    if(more)SetTimer(popup,1,15,NULL);else KillTimer(popup,1);
}
static void choose(int id){
    int command=0;
    if(id>=segBase && id<segBase+ui.count)command=ID_INPUT_BASE+id-segBase;
    if(id>=monBase && id<monBase+ui.monCount && id!=monBase+ui.mon)command=ID_MON_BASE+id-monBase;
    if(id==statusPill)command=ID_LINK_SETTINGS;
    if(id==settings)command=ID_SETTINGS;
    if(id==quit)command=ID_EXIT;
    if(id==restore && ui.recovery)command=ID_RESTORE;
    if(command){
        PostMessageW(ownerWindow,WM_POPUP_RESULT,command,0);
        if(command<ID_MON_BASE || command>=ID_MON_BASE+ui.monCount)DestroyWindow(popup);
    }
}
static LRESULT CALLBACK popupProc(HWND h,UINT msg,WPARAM wp,LPARAM lp){
    switch(msg){
        case WM_MOUSEMOVE:case WM_MOUSELEAVE:{
            int id=msg==WM_MOUSELEAVE?-1:ui.hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
            if(id!=ui.hot){
                TRACKMOUSEEVENT ev={sizeof ev,TME_LEAVE,h,0};TrackMouseEvent(&ev);
                ui.hot=id;animate();
            }
            SetCursor(LoadCursorW(NULL,MAKEINTRESOURCEW(id<0?32512:32649)));return 0;
        }
        case WM_LBUTTONDOWN:ui.down=ui.hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));SetCapture(h);render();return 0;
        case WM_LBUTTONUP:{
            int hit=ui.hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp)),down=ui.down;
            ui.down=-1;ReleaseCapture();if(hit==down)choose(hit);
            if(popup)render();return 0;
        }
        case WM_RBUTTONUP:{
            int id=ui.hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
            if(id>=segBase && id<segBase+ui.count)PostMessageW(ownerWindow,WM_POPUP_RESULT,ID_RENAME_BASE+id-segBase,0);
            DestroyWindow(h);return 0;
        }
        case WM_KEYDOWN:{
            int cur=ui.focus>=0?ui.focus:ui.active;
            if(wp==VK_ESCAPE){DestroyWindow(h);return 0;}
            if(wp==VK_RETURN && cur>=0){choose(segBase+cur);return 0;}
            if(ui.count && (wp==VK_LEFT||wp==VK_RIGHT||wp==VK_UP||wp==VK_DOWN)){
                int step=wp==VK_LEFT?-1:wp==VK_RIGHT?1:wp==VK_UP?-2:2;
                int next=cur<0?(step<0?ui.count-1:0):(cur+step+ui.count*2)%ui.count;
                if(ui.focus<0){
                    RectF r=ui.rect(segBase+(cur<0?next:cur));ui.focusX=r.X;ui.focusY=r.Y;ui.last=GetTickCount();
                }
                ui.focus=next;animate();return 0;
            }
            break;
        }
        case WM_TIMER:animate();return 0;
        case WM_ACTIVATE:if(LOWORD(wp)==WA_INACTIVE)DestroyWindow(h);return 0;
        case WM_DESTROY:KillTimer(h,1);if(h==popup)popup=NULL;return 0;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
static void ensure(){
    if(!initialized){
        GdiplusStartupInput input;ULONG_PTR token;GdiplusStartup(&token,&input,NULL);
        WNDCLASSEXW cls={};cls.cbSize=sizeof cls;cls.lpfnWndProc=popupProc;
        cls.hInstance=GetModuleHandleW(NULL);cls.lpszClassName=L"MISPopupWnd";
        RegisterClassExW(&cls);initialized=true;
    }
    readTheme();
}
BOOL PopupIsOpen(){return popup!=NULL;}
void PopupDismiss(){if(popup)DestroyWindow(popup);}
static void layout(const PopupItem *mons,int n,int selected,const PopupItem *items,int count,DWORD code,BOOL ok,
                   BOOL recovery,DWORD local,DWORD peer,BOOL shared,BOOL online){
    ui=Panel{};ui.focus=ui.active=ui.hot=ui.down=-1;
    ui.monCount=n>4?4:n;ui.mon=selected;ui.count=count>8?8:count;
    ui.recovery=recovery;ui.local=local;ui.peer=peer;ui.online=online;ui.shared=shared;
    wcscpy(ui.title,L"输入未知");
    if(ok)swprintf(ui.title,64,L"0x%02lX",code);
    for(int i=0;i<ui.monCount;i++)ui.mons[i]=mons[i];
    for(int i=0;i<ui.count;i++){
        ui.inputs[i]=items[i];
        if(ok && items[i].code==code){ui.active=i;wcscpy(ui.title,items[i].label);}
    }
    ui.heroY=n>1?104:54;ui.gridY=ui.heroY+96;
    ui.footerY=ui.gridY+((ui.count+1)/2)*62+15;ui.height=ui.footerY+46;
    ui.started=ui.last=GetTickCount();
}
void PopupShow(HWND owner,POINT pt,const PopupItem *mons,int n,int selected,const PopupItem *items,int count,
               DWORD code,BOOL ok,BOOL recovery,DWORD local,DWORD peer,BOOL shared,BOOL online){
    ensure();
    ownerWindow=owner;
    const Panel previous=ui;
    layout(mons,n,selected,items,count,code,ok,recovery,local,peer,shared,online);
    if(popup){
        // Preserve interaction during background reads, never carry a press to a new target.
        ui.started=previous.started;
        ui.appear=previous.appear;
        bool same=ui.mon==previous.mon && ui.monCount==previous.monCount && ui.count==previous.count;
        for(int i=0;same && i<ui.monCount;++i)
            same=wcscmp(ui.mons[i].label,previous.mons[i].label)==0;
        for(int i=0;same && i<ui.count;++i)
            same=ui.inputs[i].code==previous.inputs[i].code;
        if(same){
            ui.down=previous.down;ui.focus=previous.focus;
            ui.focusX=previous.focusX;ui.focusY=previous.focusY;
            memcpy(ui.hover,previous.hover,sizeof ui.hover);
        }
    }else popup=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_LAYERED,L"MISPopupWnd",L"",WS_POPUP,
                          pt.x,pt.y,1,1,owner,NULL,GetModuleHandleW(NULL),NULL);
    if(!popup)return;
    MONITORINFO mi={sizeof mi};GetMonitorInfoW(MonitorFromPoint(pt,MONITOR_DEFAULTTONEAREST),&mi);
    RECT area=mi.rcWork;
    ui.scale=GetDpiForWindow(popup)/96.f;
    ui.scale=fminf(ui.scale,fminf((area.right-area.left)/(float)(W+2*margin),(area.bottom-area.top)/(float)(ui.height+2*margin)));
    int w=(int)ceil((W+2*margin)*ui.scale),h=(int)ceil((ui.height+2*margin)*ui.scale);
    int x=pt.x-w/2,y=pt.y-h;
    if(y<area.top)y=pt.y;
    if(y+h>area.bottom)y=area.bottom-h;
    if(x+w>area.right)x=area.right-w;
    if(x<area.left)x=area.left;
    SetWindowPos(popup,HWND_TOPMOST,x,y,w,h,SWP_NOACTIVATE);
    if(IsWindowVisible(popup)){
        POINT mouse;
        GetCursorPos(&mouse);
        ScreenToClient(popup,&mouse);
        ui.hot=ui.hit(mouse.x,mouse.y);
        animate();
        return;
    }
    animate();ShowWindow(popup,SW_SHOW);SetForegroundWindow(popup);SetFocus(popup);
}
void PopupGetTheme(UiTheme *t){
    ensure();t->dark=dark;
    t->panel=dark?RGB(23,33,54):RGB(236,244,255);
    t->border=dark?RGB(72,90,116):RGB(185,201,222);
    t->textMain=dark?RGB(243,248,255):RGB(18,32,57);
    t->textSub=dark?RGB(184,204,229):RGB(67,86,115);
    t->accent=RGB(39,99,232);t->onAccent=RGB(255,255,255);
    t->field=dark?RGB(16,25,44):RGB(255,255,255);
    t->fieldBorder=t->border;
}
