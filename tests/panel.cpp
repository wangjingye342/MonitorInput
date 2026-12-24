// Offscreen render and hit testing. No application startup or hardware access.
#include "../windows/popup.cpp"
#include <cassert>
#include <initializer_list>
static CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
int main(){
    ensure();
    PopupItem monitors[]={{0,L"主显示器",L""},{1,L"工作室",L""}};
    PopupItem items[]={{16,L"DisplayPort",L"DP"},{17,L"HDMI 1",L"HDMI 1"},{18,L"HDMI 2",L"HDMI 2"},{15,L"USB-C",L"USB-C"},
        {1,L"VGA",L"VGA"},{2,L"DVI",L"DVI"},{3,L"游戏机",L"游戏机"},{4,L"投影仪",L"投影仪"}};
    const RECT ultrawide={-2560,-200,0,880};
    const float boost=popupScale(ultrawide,96);
    assert(lround(boost*W)==400);
    assert(popupScale(ultrawide,120)==1.25f && popupScale(ultrawide,144)==1.5f);
    assert(popupScale(RECT{0,0,1920,1080},96)==1.f);
    assert(popupScale(RECT{0,0,3440,1440},96)==1.f);
    for(int n=1;n<=8;n++)for(float dpi:{1.f,boost,1.25f,1.5f,2.f}){
        layout(monitors,2,1,items,n,0,FALSE,TRUE,16,15,TRUE,TRUE);
        assert(ui.active==-1);ui.scale=dpi;
        for(int i=0;i<n;i++){
            RectF r=ui.rect(segBase+i);
            assert(ui.hit((r.X+margin+12)*dpi,(r.Y+margin+12)*dpi)==segBase+i);
            assert(r.GetRight()<W && r.GetBottom()<ui.footerY);
        }
        assert(ui.hit(0,0)==-1);
        for(int id : {monBase,monBase+1,settings,restore,quit,statusPill}){
            RectF r=ui.rect(id);
            assert(ui.hit((r.X+margin+r.Width/2)*dpi,(r.Y+margin+r.Height/2)*dpi)==id);
        }
    }
    for(int scenario=0;scenario<4;scenario++){
        dark=scenario!=1;
        layout(monitors,2,0,items,4,scenario==1?15:16,scenario!=2,scenario==1,16,15,TRUE,scenario!=2);
        ui.appear=1;translucency=true;
        const float raster=scenario==3?boost:2.f;
        ui.scale=raster;
        Bitmap canvas((int)ceil(raster*(W+margin*2)),(int)ceil(raster*(ui.height+margin*2)),PixelFormat32bppPARGB);
        {
            Graphics g(&canvas);
            g.Clear(rgb(dark?0x10172b:0xd6e2f5));
            g.ScaleTransform(raster,raster);g.TranslateTransform(margin,margin);
            paintPanel(g);
        }
        assert(canvas.Save(scenario==0?L"dark.png":scenario==1?L"light.png":scenario==3?L"wide.png":L"unknown.png",&png,NULL)==Ok);
    }
}
