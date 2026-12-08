// update.h — 就地替换旧版本
//
// 需求：每次更新都叫 MonitorInput，用户把新下载的 exe 丢进同目录就能换掉旧版，
// 不用先去托盘退出、也不用管"文件正在使用"。
//
// 做法：
//   1. 扫描 exe 同目录，找 MonitorInput*.exe（排除正在运行的那个）
//   2. 用户确认后，用"新 exe"以 --apply-update <旧进程PID> <旧exe路径>" 启动一个助手进程
//   3. 主程序立刻退出，助手等旧进程真的没了，再把自己改名成 MonitorInput.exe 并重启
//
// 关键点：Windows 不允许覆盖正在运行的 exe，但允许"改名"。
// 所以助手进程虽然正在运行，仍然能 MoveFile 到自己最终的位置。
#pragma once
#include <windows.h>

// 找到待安装的新版；返回 TRUE 并把完整路径写进 out
BOOL Update_FindNew(WCHAR *out, int cap);

// 起助手进程并准备替换。返回 TRUE 表示调用方应立刻退出
BOOL Update_Launch(const WCHAR *newPath);

// 助手模式入口（命令行带 --apply-update 时调用），返回进程退出码
int Update_ApplySelf(int argc, LPWSTR *argv);
