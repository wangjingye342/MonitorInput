// update.c — 就地替换旧版本（详见 update.h 的说明）
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include "update.h"

#define APP_EXE_NAME  L"MonitorInput.exe"
#define APP_NEW_NAME  L"MonitorInput.new.exe"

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

// 判断 name 是不是"候选的新版本"：以 MonitorInput 开头、.exe 结尾，但不是自己
static BOOL isCandidate(const WCHAR *name) {
    if (_wcsicmp(name, selfName()) == 0) return FALSE;
    if (_wcsicmp(name, APP_EXE_NAME) == 0) return FALSE;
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
