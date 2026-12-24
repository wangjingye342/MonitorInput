// update.c — 在线自动更新（WinHTTP） + 本地就地替换
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <string.h>
#include "update.h"

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

#define APP_EXE_NAME   L"MonitorInput.exe"
#define APP_NEW_NAME   L"MonitorInput.new.exe"
#define GH_API_HOST    L"api.github.com"
#define RELEASES "/wangjingye342/MonitorInput/releases/"
#define GH_API_PATH    L"/repos" RELEASES "latest"
#define GH_WEB_HOST    L"github.com"
#define GH_WEB_PATH    L"" RELEASES "latest"

// exe 所在目录，带结尾反斜杠
static void exeDir(WCHAR *out, int cap) {
    GetModuleFileNameW(NULL, out, cap);
    WCHAR *s = wcsrchr(out, L'\\');
    if (s) s[1] = 0; else wcscat(out, L"\\");
}

// 当前进程的 exe 文件名（不含路径）
static const WCHAR *selfName(void) {
    static WCHAR buf[MAX_PATH];
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    const WCHAR *s = wcsrchr(buf, L'\\');
    return s ? s + 1 : buf;
}

// ---------------- 版本比较 ----------------

int Update_CompareVersion(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;

    while (*a || *b) {
        long xa = 0, xb = 0;
        while (*a >= '0' && *a <= '9') { xa = xa * 10 + (*a - '0'); a++; }
        while (*b >= '0' && *b <= '9') { xb = xb * 10 + (*b - '0'); b++; }
        if (xa != xb) return xa > xb ? 1 : -1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if (*a && (*a < '0' || *a > '9') && *a != '.') break;
        if (*b && (*b < '0' || *b > '9') && *b != '.') break;
    }
    return 0;
}

// ---------------- 轻量 JSON 字段提取 ----------------

// 在 text 中查找 "key": "value" 并提取字符串值；返回匹配结束后的指针，未找到返回 NULL
static const char *jsonFindString(const char *text, const char *key, char *out, int cap) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(text, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return NULL;
    p++;

    int i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            if (i < cap - 1) out[i++] = *p;
            p++;
        } else {
            if (i < cap - 1) out[i++] = *p;
            p++;
        }
    }
    out[i] = 0;
    return *p == '"' ? p + 1 : p;
}

// Only accept stable release tags from this project. Never use a URL or a
// filename taken from a release note, HTML document or an arbitrary redirect.
static BOOL stableTag(const char *tag) {
    if (!tag || *tag++!='v') return FALSE;
    for (int i=0;i<3;i++) {
        size_t n=strspn(tag,"0123456789");
        if (!n || n>9 || (n>1 && *tag=='0')) return FALSE;
        tag+=n;
        if (i<2 && *tag++!='.') return FALSE;
    }
    return !*tag;
}

static void assetName(char name[80],const char *version,BOOL setup) {
    snprintf(name,80,"MonitorInput-%s%s.exe",setup?"Setup-":"",version);
}

static void assetPath(WCHAR path[256],const char *tag,const char *name) {
    swprintf(path,256,L"" RELEASES "download/%hs/%hs",tag,name);
}

static BOOL releaseInfo(UpdateOnlineInfo *info,const char *current,const char *tag,
                        const char *json) {
    if (!stableTag(tag)) return FALSE;
    UpdateOnlineInfo next={0};
    strcpy(next.tag,tag);
    strcpy(next.version,tag+1);
    next.viaRelease=!json;
    next.hasUpdate=Update_CompareVersion(next.version,current)>0;
    if (next.hasUpdate) {
        // Release filenames are part of the build contract. The fallback
        // only needs the tag, regardless of changes to the HTML layout.
        for (int setup=1;setup>=0;setup--) {
            char name[80],expected[256];
            assetName(name,next.version,setup);
            snprintf(expected,sizeof expected,"https://github.com" RELEASES "download/%s/%s",tag,name);
            if (json) {
                char quoted[280];
                snprintf(quoted,sizeof quoted,"\"%s\"",expected);
                if (!strstr(json,quoted)) continue;
            }
            MultiByteToWideChar(CP_UTF8,0,expected,-1,next.url,512);
            next.isSetup=setup;
            break;
        }
        if (!*next.url) return FALSE;
    }
    *info=next;
    return TRUE;
}

