// Synthetic activity and offscreen rendering only. No clipboard or window.
#include "../windows/cliphud.cpp"
#include <cassert>
#include <cstdio>

static MIClipActivity observer;
static MIClipConfirmPrompt prompt;
static uint64_t answeredToken;
static int approvals,denials;
extern "C" void mi_clip_observe(MIClipActivity fn){observer=fn;}
extern "C" void mi_clip_confirm_handler(MIClipConfirmPrompt fn){prompt=fn;}
extern "C" void mi_clip_confirm(uint64_t id,int allowed){
    answeredToken=id;
    if(allowed)approvals++;else denials++;
}
extern "C" uint64_t mi_clip_last_activity(){return 7;}

int main(){
    const RECT ultrawide={-2560,-100,0,980};
    const RECT fullHD={0,0,1920,1080};
    assert(metricsFor(ultrawide,96).font==15 && metricsFor(ultrawide,96).height==42);
    assert(metricsFor(fullHD,96).height==38);
    assert(metricsFor({0,0,1920,900},96).height==42);
    assert(metricsFor({0,0,2400,1200},96).height==42);
    assert(metricsFor({0,0,2399,1200},96).height==38);
    assert(metricsFor({0,0,2560,899},96).height==38);
    assert(metricsFor({0,0,3440,1440},96).height==38);
    for(UINT dpi:{0u,97u,120u,144u,192u})assert(metricsFor(ultrawide,dpi).font==13);
    screenBounds=ultrawide;
    updateDensity(96);
    assert(scale==1 && metrics.minWidth==166);
    proc(nullptr,WM_DPICHANGED,MAKELONG(120,120),0);
    assert(scale==1.25f && metrics.minWidth==150);
    screenBounds=fullHD;
    updateDensity(96);
    assert(scale==1 && metrics.minWidth==150);
    ClipHud_Init(nullptr,nullptr);
    assert(observer && prompt);
    prompt(5,2,MI_CLIP_AUTO_FILES+1);
    assert(answeredToken==5 && !approvals && denials==1); // No window. Fail closed.
    Event text{1,MI_CLIP_SENDING,MI_CLIP_TEXT,42,0,123,150};
    assert(!text.silent() && text.due()==473 && text.measured());
    Event sent{1,MI_CLIP_DONE,MI_CLIP_TEXT,-1,MI_CLIP_SENT_TEXT,123,472};
    assert(sent.silent());
    sent.updated++;
    assert(!sent.silent() && sent.expires()-sent.updated==1050);
    sent.updated=130;sent.result=MI_CLIP_DECLINED;
    assert(!sent.silent() && !sent.success() && sent.expires()-sent.updated==2100);
    assert(messages.accept(text));
    sent.started=127;
    assert(messages.accept(sent) && messages.latest.started==123);
    assert(!messages.accept(text)); // Late progress after completion.
    Event received{2,MI_CLIP_RECEIVING,MI_CLIP_IMAGE,3,0,150,150};
    assert(messages.accept(received));
    assert(!messages.accept(sent));
    sent.phase=MI_CLIP_HIDE;
    assert(!messages.accept(sent)); // Stale cancellation cannot hide a new transfer.
    received.phase=MI_CLIP_HIDE;
    assert(messages.accept(received) && messages.latest.silent());
    received.phase=MI_CLIP_RECEIVING;
    assert(!messages.accept(received));
    ClipHud_Reset();
    received.token=7;
    assert(!messages.accept(received));
    received.token=8;
    assert(messages.accept(received));
    // A burst of progress must not restart the appearance animation.
    for(int percentage=1;percentage<=100;percentage++) {
        received.percent=percentage;
        received.started=received.updated=150+percentage;
        assert(messages.accept(received));
        assert(messages.latest.started==150 && messages.latest.due()==200);
        assert(messages.latest.percent==percentage && standard.width(messages.latest)==180);
        assert(wide.width(messages.latest)==200);
    }
    current=messages.latest;
    appeared=230;
    proc(nullptr,WM_DISPLAYCHANGE,0,0);
    assert(!current.token && !appeared);

    Event preparing{9,MI_CLIP_PREPARING,MI_CLIP_FILES,-1,0,230,230};
    assert(messages.accept(preparing));
    Event ask{9,MI_CLIP_PREPARING,MI_CLIP_FILES,-1,0,234,234,2,MI_CLIP_AUTO_FILES+1u};
    assert(ask.asking() && ask.due()==234 && ask.expires()==30234);
    assert(messages.accept(ask) && !messages.accept(preparing));
    assert(messages.latest.bytes==ask.bytes && messages.latest.count==2);
    Event sending{9,MI_CLIP_SENDING,MI_CLIP_FILES,1,0,240,240};
    assert(messages.accept(sending) && !messages.accept(ask));
    WCHAR summary[48];
    fileSummary(ask,summary);
    assert(!wcscmp(summary,L"2 个文件 · 50.1 MB"));
    Event largest=ask;
    largest.count=32;largest.bytes=MI_CLIP_MAX_BATCH;
    fileSummary(largest,summary);
    assert(!wcscmp(summary,L"32 个文件 · 2048 MB"));
    for(UINT dpi:{96u,120u,144u,192u}) {
        screenBounds=ultrawide;
        updateDensity(dpi);
        current=ask;
        assert(hitButton({0,0})==Button::none);
        assert(hitButton({(int)(80*scale),(int)(32*scale)})==Button::none);
        for(Button b:{Button::cancel,Button::send}) {
            auto r=metrics.button(b);
            assert(hitButton({(int)((margin+r.X+1)*scale),(int)((margin+r.Y+1)*scale)})==Button::none);
            POINT p={(LONG)((margin+r.X+r.Width/2)*scale),(LONG)((margin+r.Y+r.Height/2)*scale)};
            assert(hitButton(p)==b);
            current=sending;
            assert(hitButton(p)==Button::none);
            current=ask;
        }
    }
    updateDensity(96);
    const auto up=[&](Button button) {
        RectF r=metrics.button(button);
        proc(nullptr,WM_LBUTTONUP,0,MAKELPARAM((int)(margin+r.X+10),(int)(margin+r.Y+10)));
    };
    current.updated=GetTickCount64();
    up(Button::send);
    assert(!approvals && current.asking()); // Never respond to a stray release.
    pressed=Button::send;
    proc(nullptr,WM_DISPLAYCHANGE,0,0);
    assert(answeredToken==9 && denials==2 && !approvals && !current.asking());
    current=ask;current.token=10;current.updated=GetTickCount64();
    up(Button::send);
    assert(!approvals && current.asking()); // Another batch replaced the old press.
    pressed=Button::cancel;up(Button::cancel);
    assert(answeredToken==10 && denials==3 && !approvals && !current.asking());
    current=ask;current.token=11;current.updated=GetTickCount64();
    pressed=Button::send;up(Button::send);up(Button::send);
    assert(answeredToken==11 && approvals==1 && denials==3 && !current.asking());
    current=ask;current.token=12;current.updated=GetTickCount64()-30000;
    pressed=Button::send;up(Button::send);
    assert(answeredToken==12 && approvals==1 && denials==4 && !current.asking());
    ClipHud_Shutdown();
    assert(!observer && !prompt);

    const RECT area={-1920,-100,0,900};
    POINT center=location(area,SIZE{150,38},0);
    assert(center.x==-1035 && center.y==762);
    const RECT wideWork={-2560,-100,0,940};
    POINT wideCenter=location(wideWork,SIZE{166+24,42+24},12);
    assert(wideCenter.x==-1280-95 && wideCenter.y+12+42==940-104);
    assert(proc(nullptr,WM_NCHITTEST,0,0)==HTTRANSPARENT);
    assert(proc(nullptr,WM_MOUSEACTIVATE,0,0)==MA_NOACTIVATE);
    Event samples[]={
        {1,MI_CLIP_PREPARING,MI_CLIP_IMAGE,-1,0,0,0},
        {2,MI_CLIP_SENDING,MI_CLIP_IMAGE,42,0,0,0},
        {3,MI_CLIP_RECEIVING,MI_CLIP_FILES,100,0,0,0},
        {4,MI_CLIP_APPLYING,MI_CLIP_TEXT,-1,0,0,0},
        {5,MI_CLIP_DONE,MI_CLIP_IMAGE,-1,MI_CLIP_RECEIVED,0,0},
        {6,MI_CLIP_DONE,MI_CLIP_IMAGE,-1,MI_CLIP_UNREACHABLE,0,0},
        {7,MI_CLIP_DONE,MI_CLIP_IMAGE,-1,MI_CLIP_SENT,0,0}
    };
    assert(!wcscmp(label(samples[0]),L"正在处理图片"));
    assert(!wcscmp(label(samples[4]),L"图片可粘贴"));
    CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
    ULONG_PTR token;
    GdiplusStartupInput input;
    assert(GdiplusStartup(&token,&input,nullptr)==Ok);
    // Offscreen confirmation pills at 1x, including max text width and hover.
    {
        Bitmap canvas(400,152,PixelFormat32bppPARGB);
        {
            Graphics g(&canvas);
            g.Clear(rgb(0xe9edf2));
            ask.bytes=63*1024*1024+512*1024;
            largest.bytes=2047ull*1024*1024+900*1024;
            g.TranslateTransform((400-standard.width(ask))/2,17);
            paint(g,ask,-90,standard);
            g.ResetTransform();
            g.TranslateTransform((400-wide.width(largest))/2,91);
            paint(g,largest,-90,wide,Button::send);
            assert(g.GetLastStatus()==Ok);
        }
        assert(canvas.Save(L"cliphud-confirm.png",&png,nullptr)==Ok);
    }
    for(float dpi:{1.f,1.25f,1.5f,2.f}){
        Bitmap canvas((int)(460*dpi),(int)(210*dpi),PixelFormat32bppPARGB);
        {
            Graphics g(&canvas);
            g.Clear(rgb(0xe9edf2));
            g.ScaleTransform(dpi,dpi);
            for(int i=0;i<6;i++){
                const Event &sample=samples[i];
                assert(standard.width(sample)>=150 && standard.width(sample)<=214);
                GraphicsState state=g.Save();
                g.TranslateTransform((i%2)*230+115-standard.width(sample)/2,(i/2)*70+16.f);
                paint(g,sample,-90,standard);
                g.Restore(state);
            }
            assert(g.GetLastStatus()==Ok);
        }
        if(dpi==2)assert(canvas.Save(L"cliphud.png",&png,nullptr)==Ok);
    }
    // Actual 1x pixels: standard on the left, 1080p ultrawide on the right.
    {
        Bitmap canvas(490,204,PixelFormat32bppPARGB);
        {
            Graphics g(&canvas);
            g.Clear(rgb(0x353638));
            int x=122;
            for(const Metrics &m:{standard,wide}) {
                int y=34;
                for(int i:{6,2,5}) {
                    const auto &e=samples[i];
                    assert(m.width(e)<=214 && m.width(e)-m.groupWidth(e)>=32);
                    GraphicsState state=g.Save();
                    g.TranslateTransform(x-floorf(m.width(e)/2),y-m.height/2);
                    paint(g,e,-90,m);
                    g.Restore(state);
                    y+=68;
                }
                x+=245;
            }
            assert(g.GetLastStatus()==Ok);
        }
        assert(canvas.Save(L"cliphud-1x.png",&png,nullptr)==Ok);
    }
    GdiplusShutdown(token);
    puts("Clipboard HUD progress, timing, file confirmation, placement, DPI and 1x ultrawide checks passed.");
}
