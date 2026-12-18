// display.c — 显示器挂起 / 恢复
//
// 思路：
//   显示器切到别的输入源后，Windows 仍然认为它连着，桌面继续扩展过去，
//   窗口就跑到看不见的地方了。这里用 SetDisplayConfig 把该输出从
//   拓扑里摘掉（等于"关掉这块屏"），并把摘之前的完整路径/模式存下来，
//   之后原样还原——分辨率、位置、旋转、刷新率、主屏关系一个不差。
//
// 注意：只把 *活动路径* 交给 SetDisplayConfig，不要把 QDC_ALL_PATHS
// 返回的一大堆未激活路径一起塞进去，否则容易 ERROR_INVALID_PARAMETER。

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
static WCHAR  g_hiddenName[64] = L"";
static LONG   g_lastErr = 0;      // 最近一次 SetDisplayConfig 的返回码，便于排查

// ---------------- 快照落盘 ----------------
//
// 只在内存里存快照是不够的：程序崩了 / 被任务管理器杀掉 / 用户重启，
// 那块屏就再也回不来（除非手动去显示设置里重新启用）。
// 所以挂起成功后把快照写到 exe 同目录，下次启动时自动恢复。

typedef struct {
    char   magic[8];      // "MIHIDE1\0"
    UINT32 nActive;
    UINT32 nMode;
    WCHAR  hiddenName[64];
} SNAP_HDR;

static void snapPath(WCHAR *out, int cap) {
    WCHAR exe[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    WCHAR *slash = wcsrchr(exe, L'\\');
    if (slash) slash[1] = 0; else exe[0] = 0;
    swprintf(out, (size_t)cap, L"%shidden.dat", exe);
    out[cap - 1] = 0;
}

static BOOL saveSnapshotFile(const WCHAR *key) {
    if (g_nOrigActive == 0 || !g_origModes) return FALSE;
    WCHAR path[MAX_PATH];
    snapPath(path, MAX_PATH);

    WCHAR temp[MAX_PATH+8];
    swprintf(temp,MAX_PATH+8,L"%ls.tmp",path);
    HANDLE h = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    SNAP_HDR hdr;
    ZeroMemory(&hdr, sizeof(hdr));
    memcpy(hdr.magic, "MIHIDE1", 7);
    hdr.nActive = g_nOrigActive;
    hdr.nMode = g_nOrigModes;
    wcsncpy(hdr.hiddenName, g_hiddenName, 63);

    DWORD wr=0,np=g_nOrigActive*sizeof(*g_origActive),nm=g_nOrigModes*sizeof(*g_origModes);
    WCHAR saved[32]={0};
    wcsncpy(saved,key,31);
    BOOL ok=WriteFile(h,&hdr,sizeof hdr,&wr,NULL)&&wr==sizeof hdr &&
        WriteFile(h,g_origActive,np,&wr,NULL)&&wr==np &&
        WriteFile(h,g_origModes,nm,&wr,NULL)&&wr==nm &&
        WriteFile(h,saved,sizeof saved,&wr,NULL)&&wr==sizeof saved && FlushFileBuffers(h);
    CloseHandle(h);
    if(ok && MoveFileExW(temp,path,MOVEFILE_WRITE_THROUGH))return TRUE;
    DeleteFileW(temp);return FALSE;
}

void Disp_ReadHiddenKey(WCHAR key[32]) {
    WCHAR path[MAX_PATH];snapPath(path,MAX_PATH);
    FILE *fp=_wfopen(path,L"rb");
    if(!fp)return;
    SNAP_HDR hdr;
    if(fread(&hdr,sizeof hdr,1,fp)==1 && !memcmp(hdr.magic,"MIHIDE1",7) &&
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
        deleteSnapshotFile();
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

    // 先看看现在是不是真的少了屏。快照里的活动路径数不比现在多，
    // 说明桌面是齐的——这时候再照快照重放一遍，等于把用户后来手动改过的
    // 分辨率和排布按老样子覆盖回去。宁可不动。
    if (ok) {
        UINT32 curPaths = 0, curModes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &curPaths, &curModes) == ERROR_SUCCESS &&
            curPaths >= hdr.nActive) {
            free(paths); free(modes);
            deleteSnapshotFile();
            return FALSE;
        }
    }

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
    if(!saveSnapshotFile(key)){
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