enum Endpoint { API, WEB, CHECKSUM, PACKAGE };
typedef struct {
    DWORD status, size;
    BYTE *body;
    char location[512];
    time_t retryAt;
} Response;
typedef void (*Fetch)(enum Endpoint,const WCHAR *,Response *);

static time_t retryTime(time_t now,const WCHAR *after,const WCHAR *reset) {
    WCHAR *end;
    long long seconds=wcstoll(after,&end,10);
    if (*end || seconds<=0 || seconds>86400) {
        SYSTEMTIME date;
        FILETIME stamp;
        seconds=0;
        if (*after && WinHttpTimeToSystemTime(after,&date) && SystemTimeToFileTime(&date,&stamp)) {
            ULARGE_INTEGER ticks;
            ticks.LowPart=stamp.dwLowDateTime;
            ticks.HighPart=stamp.dwHighDateTime;
            long long delta=(long long)(ticks.QuadPart/10000000)-11644473600LL-now;
            if (delta>0 && delta<=86400) seconds=delta;
        }
    }
    long long ts=wcstoll(reset,&end,10);
    if (!*end && ts>now && ts-now<=86400 && ts-now>seconds) seconds=ts-now;
    return now+(seconds ? seconds : 60)+1;
}

static HINTERNET openHttpSession(void) {
    HINTERNET h = WinHttpOpen(L"MonitorInput-Updater/1.0",
                              WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h) {
        h = WinHttpOpen(L"MonitorInput-Updater/1.0",
                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME,
                        WINHTTP_NO_PROXY_BYPASS, 0);
    }
    return h;
}

static BOOL trustedAsset(HINTERNET request) {
    WCHAR target[4096];
    DWORD length=sizeof target;
    if (!WinHttpQueryOption(request,WINHTTP_OPTION_URL,target,&length)) return FALSE;
    static const WCHAR *allowed[]={
        L"https://github.com" RELEASES "download/",
        L"https://release-assets.githubusercontent.com/",
        L"https://objects.githubusercontent.com/",
        L"https://github-releases.githubusercontent.com/"
    };
    for (size_t i=0;i<sizeof allowed/sizeof *allowed;i++)
        if (!_wcsnicmp(target,allowed[i],wcslen(allowed[i]))) return TRUE;
    return FALSE;
}

static BOOL readResponse(HINTERNET request,Response *r,DWORD limit) {
    DWORD cap=0;
    for (;;) {
        BYTE buf[32768];
        DWORD n=0;
        if (!WinHttpReadData(request,buf,sizeof buf,&n)) return FALSE;
        if (!n) break;
        if (n>limit-r->size) return FALSE;
        if (r->size+n>cap) {
            cap=cap?cap*2:sizeof buf;
            if (cap>limit) cap=limit;
            BYTE *data=realloc(r->body,(size_t)cap+1);
            if (!data) return FALSE;
            r->body=data;
        }
        memcpy(r->body+r->size,buf,n);
        r->size+=n;
    }
    if (!r->size) return FALSE;
    r->body[r->size]=0;
    return TRUE;
}

