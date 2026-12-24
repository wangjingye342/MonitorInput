// Synthetic activity and offscreen rendering only. No clipboard or window.
#include "../windows/cliphud.cpp"
#include <cassert>
#include <cstdio>

static MIClipActivity observer;
extern "C" void mi_clip_observe(MIClipActivity fn){observer=fn;}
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
    assert(observer);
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
    ClipHud_Shutdown();
    assert(!observer);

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
    puts("Clipboard HUD progress, timing, cancellation, placement, DPI and 1x ultrawide checks passed.");
}
