// Clipboard activity only. No clipboard contents, path names or focus changes.
#define _WIN32_WINNT 0x0A00
#define NOMINMAX
#include "cliphud.h"
#include "glass.h"
#include "../shared/clipboard.h"
#include <algorithm>
#include <cwchar>

namespace {
using namespace Glass;
using namespace Gdiplus;
using Tick=ULONGLONG;
struct Event {
    uint64_t token;
    int phase,kind,percent,result;
    Tick started,updated;
    unsigned count=0;
    uint64_t bytes=0;
    bool asking() const { return count!=0; }
    bool done() const { return phase==MI_CLIP_DONE; }
    bool success() const {
        switch(result) {
        case MI_CLIP_SENT: case MI_CLIP_RECEIVED: case MI_CLIP_RECOVERED:
        case MI_CLIP_SENT_TEXT: case MI_CLIP_RECEIVED_TEXT:
        case MI_CLIP_SENT_FILES: case MI_CLIP_RECEIVED_FILES:return true;
        default:return false;
        }
    }
    bool silent() const {
        return phase==MI_CLIP_HIDE ||
               (kind==MI_CLIP_TEXT && done() && success() && updated-started<350);
    }
    Tick due() const { return (done() || asking())?updated:started+(kind==MI_CLIP_TEXT?350:50); }
    Tick expires() const {
        if(asking())return updated+30000;
        return updated+(done()?(success()?1050:2100):45000);
    }
    bool measured() const {
        return (phase==MI_CLIP_SENDING || phase==MI_CLIP_RECEIVING) && percent>=0 && percent<=100;
    }
};

// Coalesce progress while the UI thread is busy. Post a wakeup only, never
// a pointer in a window message. All window and GDI+ calls stay on the UI thread.
struct Mailbox {
    uint64_t discarded;
    Event latest;
    bool posted;
    bool accept(Event event) {
        if(event.token<=discarded || event.token<latest.token)return false;
        if(event.phase==MI_CLIP_HIDE && event.token!=latest.token)return false;
        if(event.token==latest.token) {
            if(latest.phase==MI_CLIP_HIDE ||
               (latest.done() && !event.done() && event.phase!=MI_CLIP_HIDE))return false;
            if(event.phase==MI_CLIP_PREPARING && (latest.asking() || latest.phase!=MI_CLIP_PREPARING))
                return false;
            event.started=latest.started;
        }
        latest=event;
        return true;
    }
};
Mailbox messages{};
SRWLOCK guard=SRWLOCK_INIT;
HWND owner;
bool enqueue(const Event &event) {
    AcquireSRWLockExclusive(&guard);
    const bool accepted=owner && messages.accept(event);
    if(accepted && !messages.posted)
        messages.posted=PostMessageW(owner,WM_CLIPHUD,0,0)!=FALSE;
    const bool queued=accepted && messages.posted;
    ReleaseSRWLockExclusive(&guard);
    return queued;
}
void activity(uint64_t token,int phase,int kind,int percent,int result) {
    const Tick now=GetTickCount64();
    enqueue({token,phase,kind,percent,result,now,now});
}
void confirmPrompt(uint64_t token,unsigned count,uint64_t bytes) {
    const Tick now=GetTickCount64();
    if(!enqueue({token,MI_CLIP_PREPARING,MI_CLIP_FILES,-1,0,now,now,count,bytes}))
        mi_clip_confirm(token,0);
}

const WCHAR *label(const Event &e) {
    const bool text=e.kind==MI_CLIP_TEXT,files=e.kind==MI_CLIP_FILES;
    switch(e.phase) {
    case MI_CLIP_PREPARING:return files?L"正在处理文件":text?L"正在处理文本":L"正在处理图片";
    case MI_CLIP_SENDING:return files?L"正在发送文件":text?L"正在发送文本":L"正在发送图片";
    case MI_CLIP_RECEIVING:return files?L"正在接收文件":text?L"正在接收文本":L"正在接收图片";
    case MI_CLIP_APPLYING:return L"正在写入剪贴板";
    case MI_CLIP_WAITING:return L"等待对端接收";
    }
    switch(e.result) {
    case MI_CLIP_SENT: case MI_CLIP_SENT_TEXT: case MI_CLIP_SENT_FILES:
        return files?L"文件已送达":text?L"文本已送达":L"图片已送达";
    case MI_CLIP_RECEIVED: case MI_CLIP_RECEIVED_TEXT: case MI_CLIP_RECEIVED_FILES:
        return files?L"文件可粘贴":text?L"文本可粘贴":L"图片可粘贴";
    case MI_CLIP_RECOVERED:return L"已恢复为可粘贴的图片";
    case MI_CLIP_REPLACED:return L"接收后剪贴板已被替换";
    case MI_CLIP_LIMIT:return L"超出大小上限";
    case MI_CLIP_UNREACHABLE:return L"请检查对端的同步设置";
    case MI_CLIP_UNSUPPORTED:return L"不支持此内容";
    case MI_CLIP_DECLINED:return L"对端未开启此类型";
    case MI_CLIP_PORT:return L"同步端口不可用";
    case MI_CLIP_SKIPPED:return L"已跳过本次同步";
    case MI_CLIP_CANCELLED:return L"已取消文件发送";
    case MI_CLIP_NO_SPACE:return L"接收端暂存空间不足";
    case MI_CLIP_UPDATE_REQUIRED:return L"请更新对端软件";
    case MI_CLIP_FILE_UNAVAILABLE:return L"请确认文件已下载且可读";
    case MI_CLIP_BATCH_LIMIT:return L"单次最多 32 个文件、2 GB";
    default:return L"同步未完成";
    }
}

constexpr float margin=12;
enum class Button {none,cancel,send};
struct Metrics {
    float height,font,minWidth,numberWidth,iconSpace,padding,promptWidth,buttonWidth;
    float textWidth(const Event &e) const {
        float width=0;
        for(const WCHAR *c=label(e);*c;c++)width+=*c<128?.55f:1.f;
        return font*width;
    }
    // Reserve the whole number field so progress never shifts the label.
    float groupWidth(const Event &e) const {
        return iconSpace+textWidth(e)+(e.measured()?numberWidth:0.f);
    }
    float width(const Event &e) const {
        return e.asking()?promptWidth:std::max(minWidth,padding+groupWidth(e));
    }
    float pillHeight(const Event &e) const { return height+(e.asking()?4.f:0.f); }
    RectF button(Button action) const {
        const float x=promptWidth-(buttonWidth+6)*(action==Button::cancel?2:1);
        return RectF(x,6,buttonWidth,height-8);
    }
};
constexpr Metrics standard{38,13,150,44,25,33,304,54},wide{42,15,166,49,27,34,340,60};
Metrics metricsFor(const RECT &screen,UINT dpi) {
    return compactUltrawide(screen,dpi) ? wide : standard;
}

// Round up to avoid showing "50 MB" when even one byte over the threshold.
void fileSummary(const Event &e,WCHAR (&line)[48]) {
    constexpr unsigned MB=1024*1024;
    const unsigned tenths=(unsigned)((e.bytes*10+MB-1)/MB);
    if(tenths%10)swprintf(line,48,L"%u 个文件 · %u.%u MB",e.count,tenths/10,tenths%10);
    else swprintf(line,48,L"%u 个文件 · %u MB",e.count,tenths/10);
}

void paint(Graphics &g,const Event &e,float spin,const Metrics &m,
           Button hover=Button::none,Button pressed=Button::none) {
    const float w=m.width(e),height=m.pillHeight(e),cy=height/2;
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    for(int i=9;i>0;i--)
        flat(g,RectF(-i*.9f,3-i*.75f,w+i*1.8f,height+i*1.5f),cy+i*.75f,
             rgb(0x0b1019,(BYTE)(10-i)));
    flat(g,RectF(.5f,.5f,w-1,height-1),cy,rgb(0x202329,243),rgb(0xffffff,40));

    const float left=e.asking()?16:(w-m.groupWidth(e))/2;
    const float textStart=left+m.iconSpace;
    const float iconScale=(m.iconSpace-9)/16;
    const auto state=g.Save();
    g.TranslateTransform(left+8*iconScale,cy);
    g.ScaleTransform(iconScale,iconScale);
    const Color color=rgb(!e.done()?0x65b2ff:e.success()?0x5fde9c:0xffc05e);
    Pen line(color,1.7f);
    line.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    line.SetLineJoin(LineJoinRound);
    RectF circle(-7.4f,-7.4f,14.8f,14.8f);
    if(e.asking()) {
        g.DrawEllipse(&line,circle);
        PointF arrow[]={{-3.f,-.3f},{0,-3.3f},{3.f,-.3f}};
        g.DrawLines(&line,arrow,3);
        g.DrawLine(&line,0.f,-3.2f,0.f,3.3f);
    } else if(!e.done()) {
        Pen rail(rgb(0x65b2ff,65),1.7f);
        g.DrawEllipse(&rail,circle);
        if(e.percent!=0)
            g.DrawArc(&line,circle,e.measured()?-90.f:spin,e.measured()?e.percent*3.6f:102.f);
    } else {
        g.DrawEllipse(&line,circle);
        if(e.success()) {
            PointF path[]={{-3.3f,0},{-.85f,2.5f},{3.5f,-2.3f}};
            g.DrawLines(&line,path,3);
        } else {
            g.DrawLine(&line,0.f,-3.5f,0.f,.6f);
            SolidBrush dot(color);
            g.FillEllipse(&dot,-1.f,2.25f,2.f,2.f);
        }
    }
    g.Restore(state);
    // The half-pixel offset smooths vector edges but softens small CJK
    // strokes. On the 1x layout draw the larger glyphs on the pixel grid.
    if(m.font==wide.font)g.SetPixelOffsetMode(PixelOffsetModeDefault);
    Font font(L"Microsoft YaHei UI",m.font,FontStyleRegular,UnitPixel);
    StringFormat fmt(StringFormat::GenericTypographic());
    fmt.SetFormatFlags(StringFormatFlagsNoWrap|StringFormatFlagsNoClip|StringFormatFlagsNoFitBlackBox);
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    SolidBrush ink(rgb(0xffffff));
    if(e.asking()) {
        WCHAR summary[48];
        fileSummary(e,summary);
        fmt.SetAlignment(StringAlignmentNear);
        g.DrawString(summary,-1,&font,PointF(textStart,cy),&fmt,&ink);
        fmt.SetAlignment(StringAlignmentCenter);
        for(Button b:{Button::cancel,Button::send}) {
            const bool active=hover==b,down=active && pressed==b;
            const RectF r=m.button(b);
            const Color fill=b==Button::send?rgb(down?0x195cb6:active?0x3080eb:0x246fd4)
                                            :rgb(0xffffff,down?15:active?44:26);
            flat(g,r,r.Height/2,fill);
            g.DrawString(b==Button::send?L"发送":L"取消",-1,&font,
                         PointF(r.X+r.Width/2,cy),&fmt,&ink);
        }
        return;
    }
    g.DrawString(label(e),-1,&font,PointF(textStart+m.textWidth(e)/2,cy),&fmt,&ink);
    if(e.measured()) {
        WCHAR number[8];
        swprintf(number,8,L"%d%%",e.percent);
        Font digits(L"Segoe UI",m.font,FontStyleBold,UnitPixel);
        fmt.SetAlignment(StringAlignmentFar);
        g.DrawString(number,-1,&digits,PointF(left+m.groupWidth(e),cy),&fmt,&ink);
    }
}

HWND pill;
HMONITOR (*chooseMonitor)(void);
ULONG_PTR gdi;
Event current{};
Button hover=Button::none,pressed=Button::none;
RECT work,screenBounds;
float scale=1;
Metrics metrics=standard;
void updateDensity(UINT dpi) {
    scale=dpi?dpi/96.f:1.f;
    metrics=metricsFor(screenBounds,dpi);
}
Tick appeared;
bool animate;

Button hitButton(POINT pt) {
    if(!current.asking())return Button::none;
    const PointF dip(pt.x/scale-margin,pt.y/scale-margin);
    for(Button b:{Button::cancel,Button::send}) {
        const RectF r=metrics.button(b);
        const float radius=r.Height/2;
        const float dx=dip.X-std::max(r.X+radius,std::min(r.GetRight()-radius,dip.X));
        const float dy=dip.Y-r.Y-radius;
        if(dx*dx+dy*dy<=radius*radius)return b;
    }
    return Button::none;
}

POINT mousePoint(LPARAM lp) {
    return {(short)LOWORD(lp),(short)HIWORD(lp)};
}

void resetButtons() {
    hover=pressed=Button::none;
    if(pill && GetCapture()==pill)ReleaseCapture();
}

POINT location(RECT area,SIZE size,int lift) {
    return {area.left+(area.right-area.left-size.cx)/2,
            area.bottom-(area.bottom-area.top)/10-size.cy+lift};
}

bool render(Tick now,float opacity) {
    SIZE size={(LONG)ceilf((metrics.width(current)+2*margin)*scale),
               (LONG)ceilf((metrics.pillHeight(current)+2*margin)*scale)};
    BITMAPINFO info={};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=size.cx;info.bmiHeader.biHeight=-size.cy;
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
    void *bits=nullptr;
    HBITMAP bitmap=CreateDIBSection(nullptr,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    if(!bitmap)return false;
    {
        Bitmap canvas(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,(BYTE*)bits);
        Graphics g(&canvas);
        g.Clear(Color(0,0,0,0));
        g.ScaleTransform(scale,scale);
        g.TranslateTransform(margin,margin);
        paint(g,current,animate?(now-current.started)%900*.4f-90.f:-90.f,metrics,hover,pressed);
    }
    HDC mem=CreateCompatibleDC(nullptr);
    if(!mem){DeleteObject(bitmap);return false;}
    HGDIOBJ old=SelectObject(mem,bitmap);
    if(!old){DeleteDC(mem);DeleteObject(bitmap);return false;}
    POINT src={},pos=location(work,size,(int)roundf((margin+6*(1-opacity))*scale));
    BLENDFUNCTION blend={AC_SRC_OVER,0,(BYTE)(opacity*255),AC_SRC_ALPHA};
    BOOL ok=UpdateLayeredWindow(pill,nullptr,&pos,&size,mem,&src,0,&blend,ULW_ALPHA);
    SelectObject(mem,old);DeleteDC(mem);DeleteObject(bitmap);
    return ok!=FALSE;
}

void hide() {
    resetButtons();
    if(pill) {
        KillTimer(pill,1);
        ShowWindow(pill,SW_HIDE);
    }
    appeared=0;
}

void dismiss(bool allow=false) {
    const uint64_t token=current.asking()?current.token:0;
    current={};
    hide();
    if(token)mi_clip_confirm(token,allow);
}

void frame() {
    Tick now=GetTickCount64(),end=current.expires();
    if(!current.token || current.silent() || now>=end){dismiss();return;}
    if(now<current.due()) {
        hide();
        SetTimer(pill,1,(UINT)(current.due()-now),nullptr);
        return;
    }
    if(!appeared)appeared=now;
    float opacity=animate?std::min(1.f,std::min((now-appeared)/115.f,(end-now)/155.f)):1.f;
    opacity=1-(1-opacity)*(1-opacity);
    if(!render(now,opacity)){dismiss();return;}
    if(!IsWindowVisible(pill))ShowWindow(pill,SW_SHOWNOACTIVATE);
    UINT delay=(UINT)(end-now);
    if(animate) {
        if(opacity<1 || delay<=155)delay=16;
        else if(!current.done() && !current.asking() && !current.measured())delay=30;
        else delay-=155;
    }
    if(!SetTimer(pill,1,delay,nullptr))dismiss();
}

LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_NCHITTEST:
        if(current.asking()) {
            POINT pt=mousePoint(lp);
            ScreenToClient(hwnd,&pt);
            if(hitButton(pt)!=Button::none)return HTCLIENT;
        }
        return HTTRANSPARENT;
    case WM_SETCURSOR:
        if(current.asking() && LOWORD(lp)==HTCLIENT) {
            SetCursor(LoadCursor(nullptr,IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        Button hit=hitButton(mousePoint(lp));
        if(hit!=hover) {
            hover=hit;
            TRACKMOUSEEVENT track={sizeof(track),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&track);
            frame();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if(hover!=Button::none){hover=Button::none;frame();}
        return 0;
    case WM_LBUTTONDOWN:
        if(current.asking() && (LONG)((DWORD)GetMessageTime()-(DWORD)current.updated)>=0) {
            pressed=hover=hitButton(mousePoint(lp));
            if(pressed!=Button::none){SetCapture(hwnd);frame();}
        }
        return 0;
    case WM_LBUTTONUP:
        // Both down and up must be on the same button of the same prompt.
        // A new event clears the press even if it reuses the same window.
        if(pressed!=Button::none) {
            if(pressed==hitButton(mousePoint(lp)))
                dismiss(pressed==Button::send && GetTickCount64()<current.expires());
            else {resetButtons();frame();}
        }
        return 0;
    case WM_CAPTURECHANGED:
        if(pressed!=Button::none){pressed=Button::none;frame();}
        return 0;
    case WM_CLOSE:dismiss();return 0;
    case WM_TIMER:if(wp==1 && hwnd==pill)frame();return 0;
    case WM_DPICHANGED:
        if(hwnd==pill) {
            updateDensity(HIWORD(wp));
            if(pill && current.asking()) {
                resetButtons();
                SetTimer(pill,1,1,nullptr);
            }
        }
        return 0;
    case WM_DISPLAYCHANGE:
        // Invalidate the anchor. A subsequent progress event, even for the
        // same transfer, chooses a monitor again after display hotplug.
        dismiss();
        return 0;
    case WM_NCDESTROY:if(hwnd==pill)pill=nullptr;break;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

bool place() {
    MONITORINFO mi={};
    mi.cbSize=sizeof mi;
    if(!GetMonitorInfoW(chooseMonitor(),&mi) &&
       !GetMonitorInfoW(MonitorFromPoint(POINT{},MONITOR_DEFAULTTOPRIMARY),&mi))return false;
    if(!gdi) {
        GdiplusStartupInput input;
        if(GdiplusStartup(&gdi,&input,nullptr)!=Ok)return false;
        WNDCLASSW wc={};
        wc.lpfnWndProc=proc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"MonitorInputClipboardHud";
        RegisterClassW(&wc);
    }
    if(!EqualRect(&work,&mi.rcWork))hide();
    work=mi.rcWork;
    screenBounds=mi.rcMonitor;
    if(!pill) {
        DWORD ex=WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_TRANSPARENT;
        pill=CreateWindowExW(ex,L"MonitorInputClipboardHud",L"",WS_POPUP,work.left,work.top,1,1,
                             owner,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!pill)return false;
    }
    if(!appeared)SetWindowPos(pill,HWND_TOPMOST,work.left,work.top,1,1,SWP_NOACTIVATE);
    updateDensity(GetDpiForWindow(pill));
    animate=motion();
    return true;
}
}

void ClipHud_Init(HWND window,HMONITOR (*monitor)(void)) {
    owner=window;
    chooseMonitor=monitor;
    mi_clip_observe(activity);
    mi_clip_confirm_handler(confirmPrompt);
}

void ClipHud_Dispatch() {
    AcquireSRWLockExclusive(&guard);
    bool ready=messages.posted;
    Event next=messages.latest;
    messages.posted=false;
    ReleaseSRWLockExclusive(&guard);
    if(!ready)return;
    resetButtons();
    bool fresh=current.token!=next.token;
    current=next;
    if(current.silent()){hide();return;}
    if((fresh || !pill) && !place()){dismiss();return;}
    // Progress is always click-through. Only the two confirmation buttons
    // take input, and the window stays nonactivating throughout.
    LONG_PTR style=GetWindowLongPtrW(pill,GWL_EXSTYLE);
    LONG_PTR desired=current.asking()?(style&~WS_EX_TRANSPARENT):(style|WS_EX_TRANSPARENT);
    if(style!=desired) {
        if(!SetWindowLongPtrW(pill,GWL_EXSTYLE,desired) ||
           !SetWindowPos(pill,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)) {
            dismiss();
            return;
        }
    }
    frame();
}

void ClipHud_Reset() {
    uint64_t watermark=mi_clip_last_activity();
    AcquireSRWLockExclusive(&guard);
    messages={};
    messages.discarded=watermark;
    ReleaseSRWLockExclusive(&guard);
    dismiss();
}

void ClipHud_Shutdown() {
    mi_clip_confirm_handler(nullptr);
    mi_clip_observe(nullptr);
    AcquireSRWLockExclusive(&guard);
    owner=nullptr;
    ReleaseSRWLockExclusive(&guard);
    ClipHud_Reset();
    if(pill && IsWindow(pill))DestroyWindow(pill);
    pill=nullptr;
    if(gdi)GdiplusShutdown(gdi);
    gdi=0;
}
