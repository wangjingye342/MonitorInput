#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// 弹窗选择结果：wParam = 命令 id（0 表示取消）
#define WM_POPUP_RESULT (WM_APP + 4)

typedef struct {
    DWORD code;
    WCHAR label[48];   // 全名，用于标题
    WCHAR shortName[24]; // 短名，用于滑块
} PopupItem;

void PopupShow(HWND owner, POINT pt,
               const PopupItem *items, int itemCount,
               DWORD curCode, BOOL curOk,
               BOOL autostart);

void PopupDismiss(void);

#ifdef __cplusplus
}
#endif
