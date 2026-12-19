#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// 弹窗选择结果：wParam = 命令 id（0 表示取消）
//   ID_INPUT_BASE  + n  → 第 n 个输入源
//   ID_MON_BASE    + n  → 第 n 台显示器
//   ID_RENAME_BASE + n  → 给第 n 个输入源改名（右键端口 / 改名模式）
#define WM_POPUP_RESULT (WM_APP + 4)

#define ID_INPUT_BASE   1000
#define ID_MON_BASE     3000
#define ID_RENAME_BASE  4000

#define ID_LINK_SETTINGS 2012
#define ID_EXIT       2005
#define ID_RESTORE    2006   // 把之前摘掉的屏幕恢复回来
#define ID_EDITCFG    2007   // 打开 inputs.ini 编辑
#define ID_RENAME_MON 2008   // 给当前显示器改名
#define ID_RENAME_IN  2009   // 进入"选择要改名的端口"模式
#define ID_UPDATE     2010   // 打开下载页
#define ID_SETTINGS   2011   // 打开设置窗口

typedef struct {
    DWORD code;
    WCHAR label[48];     // 全名，用于标题
    WCHAR shortName[24]; // 短名，用于输入源按钮
} PopupItem;

// mons 为多显示器列表（monCount > 1 时面板上会多出一行显示器选择）
// selfCode  = 本机接的端口，本机标记；0 = 未知
// peerCode  = 局域网里配对设备的端口，在按钮上标记对端；0 = 未知
void PopupShow(HWND owner, POINT pt,
               const PopupItem *mons, int monCount, int monSel,
               const PopupItem *items, int itemCount,
               DWORD curCode, BOOL curOk,
               BOOL restorePending,
               DWORD selfCode, DWORD peerCode, BOOL shared, BOOL online);

void PopupDismiss(void);
BOOL PopupIsOpen(void);

// 供其它自绘窗口复用同一套配色
typedef struct {
    BOOL     dark;
    COLORREF panel, border, textMain, textSub, accent, onAccent;
    COLORREF field, fieldBorder;
} UiTheme;

void PopupGetTheme(UiTheme *t);

#ifdef __cplusplus
}
#endif
