#pragma once
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
BOOL ImageClip_Init(HWND hwnd);
void ImageClip_Close(void);
uint64_t ImageClip_Sequence(void);
// Worker callbacks. The caller frees the returned PNG with free().
unsigned char *ImageClip_Read(uint64_t expected,size_t limit,size_t *length);
int ImageClip_Write(uint64_t expected,const unsigned char *png,size_t length);
#ifdef __cplusplus
}
#endif
