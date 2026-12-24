#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// One active item at a time, with independent opt-in on each endpoint.
// readAny returns malloc-owned bytes on the sender thread. NULL with length
// 0 means ignore, SIZE_MAX unsupported, SIZE_MAX-1 batch too large,
// SIZE_MAX-2 unavailable file. writeAny returns 1 on commit, 0 on
// failure, -1 if the receiving cache cannot accommodate the batch.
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
// Sender-only, synchronous with readAny. Report a local MI_CLIP_FILE_*
// error for the current image or file copy, then return NULL/zero length.
void mi_clip_read_error(uint64_t expected,int result);
// File sizes exclude the leaf names and protocol headers. The ordinary
// MIF1 path remains compatible with 2.5. Larger transfers use bounded I/O.
#define MI_CLIP_AUTO_FILES (50u*1024u*1024u)
#define MI_CLIP_MAX_BATCH (2u*1024u*1024u*1024u)
// Return 1 on success, 0 on generic failure or a negative MI_CLIP_FILE_*
// error. Specific source diagnostics stay on the sender.
typedef int (*MIClipFileRead)(void *ctx,unsigned index,uint64_t offset,unsigned char *out,size_t length);
typedef void *(*MIClipFileBegin)(uint64_t expected,const unsigned char *manifest,size_t n);
typedef int (*MIClipFileWrite)(void *ctx,unsigned index,uint64_t offset,const unsigned char *data,size_t length);
typedef int (*MIClipFileEnd)(void *ctx,int commit);
// Register once before configure_content. A successful begin always gets
// exactly one end, including commit=0 on disconnect, cancellation or error.
void mi_clip_file_sink(MIClipFileBegin begin,MIClipFileWrite write,MIClipFileEnd end);
typedef void (*MIClipConfirmPrompt)(uint64_t token,unsigned count,uint64_t bytes);
void mi_clip_confirm_handler(MIClipConfirmPrompt prompt);
void mi_clip_confirm(uint64_t token,int allow);
// Call synchronously from readAny after inspecting metadata, without
// holding the clipboard. Big-endian u32 count, repeated (u16 name length,
// u32 file size, UTF-8 leaf name). Return 0 to continue with a regular
// MIF1 payload, 1 if handled (return NULL and zero length from readAny).
int mi_clip_offer_files(uint64_t expected,const unsigned char *manifest,size_t n,
                        void *ctx,MIClipFileRead reader);
void mi_clip_disable(void);
void mi_clip_changed(uint64_t sequence);
// Sender-only retry for an item rendered lazily by the same local owner.
void mi_clip_rendered(uint64_t expected,uint64_t current);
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
       MI_CLIP_UNSUPPORTED, MI_CLIP_DECLINED, MI_CLIP_CANCELLED,
       MI_CLIP_NO_SPACE, MI_CLIP_UPDATE_REQUIRED, MI_CLIP_FILE_UNAVAILABLE,
       MI_CLIP_BATCH_LIMIT, MI_CLIP_FILE_PERMISSION, MI_CLIP_FILE_OFFLINE,
       MI_CLIP_FILE_MISSING, MI_CLIP_FILE_CHANGED, MI_CLIP_FILE_KIND,
       MI_CLIP_FILE_REFERENCE };
int mi_clip_status(void);
#ifdef __cplusplus
}
#endif
