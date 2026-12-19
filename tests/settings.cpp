// Offscreen test for the pairing page, using documentation-only addresses.
#include "../windows/settings.cpp"
#include <cassert>
int main() {
    PopupGetTheme(&g_set.th);
    g_set.hover=g_set.hoverTab=-1;
    g_set.scale=1.5f;
    g_set.tab=STAB_LINK;
    g_set.tabPosition=1;
    SetRow rows[]={
        {1,SR_GROUP,0,0,L"共享与配对"},
        {1,SR_SWITCH,0,0,L"启用局域网联动",L"",TRUE,TRUE},
        {1,SR_ROW,0,0,L"共享显示器",L"主显示器 · LHC907D",FALSE,TRUE},
        {1,SR_ROW,0,0,L"核对两端词组",L"木马 · 青柠 · 月亮 · 吉他 · 山谷"},
        {1,SR_ROW,0,0,L"词组相同，确认配对",L"192.0.2.10",FALSE,TRUE},
        {1,SR_ROW,0,0,L"取消本次配对",L"",FALSE,TRUE},
        {1,SR_GROUP,0,0,L"连接状态"},
        {1,SR_ROW,0,0,L"对端状态",L"配对中"},
        {1,SR_ROW,0,0,L"本机地址",L"192.0.2.11:47823"},
        {1,SR_ROW,0,0,L"自定义命名同步",L"已开启 · 改名自动同步"},
        {1,SR_ROW,0,0,L"解除配对",L"忘记已配对的电脑"}
    };
    g_set.n=sizeof rows/sizeof rows[0];
    memcpy(g_set.rows,rows,sizeof rows);
    computeSize();
    int h=g_set.h;
    for (int t=0;t<TAB_COUNT;t++) {
        g_set.tab=t;
        computeSize();
        assert(g_set.h==h && !!g_set.rowVis[0]==(t==STAB_LINK));
    }
    g_set.tab=STAB_LINK;
    computeSize();
    Bitmap canvas(g_set.w,h,PixelFormat32bppPARGB);
    {
        Graphics g(&canvas);
        drawSettings(g,g_set.w,h,g_set.scale);
    }
    CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
    assert(canvas.Save(L"settings.png",&png,NULL)==Ok);
    g_set.maxHeight=600;
    computeSize();
    assert(g_set.h<=600);
}
