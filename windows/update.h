// update.h — 在线自动更新 + 本地就地替换
//
// 1. 在线更新（和 Mac 端 Update.swift 一致）：
//    - 通过 WinHTTP 查询 GitHub Releases API，必要时改用公开发布页
//    - 优先下载 MonitorInput-Setup-<ver>.exe，通过 SHA256SUMS.txt 校验后安装
//    - 若 Release 只有单文件 MonitorInput-*.exe，则自动回退到就地替换流程
// 2. 本地就地替换（兼容手动下载 exe 放进同目录的场景）：
//    - 扫描同目录 MonitorInput*.exe，通过 --apply-update 助手进程替换并重启
#pragma once
#include <windows.h>

typedef struct {
    char  version[32];    // 例如 "1.6.9"
    char  tag[32];        // 例如 "v1.6.9"
    WCHAR url[512];       // GitHub 附件直链
    BOOL  isSetup;        // TRUE = 安装包 (MonitorInput-Setup-*.exe)
    BOOL  viaRelease;     // API 不可用时，通过公开发布页的跳转检查版本
    BOOL  hasUpdate;      // TRUE = 远端版本高于当前版本
} UpdateOnlineInfo;

// 按数字段比较版本号：a > b 返回 1，a < b 返回 -1，相等返回 0
int Update_CompareVersion(const char *a, const char *b);

// 联网检查 GitHub Releases 最新版本；请求成功返回 TRUE（结果看 out->hasUpdate），网络失败返回 FALSE
BOOL Update_CheckOnline(const char *currentVersion, UpdateOnlineInfo *out);

// 下载更新文件到本地；成功返回 TRUE 并写入 outPath
BOOL Update_Download(const UpdateOnlineInfo *info, WCHAR *outPath, int cap);

// 启动已下载的更新（安装包走静默升级并重启，单文件走自替换）；返回 TRUE 表示调用方应立刻退出
BOOL Update_RunDownloaded(const WCHAR *path, BOOL isSetup);

// 找到同目录下待安装的新版 exe；返回 TRUE 并把完整路径写进 out
BOOL Update_FindNew(WCHAR *out, int cap);

// 起助手进程并准备替换。返回 TRUE 表示调用方应立刻退出
BOOL Update_Launch(const WCHAR *newPath);

// 助手模式入口（命令行带 --apply-update 时调用），返回进程退出码
int Update_ApplySelf(int argc, LPWSTR *argv);
