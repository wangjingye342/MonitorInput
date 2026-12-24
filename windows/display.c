// Automatic folding duplicates the local desktop onto the shared output.
// The explicit --hide command still removes a path. Never persist a temporary
// display configuration in the Windows topology database.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include <limits.h>
#include "display.h"

static DISPLAYCONFIG_PATH_INFO g_origActive[16];
static UINT32 g_nOrigActive = 0;

static DISPLAYCONFIG_MODE_INFO *g_origModes = NULL;
static UINT32 g_nOrigModes = 0;

static BOOL   g_hidden = FALSE;
static BOOL   g_clone = FALSE;
static WCHAR  g_cloneSource[64],g_cloneLocal[32];
typedef struct { WCHAR path[128]; } TargetName;
static TargetName g_targets[16];
static WCHAR  g_hiddenName[64] = L"";
static LONG   g_lastErr = 0;      // 最近一次 SetDisplayConfig 的返回码，便于排查

// ---------------- 快照落盘 ----------------
//
// 应用前先原子保存扩展布局。重启后按实际桌面判断是否仍需恢复。

typedef struct {
    char   magic[8];      // MIHIDE1 or MICLONE1
    UINT32 nActive;
    UINT32 nMode;
    WCHAR  hiddenName[64];
} SNAP_HDR;

static void snapPath(WCHAR *out, int cap) {
    WCHAR exe[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    WCHAR *slash = wcsrchr(exe, L'\\');
    if (slash) slash[1] = 0; else exe[0] = 0;
    swprintf(out, (size_t)cap, L"%lshidden.dat", exe);
    out[cap - 1] = 0;
}

static BOOL saveSnapshotFile(const WCHAR *key,BOOL clone) {
    if (g_nOrigActive == 0 || !g_origModes) return FALSE;
    WCHAR path[MAX_PATH];
    snapPath(path, MAX_PATH);

    WCHAR temp[MAX_PATH+8];
    swprintf(temp,MAX_PATH+8,L"%ls.tmp",path);
    HANDLE h = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    SNAP_HDR hdr;
    ZeroMemory(&hdr, sizeof(hdr));
    memcpy(hdr.magic, clone ? "MICLONE1" : "MIHIDE1", 8);
    hdr.nActive = g_nOrigActive;
    hdr.nMode = g_nOrigModes;
    wcsncpy(hdr.hiddenName, g_hiddenName, 63);

    DWORD wr=0,np=g_nOrigActive*sizeof(*g_origActive),nm=g_nOrigModes*sizeof(*g_origModes);
    WCHAR saved[32]={0};
    wcsncpy(saved,key,31);
    DWORD nt=g_nOrigActive*sizeof(TargetName);
    BOOL ok=WriteFile(h,&hdr,sizeof hdr,&wr,NULL)&&wr==sizeof hdr &&
        WriteFile(h,g_origActive,np,&wr,NULL)&&wr==np &&
        WriteFile(h,g_origModes,nm,&wr,NULL)&&wr==nm &&
        WriteFile(h,saved,sizeof saved,&wr,NULL)&&wr==sizeof saved &&
        (!clone || (WriteFile(h,g_targets,nt,&wr,NULL) && wr==nt)) && FlushFileBuffers(h);
    CloseHandle(h);
    if(ok && MoveFileExW(temp,path,MOVEFILE_WRITE_THROUGH))return TRUE;
    DeleteFileW(temp);return FALSE;
}

void Disp_ReadHiddenKey(WCHAR key[32]) {
    WCHAR path[MAX_PATH];snapPath(path,MAX_PATH);
    FILE *fp=_wfopen(path,L"rb");
    if(!fp)return;
    SNAP_HDR hdr;
    if(fread(&hdr,sizeof hdr,1,fp)==1 && (!memcmp(hdr.magic,"MIHIDE1",7) || !memcmp(hdr.magic,"MICLONE1",8)) &&
       hdr.nActive<=16 && hdr.nMode<=512 &&
       !fseek(fp,hdr.nActive*sizeof(DISPLAYCONFIG_PATH_INFO)+hdr.nMode*sizeof(DISPLAYCONFIG_MODE_INFO),SEEK_CUR)) {
        WCHAR saved[32]={0};
        if(fread(saved,sizeof saved,1,fp)==1 && saved[7]==0 && wcslen(saved)==7)wcscpy(key,saved);
    }
    fclose(fp);
}

static void deleteSnapshotFile(void) {
    WCHAR path[MAX_PATH];
    snapPath(path, MAX_PATH);
    DeleteFileW(path);
}

// 启动时调用：上次没恢复成功就补上
BOOL Disp_RecoverIfNeeded(void) {
    Disp_Reconcile();
    if(Disp_IsClone()) return Disp_Restore();
    WCHAR path[MAX_PATH];
    snapPath(path, MAX_PATH);

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    SNAP_HDR hdr;
    DWORD rd = 0;
    if (!ReadFile(h, &hdr, sizeof(hdr), &rd, NULL) || rd != sizeof(hdr) ||
        memcmp(hdr.magic, "MIHIDE1", 7) != 0 ||
        hdr.nActive == 0 || hdr.nActive > 16 || hdr.nMode == 0 || hdr.nMode > 512) {
        CloseHandle(h);
        return FALSE;
    }

    UINT32 szPath = hdr.nActive * (UINT32)sizeof(DISPLAYCONFIG_PATH_INFO);
    UINT32 szMode = hdr.nMode * (UINT32)sizeof(DISPLAYCONFIG_MODE_INFO);
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)malloc(szPath);
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)malloc(szMode);
    BOOL ok = paths && modes &&
              ReadFile(h, paths, szPath, &rd, NULL) && rd == szPath &&
              ReadFile(h, modes, szMode, &rd, NULL) && rd == szMode;
    CloseHandle(h);

    // Disp_Reconcile has already retired snapshots of an extended desktop.
    // Never apply a legacy layout unless exactly one output is absent.
    DISPLAYCONFIG_PATH_INFO active[16];
    DISPLAYCONFIG_MODE_INFO current[64];
    UINT32 np=16,nm=64;
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,active,&nm,current,NULL)!=ERROR_SUCCESS ||
       np+1!=hdr.nActive) ok=FALSE;
    BOOL done = FALSE;
    if (ok) {
        LONG r = SetDisplayConfig(hdr.nActive, paths, hdr.nMode, modes,
                                  SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);

        done = (r == ERROR_SUCCESS);
    }
    free(paths);
    free(modes);

    if (done) deleteSnapshotFile();
    return done;
}

