// Per-screen Windows HDR preference. Only the display worker owns this state.
// Keep the settings separate from temporary clone and switch-time color modes.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include "hdr.h"
#include <wchar.h>

static const WCHAR prefs[]=L"Software\\MonitorInputSwitcher\\DisplayHDR";

typedef struct {
    LUID adapter;
    UINT32 id;
    BOOL modern;
    DWORD enabled;
} HdrSample;

static BOOL sameAdapter(LUID a,LUID b) {
    return a.LowPart==b.LowPart && a.HighPart==b.HighPart;
}

// Resolve the target afresh: source IDs and GDI names can change after a
// display switch. Never program a target sharing its source with another sink.
static BOOL findTarget(const WCHAR *model,HdrSample *out) {
    DISPLAYCONFIG_PATH_INFO paths[16];
    DISPLAYCONFIG_MODE_INFO modes[64];
    UINT32 n=16,m=64;
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&n,paths,&m,modes,NULL))return FALSE;
    int match=-1;
    for(UINT32 i=0;i<n;i++) {
        DISPLAYCONFIG_PATH_TARGET_INFO *sink=&paths[i].targetInfo;
        DISPLAYCONFIG_TARGET_DEVICE_NAME name={0};
        name.header.type=DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        name.header.size=sizeof name;
        name.header.adapterId=sink->adapterId;
        name.header.id=sink->id;
        if(DisplayConfigGetDeviceInfo(&name.header))return FALSE;
        const WCHAR *part=wcschr(name.monitorDevicePath,L'#');
        if(!part || _wcsnicmp(part+1,model,7) || part[8]!=L'#')continue;
        if(match>=0 || !sink->targetAvailable)return FALSE;
        match=(int)i;
    }
    if(match<0)return FALSE;
    DISPLAYCONFIG_PATH_SOURCE_INFO *source=&paths[match].sourceInfo;
    if(source->modeInfoIdx>=m ||
       modes[source->modeInfoIdx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)return FALSE;
    POINTL origin=modes[source->modeInfoIdx].sourceMode.position;
    for(UINT32 i=0;i<n;i++) {
        if((int)i==match)continue;
        DISPLAYCONFIG_PATH_SOURCE_INFO *s=&paths[i].sourceInfo;
        if(s->id==source->id && sameAdapter(s->adapterId,source->adapterId))return FALSE;
        if(s->modeInfoIdx>=m || modes[s->modeInfoIdx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
            return FALSE;
        // Cross-adapter duplicates can expose two distinct source IDs.
        POINTL other=modes[s->modeInfoIdx].sourceMode.position;
        if(origin.x==other.x && origin.y==other.y)return FALSE;
    }
    out->adapter=paths[match].targetInfo.adapterId;
    out->id=paths[match].targetInfo.id;
    return TRUE;
}

static BOOL readHdr(const WCHAR *model,HdrSample *s) {
    if(!findTarget(model,s))return FALSE;
    // The current SDK distinguishes the user's HDR toggle from a temporary
    // SDR mode or wide-color gamut. Probe support instead of checking OS version.
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 info={0};
    info.header=(DISPLAYCONFIG_DEVICE_INFO_HEADER){
        DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof info,s->adapter,s->id};
    LONG result=DisplayConfigGetDeviceInfo(&info.header);
    if(result==ERROR_SUCCESS) {
        if(!info.highDynamicRangeSupported || info.advancedColorLimitedByPolicy)return FALSE;
        s->modern=TRUE;
        s->enabled=info.highDynamicRangeUserEnabled;
        return TRUE;
    }
    if(result!=ERROR_INVALID_PARAMETER && result!=ERROR_NOT_SUPPORTED)return FALSE;
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO old={0};
    old.header=(DISPLAYCONFIG_DEVICE_INFO_HEADER){
        DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,sizeof old,s->adapter,s->id};
    if(DisplayConfigGetDeviceInfo(&old.header) || !old.advancedColorSupported ||
       old.wideColorEnforced || old.advancedColorForceDisabled)return FALSE;
    s->modern=FALSE;
    s->enabled=old.advancedColorEnabled;
    return TRUE;
}

static void applyHdr(const HdrSample *s,DWORD enabled) {
    if(s->modern) {
        DISPLAYCONFIG_SET_HDR_STATE set={0};
        set.header=(DISPLAYCONFIG_DEVICE_INFO_HEADER){
            DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE,sizeof set,s->adapter,s->id};
        set.enableHdr=enabled;
        DisplayConfigSetDeviceInfo(&set.header);
    } else {
        DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE set={0};
        set.header=(DISPLAYCONFIG_DEVICE_INFO_HEADER){
            DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE,sizeof set,s->adapter,s->id};
        set.enableAdvancedColor=enabled;
        DisplayConfigSetDeviceInfo(&set.header);
    }
}

void Hdr_Tick(const WCHAR *model,int state) {
    static struct {
        WCHAR key[8];
        BOOL restoring, sampled;
        HdrSample last;
        ULONGLONG since, retryAt, deadline;
        unsigned attempts;
    } h;
    if(!model || wcslen(model)!=7 ||
       wcsspn(model,L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789")!=7) {
        h.sampled=FALSE;
        return;
    }
    if(_wcsicmp(model,h.key)) {
        ZeroMemory(&h,sizeof h);
        wcscpy(h.key,model);
        h.restoring=TRUE;
    }
    if(state==HDR_AWAY || state==HDR_RETURNING) {
        h.restoring=TRUE;
        h.attempts=0;
        h.sampled=FALSE;
        return;
    }
    HdrSample now;
    if((state!=HDR_LOCAL && state!=HDR_LEAVING) || !readHdr(h.key,&now)) {
        h.sampled=FALSE;
        return;
    }
    ULONGLONG time=GetTickCount64();
    if(!h.sampled || !sameAdapter(now.adapter,h.last.adapter) || now.id!=h.last.id ||
       now.modern!=h.last.modern || now.enabled!=h.last.enabled) {
        h.sampled=TRUE;
        h.last=now;
        h.since=time;
    }
    DWORD saved=0,size=sizeof saved;
    LSTATUS status=RegGetValueW(HKEY_CURRENT_USER,prefs,h.key,RRF_RT_REG_DWORD,NULL,&saved,&size);
    if(status!=ERROR_SUCCESS && status!=ERROR_FILE_NOT_FOUND && status!=ERROR_PATH_NOT_FOUND)return;
    BOOL known=status==ERROR_SUCCESS && saved<=1;
    if(known && saved==now.enabled) {
        // A matching read also verifies a prior request. A manual change after
        // this point is the new preference, even if Windows triggers a rescan.
        if(h.attempts || time-h.since>=1500)h.restoring=FALSE;
        return;
    }
    if(state==HDR_LOCAL && time-h.since<1500)return;
    if(known && h.restoring) {
        // Readback is authoritative. Bound retries even when the driver
        // accepts a request but does not actually change the setting.
        if(state==HDR_LEAVING || h.attempts>=3)return;
        if(h.attempts && (time<h.retryAt || time>=h.deadline))return;
        if(!h.attempts)h.deadline=time+20000;
        h.attempts++;
        h.retryAt=time+4000;
        applyHdr(&now,saved);
        return;
    }
    if(RegSetKeyValueW(HKEY_CURRENT_USER,prefs,h.key,REG_DWORD,&now.enabled,sizeof now.enabled)==ERROR_SUCCESS)
        h.restoring=FALSE;
}
