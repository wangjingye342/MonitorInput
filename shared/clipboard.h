#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// One active item at a time, with independent opt-in on each endpoint.
// readAny returns malloc-owned bytes on the sender thread. NULL with length
// 0 means ignore, SIZE_MAX means unsupported, > limit means over the cap.
enum { MI_CLIP_IMAGE=1, MI_CLIP_TEXT=2, MI_CLIP_FILES=4 };
typedef uint64_t (*MIClipSequence)(void);
typedef unsigned char *(*MIClipReadAny)(uint64_t expected,size_t limit,int enabled,int *kind,size_t *length);
typedef int (*MIClipWriteAny)(uint64_t expected,int kind,const unsigned char *data,size_t length);
void mi_clip_configure_content(const char *code,const char *ip,int port,int limitMB,int enabled,
                               MIClipSequence sequence,MIClipReadAny readAny,MIClipWriteAny writeAny);
// Optional native handler for a competing sync service that publishes an
// image as a file list, either during transfer or shortly after a paste.
typedef int (*MIClipReplacement)(uint64_t previous,uint64_t current);
void mi_clip_watch_replacement(MIClipReplacement check);
// Progress contains no clipboard bytes, filenames or addresses. The observer
// runs on a worker thread. Dispatch UI work asynchronously and ignore late
// updates for older tokens. Only DONE carries a result from mi_clip_status.
enum { MI_CLIP_PREPARING=1, MI_CLIP_SENDING, MI_CLIP_RECEIVING, MI_CLIP_APPLYING,
       MI_CLIP_WAITING, MI_CLIP_DONE, MI_CLIP_HIDE };
typedef void (*MIClipActivity)(uint64_t token,int phase,int kind,int percent,int result);
void mi_clip_observe(MIClipActivity callback);
uint64_t mi_clip_last_activity(void);
// A read adapter calls this once it has classified an eligible item.
void mi_clip_preparing(uint64_t expected,int kind);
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
       MI_CLIP_RECOVERED, MI_CLIP_REPLACED, MI_CLIP_SENT_TEXT,
       MI_CLIP_RECEIVED_TEXT, MI_CLIP_SENT_FILES, MI_CLIP_RECEIVED_FILES,
       MI_CLIP_UNSUPPORTED, MI_CLIP_DECLINED };
int mi_clip_status(void);
#ifdef __cplusplus
}
#endif
