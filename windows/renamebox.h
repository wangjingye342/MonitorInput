#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// 弹出重命名小窗。用户点「确定」则把新名字写进 out（最多 cch 个宽字符）并返回 TRUE。
//   title : 标题，例如 L"重命名显示器"
//   hint  : 标题下面的一行灰色说明，可传 NULL
//   init  : 输入框初始内容
BOOL RenameBox(HWND owner, const WCHAR *title, const WCHAR *hint,
               const WCHAR *init, WCHAR *out, int cch);

#ifdef __cplusplus
}
#endif
