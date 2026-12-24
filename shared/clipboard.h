#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// App lifetime callbacks, invoked on background threads. The reader returns
// malloc-owned PNG bytes. NULL = ignore (length > limit = too large).
typedef uint64_t (*MIClipSequence)(void);
typedef unsigned char *(*MIClipRead)(uint64_t expected,size_t limit,size_t *length);
typedef int (*MIClipWrite)(uint64_t expected,const unsigned char *png,size_t length);
void mi_clip_configure(const char *code,const char *ip,int port,int limitMB,
                       MIClipSequence sequence,MIClipRead readPNG,MIClipWrite writePNG);
// Optional native handler for a competing sync service that publishes an
// image as a file list, either during transfer or shortly after a paste.
typedef int (*MIClipReplacement)(uint64_t previous,uint64_t current);
void mi_clip_watch_replacement(MIClipReplacement check);
void mi_clip_disable(void);
void mi_clip_changed(uint64_t sequence);
// Check at commit time, including on the main thread after dispatch.
int mi_clip_can_write(void);
// Optional exact sequence sampled before releasing the native clipboard lock.
void mi_clip_committed(uint64_t sequence);
// Stable identifier of the currently authorized relationship, or empty string.
void mi_clip_binding(char out[33],const char *pin,const char *code);
enum { MI_CLIP_OFF, MI_CLIP_READY, MI_CLIP_SENT, MI_CLIP_RECEIVED,
       MI_CLIP_LIMIT, MI_CLIP_UNREACHABLE, MI_CLIP_PORT, MI_CLIP_SKIPPED,
       MI_CLIP_RECOVERED, MI_CLIP_REPLACED };
int mi_clip_status(void);
#ifdef __cplusplus
}
#endif
