#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// 设置窗口的行模型。数据由调用方（tray.c）填，这里只负责画和派发点击。
enum {
    SR_GROUP,    // 分组小标题
    SR_ROW,      // 普通行：左标签 + 右侧灰值
    SR_SWITCH,   // 开关行
    SR_SEP       // 分隔线
};

// 设置窗口的标签页（与 macOS 端保持一致）
enum {
    STAB_DISPLAY = 0,  // 显示器
    STAB_LINK    = 1,  // 局域网联动
    STAB_GENERAL = 2   // 通用与诊断
};

typedef struct {
    int   tab;           // 所属标签页：STAB_DISPLAY / STAB_LINK / STAB_GENERAL
    int   kind;
    int   id;            // 点击时回传的动作 id
    int   index;         // 附带索引（哪台显示器 / 哪一路输入）
    WCHAR label[64];
    WCHAR value[72];
    BOOL  on;            // SR_SWITCH 用
    BOOL  enabled;
    BOOL  primary;
} SetRow;

typedef void (*SetActionFn)(int id, int index);

// 打开（或重建）设置窗口。rows 会被拷进内部缓冲，调用方不用保活
void SettingsShow(HWND owner, const SetRow *rows, int n, SetActionFn fn, BOOL openLink);
// 状态变了以后原地刷新（窗口位置不动）
void SettingsUpdate(const SetRow *rows, int n);
void SettingsDismiss(void);
BOOL SettingsIsOpen(void);
BOOL SettingsLinkVisible(void);

// 通用单选列表：返回选中的下标，取消返回 -1
int PickBox(HWND owner, const WCHAR *title, const WCHAR *const *items, int n, int sel);

#ifdef __cplusplus
}
#endif
