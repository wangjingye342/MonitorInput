// display.h — 显示器挂起 / 恢复（Windows 显示拓扑）
#pragma once
#include <windows.h>

// 把指定 GDI 输出（如 L"\\\\.\\DISPLAY11"）从桌面拓扑里摘掉，
// 同时把当前完整拓扑存进快照，供 Disp_Restore 原样还原。
BOOL Disp_Hide(const WCHAR *gdiName);

// 用快照恢复（分辨率、位置、旋转、刷新率、主屏关系全部还原）
BOOL Disp_Restore(void);

// 是否处于"已挂起"状态
BOOL Disp_IsHidden(void);
BOOL Disp_Pending(void);      // 内存或磁盘上有待恢复的快照

// 丢掉快照（不恢复）
void Disp_Forget(void);

// 启动时调用：如果上次挂起后没恢复（程序崩溃/被强杀），这里补上
BOOL Disp_RecoverIfNeeded(void);

// 挂起的是哪台（GDI 名），供 UI 显示
const WCHAR *Disp_HiddenName(void);

// 这块屏接在哪种接口上（DISPLAYCONFIG_OUTPUT_TECHNOLOGY_*，如
// DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL / _HDMI / _DISPLAYPORT_EMBEDDED）。
// 返回 -1 表示查不到。和 DDC 无关，屏幕被切走之后照样能查。
int Disp_OutputTech(const WCHAR *gdiName);

// 按显示器型号码（如 L"LHC907D"）查接口类型，供未激活/已挂起的显示器使用
int Disp_OutputTechByKey(const WCHAR *monKey);

// 枚举所有物理已连接（含当前未激活/已挂起）的显示器型号码，去重后写入 outKeys，返回数量
int Disp_ListAttachedKeys(WCHAR outKeys[][32], int maxKeys);

// 恢复已挂起或被禁用的显示器到扩展桌面（优先用快照，失败或无快照时用 SDC_TOPOLOGY_EXTEND 兜底）
BOOL Disp_EnsureExtended(void);

// 最近一次 SetDisplayConfig 的返回码（排查挂起失败用）
LONG Disp_LastError(void);
