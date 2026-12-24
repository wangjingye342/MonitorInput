// Offscreen test for LAN and image preferences, using sample data only.
#include "../windows/settings.cpp"
#include <cassert>
int main() {
    PopupGetTheme(&g_set.th);
    g_set.hover=g_set.hoverTab=-1;
    g_set.scale=1.5f;
    g_set.tab=STAB_LINK;
    g_set.tabPosition=1;
    SetRow rows[]={
        {1,SR_GROUP,0,0,L"自动连接"},
        {1,SR_SWITCH,0,0,L"启用局域网联动",L"",TRUE,TRUE},
        {1,SR_ROW,0,0,L"共享显示器",L"主显示器 · LHC907D",FALSE,TRUE},
        {1,SR_GROUP,0,0,L"连接状态"},
        {1,SR_ROW,0,0,L"对端状态",L"在线 · 192.0.2.11"},
        {1,SR_ROW,0,0,L"本机地址",L"192.0.2.10:47823"},
        {1,SR_ROW,0,0,L"忘记此电脑",L"同时关闭联动",FALSE,TRUE},
        {1,SR_GROUP,0,0,L"图片同步"},
        {1,SR_SWITCH,0,0,L"同步剪贴板图片",L"仅同步开启后新复制的图片，不传输文字或文件。",FALSE,TRUE},
        {1,SR_ROW,0,0,L"单张大小上限",L"30 MB",FALSE,TRUE},
        {1,SR_ROW,0,0,L"同步状态",L"已关闭"}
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
    assert(g_set.rowDip[8].bottom-g_set.rowDip[8].top>H_ROW);
    assert(g_set.rowDip[9].top==g_set.rowDip[8].bottom);
    assert(S(g_set.rowDip[10].bottom+PAD_BOT)<=h+1);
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
