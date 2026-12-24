"""Exercise the Windows input routing and automatic clone worker offline.
Requires Python 3 and MinGW gcc.
No DDC, registry, network, desktop or application file operations are linked.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

win = Path(__file__).resolve().parents[1] / "windows"
source = (win / "tray.c").read_text(encoding="utf-8")


def function(signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2] + "\n"


worker = function("static DWORD WINAPI workerProc")
assert worker.count("for (;;)") == 1
worker = worker.replace("for (;;)", "for (int pass=0; pass<1; ++pass)")
worker = worker.replace("WaitForSingleObject(g_evtWork, 4000);", "")
stubs = r'''
#include <assert.h>
static int accessible, written, cloned, sent, online, restored, wrote;
static int failedReads, reads;
static DWORD localPort, sharedInput, writtenPort;
static BOOL WINAPI fakeSet(HANDLE h,BYTE v,DWORD code) {
    assert(!cloned && !g_mons[g_hMonIdx].isHidden);
    written=g_hMonIdx;
    writtenPort=code;
    if(wrote)accessible=0;
    return wrote;
}
static BOOL WINAPI fakeGet(HANDLE h,BYTE v,DWORD *t,DWORD *c,DWORD *m) {
    reads++;
    if(failedReads>0){failedReads--;return FALSE;}
    *c=sharedInput;
    return accessible;
}
static BOOL openMonitorAt(int i){
    g_hMonIdx=i;
    return accessible && !cloned && !g_mons[i].isHidden;
}
static BOOL readSelected(DWORD *c){
    *c=g_monSel==0 ? sharedInput : 0x11;
    return !cloned && !g_mons[g_monSel].isHidden && (accessible || g_monSel==1);
}
static DWORD selfPortFor(int i){return i==0 ? localPort : 0x11;}
static int itemsFor(int i,INPUT_ITEM **out){*out=g_defItems;return 2;}
static MON_CFG *findCfg(const WCHAR *k){return NULL;}
static BOOL loadSelfPort(const WCHAR *k,DWORD *p){
    *p=!wcscmp(k,sharedKey) ? localPort : 0x11;
    return *p!=0;
}
static void saveSelfPort(const WCHAR *k,DWORD p){if(!wcscmp(k,sharedKey))localPort=p;}
static void checkUpdateQuietly(void){}
static void scanMonitors(void){
    if(cloned || restored)g_mons[0].isHidden=cloned;
}
static void releaseMonitor(void){}
static void dbglog(const char *fmt,...){}
void Hdr_Tick(const WCHAR *model,int state){}
BOOL Disp_Pending(void){return cloned;}
void Disp_Reconcile(void){}
BOOL Disp_IsClone(void){return cloned;}
LONG Disp_LastError(void){return ERROR_SUCCESS;}
BOOL Disp_Clone(const WCHAR *d,const WCHAR *key){
    assert(!cloned && !wcscmp(d,L"A") && !wcscmp(key,L"DEL1234"));
    cloned=1;
    return TRUE;
}
BOOL Disp_Restore(void){assert(cloned);restored++;cloned=0;return TRUE;}
BOOL Disp_RecoverIfNeeded(void){assert(0);return FALSE;}
void Link_SetSelfPort(unsigned int p){}
void Link_SetActive(BOOL active){}
BOOL Link_Online(void){return online;}
void Link_SetPeerIp(const char *s){}
BOOL Link_SendHello(void){return TRUE;}
BOOL Link_SendRestore(const char *k,unsigned int p){assert(!strcmp(k,"DEL1234"));return TRUE;}
BOOL Link_SendSwitch(const char *k,unsigned int p){
    assert(!strcmp(k,"DEL1234") && p==localPort);
    assert(online && peerActive && g_peerSelfPort && g_peerSelfPort!=p);
    sent++;
    return online;
}
#define Sleep(ms) ((void)0)
'''
tests = r'''
static void reset(void){
    written=-1; accessible=cloned=sent=restored=wrote=0;
    writtenPort=reads=failedReads=0;
    localPort=sharedInput=0x10;
    online=g_linkOn=g_autoHide=1; g_monSel=0;g_monTotal=2;g_pending=-1;
    g_defItems[0].code=0x10;g_defItems[1].code=0x0F;
    g_pendingKey[0]=0;g_pendingIsRemote=FALSE;g_rescan=0;
    g_darkTicks=g_idleReports=peerActive=restoreRequest=awaiting=pauseHide=0;
    g_curOk=g_hasPrev=FALSE;
    g_hiddenKey[0]=0; g_hiddenSelfPort=0; g_peerSelfPort=0x0F;
    g_mons[0].isHidden=FALSE;
    wcscpy(sharedKey,L"DEL1234");
    wcscpy(g_mons[0].key,sharedKey);wcscpy(g_mons[0].devName,L"A");
    wcscpy(g_mons[1].key,L"ABC0001");wcscpy(g_mons[1].devName,L"B");
    pSetVCP=fakeSet;pGetVCP=fakeGet;
}
static void expectExtended(void){
    for(int i=0;i<3;i++)workerProc(NULL);
    assert(!cloned && !restored && written==-1 && !sent);
}
static void testAutomaticClone(void){
    reset();peerActive=1;g_autoHide=FALSE;expectExtended();
    reset();peerActive=1;online=FALSE;expectExtended();
    reset();peerActive=1;g_peerSelfPort=0;expectExtended();
    reset();peerActive=1;localPort=0;expectExtended();
    reset();peerActive=1;g_peerSelfPort=localPort;expectExtended();
    reset();peerActive=1;accessible=1;expectExtended();
    reset();online=FALSE;accessible=1;sharedInput=0x0F;expectExtended();
    assert(localPort==0x10);
    reset();accessible=1;sharedInput=0x0F;
    onLinkEvent("HELLO","peer","",0x0F,"0");
    expectExtended();
    assert(localPort==0x10);

    // Some monitors still answer DDC from the inactive port. A matching
    // peer report must not turn that VCP value into the local port.
    reset();accessible=1;sharedInput=0x0F;
    onLinkEvent("HELLO","peer","",0x0F,"1");
    workerProc(NULL);workerProc(NULL);
    assert(cloned && localPort==0x10 && written==-1 && !sent);
    assert(!wcscmp(g_hiddenKey,sharedKey));
    g_autoHide=FALSE;
    workerProc(NULL);workerProc(NULL);
    assert(!cloned && restored==1 && !g_hiddenKey[0]);

    reset();peerActive=1;
    workerProc(NULL);workerProc(NULL);
    assert(cloned);
    g_linkOn=FALSE;
    workerProc(NULL);workerProc(NULL);
    assert(!cloned && restored==1 && !g_hiddenKey[0]);
}
static void startClone(void){
    reset();
    onLinkEvent("HELLO","peer","",0x0F,"1");
    workerProc(NULL);workerProc(NULL);
    assert(cloned && g_mons[0].isHidden && !wcscmp(g_hiddenKey,sharedKey));
}
static void testRecoverClone(void){
    // With the peer still in control, request a return without exposing
    // the hidden desktop or writing to the other physical monitor.
    startClone();
    doSet(0x10);workerProc(NULL);
    assert(cloned && !restored && sent==1 && written==-1);

    // The panel has returned to Windows, but the RESTORE packet was lost.
    // The local DDC device becomes available only after restoring Extend.
    for(int remote=0;remote<2;remote++){
        startClone();
        onLinkEvent("HELLO","peer","",0x0F,"0");
        accessible=wrote=1;
        if(remote)onLinkEvent("SWITCH","peer","DEL1234",0x0F,"");
        else doSet(0x0F);
        workerProc(NULL);
        assert(restored==1 && !cloned && !g_mons[0].isHidden);
        assert(written==0 && writtenPort==0x0F && !sent);
    }
    // Require three consecutive reports, not three worker iterations.
    startClone();
    for(int i=0;i<2;i++){
        onLinkEvent("HELLO","peer","",0x0F,"0");workerProc(NULL);
    }
    workerProc(NULL);
    assert(cloned && !restored);
    onLinkEvent("HELLO","peer","",0x0F,"1");workerProc(NULL);
    for(int i=0;i<3;i++){
        onLinkEvent("HELLO","peer","",0x0F,"0");workerProc(NULL);
        if(i<2)assert(cloned && !restored);
    }
    assert(!cloned && restored==1 && !sent && written==-1);
}
static void testSwitchRouting(void){
    // A transient local VCP failure must not redirect a switch to the peer.
    reset();accessible=wrote=1;failedReads=1;
    doSet(0x0F);workerProc(NULL);
    assert(reads>=2 && written==0 && writtenPort==0x0F && !sent);
    // Fresh local DDC evidence wins even if HELLO still claims peer ownership.
    reset();accessible=wrote=peerActive=1;
    doSet(0x0F);workerProc(NULL);
    assert(written==0 && writtenPort==0x0F && !sent);

    // Online only means reachable. Only the active owner can switch back.
    reset();doSet(0x10);workerProc(NULL);assert(!sent && written==-1);
    reset();peerActive=1;online=0;doSet(0x10);workerProc(NULL);assert(!sent);
    reset();peerActive=1;g_peerSelfPort=0;doSet(0x10);workerProc(NULL);assert(!sent);
    reset();peerActive=1;g_peerSelfPort=0x10;doSet(0x10);workerProc(NULL);assert(!sent);
    reset();peerActive=1;doSet(0x0F);workerProc(NULL);assert(!sent);
    reset();peerActive=1;accessible=1;
    doSet(0x10);workerProc(NULL);assert(!sent && written==-1);
    for(int readable=0;readable<2;readable++){
        reset();peerActive=1;accessible=readable;sharedInput=0x0F;
        doSet(0x10);workerProc(NULL);
        assert(sent==1 && written==-1 && localPort==0x10);
    }
    reset();accessible=1;failedReads=100;
    doSet(0x0F);workerProc(NULL);
    assert(reads>=2 && !sent && written==-1);
}
int main(void){
    InitializeCriticalSection(&g_cs);
    g_evtWork=CreateEventW(NULL,FALSE,FALSE,NULL);
    testAutomaticClone();
    testRecoverClone();
    testSwitchRouting();
    reset(); accessible=1; doSet(0x0F); workerProc(NULL);
    assert(written==0 && !cloned && !sent);
    reset(); online=0; g_mons[0].isHidden=TRUE; doSet(0x10); workerProc(NULL);
    assert(!sent && !restored);
    reset(); g_monSel=1; accessible=1;
    onLinkEvent("SWITCH","peer","",0x0F,"");
    onLinkEvent("SWITCH","peer","ABC0001",0x0F,"");
    onLinkEvent("SWITCH","peer","DEL1234",0x77,"");
    workerProc(NULL);assert(written==-1 && !cloned);
    onLinkEvent("SWITCH","peer","DEL1234",0x0F,"");workerProc(NULL);
    assert(written==0 && !cloned);
    reset(); accessible=1;doSet(0x0F);g_monSel=1;workerProc(NULL);
    assert(written==0);
    reset();g_monSel=1;workerProc(NULL);workerProc(NULL);
    assert(!cloned);peerActive=1;workerProc(NULL);workerProc(NULL);
    assert(cloned==1 && !wcscmp(g_hiddenKey,sharedKey));
    onLinkEvent("RESTORE","peer","ABC0001",0x10,"");
    onLinkEvent("RESTORE","peer","DEL1234",0x0F,"");
    assert(!restoreRequest);
    onLinkEvent("RESTORE","peer","DEL1234",0x10,"");workerProc(NULL);assert(restored==1);
    reset();g_mons[0].isHidden=TRUE;peerActive=1;
    onLinkEvent("SWITCH","peer","OTHER",0x0F,"");doSet(0x10);workerProc(NULL);
    assert(sent==1 && !restored);
    reset();accessible=1;wcscpy(g_mons[1].key,sharedKey);
    onLinkEvent("SWITCH","peer","DEL1234",0x0F,"");workerProc(NULL);assert(written==-1);
    reset();accessible=wrote=1;doSet(0x0F);workerProc(NULL);assert(!cloned && written==0);
    CloseHandle(g_evtWork);DeleteCriticalSection(&g_cs);
    puts("Windows routing, automatic clone and display isolation tests passed.");
}
'''
code = (source[:source.index("static void dbglog")] + stubs
        + function("static int findMonitorByKey(const WCHAR *key) {")
        + function("static int uniqueMonitor(") + function("static BOOL sharedAt(")
        + function("static BOOL knownInput(") + function("static BOOL peerPortValue(")
        + function("static BOOL peerInput(")
        + function("static void doRestore(")
        + function("static BOOL readForSwitch(") + function("static BOOL restoreDesktop(")
        + function("static void requestInput(")
        + worker + function("static void doSet(") + function("static void onLinkEvent(")
        + tests)
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "replay.c"
    path.write_text(code, encoding="utf-8")
    exe = path.with_suffix(".exe")
    subprocess.run([sys.argv[1] if len(sys.argv)>1 else "gcc", "-I", str(win), str(path), "-o", str(exe), "-luser32"], check=True)
    subprocess.run([str(exe)], check=True)
