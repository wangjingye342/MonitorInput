// MinGW: gcc tests/display.c -o display-test.exe
// Exercise the real snapshot code with a simulated display driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static WCHAR folder[MAX_PATH], snapshot[MAX_PATH];
static const WCHAR *gdi[] = {L"\\\\.\\DISPLAY1", L"\\\\.\\DISPLAY2"};
static DISPLAYCONFIG_PATH_INFO active[2];
static DISPLAYCONFIG_MODE_INFO modes[4];
static BOOL duplicate, reject, skipApply;
static int validations, applications;

static DWORD moduleName(HMODULE module, WCHAR *out, DWORD capacity) {
    (void)module;
    assert(folder[0] && capacity > wcslen(folder)+10);
    return swprintf(out,capacity,L"%ls\\test.exe",folder);
}
static LONG sizes(UINT32 flags, UINT32 *np, UINT32 *nm) {
    (void)flags;
    *np=4; *nm=8; // The API returns upper bounds, not exact counts.
    return ERROR_SUCCESS;
}
static LONG query(UINT32 flags, UINT32 *np, DISPLAYCONFIG_PATH_INFO *p,
                  UINT32 *nm, DISPLAYCONFIG_MODE_INFO *m, DISPLAYCONFIG_TOPOLOGY_ID *id) {
    (void)flags; (void)id;
    assert(*np>=2 && *nm>=4);
    *np=2; *nm=4;
    memcpy(p,active,sizeof active);
    memcpy(m,modes,sizeof modes);
    return ERROR_SUCCESS;
}
static LONG fakeDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
    UINT32 id=header->id;
    if(id==0x0100000b) id=11; // same display path after cloning
    if(header->type==DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME && id<2) {
        wcscpy(((DISPLAYCONFIG_SOURCE_DEVICE_NAME *)header)->viewGdiDeviceName,gdi[id]);
    } else if(header->type==DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME && id>=10 && id<=11) {
        DISPLAYCONFIG_TARGET_DEVICE_NAME *target=(void *)header;
        swprintf(target->monitorDevicePath,128,L"\\\\?\\DISPLAY#%ls#TEST%u",
                 id==11 || duplicate ? L"LHC907D" : L"HKM2900",id);
    } else return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}
static LONG submit(UINT32 np, const DISPLAYCONFIG_PATH_INFO *p, UINT32 nm,
                   const DISPLAYCONFIG_MODE_INFO *m, UINT32 flags) {
    assert((flags & SDC_USE_SUPPLIED_DISPLAY_CONFIG) && !(flags & SDC_SAVE_TO_DATABASE));
    assert(np==2 && p && p[0].targetInfo.id!=p[1].targetInfo.id);
    assert((p[0].flags & p[1].flags & DISPLAYCONFIG_PATH_ACTIVE)!=0);
    if(flags & SDC_VALIDATE) {
        assert(!(flags & SDC_APPLY));
        if(p[0].sourceInfo.id==p[1].sourceInfo.id) {
            validations++;
            if(reject)return ERROR_BAD_CONFIGURATION;
        }
        return ERROR_SUCCESS;
    }
    assert((flags & SDC_APPLY) && !reject && validations);
    assert(GetFileAttributesW(snapshot)!=INVALID_FILE_ATTRIBUTES);
    assert(m && nm<=4);
    applications++;
    if(skipApply)return ERROR_SUCCESS;
    memcpy(active,p,sizeof active);
    memcpy(modes,m,nm*sizeof *m);
    return ERROR_SUCCESS;
}

#define GetModuleFileNameW moduleName
#define GetDisplayConfigBufferSizes sizes
#define QueryDisplayConfig query
#define DisplayConfigGetDeviceInfo fakeDeviceInfo
#define SetDisplayConfig submit
#include "../windows/display.c"

static void extend(BOOL sharedPrimary) {
    memset(active,0,sizeof active);
    memset(modes,0,sizeof modes);
    for(UINT32 i=0;i<2;i++) {
        DISPLAYCONFIG_PATH_INFO *p=&active[i];
        p->flags=DISPLAYCONFIG_PATH_ACTIVE;
        p->sourceInfo.adapterId.LowPart=p->targetInfo.adapterId.LowPart=42;
        p->sourceInfo.id=i;
        p->targetInfo.id=10+i;
        p->sourceInfo.modeInfoIdx=i;
        p->targetInfo.modeInfoIdx=2+i;
        p->targetInfo.targetAvailable=TRUE;
        p->targetInfo.rotation=DISPLAYCONFIG_ROTATION_IDENTITY;
        p->targetInfo.scaling=DISPLAYCONFIG_SCALING_IDENTITY;
        modes[i].infoType=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        modes[i].id=i;
        modes[i].adapterId=modes[2+i].adapterId=p->sourceInfo.adapterId;
        modes[i].sourceMode.width=i ? 2560 : 3840;
        modes[i].sourceMode.height=i ? 1440 : 1620;
        modes[i].sourceMode.position.x=(i ? 3840 : 0)-(sharedPrimary ? 3840 : 0);
        modes[2+i].infoType=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
        modes[2+i].id=p->targetInfo.id;
        DISPLAYCONFIG_VIDEO_SIGNAL_INFO *signal=&modes[2+i].targetMode.targetVideoSignalInfo;
        signal->activeSize.cx=modes[i].sourceMode.width;
        signal->activeSize.cy=modes[i].sourceMode.height;
        signal->vSyncFreq=p->targetInfo.refreshRate=(DISPLAYCONFIG_RATIONAL){i ? 144 : 60,1};
    }
    if(sharedPrimary) {
        DISPLAYCONFIG_PATH_INFO tmp=active[0];
        active[0]=active[1];active[1]=tmp;
    }
    applications=validations=0;
}

