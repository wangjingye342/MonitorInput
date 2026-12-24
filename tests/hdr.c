// MinGW: gcc -O2 tests/hdr.c -o hdr-test.exe
// All display, clock and registry access is mocked.
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static ULONGLONG clockMs;
static BOOL modern=TRUE,supported=TRUE,limited,configured,cloned,duplicate,disconnected;
static BOOL wideOnly,fail,ignoreSet,swap,denied,crossClone;
static DWORD target=19;
static int stored=-1,reads,changes,saves;

static LONG query(UINT32 flags,UINT32 *n,DISPLAYCONFIG_PATH_INFO *p,
                  UINT32 *m,DISPLAYCONFIG_MODE_INFO *modes,DISPLAYCONFIG_TOPOLOGY_ID *id) {
    assert(flags==QDC_ONLY_ACTIVE_PATHS && *n>=2 && *m>=2 && modes && !id);
    *n=2; *m=2;
    ZeroMemory(p,2*sizeof *p);
    ZeroMemory(modes,2*sizeof *modes);
    for(UINT32 i=0;i<2;i++) {
        p[i].flags=DISPLAYCONFIG_PATH_ACTIVE;
        p[i].sourceInfo.adapterId.LowPart=p[i].targetInfo.adapterId.LowPart=42;
        p[i].sourceInfo.id=cloned?0:i;
        p[i].sourceInfo.modeInfoIdx=i;
        modes[i].infoType=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        modes[i].sourceMode.position.x=crossClone?0:1920*i;
        p[i].targetInfo.id=((BOOL)i==swap)?target:7;
        p[i].targetInfo.targetAvailable=!disconnected;
    }
    return ERROR_SUCCESS;
}
static LONG getInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *h) {
    assert(h->adapterId.LowPart==42);
    if(h->type==DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME) {
        DISPLAYCONFIG_TARGET_DEVICE_NAME *n=(void*)h;
        swprintf(n->monitorDevicePath,128,L"\\\\?\\DISPLAY#%ls#TEST%u",
                 h->id==target || duplicate ? L"LHC907D" : L"HKM2900",h->id);
        return ERROR_SUCCESS;
    }
    assert(h->id==target);
    if(h->type==DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2) {
        if(!modern)return ERROR_INVALID_PARAMETER;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 *i=(void*)h;
        assert(h->size==sizeof *i);
        i->highDynamicRangeSupported=supported;
        i->advancedColorLimitedByPolicy=limited;
        i->highDynamicRangeUserEnabled=configured;
        i->activeColorMode=DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR;
    } else {
        assert(!modern && h->type==DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO);
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO *i=(void*)h;
        assert(h->size==sizeof *i);
        i->advancedColorSupported=supported;
        i->advancedColorForceDisabled=limited;
        i->wideColorEnforced=wideOnly;
        i->advancedColorEnabled=configured;
    }
    return ERROR_SUCCESS;
}
static LONG setInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *h) {
    assert(!cloned && !duplicate && !disconnected && !limited && !wideOnly && supported);
    assert(h->id==target && h->adapterId.LowPart==42);
    if(modern) {
        DISPLAYCONFIG_SET_HDR_STATE *s=(void*)h;
        assert(h->type==DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE && h->size==sizeof *s);
        assert((int)s->enableHdr==stored);
    } else {
        DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE *s=(void*)h;
        assert(h->type==DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE && h->size==sizeof *s);
        assert((int)s->enableAdvancedColor==stored);
    }
    changes++;
    if(fail)return ERROR_GEN_FAILURE;
    if(!ignoreSet)configured=stored;
    return ERROR_SUCCESS;
}
static LSTATUS readPref(HKEY root,LPCWSTR path,LPCWSTR key,DWORD flags,DWORD *type,void *out,DWORD *size) {
    assert(root==HKEY_CURRENT_USER && !wcscmp(path,L"Software\\MonitorInputSwitcher\\DisplayHDR"));
    assert(!wcscmp(key,L"LHC907D") && flags==RRF_RT_REG_DWORD && !type && *size==4);
    reads++;
    if(denied)return ERROR_ACCESS_DENIED;
    if(stored<0)return ERROR_FILE_NOT_FOUND;
    *(DWORD*)out=(DWORD)stored;
    return ERROR_SUCCESS;
}
static LSTATUS savePref(HKEY root,LPCWSTR path,LPCWSTR key,DWORD type,const void *src,DWORD size) {
    assert(root==HKEY_CURRENT_USER && !wcscmp(path,L"Software\\MonitorInputSwitcher\\DisplayHDR"));
    assert(!wcscmp(key,L"LHC907D") && type==REG_DWORD && size==4);
    assert(!cloned && !denied);
    saves++;
    stored=(int)*(const DWORD*)src;
    return ERROR_SUCCESS;
}