static void fetch(enum Endpoint route,const WCHAR *path,Response *r) {
    HINTERNET session=openHttpSession(),connect=NULL,request=NULL;
    if (!session) return;
    int timeout=route==PACKAGE ? 60000 : (route==API ? 6000 : 12000);
    WinHttpSetTimeouts(session,5000,6000,timeout,timeout);
    connect=WinHttpConnect(session,route==API ? GH_API_HOST : GH_WEB_HOST,INTERNET_DEFAULT_HTTPS_PORT,0);
    if (!connect) goto done;
    request=WinHttpOpenRequest(connect,L"GET",path,NULL,WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH);
    if (!request) goto done;
    // Inspect the release redirect without downloading the HTML. Only the
    // two pinned asset paths can follow GitHub's HTTPS CDN redirects.
    DWORD policy=route==API || route==WEB ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER :
                                          WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(request,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof policy)) goto done;
    const WCHAR *headers=route==API ? L"Accept: application/vnd.github+json\r\n" : NULL;
    if (!WinHttpSendRequest(request,headers,headers?(DWORD)-1:0,NULL,0,0,0) ||
        !WinHttpReceiveResponse(request,NULL)) goto done;
    DWORD len=sizeof r->status;
    if (!WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                             NULL,&r->status,&len,NULL)) goto done;
    if (route==WEB) {
        WCHAR location[512];
        len=sizeof location;
        if (WinHttpQueryHeaders(request,WINHTTP_QUERY_LOCATION,NULL,location,&len,NULL))
            WideCharToMultiByte(CP_UTF8,0,location,-1,r->location,sizeof r->location,NULL,NULL);
    } else if (route==API && (r->status==403 || r->status==429)) {
        WCHAR after[48]=L"",reset[48]=L"";
        len=sizeof after;
        WinHttpQueryHeaders(request,WINHTTP_QUERY_CUSTOM,L"Retry-After",after,&len,NULL);
        len=sizeof reset;
        WinHttpQueryHeaders(request,WINHTTP_QUERY_CUSTOM,L"X-RateLimit-Reset",reset,&len,NULL);
        r->retryAt=retryTime(time(NULL),after,reset);
    } else if (r->status==200) {
        DWORD limit=route==PACKAGE ? 64*1024*1024 : (route==API ? 512*1024 : 65536);
        if ((route!=API && !trustedAsset(request)) || !readResponse(request,r,limit))
            r->status=0;
    }
done:
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
}

static BOOL checkLatest(const char *current,UpdateOnlineInfo *info,Fetch get,time_t *retryAt) {
    if (!info || !current) return FALSE;
    ZeroMemory(info,sizeof *info);
    if (time(NULL)>=*retryAt) {
        Response api={0};
        get(API,GH_API_PATH,&api);
        char tag[32];
        BOOL ok=api.status==200 && api.body &&
                jsonFindString((char *)api.body,"tag_name",tag,sizeof tag) &&
                releaseInfo(info,current,tag,(char *)api.body);
        if (api.status==403 || api.status==429)
            *retryAt=api.retryAt ? api.retryAt : time(NULL)+60;
        free(api.body);
        if (ok) return TRUE;
    }
    Response page={0};
    get(WEB,GH_WEB_PATH,&page);
    free(page.body);
    if (page.status!=301 && page.status!=302 && page.status!=303 &&
        page.status!=307 && page.status!=308) return FALSE;
    const char *url=page.location;
    static const char host[]="https://github.com",prefix[]=RELEASES "tag/";
    if (!strncmp(url,host,sizeof host-1)) url+=sizeof host-1;
    return !strncmp(url,prefix,sizeof prefix-1) &&
           releaseInfo(info,current,url+sizeof prefix-1,NULL);
}

BOOL Update_CheckOnline(const char *currentVersion,UpdateOnlineInfo *out) {
    // Respect the API's backoff across restarts. A manual check still works
    // via the ordinary public release redirect throughout the cooldown.
    static const WCHAR key[]=L"Software\\MonitorInputSwitcher";
    static const WCHAR value[]=L"UpdateAPIRetry";
    ULONGLONG saved=0;
    DWORD size=sizeof saved;
    RegGetValueW(HKEY_CURRENT_USER,key,value,RRF_RT_REG_QWORD|RRF_ZEROONFAILURE,NULL,&saved,&size);
    time_t now=time(NULL);
    time_t retry=saved>(ULONGLONG)now && saved<=(ULONGLONG)now+86401 ? (time_t)saved : 0;
    BOOL ok=checkLatest(currentVersion,out,fetch,&retry);
    if (saved!=(ULONGLONG)retry) {
        saved=(ULONGLONG)retry;
        RegSetKeyValueW(HKEY_CURRENT_USER,key,value,REG_QWORD,&saved,sizeof saved);
    }
    return ok;
}