static void roundTrip(BOOL sharedPrimary) {
    extend(sharedPrimary);
    DISPLAYCONFIG_PATH_INFO original[2];
    DISPLAYCONFIG_MODE_INFO originalModes[4];
    memcpy(original,active,sizeof original);
    memcpy(originalModes,modes,sizeof originalModes);
    assert(Disp_Clone(gdi[1],L"LHC907D"));
    assert(applications==1 && Disp_IsClone() && Disp_Pending());
    assert(active[0].targetInfo.id==10 && active[1].targetInfo.id==11);
    assert(active[0].sourceInfo.id==active[1].sourceInfo.id);
    UINT32 index=active[0].sourceInfo.modeInfoIdx;
    assert(index<4 && index==active[1].sourceInfo.modeInfoIdx);
    DISPLAYCONFIG_SOURCE_MODE source=modes[index].sourceMode;
    assert(!source.position.x && !source.position.y);
    assert(source.width==3840 && source.height==1620);
    if(sharedPrimary) {
        // Lose all in-memory state but keep the snapshot, as on process restart.
        WCHAR saved[MAX_PATH];
        swprintf(saved,MAX_PATH,L"%ls\\saved.dat",folder);
        assert(MoveFileW(snapshot,saved));
        Disp_Forget();
        assert(MoveFileW(saved,snapshot));
        // Replay the observed driver behavior: target ID changes in clone
        // mode while the full device path remains identical.
        active[1].targetInfo.id=modes[3].id=0x0100000b;
        original[0].targetInfo.id=originalModes[3].id=0x0100000b;
        // Physical connectors persist even when the adapter LUID changes.
        for(int i=0;i<2;i++) {
            active[i].sourceInfo.adapterId.LowPart=active[i].targetInfo.adapterId.LowPart=43;
            original[i].sourceInfo.adapterId.LowPart=original[i].targetInfo.adapterId.LowPart=43;
        }
        for(int i=0;i<4;i++)modes[i].adapterId.LowPart=originalModes[i].adapterId.LowPart=43;
    }
    Disp_Reconcile();
    assert(Disp_IsClone() && Disp_Pending() && applications==1);
    WCHAR key[32]={0};
    assert(Disp_CloneLocal(gdi[0],key) && !wcscmp(key,L"HKM2900"));
    Disp_ReadHiddenKey(key);
    assert(!wcscmp(key,L"LHC907D"));
    duplicate=TRUE; // The local output was replaced. Don't replay an old layout.
    assert(!Disp_Restore() && applications==1 && Disp_Pending());
    duplicate=FALSE;
    assert(Disp_Restore());
    assert(applications==2 && !Disp_Pending() && !Disp_IsClone());
    assert(!memcmp(original,active,sizeof original));
    assert(!memcmp(originalModes,modes,sizeof originalModes));
}

int main(void) {
    WCHAR temp[MAX_PATH];
    DWORD n=GetTempPathW(MAX_PATH,temp);
    assert(n && n<MAX_PATH-64);
    swprintf(folder,MAX_PATH,L"%lsMonitorInput-test-%lu-%lu",temp,GetCurrentProcessId(),GetTickCount());
    assert(CreateDirectoryW(folder,NULL));
    swprintf(snapshot,MAX_PATH,L"%ls\\hidden.dat",folder);

    roundTrip(FALSE);
    roundTrip(TRUE);
    extend(FALSE);
    duplicate=TRUE;
    assert(!Disp_Clone(gdi[1],L"LHC907D") && !Disp_Pending() && !applications);
    duplicate=FALSE;
    reject=TRUE;
    assert(!Disp_Clone(gdi[1],L"LHC907D") && validations && !applications && !Disp_Pending());
    reject=FALSE;
    skipApply=TRUE;
    assert(!Disp_Clone(gdi[1],L"LHC907D") && !Disp_Pending() && applications==1);
    skipApply=FALSE;

    // Windows itself restored Extend on boot. Retire the old clone snapshot.
    assert(Disp_Clone(gdi[1],L"LHC907D"));
    extend(TRUE);
    Disp_Reconcile();
    assert(!Disp_Pending() && !Disp_IsClone() && !applications);

    // A v1.6 snapshot without a trailing model name, already extended on boot.
    struct { char magic[8]; UINT32 paths, modes; WCHAR name[64]; } legacy={"MIHIDE1",2,4,L""};
    wcscpy(legacy.name,gdi[1]);
    FILE *fp=_wfopen(snapshot,L"wb");
    assert(fp && fwrite(&legacy,sizeof legacy,1,fp)==1);
    assert(fwrite(active,sizeof active,1,fp)==1 && fwrite(modes,sizeof modes,1,fp)==1);
    assert(!fclose(fp));
    Disp_Reconcile();
    assert(!Disp_Pending() && !applications);
    assert(RemoveDirectoryW(folder));
    puts("Display cloning, recovery, isolation and stale snapshots passed.");
    return 0;
}