static void freeSnapshot(void) {
    free(g_origModes);
    g_origModes = NULL;
    g_nOrigModes = 0;
    g_nOrigActive = 0;
    g_clone=FALSE;
    g_cloneLocal[0]=g_cloneSource[0]=0;
}

static BOOL queryAll(DISPLAYCONFIG_PATH_INFO **outPaths, UINT32 *outNPath,
                     DISPLAYCONFIG_MODE_INFO **outModes, UINT32 *outNMode) {
    UINT32 nPath = 0, nMode = 0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &nPath, &nMode) != ERROR_SUCCESS) return FALSE;

    DISPLAYCONFIG_PATH_INFO *paths =
        (DISPLAYCONFIG_PATH_INFO *)calloc(nPath, sizeof(DISPLAYCONFIG_PATH_INFO));
    DISPLAYCONFIG_MODE_INFO *modes =
        (DISPLAYCONFIG_MODE_INFO *)calloc(nMode, sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!paths || !modes) { free(paths); free(modes); return FALSE; }

    LONG r = QueryDisplayConfig(QDC_ALL_PATHS, &nPath, paths, &nMode, modes, NULL);
    if (r != ERROR_SUCCESS) { free(paths); free(modes); return FALSE; }

    *outPaths = paths;
    *outNPath = nPath;
    *outModes = modes;
    *outNMode = nMode;
    return TRUE;
}

static void gdiNameOf(const DISPLAYCONFIG_PATH_INFO *p, WCHAR *out, int cap) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME s;
    ZeroMemory(&s, sizeof(s));
    s.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    s.header.size = sizeof(s);
    s.header.adapterId = p->sourceInfo.adapterId;
    s.header.id = p->sourceInfo.id;
    out[0] = 0;
    if (DisplayConfigGetDeviceInfo(&s.header) == ERROR_SUCCESS) {
        wcsncpy(out, s.viewGdiDeviceName, (size_t)cap - 1);
        out[cap - 1] = 0;
    }
}