// SHA256SUMS.txt is generated alongside both packages in the release job.
// Reject ambiguous entries and check the exact asset before writing any EXE.
static BOOL checksum(const char *manifest,const char *name,BYTE hash[32]) {
    BOOL found=FALSE;
    while (*manifest) {
        size_t n=strcspn(manifest,"\r\n");
        if (n==66+strlen(name) && manifest[64]==' ' &&
            (manifest[65]==' ' || manifest[65]=='*') && !memcmp(manifest+66,name,n-66)) {
            if (found || strspn(manifest,"0123456789abcdefABCDEF")!=64) return FALSE;
            for (int i=0;i<32;i++) {
                char hex[3]={manifest[i*2],manifest[i*2+1],0};
                hash[i]=(BYTE)strtoul(hex,NULL,16);
            }
            found=TRUE;
        }
        manifest+=n;
        manifest+=strspn(manifest,"\r\n");
    }
    return found;
}

static BOOL verifiedPackage(const Response *file,const BYTE expected[32]) {
    if (file->status!=200 || !file->body || file->size<65536 ||
        file->body[0]!='M' || file->body[1]!='Z') return FALSE;
    BCRYPT_ALG_HANDLE alg=NULL;
    BYTE actual[32];
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,0)<0) return FALSE;
    BOOL ok=BCryptHash(alg,NULL,0,file->body,file->size,actual,sizeof actual)>=0 &&
            !memcmp(actual,expected,sizeof actual);
    BCryptCloseAlgorithmProvider(alg,0);
    return ok;
}