#define QueryDisplayConfig query
#define DisplayConfigGetDeviceInfo getInfo
#define DisplayConfigSetDeviceInfo setInfo
#define RegGetValueW readPref
#define RegSetKeyValueW savePref
#define GetTickCount64() clockMs
#include "../windows/hdr.c"

static void tick(int state) {
    clockMs+=4000;
    Hdr_Tick(L"LHC907D",state);
}
static void local(int n) {
    for(int i=0;i<n;i++)tick(HDR_LOCAL);
}

int main(void) {
    Hdr_Tick(L"",HDR_LOCAL);
    Hdr_Tick(NULL,HDR_LOCAL);
    Hdr_Tick(L"XXX0000",HDR_LOCAL);
    tick(HDR_UNKNOWN);tick(HDR_AWAY);tick(HDR_RETURNING);
    cloned=TRUE;local(3);cloned=FALSE;
    crossClone=TRUE;local(3);crossClone=FALSE;
    duplicate=TRUE;local(3);duplicate=FALSE;
    disconnected=TRUE;local(3);disconnected=FALSE;
    limited=TRUE;local(3);limited=FALSE;
    supported=FALSE;local(3);supported=TRUE;
    assert(!reads && !saves && !changes);

    // The user prefers HDR even when Windows is temporarily composing SDR.
    configured=TRUE; local(1);
    Hdr_Tick(L"LHC907D",HDR_LOCAL);
    assert(!saves);
    local(3);assert(stored==1 && saves==1 && !changes);
    tick(HDR_LEAVING); tick(HDR_AWAY);configured=FALSE;
    cloned=TRUE;local(3);tick(HDR_RETURNING);cloned=FALSE;
    swap=TRUE;local(1);target++;local(1);
    assert(stored==1 && !changes);
    fail=TRUE;local(1);fail=FALSE;
    assert(changes==1 && !configured);
    Hdr_Tick(L"LHC907D",HDR_LOCAL);
    assert(changes==1);
    local(4);assert(stored==1 && configured && changes==2 && saves==1);

    // A rescan must not rearm restoration and undo a manual toggle.
    tick(HDR_UNKNOWN);configured=FALSE;local(1);assert(stored==1);
    local(4);assert(!stored && changes==2 && saves==2);
    configured=TRUE;tick(HDR_LEAVING);assert(stored==1 && saves==3);
    tick(HDR_AWAY);configured=FALSE;tick(HDR_RETURNING);
    modern=FALSE;wideOnly=TRUE;local(4);wideOnly=FALSE;
    denied=TRUE;local(3);denied=FALSE;
    assert(changes==2 && saves==3);
    ignoreSet=TRUE;local(100);tick(HDR_LEAVING);
    assert(changes==5 && stored==1 && saves==3);
    ignoreSet=FALSE;tick(HDR_AWAY);local(4);
    assert(changes==6 && configured && saves==3);
    configured=FALSE;local(2);assert(stored==0 && saves==4);
    tick(HDR_AWAY);configured=TRUE;local(3);
    assert(changes==7 && !configured && saves==4);
    tick(HDR_AWAY);local(1);configured=TRUE;
    fail=TRUE;local(2);fail=FALSE;
    assert(changes==8);
    clockMs+=30000;
    tick(HDR_UNKNOWN);local(5);
    assert(changes==8 && saves==4 && !stored);
    puts("Windows HDR preference, delayed restore, retries and display isolation passed.");
    return 0;
}
