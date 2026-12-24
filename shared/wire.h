#pragma once
#include "pair.h"
#include "clipboard.h"
#ifdef __APPLE__
#include "clip_png.h"
#endif
// All strings are UTF-8. Output buffers are MI_CAP bytes (21 for a new code).
#define MI_CAP 768
int mi_generate(char *code);
int mi_valid(const char *code);
int mi_pack(const char *code,const char *screen,const char *body,char *output);
int mi_unpack(const char *code,const char *screen,const char *packet,char *body);
#if defined(__APPLE__) && defined(__OBJC__)
#include "../macos/Sources/HDR.h"
#endif
