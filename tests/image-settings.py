"""Exercise Windows clipboard consent with MinGW gcc and in-memory test doubles.

Use the real tray settings, event handlers and sequence tracking. No registry,
clipboard, display, listener or network calls are made by the test.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

win = Path(__file__).resolve().parents[1] / "windows"
tray = (win / "tray.c").read_text(encoding="utf-8")


def block(start, end):
    pos = tray.index(start)
    return tray[pos:tray.index(end, pos)]


stubs = r'''
#include <assert.h>
static char stored[3][33], ip[16]="192.0.2.1";
static DWORD limit;
static int online, enabled, changed, choice, listenerReady, registered;
static int cleanupCount,hudResetCount;
static uint64_t sequence=123;

// Only clipboard preferences survive a simulated restart. The current
// relationship is supplied by the test, independent of the stored consent.
static char *value(const char *key){
    if(!strcmp(key,"ImageBinding"))return stored[0];
    if(!strcmp(key,"TextBinding"))return stored[1];
    if(!strcmp(key,"FilesBinding"))return stored[2];
    return NULL;
}
static int grants(void){
    return (*stored[0]?MI_CLIP_IMAGE:0) | (*stored[1]?MI_CLIP_TEXT:0) | (*stored[2]?MI_CLIP_FILES:0);
}
#define RegCreateKeyExW(h,sub,a,b,c,d,e,k,f) (*(k)=NULL,0)
#define RegCloseKey(k) ((void)0)
#define RegGetValueA(h,sub,key,t,r,v,sz) do{if(value(key))strcpy(v,value(key));}while(0)
#define RegGetValueW(h,sub,key,t,r,v,sz) do{if(!wcscmp(key,L"ImageLimitMB"))memcpy(v,&limit,sizeof limit);}while(0)
#define RegSetValueExA(k,key,z,t,v,sz) do{if(value(key))memcpy(value(key),v,sz);}while(0)
#define RegSetValueExW(k,key,z,t,v,sz) do{if(!wcscmp(key,L"ImageLimitMB"))memcpy(&limit,v,sz);}while(0)
#define RegDeleteValueA(k,key) do{assert(value(key));*value(key)=0;}while(0)

// tests/clipboard.py tests the production binding function separately.
int mi_valid(const char *s){return 1;}
int mi_identity(char *s){assert(0);return 0;}
int mi_generate(char *s){assert(0);return 0;}
void mi_clip_binding(char out[33],const char *pin,const char *code){
    if(!*pin || !*code)*out=0;
    else snprintf(out,33,"%s-%s",pin,code);
}
BOOL Link_Online(void){return online;}
const char *Link_PeerIp(void){return ip;}
BOOL ImageClip_Init(HWND h){assert(!registered);return registered=listenerReady;}
void ImageClip_Close(void){assert(registered && !enabled);registered=0;}
void ImageClip_Cleanup(void){cleanupCount++;}
uint64_t ImageClip_Sequence(void){return sequence;}
unsigned char *ImageClip_ReadAny(uint64_t s,size_t m,int e,int *kind,size_t *n){assert(0);return NULL;}
int ImageClip_WriteAny(uint64_t s,int kind,const unsigned char *p,size_t n){assert(0);return 0;}
int mi_clip_status(void){return enabled ? MI_CLIP_READY : MI_CLIP_OFF;}
void mi_clip_disable(void){enabled=0;}
void ClipHud_Reset(void){assert(!enabled);hudResetCount++;}
void mi_clip_changed(uint64_t s){assert(enabled && s==sequence);changed++;}
void mi_clip_configure_content(const char *code,const char *peer,int port,int mb,int mask,
                               MIClipSequence seq,MIClipReadAny read,MIClipWriteAny write){
    assert(g_linkOn && online && registered && mask && mask==grants());
    assert(!strcmp(code,pairingCode) && !strcmp(peer,ip) && port==g_linkPort && mb==(int)limit);
    assert(seq==ImageClip_Sequence && read==ImageClip_ReadAny && write==ImageClip_WriteAny);
    enabled=mask;
}
int PickBox(HWND h,const WCHAR *title,const WCHAR *const *labels,int n,int i){
    assert(n==3 && i>=0 && i<3);
    return choice;
}
static void refreshSettings(void){}
'''

tests = r'''
#define click(id) onSettingsAction(id,0)
static void checkRows(int mask,int ready){
    SetRow rows[8];
    assert(buildClipboardRows(rows)==6 && rows[0].value[0]);
    const int ids[]={SID_IMAGE_SYNC,SID_TEXT_SYNC,SID_FILES_SYNC};
    for(int i=0;i<3;i++){
        SetRow *r=rows+i+1;
        assert(r->id==ids[i] && r->kind==SR_SWITCH && r->value[0]);
        assert(r->on==!!(mask&(1<<i)) && r->enabled==(r->on || ready));
    }
    assert(rows[4].id==SID_CLIP_LIMIT && !rows[5].enabled && rows[5].value[0]);
    assert(wcsstr(rows[3].value,L"合计 50 MB 以内自动发送，超出需确认"));
    assert(!wcscmp(rows[4].label,L"单张图片上限"));
}
static void restart(void){
    pauseClipboard();
    clipLimitMB=30;
    for(size_t i=0;i<CLIP_OPTION_COUNT;i++)clipOptions[i].binding[0]=0;
    loadOptions();clipTick();clipChanged();
}
int main(void){
    const int all=MI_CLIP_IMAGE|MI_CLIP_TEXT|MI_CLIP_FILES;
    wcscpy(sharedKey,L"EXA0001");
    strcpy(peerPin,"device1");strcpy(pairingCode,"code1");strcpy(autoIdentity,"sample");
    restart();checkRows(0,0);
    clipCleanupDue(0);clipCleanupDue(1);clipCleanupDue(15*60*1000);
    assert(cleanupCount==2); // Startup and periodic cleanup even while disabled.
    click(SID_IMAGE_SYNC);click(SID_TEXT_SYNC);click(SID_FILES_SYNC);
    assert(limit==30 && !grants() && !enabled && !registered && !changed);
    online=1;clipTick();clipChanged();checkRows(0,1);
    command(SID_IMAGE_SYNC);command(SID_TEXT_SYNC);command(SID_FILES_SYNC);command(SID_CLIP_LIMIT);
    assert(limit==30 && !grants() && !enabled && !changed); // --cmd cannot grant consent.

    // A 2.4 image grant never authorizes the other content types.
    strcpy(stored[0],"device1-code1");
    restart();assert(grants()==MI_CLIP_IMAGE && !enabled); // Listener failed.
    listenerReady=1;sequence++;clipTick();clipChanged();
    assert(enabled==MI_CLIP_IMAGE && !changed);
    checkRows(MI_CLIP_IMAGE,1);
    sequence++;clipChanged();clipChanged();assert(changed==1);

    // A queued clipboard notification from before opting in must be ignored.
    sequence++;click(SID_TEXT_SYNC);clipChanged();
    assert(enabled==(MI_CLIP_IMAGE|MI_CLIP_TEXT) && changed==1);
    sequence++;click(SID_FILES_SYNC);clipChanged();
    assert(enabled==all && changed==1);
    click(SID_IMAGE_SYNC);restart();assert(enabled==(MI_CLIP_TEXT|MI_CLIP_FILES));
    click(SID_TEXT_SYNC);restart();assert(enabled==MI_CLIP_FILES);
    click(SID_FILES_SYNC);assert(!enabled && !registered && !grants());
    click(SID_TEXT_SYNC);restart();assert(enabled==MI_CLIP_TEXT);
    click(SID_IMAGE_SYNC);click(SID_FILES_SYNC);restart();checkRows(all,1);

    // Dormant or preexisting contents must not be replayed on connection.
    online=0;sequence++;clipChanged();assert(!enabled && !registered && grants()==all);
    click(SID_TEXT_SYNC);click(SID_TEXT_SYNC);checkRows(MI_CLIP_IMAGE|MI_CLIP_FILES,0);
    online=1;clipTick();clipChanged();assert(enabled==(MI_CLIP_IMAGE|MI_CLIP_FILES) && changed==1);
    click(SID_TEXT_SYNC);
    strcpy(ip,"192.0.2.2");sequence++;clipTick();clipChanged();
    g_linkOn=FALSE;saveOptions();sequence++;clipChanged();assert(!enabled && grants()==all);
    g_linkOn=TRUE;clipTick();clipChanged();
    // Sleep/reconnect at the same IP, in both message/timer arrival orders.
    pauseClipboard();sequence++;clipTick();clipChanged();
    sequence++;peerGeneration++;clipChanged();clipTick();clipChanged();
    sequence++;peerGeneration++;clipTick();clipChanged();
    assert(enabled==all && changed==1);
    sequence++;clipChanged();assert(changed==2);

    int before=hudResetCount;
    choice=2;click(SID_CLIP_LIMIT);assert(limit==50 && hudResetCount==before+1 && enabled==all);
    choice=1;click(SID_CLIP_LIMIT);assert(limit==30);
    restart();checkRows(all,1);assert(clipLimitMB==30 && enabled==all);
    choice=0;click(SID_CLIP_LIMIT);assert(limit==10);
    choice=-1;click(SID_CLIP_LIMIT);assert(limit==10);
    restart();assert(clipLimitMB==10 && enabled==all);
    checkRows(all,1); // Smaller image limits do not affect file prompts.
    limit=100;loadOptions();assert(limit==30);

    // Changing peer, replacing credentials and forgetting invalidate all grants.
    strcpy(peerPin,"device2");saveOptions();assert(!enabled && !grants());
    click(SID_FILES_SYNC);click(SID_TEXT_SYNC);click(SID_IMAGE_SYNC);assert(enabled==all);
    strcpy(pairingCode,"code2");restart();assert(!enabled && !grants());
    click(SID_TEXT_SYNC);click(SID_FILES_SYNC);click(SID_IMAGE_SYNC);assert(enabled==all);
    *peerPin=0;saveOptions();assert(!enabled && !registered && !grants());
    strcpy(peerPin,"device2");clipTick();sequence++;clipChanged();assert(!enabled && changed==2);
    click(SID_IMAGE_SYNC);assert(enabled==MI_CLIP_IMAGE);
    online=0;click(SID_IMAGE_SYNC);assert(!enabled && !grants() && !registered);
    puts("Windows clipboard settings, consent and reconnect checks passed.");
}
'''

code = (tray[:tray.index("static void dbglog")] + stubs
        + block("// ---------------- 剪贴板同步", "static const WCHAR *labelOfFor(")
        + block("static void setRow(", "static void buildSettingsRows(")
        + "static void onSettingsAction(int id,int index){switch(id){\n"
        + block("    case SID_IMAGE_SYNC:", "    case SID_EDITCFG:") + "}}\n"
        + "static void command(int id){\n"
        + block("if (id >= 100 && id < 1000)", "\n}") + "}\n" + tests)
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "image-settings.c"
    path.write_text(code, encoding="utf-8")
    exe = path.with_suffix(".exe")
    subprocess.run([sys.argv[1] if len(sys.argv) > 1 else "gcc", "-I", str(win),
                    str(path), "-o", str(exe), "-luser32"], check=True)
    subprocess.run([str(exe)], check=True)