static void keyFromTargetPath(const WCHAR *path, WCHAR *out, int cap);

// Use actual path counts, not the buffer size estimate. A clone has two
// physical targets and one source, so counting active targets isn't enough.
typedef struct {
    DISPLAYCONFIG_PATH_INFO paths[16];
    DISPLAYCONFIG_MODE_INFO modes[64];
    UINT32 np,nm;
} Layout;

static BOOL queryActive(Layout *l) {
    l->np=16;l->nm=64;
    g_lastErr=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&l->np,l->paths,&l->nm,l->modes,NULL);
    return g_lastErr==ERROR_SUCCESS && l->np && l->nm;
}

static BOOL sameAdapter(LUID a,LUID b) {
    return a.LowPart==b.LowPart && a.HighPart==b.HighPart;
}

static BOOL sameSource(const DISPLAYCONFIG_PATH_INFO *a,const DISPLAYCONFIG_PATH_INFO *b) {
    return a->sourceInfo.id==b->sourceInfo.id &&
           sameAdapter(a->sourceInfo.adapterId,b->sourceInfo.adapterId);
}

static UINT32 desktops(const Layout *l) {
    UINT32 n=0;
    for(UINT32 i=0;i<l->np;i++) {
        UINT32 j=0;
        while(j<i && !sameSource(&l->paths[i],&l->paths[j])) j++;
        if(j==i)n++;
    }
    return n;
}

static BOOL targetName(const DISPLAYCONFIG_PATH_INFO *p,TargetName *t) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME info={0};
    info.header.type=DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    info.header.size=sizeof info;
    info.header.adapterId=p->targetInfo.adapterId;
    info.header.id=p->targetInfo.id;
    if(DisplayConfigGetDeviceInfo(&info.header)!=ERROR_SUCCESS || !info.monitorDevicePath[0])return FALSE;
    memcpy(t->path,info.monitorDevicePath,sizeof t->path);
    t->path[127]=0;
    return TRUE;
}

