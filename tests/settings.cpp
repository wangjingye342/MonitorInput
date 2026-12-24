// Offscreen test for LAN and clipboard preferences, using sample data only.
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
        {1,SR_GROUP,0,0,L"剪贴板同步",L"两台电脑都需开启对应类型"},
        {1,SR_SWITCH,415,0,L"同步图片",L"仅同步开启后新复制的图片",TRUE,TRUE},
        {1,SR_SWITCH,417,0,L"同步文本",L"仅纯文本，最多 1 MB，可能包含密码和验证码",FALSE,TRUE},
        {1,SR_SWITCH,418,0,L"同步文件",L"合计 50 MB 以内自动发送，超出需确认。暂存 24 小时。",FALSE,TRUE},
        {1,SR_ROW,416,0,L"单张图片上限",L"30 MB",FALSE,TRUE},
        {1,SR_ROW,0,0,L"同步状态",L"等待复制内容"}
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
    assert(h<=S(720));
    for(int i=8;i<=10;i++) {
        const RECT r=g_set.rowDip[i];
        assert(r.bottom-r.top>H_ROW && g_set.rowDip[i+1].top==r.bottom);
        assert(hitRow(NULL,S(r.right-30),S((r.top+r.bottom)/2))==i);
    }
    assert(S(g_set.rowDip[12].bottom+PAD_BOT)<=h+1);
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
    assert((g_set.rowDip[12].bottom+PAD_BOT)*g_set.w/SET_W<=g_set.h);
}
