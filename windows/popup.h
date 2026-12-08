#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// 弹窗选择结果：wParam = 命令 id（0 表示取消）
//   ID_INPUT_BASE + n  → 第 n 个输入源
//   ID_MON_BASE   + n  → 第 n 台显示器
#define WM_POPUP_RESULT (WM_APP + 4)

#define ID_INPUT_BASE 1000
#define ID_MON_BASE   3000

typedef struct {
    DWORD code;
    WCHAR label[48];     // 全名，用于标题
    WCHAR shortName[24]; // 短名，用于滑块
} PopupItem;

// mons 为多显示器列表（monCount > 1 时面板上会多出一行显示器选择）
void PopupShow(HWND owner, POINT pt,
               const PopupItem *mons, int monCount, int monSel,
               const PopupItem *items, int itemCount,
               DWORD curCode, BOOL curOk,
               BOOL autostart);

void PopupDismiss(void);

#ifdef __cplusplus
}
#endif
