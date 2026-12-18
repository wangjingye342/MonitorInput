// update.c — 在线自动更新（WinHTTP） + 本地就地替换
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winhttp.h>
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
#define GH_API_PATH    L"/repos/wangjingye342/MonitorInput/releases/latest"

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

static BOOL endsWithIgnoreCase(const char *s, const char *suf) {
    size_t sl = strlen(s), sufl = strlen(suf);
    if (sl < sufl) return FALSE;
    return _stricmp(s + sl - sufl, suf) == 0;
}

static BOOL startsWithIgnoreCase(const char *s, const char *pre) {
    return _strnicmp(s, pre, strlen(pre)) == 0;
}

// ---------------- WinHTTP 辅助 ----------------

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

BOOL Update_CheckOnline(const char *currentVersion, UpdateOnlineInfo *out) {
    if (!out) return FALSE;
    ZeroMemory(out, sizeof(*out));

    HINTERNET hSession = openHttpSession();
    if (!hSession) return FALSE;
    WinHttpSetTimeouts(hSession, 12000, 12000, 15000, 15000);

    HINTERNET hConnect = WinHttpConnect(hSession, GH_API_HOST, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return FALSE; }

    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", GH_API_PATH, NULL,
                                        WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        WINHTTP_FLAG_SECURE);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return FALSE;
    }

    WinHttpAddRequestHeaders(hReq,
        L"Accept: application/vnd.github+json\r\n",
        (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
           && WinHttpReceiveResponse(hReq, NULL);

    DWORD status = 0, statusSize = sizeof(status);
    if (ok) {
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                            WINHTTP_NO_HEADER_INDEX);
        if (status != 200) ok = FALSE;
    }

    // 读取响应 JSON（上限 512 KB）
    char *body = NULL;
    DWORD total = 0, cap = 65536;
    if (ok) {
        body = (char *)malloc(cap);
        if (!body) ok = FALSE;
    }

    while (ok) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) { ok = FALSE; break; }
        if (!avail) break;
        if (total + avail + 1 > cap) {
            if (cap >= 512 * 1024) break;
            cap *= 2;
            char *nb = (char *)realloc(body, cap);
            if (!nb) { ok = FALSE; break; }
            body = nb;
        }
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, body + total, avail, &rd) || rd == 0) break;
        total += rd;
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (!ok || !body || total == 0) {
        free(body);
        return FALSE;
    }
    body[total] = 0;

    char tag[32] = "";
    if (!jsonFindString(body, "tag_name", tag, sizeof(tag)) || !tag[0]) {
        free(body);
        return FALSE;
    }

    strncpy(out->tag, tag, sizeof(out->tag) - 1);
    const char *ver = (tag[0] == 'v' || tag[0] == 'V') ? tag + 1 : tag;
    strncpy(out->version, ver, sizeof(out->version) - 1);

    if (Update_CompareVersion(out->version, currentVersion) <= 0) {
        out->hasUpdate = FALSE;
        free(body);
        return TRUE;
    }

    // 在 "assets" 中寻找 Windows 产物：优先安装包 MonitorInput-Setup*.exe，其次单文件 MonitorInput*.exe
    const char *assets = strstr(body, "\"assets\"");
    char bestUrl[512] = "";
    BOOL bestIsSetup = FALSE;

    if (assets) {
        const char *scan = assets;
        while (scan) {
            char name[128] = "";
            const char *afterName = jsonFindString(scan, "name", name, sizeof(name));
            if (!afterName) break;

            char dlUrl[512] = "";
            const char *afterUrl = jsonFindString(afterName, "browser_download_url", dlUrl, sizeof(dlUrl));
            if (!afterUrl) break;

            if (startsWithIgnoreCase(name, "MonitorInput") && endsWithIgnoreCase(name, ".exe")) {
                BOOL isSetup = (strstr(name, "Setup") != NULL || strstr(name, "setup") != NULL);
                if (isSetup) {
                    strncpy(bestUrl, dlUrl, sizeof(bestUrl) - 1);
                    bestIsSetup = TRUE;
                    break;
                } else if (!bestUrl[0]) {
                    strncpy(bestUrl, dlUrl, sizeof(bestUrl) - 1);
                    bestIsSetup = FALSE;
                }
            }
            scan = afterUrl;
        }
    }

    free(body);

    if (!bestUrl[0]) {
        out->hasUpdate = FALSE;
        return TRUE;
    }

    MultiByteToWideChar(CP_UTF8, 0, bestUrl, -1, out->url, 512);
    out->url[511] = 0;
    out->isSetup = bestIsSetup;
    out->hasUpdate = TRUE;
    return TRUE;
}

BOOL Update_Download(const UpdateOnlineInfo *info, WCHAR *outPath, int cap) {
    if (!info || !info->url[0] || !outPath || cap <= 0) return FALSE;

    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    WCHAR host[256] = L"";
    WCHAR path[1024] = L"";
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(info->url, 0, 0, &uc)) return FALSE;

    // 目标路径：安装包放 %TEMP%，单文件放 exe 同目录 MonitorInput.new.exe
    WCHAR dest[MAX_PATH] = L"";
    if (info->isSetup) {
        WCHAR tmpDir[MAX_PATH] = L"";
        if (!GetTempPathW(MAX_PATH, tmpDir)) return FALSE;
        WCHAR wver[32] = L"";
        MultiByteToWideChar(CP_UTF8, 0, info->version, -1, wver, 32);
        swprintf(dest, MAX_PATH, L"%sMonitorInput-Setup-%s.exe", tmpDir, wver[0] ? wver : L"latest");
    } else {
        WCHAR dir[MAX_PATH] = L"";
        exeDir(dir, MAX_PATH);
        swprintf(dest, MAX_PATH, L"%s%s", dir, APP_NEW_NAME);
    }

    WCHAR part[MAX_PATH] = L"";
    swprintf(part, MAX_PATH, L"%s.part", dest);

    HINTERNET hSession = openHttpSession();
    if (!hSession) return FALSE;
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 120000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return FALSE; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, NULL,
                                        WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return FALSE;
    }

    BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
           && WinHttpReceiveResponse(hReq, NULL);

    DWORD status = 0, statusSize = sizeof(status);
    if (ok) {
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                            WINHTTP_NO_HEADER_INDEX);
        if (status != 200) ok = FALSE;
    }

    HANDLE hf = INVALID_HANDLE_VALUE;
    DWORD totalBytes = 0;
    if (ok) {
        hf = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) ok = FALSE;
    }

    BYTE buf[32768];
    while (ok) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) { ok = FALSE; break; }
        if (!avail) break;
        while (avail > 0) {
            DWORD chunk = avail > sizeof(buf) ? sizeof(buf) : avail;
            DWORD rd = 0;
            if (!WinHttpReadData(hReq, buf, chunk, &rd) || rd == 0) { ok = FALSE; break; }
            DWORD wr = 0;
            if (!WriteFile(hf, buf, rd, &wr, NULL) || wr != rd) { ok = FALSE; break; }
            totalBytes += rd;
            avail -= rd;
        }
    }

    if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    // 防止误把短错误页当成可执行文件运行
    if (!ok || totalBytes < 65536) {
        DeleteFileW(part);
        return FALSE;
    }

    if (!MoveFileExW(part, dest, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        return FALSE;
    }

    wcsncpy(outPath, dest, cap - 1);
    outPath[cap - 1] = 0;
    return TRUE;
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