static BOOL savePackage(const Response *file,BOOL setup,const char *version,WCHAR *outPath,int cap) {
    WCHAR dir[MAX_PATH]={0},dest[MAX_PATH]={0},part[MAX_PATH]={0};
    ULONG random=0;
    if (BCryptGenRandom(NULL,(BYTE *)&random,sizeof random,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0) return FALSE;
    int n;
    if (setup) {
        DWORD count=GetTempPathW(MAX_PATH,dir);
        if (!count || count>=MAX_PATH) return FALSE;
        n=swprintf(dest,MAX_PATH,L"%lsMonitorInput-Setup-%hs-%08lx.exe",dir,version,random);
    } else {
        exeDir(dir,MAX_PATH);
        n=swprintf(dest,MAX_PATH,L"%ls%ls",dir,APP_NEW_NAME);
    }
    if (n<=0 || n>=MAX_PATH || n>=cap) return FALSE;
    n=swprintf(part,MAX_PATH,L"%ls.%08lx.part",dest,random);
    if (n<=0 || n>=MAX_PATH) return FALSE;
    HANDLE f=CreateFileW(part,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if (f==INVALID_HANDLE_VALUE) return FALSE;
    DWORD written=0;
    BOOL ok=WriteFile(f,file->body,file->size,&written,NULL) && written==file->size;
    CloseHandle(f);
    if (!ok || !MoveFileExW(part,dest,setup ? 0 : MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        return FALSE;
    }
    wcscpy(outPath,dest);
    return TRUE;
}

static BOOL download(const UpdateOnlineInfo *info,WCHAR *outPath,int cap,Fetch get) {
    if (!outPath || cap<=0) return FALSE;
    *outPath=0;
    if (!info || !info->hasUpdate || !stableTag(info->tag) || strcmp(info->tag+1,info->version))
        return FALSE;
    WCHAR path[256];
    char name[80];
    assetName(name,info->version,info->isSetup);
    assetPath(path,info->tag,"SHA256SUMS.txt");
    Response list={0};
    get(CHECKSUM,path,&list);
    BYTE expected[32];
    BOOL ok=list.status==200 && list.body && checksum((char *)list.body,name,expected);
    free(list.body);
    if (!ok) return FALSE;

    assetPath(path,info->tag,name);
    Response file={0};
    get(PACKAGE,path,&file);
    ok=verifiedPackage(&file,expected) && savePackage(&file,info->isSetup,info->version,outPath,cap);
    free(file.body);
    return ok;
}

BOOL Update_Download(const UpdateOnlineInfo *info,WCHAR *outPath,int cap) {
    return download(info,outPath,cap,fetch);
}

BOOL Update_RunDownloaded(const WCHAR *path, BOOL isSetup) {
    if (!path || !path[0]) return FALSE;
    if (!isSetup) return Update_Launch(path);

    WCHAR cmd[MAX_PATH * 3];
    swprintf(cmd, MAX_PATH * 3,
             L"\"%s\" /SILENT /SP- /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS",
             path);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return FALSE;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

// ---------------- 本地就地替换（兼容手动放 exe 的场景） ----------------

// 判断 name 是不是"候选的新版本"：以 MonitorInput 开头、.exe 结尾，但不是自己，也不是 Setup 安装包
static BOOL isCandidate(const WCHAR *name) {
    if (_wcsicmp(name, selfName()) == 0) return FALSE;
    if (_wcsicmp(name, APP_EXE_NAME) == 0) return FALSE;
    if (wcsstr(name, L"Setup") != NULL || wcsstr(name, L"setup") != NULL) return FALSE;
    size_t n = wcslen(name);
    if (n < 8) return FALSE;
    if (_wcsicmp(name + n - 4, L".exe") != 0) return FALSE;
    if (_wcsnicmp(name, L"MonitorInput", 12) != 0) return FALSE;
    return TRUE;
}

BOOL Update_FindNew(WCHAR *out, int cap) {
    WCHAR dir[MAX_PATH];
    exeDir(dir, MAX_PATH);

    // 优先认约定名
    WCHAR preferred[MAX_PATH];
    swprintf(preferred, MAX_PATH, L"%s%s", dir, APP_NEW_NAME);
    if (GetFileAttributesW(preferred) != INVALID_FILE_ATTRIBUTES) {
        wcsncpy(out, preferred, cap - 1);
        out[cap - 1] = 0;
        return TRUE;
    }

    // 其余情况：浏览器另存的 "MonitorInput (1).exe" 之类也认
    WCHAR pattern[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%sMonitorInput*.exe", dir);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    BOOL found = FALSE;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!isCandidate(fd.cFileName)) continue;
        swprintf(out, cap, L"%s%s", dir, fd.cFileName);
        found = TRUE;
        break;
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    return found;
}

BOOL Update_Launch(const WCHAR *newPath) {
    if (!newPath || !newPath[0]) return FALSE;

    WCHAR self[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);

    WCHAR cmd[MAX_PATH * 3];
    swprintf(cmd, MAX_PATH * 3, L"\"%s\" --apply-update %lu \"%s\"",
             newPath, (unsigned long)GetCurrentProcessId(), self);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    // 助手进程从"新 exe"启动：这样它才有权把自己挪到目标位置
    if (!CreateProcessW(newPath, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return FALSE;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

int Update_ApplySelf(int argc, LPWSTR *argv) {
    if (argc < 4) return 1;

    DWORD pid = (DWORD)wcstoul(argv[2], NULL, 10);
    const WCHAR *target = argv[3];

    // 等旧进程退出。它退出后文件锁才会放掉
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (h) {
        WaitForSingleObject(h, 20000);
        CloseHandle(h);
    }
    Sleep(400);

    WCHAR self[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);

    BOOL ok = FALSE;
    for (int i = 0; i < 25 && !ok; i++) {
        // 旧文件已经不在了也无所谓
        DeleteFileW(target);

        // 纯改名：对运行中的 exe 也允许，所以助手进程能把自己挪过去
        if (MoveFileW(self, target)) { ok = TRUE; break; }

        // 退路：先拷一份过去，自己留给重启后删
        if (CopyFileW(self, target, FALSE)) {
            MoveFileExW(self, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
            ok = TRUE;
            break;
        }
        Sleep(200);
    }

    if (!ok) {
        WCHAR msg[512];
        swprintf(msg, 512,
                 L"替换 %s 失败。\n\n"
                 L"可能是权限不足或者文件被占用。\n"
                 L"可以手动退出程序后，把新下载的 exe 改名成 MonitorInput.exe 覆盖。",
                 target);
        MessageBoxW(NULL, msg, L"MonitorInput", MB_OK | MB_ICONERROR);
        return 1;
    }

    // 重启
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessW(target, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return 0;
}
