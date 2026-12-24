"""Exercise Windows image consent with MinGW gcc and in-memory test doubles.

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
static char stored[33], ip[16]="192.0.2.1";
static DWORD limit;
static int online, enabled, changed, choice, listenerReady;
static uint64_t sequence=123;

// Only the two image values survive a simulated restart. The current
// relationship is supplied by the test, independent of the stored consent.
#define RegCreateKeyExW(h,sub,a,b,c,d,e,k,f) (*(k)=NULL,0)
#define RegCloseKey(k) ((void)0)
#define RegGetValueA(h,sub,key,t,r,v,sz) do{if(!strcmp(key,"ImageBinding"))strcpy(v,stored);}while(0)
#define RegGetValueW(h,sub,key,t,r,v,sz) do{if(!wcscmp(key,L"ImageLimitMB"))memcpy(v,&limit,sizeof limit);}while(0)
#define RegSetValueExA(k,key,z,t,v,sz) do{if(!strcmp(key,"ImageBinding"))memcpy(stored,v,sz);}while(0)
#define RegSetValueExW(k,key,z,t,v,sz) do{if(!wcscmp(key,L"ImageLimitMB"))memcpy(&limit,v,sz);}while(0)
#define RegDeleteValueW(k,key) do{assert(!wcscmp(key,L"ImageBinding"));*stored=0;}while(0)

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
BOOL ImageClip_Init(HWND h){return listenerReady;}
uint64_t ImageClip_Sequence(void){return sequence;}
unsigned char *ImageClip_Read(uint64_t s,size_t m,size_t *n){assert(0);return NULL;}
int ImageClip_Write(uint64_t s,const unsigned char *p,size_t n){assert(0);return 0;}
int mi_clip_status(void){return enabled ? MI_CLIP_READY : MI_CLIP_OFF;}
void mi_clip_disable(void){enabled=0;}
void mi_clip_changed(uint64_t s){assert(enabled && s==sequence);changed++;}
void mi_clip_configure(const char *code,const char *peer,int port,int mb,
                       MIClipSequence seq,MIClipRead read,MIClipWrite write){
    assert(g_linkOn && online && listenerReady && *stored);
    assert(!strcmp(code,pairingCode) && !strcmp(peer,ip) && port==g_linkPort && mb==(int)limit);
    assert(seq==ImageClip_Sequence && read==ImageClip_Read && write==ImageClip_Write);
    enabled=1;
}
int PickBox(HWND h,const WCHAR *title,const WCHAR *const *labels,int n,int i){
    assert(n==3 && i>=0 && i<3);
    return choice;
}
static void refreshSettings(void){}
'''

tests = r'''
int main(void){
    wcscpy(sharedKey,L"EXA0001");
    strcpy(peerPin,"device1");strcpy(pairingCode,"code1");strcpy(autoIdentity,"sample");
    loadOptions();imageTick();imageChanged();
    assert(limit==30 && !*stored && !enabled && !changed);
    click(SID_IMAGE_SYNC);assert(!*stored);  // Offline opt-in is disallowed.
    online=1;imageTick();imageChanged();assert(!enabled && !changed);
    click(SID_IMAGE_SYNC);assert(*stored && !enabled); // Listener failed.
    listenerReady=1;sequence++;imageTick();imageChanged();
    assert(enabled && !changed);
    sequence++;imageChanged();imageChanged();assert(changed==1);

    // Dormant or preexisting contents must not be replayed on connection.
    online=0;sequence++;imageChanged();assert(!enabled && *stored);
    online=1;imageTick();imageChanged();assert(enabled && changed==1);
    strcpy(ip,"192.0.2.2");sequence++;imageTick();imageChanged();
    g_linkOn=FALSE;saveOptions();sequence++;imageChanged();assert(!enabled && *stored);
    g_linkOn=TRUE;imageTick();imageChanged();
    // Sleep/reconnect at the same IP, in both message/timer arrival orders.
    sequence++;peerGeneration++;imageChanged();imageTick();imageChanged();
    sequence++;peerGeneration++;imageTick();imageChanged();
    assert(enabled && changed==1);
    sequence++;imageChanged();assert(changed==2);

    choice=2;click(SID_IMAGE_LIMIT);assert(limit==50);
    choice=1;click(SID_IMAGE_LIMIT);assert(limit==30);
    choice=0;click(SID_IMAGE_LIMIT);assert(limit==10);
    choice=-1;click(SID_IMAGE_LIMIT);assert(limit==10);
    pauseImageSync();imageLimitMB=30;*imageBinding=0;loadOptions();imageTick();
    assert(imageLimitMB==10 && enabled);
    limit=100;loadOptions();assert(limit==30);

    strcpy(peerPin,"device2");saveOptions();assert(!enabled && !*stored);
    click(SID_IMAGE_SYNC);assert(enabled);strcpy(pairingCode,"code2");
    loadOptions();assert(!enabled && !*stored);
    click(SID_IMAGE_SYNC);assert(enabled);*peerPin=0;saveOptions();assert(!enabled && !*stored);
    strcpy(peerPin,"device2");imageTick();sequence++;imageChanged();assert(!enabled && changed==2);
    click(SID_IMAGE_SYNC);assert(enabled);online=0;click(SID_IMAGE_SYNC);assert(!enabled && !*stored);
    puts("Windows image settings, consent and reconnect checks passed.");
}
'''

code = (tray[:tray.index("static void dbglog")] + stubs
        + block("static DWORD imageLimitMB", "static const WCHAR *labelOfFor(")
        + "static void click(int id){switch(id){\n"
        + block("    case SID_IMAGE_SYNC:", "    case SID_EDITCFG:") + "}}\n" + tests)
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "image-settings.c"
    path.write_text(code, encoding="utf-8")
    exe = path.with_suffix(".exe")
    subprocess.run([sys.argv[1] if len(sys.argv) > 1 else "gcc", "-I", str(win),
                    str(path), "-o", str(exe), "-luser32"], check=True)
    subprocess.run([str(exe)], check=True)
