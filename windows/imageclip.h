#pragma once
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
BOOL ImageClip_Init(HWND hwnd);
void ImageClip_Close(void);
// Queue a background pass over expired local file batches.
void ImageClip_Cleanup(void);
uint64_t ImageClip_Sequence(void);
// Worker callbacks. The caller owns the returned bytes and calls free().
unsigned char *ImageClip_ReadAny(uint64_t expected,size_t limit,int enabled,int *kind,size_t *length);
int ImageClip_WriteAny(uint64_t expected,int kind,const unsigned char *data,size_t length);
// Image-only compatibility callbacks.
unsigned char *ImageClip_Read(uint64_t expected,size_t limit,size_t *length);
int ImageClip_Write(uint64_t expected,const unsigned char *png,size_t length);
#ifdef __cplusplus
}
#endif