static DISPLAYCONFIG_SOURCE_MODE *sourceMode(Layout *l,UINT32 i) {
    UINT32 idx=l->paths[i].sourceInfo.modeInfoIdx;
    if(idx>=l->nm || l->modes[idx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)return NULL;
    return &l->modes[idx].sourceMode;
}

BOOL Disp_IsClone(void) {return g_clone;}

BOOL Disp_CloneLocal(const WCHAR *gdiName,WCHAR key[32]) {
    if(!g_clone || !*g_cloneSource || !*g_cloneLocal || _wcsicmp(gdiName,g_cloneSource))return FALSE;
    wcscpy(key,g_cloneLocal);
    return TRUE;
}

// Match actual physical connectors before using a saved layout. The OS can
// reassign GDI names and adapter LUIDs during a reboot.
static int matchTargets(const Layout *l,const TargetName *targets,UINT32 count,int *map) {
    if(l->np!=count)return FALSE;
    for(UINT32 i=0;i<count;i++)map[i]=-1;
    for(UINT32 j=0;j<count;j++) {
        TargetName t;
        if(!targetName(&l->paths[j],&t))return FALSE;
        UINT32 i=0;
        while(i<count && _wcsicmp(t.path,targets[i].path))i++;
        if(i==count || map[i]!=-1)return FALSE;
        map[i]=(int)j;
    }
    return TRUE;
}

void Disp_Reconcile(void) {
    WCHAR path[MAX_PATH];snapPath(path,MAX_PATH);
    FILE *file=_wfopen(path,L"rb");
    if(!file)return;
    SNAP_HDR hdr;
    if(fread(&hdr,sizeof hdr,1,file)!=1 || hdr.nActive<2 || hdr.nActive>16 ||
       !hdr.nMode || hdr.nMode>512) {fclose(file);return;}
    Layout current;
    if(!queryActive(&current)) {fclose(file);return;}
    if(!memcmp(hdr.magic,"MIHIDE1",7)) {
        fclose(file);
        // v1.6 did not append a model key. Windows has already restored all
        // independent desktops, so the old DISPLAY number must not be reused.
        if(desktops(&current)>=hdr.nActive)Disp_Forget();
        return;
    }
    if(memcmp(hdr.magic,"MICLONE1",8) || hdr.nMode>64) {fclose(file);return;}
    Layout orig={.np=hdr.nActive,.nm=hdr.nMode};
    TargetName names[16];
    WCHAR shared[32];
    BOOL ok=fread(orig.paths,sizeof *orig.paths,orig.np,file)==orig.np &&
        fread(orig.modes,sizeof *orig.modes,orig.nm,file)==orig.nm &&
        fread(shared,sizeof shared,1,file)==1 && shared[7]==0 && wcslen(shared)==7 &&
        fread(names,sizeof *names,orig.np,file)==orig.np;
    fclose(file);
    if(!ok || desktops(&orig)!=orig.np)return;
    int map[16];
    for(UINT32 i=0;i<orig.np;i++)names[i].path[127]=0;
    if(!matchTargets(&current,names,orig.np,map))return;
    if(desktops(&current)==orig.np) {
        // Cold boot or an explicit change to Extend. Respect current modes.
        Disp_Forget();return;
    }
    if(desktops(&current)+1!=orig.np)return;
    int sharedIdx=-1,donor=-1;
    for(UINT32 i=0;i<orig.np;i++) {
        WCHAR key[32];keyFromTargetPath(names[i].path,key,32);
        if(!_wcsicmp(shared,key)) {
            if(sharedIdx>=0)return;
            sharedIdx=i;
        }
    }
    if(sharedIdx<0)return;
    for(UINT32 i=0;i<orig.np;i++) {
        if((int)i!=sharedIdx && sameSource(&current.paths[map[i]],&current.paths[map[sharedIdx]]))
            donor=i;
    }
    if(donor<0)return;
    // Cloning can change the driver's numeric target ID without changing
    // the device path. matchTargets verified every exact connector first.
    // Update both references to a target, including its mode descriptor.
    for(UINT32 i=0;i<orig.np;i++) {
        DISPLAYCONFIG_PATH_INFO *p=&orig.paths[i],*now=&current.paths[map[i]];
        UINT32 src=p->sourceInfo.modeInfoIdx,dst=p->targetInfo.modeInfoIdx;
        if(!sourceMode(&orig,i) || dst>=orig.nm || p->targetInfo.id!=orig.modes[dst].id ||
           orig.modes[dst].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)return;
        p->sourceInfo.adapterId=orig.modes[src].adapterId=now->sourceInfo.adapterId;
        p->targetInfo.adapterId=orig.modes[dst].adapterId=now->targetInfo.adapterId;
        p->targetInfo.id=orig.modes[dst].id=now->targetInfo.id;
    }
    DISPLAYCONFIG_MODE_INFO *m=malloc(orig.nm*sizeof(*m));
    if(!m)return;
    memcpy(m,orig.modes,orig.nm*sizeof(*m));
    freeSnapshot();
    g_origModes=m;g_nOrigModes=orig.nm;g_nOrigActive=orig.np;
    memcpy(g_origActive,orig.paths,orig.np*sizeof(*orig.paths));
    memcpy(g_targets,names,orig.np*sizeof(*names));
    gdiNameOf(&current.paths[map[donor]],g_cloneSource,64);
    keyFromTargetPath(names[donor].path,g_cloneLocal,32);
    g_hidden=g_clone=TRUE;
}

static BOOL restoreClone(void) {
    // Recheck the live layout, including the connected targets, immediately
    // before changing it. Do not blindly replay a snapshot after hotplug.
    Layout current;
    int map[16];
    if(!queryActive(&current) || !matchTargets(&current,g_targets,g_nOrigActive,map))return FALSE;
    if(desktops(&current)==g_nOrigActive) {Disp_Forget();return TRUE;}
    if(desktops(&current)+1!=g_nOrigActive)return FALSE;
    // The driver can also renumber a target between the last scan and
    // the restore request, e.g. when the monitor wakes up.
    for(UINT32 i=0;i<g_nOrigActive;i++) {
        DISPLAYCONFIG_PATH_INFO *p=&g_origActive[i],*now=&current.paths[map[i]];
        UINT32 dst=p->targetInfo.modeInfoIdx,src=p->sourceInfo.modeInfoIdx;
        if(dst>=g_nOrigModes || src>=g_nOrigModes)return FALSE;
        p->sourceInfo.adapterId=g_origModes[src].adapterId=now->sourceInfo.adapterId;
        p->targetInfo.adapterId=g_origModes[dst].adapterId=now->targetInfo.adapterId;
        p->targetInfo.id=g_origModes[dst].id=now->targetInfo.id;
    }
    WCHAR key[32]=L"";
    Disp_ReadHiddenKey(key);
    int shared=-1,local=-1;
    for(UINT32 i=0;i<g_nOrigActive;i++) {
        WCHAR k[32];keyFromTargetPath(g_targets[i].path,k,32);
        if(!_wcsicmp(key,k))shared=map[i];
        if(!_wcsicmp(g_cloneLocal,k))local=map[i];
    }
    if(shared<0 || local<0 || !sameSource(&current.paths[shared],&current.paths[local]))return FALSE;
    const DWORD use=SDC_USE_SUPPLIED_DISPLAY_CONFIG;
    g_lastErr=SetDisplayConfig(g_nOrigActive,g_origActive,g_nOrigModes,g_origModes,use|SDC_VALIDATE);
    if(!g_lastErr)g_lastErr=SetDisplayConfig(g_nOrigActive,g_origActive,g_nOrigModes,g_origModes,use|SDC_APPLY);
    if(g_lastErr)return FALSE;
    if(!queryActive(&current) || !matchTargets(&current,g_targets,g_nOrigActive,map) ||
       desktops(&current)!=g_nOrigActive)return FALSE;
    Disp_Forget();
    return TRUE;
}

BOOL Disp_Clone(const WCHAR *gdiName,const WCHAR *key) {
    Layout l;
    if(Disp_Pending() || !gdiName || !*gdiName || !key || wcslen(key)!=7 || !queryActive(&l))return FALSE;
    g_lastErr=ERROR_NOT_SUPPORTED;
    if(l.np<2 || desktops(&l)!=l.np)return FALSE;
    int shared=-1,local=-1;
    for(UINT32 i=0;i<l.np;i++) {
        DISPLAYCONFIG_SOURCE_MODE *mode=sourceMode(&l,i);
        WCHAR actual[32],name[64];
        if(!mode || !targetName(&l.paths[i],&g_targets[i]) ||
           l.paths[i].targetInfo.modeInfoIdx>=l.nm ||
           l.modes[l.paths[i].targetInfo.modeInfoIdx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)
            return FALSE;
        keyFromTargetPath(g_targets[i].path,actual,32);
        if(!_wcsicmp(actual,key)) {
            gdiNameOf(&l.paths[i],name,64);
            if(shared!=-1 || _wcsicmp(name,gdiName))return FALSE;
            shared=(int)i;
        } else if(!mode->position.x && !mode->position.y)local=(int)i;
    }
    if(shared<0)return FALSE;
    if(local<0 && l.np==2)local=1-shared;
    if(local<0 || !sameAdapter(l.paths[local].sourceInfo.adapterId,l.paths[shared].sourceInfo.adapterId))return FALSE;
    const DWORD use=SDC_USE_SUPPLIED_DISPLAY_CONFIG;
    g_lastErr=SetDisplayConfig(l.np,l.paths,l.nm,l.modes,use|SDC_VALIDATE);
    if(g_lastErr)return FALSE;
    Layout proposal=l;
    sourceMode(&proposal,local)->position=(POINTL){0,0};
    proposal.paths[shared].sourceInfo=proposal.paths[local].sourceInfo;
    // Give the independent screen priority. Keep every existing source mode.
    if(local>shared) {
        DISPLAYCONFIG_PATH_INFO temp=proposal.paths[shared];
        proposal.paths[shared]=proposal.paths[local];proposal.paths[local]=temp;
    }
    DISPLAYCONFIG_PATH_TARGET_INFO *to=&proposal.paths[local>shared?local:shared].targetInfo;
    to->scaling=DISPLAYCONFIG_SCALING_PREFERRED;
    g_lastErr=SetDisplayConfig(l.np,proposal.paths,l.nm,proposal.modes,use|SDC_VALIDATE);
    if(g_lastErr) {
        // Allow selection of a timing for the shared sink only.
        to->modeInfoIdx=DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        g_lastErr=SetDisplayConfig(l.np,proposal.paths,l.nm,proposal.modes,use|SDC_VALIDATE);
    }
    if(g_lastErr)return FALSE;
    freeSnapshot();
    g_origModes=malloc(l.nm*sizeof *g_origModes);
    if(!g_origModes){g_lastErr=ERROR_OUTOFMEMORY;return FALSE;}
    memcpy(g_origModes,l.modes,l.nm*sizeof *g_origModes);
    memcpy(g_origActive,l.paths,l.np*sizeof *g_origActive);
    g_nOrigActive=l.np;g_nOrigModes=l.nm;
    wcsncpy(g_hiddenName,gdiName,63);
    if(!saveSnapshotFile(key,TRUE)) {
        g_lastErr=GetLastError();freeSnapshot();return FALSE;
    }
    g_lastErr=SetDisplayConfig(l.np,proposal.paths,l.nm,proposal.modes,use|SDC_APPLY);
    if(g_lastErr) {Disp_Forget();return FALSE;}
    Layout actual;
    int map[16];
    if(queryActive(&actual) && matchTargets(&actual,g_targets,l.np,map)) {
        if(!sameSource(&actual.paths[map[shared]],&actual.paths[map[local]])) {
            if(desktops(&actual)==l.np)Disp_Forget();
            g_lastErr=ERROR_BAD_CONFIGURATION;
            return FALSE;
        }
        gdiNameOf(&actual.paths[map[local]],g_cloneSource,64);
    } else {
        // Keep recovery data if a hotplug interrupts verification.
        g_lastErr=ERROR_RETRY;
        return FALSE;
    }
    keyFromTargetPath(g_targets[local].path,g_cloneLocal,32);
    g_hidden=g_clone=TRUE;
    return TRUE;
}

BOOL Disp_Hide(const WCHAR *gdiName,const WCHAR *key) {
    if(Disp_Pending())return FALSE;
    if (!gdiName || !gdiName[0]) return FALSE;

    DISPLAYCONFIG_PATH_INFO *paths = NULL;
    DISPLAYCONFIG_MODE_INFO *modes = NULL;
    UINT32 nPath = 0, nMode = 0;
    if (!queryAll(&paths, &nPath, &modes, &nMode)) return FALSE;


    // 先把当前活动路径存成快照
    freeSnapshot();
    for (UINT32 i = 0; i < nPath && g_nOrigActive < 16; i++) {
        if (paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)
            g_origActive[g_nOrigActive++] = paths[i];
    }
    g_origModes = (DISPLAYCONFIG_MODE_INFO *)calloc(nMode, sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!g_origModes) { free(paths); free(modes); freeSnapshot(); return FALSE; }
    memcpy(g_origModes, modes, nMode * sizeof(DISPLAYCONFIG_MODE_INFO));
    g_nOrigModes = nMode;

    // 目标不在活动集合里就没必要摘
    BOOL found = FALSE;
    DISPLAYCONFIG_PATH_INFO keep[16];
    UINT32 nKeep = 0;
    for (UINT32 i = 0; i < g_nOrigActive; i++) {
        WCHAR gdi[64];
        gdiNameOf(&g_origActive[i], gdi, 64);
        if (gdi[0] && _wcsicmp(gdi,gdiName)==0) {
            DISPLAYCONFIG_TARGET_DEVICE_NAME tn={0};
            tn.header.type=DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            tn.header.size=sizeof tn;
            tn.header.adapterId=g_origActive[i].targetInfo.adapterId;
            tn.header.id=g_origActive[i].targetInfo.id;
            WCHAR actual[32]={0};
            if(DisplayConfigGetDeviceInfo(&tn.header)==ERROR_SUCCESS)
                keyFromTargetPath(tn.monitorDevicePath,actual,32);
            if(found || (key[0] && _wcsicmp(actual,key))) {
                free(paths);free(modes);freeSnapshot();return FALSE;
            }
            found=TRUE;continue;
        }
        keep[nKeep++] = g_origActive[i];
    }
    if (!found || !nKeep) {
        free(paths); free(modes); freeSnapshot();
        return FALSE;
    }

    // 摘掉的要是主屏（摆在 0,0 的那块），剩下的必须有人挪到 0,0，
    // 否则 Windows 会以 ERROR_INVALID_PARAMETER(87) 直接拒绝——
    // 因为虚拟桌面的原点是主屏左上角，没有 (0,0) 的屏就没有原点。
    // 只在真需要时改位置，别去动本来好好的排布。
    DISPLAYCONFIG_MODE_INFO *callModes = modes;
    DISPLAYCONFIG_MODE_INFO *shifted = NULL;

    BOOL removedAtOrigin = FALSE;
    for (UINT32 i = 0; i < g_nOrigActive; i++) {
        WCHAR gdi[64];
        gdiNameOf(&g_origActive[i], gdi, 64);
        if (!gdi[0] || _wcsicmp(gdi, gdiName) != 0) continue;
        UINT32 mi = g_origActive[i].sourceInfo.modeInfoIdx;
        if (mi != DISPLAYCONFIG_PATH_MODE_IDX_INVALID && mi < nMode &&
            modes[mi].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            POINTL p = modes[mi].sourceMode.position;
            removedAtOrigin = (p.x == 0 && p.y == 0);
        }
        break;
    }

    if (removedAtOrigin && nKeep > 0) {
        int minx = INT_MAX, miny = INT_MAX;
        for (UINT32 i = 0; i < nKeep; i++) {
            UINT32 mi = keep[i].sourceInfo.modeInfoIdx;
            if (mi == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || mi >= nMode) continue;
            if (modes[mi].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
            if (modes[mi].sourceMode.position.x < minx) minx = modes[mi].sourceMode.position.x;
            if (modes[mi].sourceMode.position.y < miny) miny = modes[mi].sourceMode.position.y;
        }
        if (minx != INT_MAX && (minx != 0 || miny != 0)) {
            shifted = (DISPLAYCONFIG_MODE_INFO *)calloc(nMode, sizeof(DISPLAYCONFIG_MODE_INFO));
            if (shifted) {
                memcpy(shifted, modes, nMode * sizeof(DISPLAYCONFIG_MODE_INFO));
                for (UINT32 i = 0; i < nKeep; i++) {
                    UINT32 mi = keep[i].sourceInfo.modeInfoIdx;
                    if (mi == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || mi >= nMode) continue;
                    if (shifted[mi].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
                    shifted[mi].sourceMode.position.x -= minx;
                    shifted[mi].sourceMode.position.y -= miny;
                }
                callModes = shifted;
            }
        }
    }

    // 先按"完全照我给的来"提交。带 SDC_ALLOW_CHANGES 时 Windows 可能自作主张
    // 换掉剩下的屏的分辨率（实测会把 3840x1620 打回 2560x1080），所以能用就不带。
    wcsncpy(g_hiddenName,gdiName,63);
    if(!saveSnapshotFile(key,FALSE)){
        free(shifted); free(paths);free(modes);freeSnapshot();return FALSE;
    }
    LONG r = SetDisplayConfig(nKeep, keep, nMode, callModes,
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG);
    if (r != ERROR_SUCCESS) {
        r = SetDisplayConfig(nKeep, keep, nMode, callModes,
                             SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    }
    free(shifted);
    free(paths);
    free(modes);

    g_lastErr = r;
    if (r != ERROR_SUCCESS) { deleteSnapshotFile();freeSnapshot(); return FALSE; }

    g_hidden = TRUE;
    wcsncpy(g_hiddenName, gdiName, 63);
    g_hiddenName[63] = 0;

    return TRUE;
}

BOOL Disp_Restore(void) {
    if(g_clone) return restoreClone();
    if (!g_hidden || g_nOrigActive == 0 || !g_origModes) return FALSE;

    LONG r = SetDisplayConfig(g_nOrigActive, g_origActive, g_nOrigModes, g_origModes,
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    g_lastErr = r;
    if (r != ERROR_SUCCESS) return FALSE;

    g_hidden = FALSE;
    g_hiddenName[0] = 0;
    freeSnapshot();
    deleteSnapshotFile();
    return TRUE;
}

BOOL Disp_IsHidden(void) { return g_hidden; }

// 内存里有快照，或者磁盘上还有没恢复的快照文件
BOOL Disp_Pending(void) {
    if (g_hidden) return TRUE;
    WCHAR path[MAX_PATH];
    snapPath(path, MAX_PATH);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

void Disp_Forget(void) {
    g_hidden = FALSE;
    g_hiddenName[0] = 0;
    freeSnapshot();
    deleteSnapshotFile();
}

const WCHAR *Disp_HiddenName(void) { return g_hiddenName; }

// ---------------- 连接方式 ----------------
//
// 这块屏是插在哪种接口上的（DP / HDMI / USB-C...）。
// 只问 Windows，不问显示器——DDC 在切走之后就断了，
// 但拓扑里的 outputTechnology 一直有效，正好用来判断"本机端口"。
int Disp_OutputTech(const WCHAR *gdiName) {
    if (!gdiName || !gdiName[0]) return -1;

    DISPLAYCONFIG_PATH_INFO *paths = NULL;
    DISPLAYCONFIG_MODE_INFO *modes = NULL;
    UINT32 nPath = 0, nMode = 0;
    if (!queryAll(&paths, &nPath, &modes, &nMode)) return -1;

    int tech = -1;
    for (UINT32 i = 0; i < nPath; i++) {
        WCHAR gdi[64];
        gdiNameOf(&paths[i], gdi, 64);
        if (!gdi[0] || _wcsicmp(gdi, gdiName) != 0) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tn;
        ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
            tech = (int)tn.outputTechnology;
            break;
        }
    }

    free(paths);
    free(modes);
    return tech;
}

// 从 monitorDevicePath 里抠出型号码：
//   \\?\DISPLAY#LHC907D#5&1234&0&UID4352#{e6f07b5f-...} -> LHC907D
static void keyFromTargetPath(const WCHAR *path, WCHAR *out, int cap) {
    out[0] = 0;
    if (!path || !path[0]) return;
    const WCHAR *p1 = wcschr(path, L'#');
    if (!p1) return;
    p1++;
    const WCHAR *p2 = wcschr(p1, L'#');
    size_t len = p2 ? (size_t)(p2 - p1) : wcslen(p1);
    if (len == 0) return;
    if (len > (size_t)cap - 1) len = (size_t)cap - 1;
    wcsncpy(out, p1, len);
    out[len] = 0;
}

int Disp_OutputTechByKey(const WCHAR *monKey) {
    if (!monKey || !monKey[0]) return -1;

    DISPLAYCONFIG_PATH_INFO *paths = NULL;
    DISPLAYCONFIG_MODE_INFO *modes = NULL;
    UINT32 nPath = 0, nMode = 0;
    if (!queryAll(&paths, &nPath, &modes, &nMode)) return -1;

    int tech = -1;
    for (UINT32 i = 0; i < nPath; i++) {
        if (!paths[i].targetInfo.targetAvailable) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tn;
        ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
            WCHAR key[32];
            keyFromTargetPath(tn.monitorDevicePath, key, 32);
            if (key[0] && _wcsicmp(key, monKey) == 0) {
                tech = (int)tn.outputTechnology;
                break;
            }
        }
    }

    free(paths);
    free(modes);
    return tech;
}

int Disp_ListAttachedKeys(WCHAR outKeys[][32], int maxKeys) {
    if (!outKeys || maxKeys <= 0) return 0;

    DISPLAYCONFIG_PATH_INFO *paths = NULL;
    DISPLAYCONFIG_MODE_INFO *modes = NULL;
    UINT32 nPath = 0, nMode = 0;
    if (!queryAll(&paths, &nPath, &modes, &nMode)) return 0;

    int count = 0;
    for (UINT32 i = 0; i < nPath && count < maxKeys; i++) {
        if (!paths[i].targetInfo.targetAvailable) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tn;
        ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) != ERROR_SUCCESS) continue;

        WCHAR key[32];
        keyFromTargetPath(tn.monitorDevicePath, key, 32);
        if (!key[0]) continue;

        BOOL dup = FALSE;
        for (int k = 0; k < count; k++) {
            if (_wcsicmp(outKeys[k], key) == 0) { dup = TRUE; break; }
        }
        if (!dup) {
            wcsncpy(outKeys[count], key, 31);
            outKeys[count][31] = 0;
            count++;
        }
    }

    free(paths);
    free(modes);
    return count;
}

LONG Disp_LastError(void) { return g_lastErr; }
