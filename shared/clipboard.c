// One clipboard item per connection. The existing authenticated link supplies the
// current peer and shared secret. No clipboard traffic on the UDP control path.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#else
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>
#include "wire.h"
#include "monocypher/monocypher.h"

#ifdef _WIN32
typedef SOCKET Socket;
typedef int AddrLen;
#define BAD_SOCKET INVALID_SOCKET
#define close_socket closesocket
#define WORKER DWORD WINAPI
static SRWLOCK mutex = SRWLOCK_INIT;
static CONDITION_VARIABLE wake = CONDITION_VARIABLE_INIT;
static void acquire(void) { AcquireSRWLockExclusive(&mutex); }
static void release(void) { ReleaseSRWLockExclusive(&mutex); }
static void notify(void) { WakeAllConditionVariable(&wake); }
static void wait_work(void) { SleepConditionVariableSRW(&wake,&mutex,INFINITE,0); }
static uint64_t millis(void) { return GetTickCount64(); }
static int random_nonce(uint8_t *p) {
    return BCryptGenRandom(NULL,p,24,BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0;
}
static int launch(DWORD (WINAPI *fn)(LPVOID)) {
    HANDLE t=CreateThread(NULL,0,fn,NULL,0,NULL);
    if (!t) return 0;
    CloseHandle(t);
    return 1;
}
static int pending(void) {
    int e=WSAGetLastError();
    return e==WSAEWOULDBLOCK || e==WSAEINPROGRESS || e==WSAEINTR;
}
static int prepare(Socket sock) {
    u_long one=1;
    return ioctlsocket(sock,FIONBIO,&one)==0;
}
#else
typedef int Socket;
typedef socklen_t AddrLen;
#define BAD_SOCKET (-1)
#define close_socket close
#define WORKER void *
static pthread_mutex_t mutex=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake=PTHREAD_COND_INITIALIZER;
static void acquire(void) { pthread_mutex_lock(&mutex); }
static void release(void) { pthread_mutex_unlock(&mutex); }
static void notify(void) { pthread_cond_broadcast(&wake); }
static void wait_work(void) { pthread_cond_wait(&wake,&mutex); }
static uint64_t millis(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static int random_nonce(uint8_t *p) { arc4random_buf(p,24); return 1; }
static int launch(void *(*fn)(void *)) {
    pthread_t t;
    if (pthread_create(&t,NULL,fn,NULL)) return 0;
    pthread_detach(t);
    return 1;
}
static int pending(void) {
    return errno==EINTR || errno==EWOULDBLOCK || errno==EAGAIN || errno==EINPROGRESS;
}
static int prepare(Socket sock) {
    int one=1;
    return sock<FD_SETSIZE && fcntl(sock,F_SETFL,O_NONBLOCK)==0 &&
           setsockopt(sock,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one)==0;
}
#endif

typedef struct {
    uint64_t epoch;
    struct sockaddr_in peer;
    size_t limit;
    uint8_t auth[32], data[32];
    MIClipSequence sequence;
    int enabled;
    MIClipReadAny readAny;
    MIClipWriteAny writeAny;
    MIClipReplacement replacement;
} Config;

// Neither I/O nor a call to a native clipboard adapter may hold the mutex.
// macOS adapters can synchronously request work on the main queue.
static Config active;
static MIClipReplacement replacement_check;
void mi_clip_watch_replacement(MIClipReplacement check) {
    acquire();
    replacement_check=check;
    release();
}
static int status, has_work, seen, bind_failed;
static uint64_t latest, write_epoch, committed_sequence;
typedef struct {
    uint8_t digest[16];
    uint64_t until;
    int kind;
} Echo;
static Echo received[6];
static unsigned next_echo;

void mi_clip_binding(char out[33],const char *pin,const char *code) {
    static const char hex[]="0123456789ABCDEF";
    out[0]=0;
    if (!pin || !code || !mi_valid(code)) return;
    if (strcmp(pin,"legacy") && (strlen(pin)!=64 || strspn(pin,"0123456789abcdefABCDEF")!=64)) return;
    char context[96]="MonitorInput/image/consent/v1/";
    strcat(context,pin);
    uint8_t id[16];
    crypto_blake2b_keyed(id,sizeof id,(const uint8_t *)code,20,(uint8_t *)context,strlen(context));
    for (size_t i=0;i<sizeof id;i++) {
        out[2*i]=hex[id[i]>>4];
        out[2*i+1]=hex[id[i]&15];
    }
    out[32]=0;
}
static int valid(const Config *c) {
    acquire();
    int ok=active.sequence && active.epoch==c->epoch;
    release();
    return ok;
}
int mi_clip_status(void) {
    acquire();
    int result=bind_failed ? MI_CLIP_PORT : status;
    release();
    return result;
}
int mi_clip_can_write(void) {
    acquire();
    int ok=active.sequence && write_epoch==active.epoch;
    release();
    return ok;
}
void mi_clip_committed(uint64_t sequence) {
    acquire();
    if (active.sequence && active.epoch==write_epoch) committed_sequence=sequence;
    release();
}
void mi_clip_changed(uint64_t sequence) {
    acquire();
    if (active.sequence && (!seen || latest!=sequence)) {
        latest=sequence;
        seen=has_work=1;
        notify();
    }
    release();
}

// Each accepted transfer gets one token on this machine. The two workers
// can race, so native dispatchers also discard older tokens on the UI thread.
typedef struct {
    uint64_t epoch,token;
    int kind;
} Activity;
static MIClipActivity observer;
static uint64_t last_activity;
void mi_clip_observe(MIClipActivity callback) {
    acquire();
    observer=callback;
    release();
}
uint64_t mi_clip_last_activity(void) {
    acquire();
    uint64_t token=last_activity;
    release();
    return token;
}
static void activity(Activity *a,int phase,int percent,int result) {
    acquire();
    MIClipActivity fn=NULL;
    if (a->epoch==active.epoch && active.sequence &&
        (a->kind==MI_CLIP_IMAGE || a->kind==MI_CLIP_FILES || a->kind==MI_CLIP_TEXT) &&
        (active.enabled&a->kind)) {
        if (!a->token && phase!=MI_CLIP_HIDE) a->token=++last_activity;
        if (a->token && a->token==last_activity) {
            // Keep Settings and the overlay on the same transfer. An older
            // prompt can be cancelled by a new incoming copy as it commits.
            if (phase==MI_CLIP_DONE) status=result;
            fn=observer;
        }
    }
    release();
    if (fn) fn(a->token,phase,a->kind,percent,result);
}
// The adapter calls this synchronously on the sender, never from the UI.
// There is exactly one sender. No other worker touches this read context.
static Activity *preparing;
static const Config *source_config;
static int offer_result;
static uint64_t preparing_sequence;
void mi_clip_rendered(uint64_t expected,uint64_t current) {
    if (!source_config || expected!=preparing_sequence || !current || current==expected) return;
    acquire();
    if (active.epoch==source_config->epoch && seen && latest==expected) {
        latest=current;
        has_work=1;
        notify();
    }
    release();
}
void mi_clip_preparing(uint64_t expected,int kind) {
    if (!preparing || expected!=preparing_sequence || preparing->token) return;
    preparing->kind=kind;
    activity(preparing,MI_CLIP_PREPARING,-1,0);
}
// Only native source callbacks may select these statuses. Keep them out
// of peer replies and never turn a failed read into a delivery notice.
static int local_file_error(int result) {
    return result==MI_CLIP_FILE_UNAVAILABLE ||
           (result>=MI_CLIP_FILE_PERMISSION && result<=MI_CLIP_FILE_REFERENCE);
}
void mi_clip_read_error(uint64_t expected,int result) {
    if (!preparing || !source_config || offer_result || expected!=preparing_sequence ||
        (preparing->kind!=MI_CLIP_IMAGE && preparing->kind!=MI_CLIP_FILES) ||
        !local_file_error(result)) return;
    acquire();
    if (active.epoch==source_config->epoch && latest==expected) offer_result=result;
    release();
}
static void no_delay(Socket sock) {
    // The short authentication tag precedes the payload. Sending it must
    // not make the first bytes wait for a delayed TCP acknowledgement.
    int one=1;
    setsockopt(sock,IPPROTO_TCP,TCP_NODELAY,(const char *)&one,sizeof one);
}
static int ready(Socket sock,int writing,uint64_t deadline,const Config *c) {
    while (valid(c)) {
        uint64_t now=millis();
        if (now>=deadline) break;
        long ms=deadline-now>150 ? 150 : (long)(deadline-now);
        struct timeval wait={0,ms*1000};
        fd_set fds,errors;
        FD_ZERO(&fds);
        FD_ZERO(&errors);
        FD_SET(sock,&fds);
        FD_SET(sock,&errors);
        int k=select((int)sock+1,writing?NULL:&fds,writing?&fds:NULL,&errors,&wait);
        if (k>0) return !FD_ISSET(sock,&errors);
        if (k<0 && !pending()) break;
    }
    return 0;
}
static int transfer_bytes(Socket sock,int sending,uint8_t *p,size_t length,uint64_t deadline,
                          const Config *c,Activity *a) {
    size_t total=length;
    // Large MIF1 batches can take more than 25 seconds on a slow LAN.
    // Give each completed MiB another 25 seconds, with a fixed upper bound.
    uint64_t maximum=millis()+300000;
    size_t checkpoint=0;
    uint64_t next=millis()+40;
    int previous=0;
    while (length && ready(sock,sending,deadline,c)) {
        int size=length>65536 ? 65536 : (int)length;
        int n=sending ? send(sock,(const char *)p,size,0) : recv(sock,(char *)p,size,0);
        if (n<0 && pending()) continue;
        if (n<=0) return 0;
        p+=n;
        length-=n;
        if (a && a->kind==MI_CLIP_FILES && total-length-checkpoint>=1024*1024) {
            checkpoint=total-length;
            deadline=millis()+25000;
            if (deadline>maximum) deadline=maximum;
        }
        if (a && length && millis()>=next) {
            int percent=(int)((total-length)*100ULL/total);
            if (percent>previous) {
                activity(a,sending ? MI_CLIP_SENDING : MI_CLIP_RECEIVING,percent,0);
                previous=percent;
            }
            next=millis()+40;
        }
    }
    return length==0;
}
static int transfer(Socket sock,int sending,uint8_t *p,size_t length,uint64_t deadline,const Config *c) {
    return transfer_bytes(sock,sending,p,length,deadline,c,NULL);
}
static int dial(Socket sock,const Config *c) {
    if (connect(sock,(const struct sockaddr *)&c->peer,sizeof c->peer)==0) return 1;
    if (!pending() || !ready(sock,1,millis()+2500,c)) return 0;
    int error=0;
    AddrLen n=sizeof error;
    return getsockopt(sock,SOL_SOCKET,SO_ERROR,(char *)&error,&n)==0 && error==0;
}
static uint32_t number(const uint8_t *p) {
    uint32_t n;
    memcpy(&n,p,4);
    return ntohl(n);
}
static int image_header(const uint8_t *png,size_t n) {
    if (n<33 || memcmp(png,"\x89PNG\r\n\x1a\n\0\0\0\rIHDR",16)) return 0;
    uint32_t w=number(png+16),h=number(png+20);
    return w && h && w<=16384 && h<=16384 && w*h<=32000000;
}

// Reject invalid UTF-8, surrogate code points, overlong sequences and NUL.
// File names and plain text never include a trailing terminator on the wire.
static int utf8(const uint8_t *p,size_t n) {
    for (size_t i=0;i<n;) {
        unsigned b=p[i++];
        if (!b) return 0;
        if (b<128) continue;
        if (b<0xc2 || b>0xf4) return 0;
        unsigned more=b<0xe0 ? 1 : b<0xf0 ? 2 : 3;
        if (n-i<more || (b==0xe0 && p[i]<0xa0) || (b==0xed && p[i]>0x9f) ||
            (b==0xf0 && p[i]<0x90) || (b==0xf4 && p[i]>0x8f)) return 0;
        for (unsigned j=0;j<more;j++) if ((p[i++]&0xc0)!=0x80) return 0;
    }
    return 1;
}

static int allowed_name(const uint8_t *name,size_t n) {
    if (!n || n>240 || name[n-1]=='.' || name[n-1]==' ' || !utf8(name,n)) return 0;
    for (size_t i=0;i<n;i++) {
        if (name[i]<32 || name[i]==127 || strchr("/\\:*?\"<>|",name[i])) return 0;
    }
    return 1;
}

// MIF1 plaintext: u32 file count, then (u16 UTF-8 leaf name length, u32
// byte length, name, bytes) per file. Integers are big endian. No paths,
// compression, permissions, symlinks or nested archive extraction.
static int valid_files(const uint8_t *p,size_t n) {
    if (n<4) return 0;
    uint32_t count=number(p);
    if (!count || count>32) return 0;
    p+=4;
    n-=4;
    for (uint32_t i=0;i<count;i++) {
        if (n<6) return 0;
        size_t name=(size_t)p[0]*256+p[1],size=number(p+2);
        p+=6;
        n-=6;
        if (name>n || size>n-name || !allowed_name(p,name)) return 0;
        n-=name+size;
        p+=name+size;
    }
    return n==0;
}

static size_t item_limit(const Config *c,int kind) {
    if (kind==MI_CLIP_FILES) return MI_CLIP_AUTO_FILES;
    return kind==MI_CLIP_TEXT ? 1024*1024 : c->limit;
}
static int valid_item(int kind,const uint8_t *data,size_t n) {
    if (!data || !n) return 0;
    switch (kind) {
        case MI_CLIP_IMAGE: return image_header(data,n);
        case MI_CLIP_TEXT: return n<=1024*1024 && utf8(data,n);
        case MI_CLIP_FILES: return valid_files(data,n);
        default: return 0;
    }
}
static int result_for(int kind,int sending) {
    if (kind==MI_CLIP_TEXT) return sending ? MI_CLIP_SENT_TEXT : MI_CLIP_RECEIVED_TEXT;
    if (kind==MI_CLIP_FILES) return sending ? MI_CLIP_SENT_FILES : MI_CLIP_RECEIVED_FILES;
    return sending ? MI_CLIP_SENT : MI_CLIP_RECEIVED;
}

// All messages have a fixed layout with no native structure padding.
// Client: MIC1 (image), MIT1 (text) or MIF1 (files), random challenge (24),
// big-endian payload size (4), MAC (16). The type is authenticated too.
// Server: fresh XChaCha20 nonce (24), decision (1), transcript MAC (16).
// Client: AEAD tag (16), ciphertext. Server: result (1), transcript MAC (16).
// Each MAC covers its own, distinct transcript length. No content leaves the
// client until the peer has authenticated the fresh challenge.
enum { HELLO=32, REQUEST=48, ANSWER=73, RESPONSE=89, RESULT=90, TOTAL=106,
       ACCEPT_ITEM=1, OVER_LIMIT=2, APPLIED=3, SKIPPED=4, NOT_ENABLED=5, STAGED=6, NO_SPACE=7 };
static void sign_prefix(const Config *c,uint8_t *wire,int end) {
    crypto_blake2b_keyed(wire+end,16,c->auth,32,wire,end);
}
static int verify_prefix(const Config *c,const uint8_t *wire,int end) {
    uint8_t proof[16];
    crypto_blake2b_keyed(proof,16,c->auth,32,wire,end);
    return !crypto_verify16(wire+end,proof);
}
static int handshake(Socket sock,const Config *c,uint8_t wire[TOTAL],size_t n) {
    uint32_t size=htonl((uint32_t)n);
    if (!prepare(sock) || !random_nonce(wire+4) || !dial(sock,c)) return MI_CLIP_UNREACHABLE;
    memcpy(wire+28,&size,4);
    sign_prefix(c,wire,HELLO);
    uint64_t end=millis()+4000;
    if (!transfer(sock,1,wire,REQUEST,end,c)) return MI_CLIP_UNREACHABLE;
    if (!transfer(sock,0,wire+REQUEST,RESPONSE-REQUEST,end,c))
        return wire[3]=='2' ? MI_CLIP_UPDATE_REQUIRED : MI_CLIP_UNREACHABLE;
    if (!verify_prefix(c,wire,ANSWER)) return MI_CLIP_UNREACHABLE;
    if (wire[ANSWER-1]==OVER_LIMIT) return MI_CLIP_LIMIT;
    if (wire[ANSWER-1]==NOT_ENABLED) return MI_CLIP_DECLINED;
    if (wire[ANSWER-1]!=ACCEPT_ITEM) return MI_CLIP_UNREACHABLE;
    return 0;
}
static int get_reply(Socket sock,const Config *c,uint8_t wire[TOTAL],int expected,int success) {
    if (!transfer(sock,0,wire+RESPONSE,TOTAL-RESPONSE,millis()+8000,c) ||
        !verify_prefix(c,wire,RESULT)) return MI_CLIP_UNREACHABLE;
    if (wire[RESULT-1]==NO_SPACE) return MI_CLIP_NO_SPACE;
    return wire[RESULT-1]==expected ? success : MI_CLIP_SKIPPED;
}
static int send_reply(Socket sock,const Config *c,uint8_t wire[TOTAL],int result) {
    wire[RESULT-1]=(uint8_t)result;
    sign_prefix(c,wire,RESULT);
    return transfer(sock,1,wire+RESPONSE,TOTAL-RESPONSE,millis()+2000,c);
}
static int upload(Socket sock,const Config *c,uint64_t seq,int kind,uint8_t *payload,size_t n,Activity *a) {
    activity(a,MI_CLIP_SENDING,-1,0);
    no_delay(sock);
    uint8_t wire[TOTAL]="MIC1",tag[16];
    if (kind==MI_CLIP_TEXT) wire[2]='T';
    if (kind==MI_CLIP_FILES) wire[2]='F';
    int result=handshake(sock,c,wire,n);
    if (result) return result;
    crypto_aead_lock(payload,tag,c->data,wire+REQUEST,wire,RESPONSE,payload,n);
    if (!valid(c) || c->sequence()!=seq) return MI_CLIP_SKIPPED;
    uint64_t end=millis()+25000;
    activity(a,MI_CLIP_SENDING,0,0);
    if (!transfer(sock,1,tag,16,end,c) || !transfer_bytes(sock,1,payload,n,end,c,a)) return MI_CLIP_UNREACHABLE;
    activity(a,MI_CLIP_WAITING,-1,0);
    return get_reply(sock,c,wire,APPLIED,result_for(kind,1));
}
// Only the receiver thread can publish authenticated content. The native
// adapter rechecks the sequence while it holds the clipboard open.
static int publish(const Config *c,uint64_t expected,int kind,const uint8_t *payload,size_t n) {
    if (!valid(c) || c->sequence()!=expected) return 0;
    acquire();
    committed_sequence=0;
    write_epoch=c->epoch;
    release();
    int ok=mi_clip_can_write() ? c->writeAny(expected,kind,payload,n) : 0;
    acquire();
    write_epoch=0;
    release();
    return ok;
}

static void suppress_echo(const Config *c,int kind,const uint8_t digest[16]) {
    acquire();
    if (active.epoch==c->epoch) {
        Echo *e=&received[next_echo++ % (sizeof received / sizeof *received)];
        memcpy(e->digest,digest,16);
        e->kind=kind;
        e->until=millis()+3000;
    }
    release();
}

// Some input methods replace a received bitmap with a file reference. Keep
// the authenticated buffer just through the handoff. No history or disk
// cache. A pending new connection, a different clipboard item, disconnect
// or a settings change immediately ends the watch. Never fight in a loop.
static int repair(const Config *c,uint64_t previous,uint64_t current,
                  const uint8_t *payload,size_t n) {
    return c->replacement && previous!=current && valid(c) &&
           c->replacement(previous,current) && publish(c,current,MI_CLIP_IMAGE,payload,n);
}
static void watch_paste(Socket server,const Config *c,uint64_t previous,
                        const uint8_t *payload,size_t n,const uint8_t digest[16],Activity *a) {
    uint64_t deadline=millis()+3000;
    while (valid(c) && millis()<deadline) {
        if (ready(server,0,millis()+70,c) || !valid(c)) return;
        uint64_t current=c->sequence();
        if (current==previous) continue;
        if (repair(c,previous,current,payload,n)) {
            suppress_echo(c,MI_CLIP_IMAGE,digest);
            activity(a,MI_CLIP_DONE,-1,MI_CLIP_RECOVERED);
        } else {
            acquire();
            if (active.epoch==c->epoch && a->token==last_activity && status==MI_CLIP_RECEIVED) status=MI_CLIP_REPLACED;
            release();
            // Another local copy is normal. Retire "ready to paste" without
            // raising an error toast for an intentional change.
            activity(a,MI_CLIP_HIDE,-1,0);
        }
        return;
    }
}

// MIF2 carries an authenticated manifest, an authenticated staging reply,
// then a sequence of authenticated chunks. No advertised length is ever
// used to allocate a file-sized buffer. The two adapters only need to hold
// a handle to the file currently being copied.
enum { MANIFEST_MAX=4+32*(6+240), FILE_CHUNK=1024*1024 };
typedef struct {
    unsigned count;
    uint32_t sizes[32];
    uint64_t total;
} FileList;
typedef struct {
    MIClipFileBegin begin;
    MIClipFileWrite write;
    MIClipFileEnd end;
} FileSink;
static FileSink file_sink;
static MIClipConfirmPrompt prompt;
static uint64_t pending_token;
static int response;
void mi_clip_file_sink(MIClipFileBegin begin,MIClipFileWrite write,MIClipFileEnd end) {
    acquire();
    file_sink=(FileSink){begin,write,end};
    release();
}
void mi_clip_confirm_handler(MIClipConfirmPrompt handler) {
    acquire();
    prompt=handler;
    release();
}
void mi_clip_confirm(uint64_t token,int allow) {
    acquire();
    if (token && pending_token==token && token==last_activity && !response)
        response=allow ? 1 : -1;
    release();
}

static int file_list(FileList *list,const uint8_t *p,size_t n) {
    if (!p || n<4 || n>MANIFEST_MAX) return 0;
    list->count=number(p);
    list->total=0;
    if (!list->count || list->count>32) return 0;
    p+=4;
    n-=4;
    for (unsigned i=0;i<list->count;i++) {
        if (n<6) return 0;
        size_t len=(size_t)p[0]*256+p[1];
        list->sizes[i]=number(p+2);
        list->total+=list->sizes[i];
        if (len>n-6 || !allowed_name(p+6,len)) return 0;
        p+=6+len;
        n-=6+len;
    }
    return n==0;
}

// A choice expires with this particular copy, token and link session. The
// native UI is asynchronous. Never block its thread or hold a clipboard lock.
#ifndef MI_CLIP_CONFIRM_MS
#define MI_CLIP_CONFIRM_MS 30000
#endif
static int approved(const Config *c,uint64_t expected,const FileList *files,Activity *a) {
    acquire();
    MIClipConfirmPrompt handler=prompt;
    int show=handler && a->token && a->token==last_activity &&
             active.epoch==c->epoch && expected==latest;
    if (show) {
        pending_token=a->token;
        response=0;
    }
    release();
    if (!show) return 0;
    uint64_t until=millis()+MI_CLIP_CONFIRM_MS;
    handler(a->token,files->count,files->total);
    for (;;) {
        int current=valid(c) && c->sequence()==expected;
        acquire();
        int stale=!current || millis()>=until || active.epoch!=c->epoch || latest!=expected ||
                  last_activity!=a->token || pending_token!=a->token || handler!=prompt;
        int choice=response;
        if (stale || choice) pending_token=0;
        release();
        if (stale || choice) return !stale && choice>0;
#ifdef _WIN32
        Sleep(50);
#else
        usleep(50000);
#endif
    }
}

// Monocypher incremental AEAD advances the stream on every record. Both
// ends derive the same record ordering and final length from the manifest.
// The handshake is associated data for every record, including the first.
typedef struct {
    const Config *config;
    Socket sock;
    uint64_t seq;
    uint8_t wire[TOTAL];
    crypto_aead_ctx cipher;
    Activity *activity;
} Stream;
static int record_io(Stream *s,int sending,uint8_t *buf,size_t n) {
    uint8_t tag[16];
    uint64_t end=millis()+25000;
    if (sending) crypto_aead_write(&s->cipher,buf,tag,s->wire,RESPONSE,buf,n);
    return transfer(s->sock,sending,tag,sizeof tag,end,s->config) &&
           transfer(s->sock,sending,buf,n,end,s->config) &&
           (sending || !crypto_aead_read(&s->cipher,buf,tag,s->wire,RESPONSE,buf,n));
}
static int still_current(const Stream *s) {
    return valid(s->config) && s->config->sequence()==s->seq;
}
static int stream_body(Stream *s,const FileList *list,void *ctx,MIClipFileRead read_file,
                       MIClipFileWrite write_file) {
    uint8_t *buf=malloc(FILE_CHUNK);
    if (!buf) return MI_CLIP_NO_SPACE;
    uint64_t done=0;
    int sending=read_file!=NULL,previous=0,result=0;
    for (unsigned i=0;i<list->count && !result;i++) {
        for (uint64_t offset=0;offset<list->sizes[i];) {
            size_t n=(size_t)(list->sizes[i]-offset);
            if (n>FILE_CHUNK) n=FILE_CHUNK;
            if (!still_current(s)) { result=MI_CLIP_SKIPPED; break; }
            // A local copy during a slow read or socket wait wins. Do not
            // attribute cancellation to a missing file or a full cache.
            int ok=sending ? read_file(ctx,i,offset,buf,n) : record_io(s,0,buf,n);
            if (!still_current(s)) { result=MI_CLIP_SKIPPED; break; }
            if (ok!=1) {
                result=sending ? MI_CLIP_FILE_UNAVAILABLE : MI_CLIP_UNREACHABLE;
                if (sending && ok<0 && ok>=-MI_CLIP_FILE_REFERENCE && local_file_error(-ok))
                    result=-ok;
                break;
            }
            ok=sending ? record_io(s,1,buf,n) : write_file(ctx,i,offset,buf,n);
            if (ok!=1) {
                result=!still_current(s) ? MI_CLIP_SKIPPED : sending ? MI_CLIP_UNREACHABLE : MI_CLIP_NO_SPACE;
                break;
            }
            offset+=n;
            done+=n;
            int percent=(int)(done*100/list->total);
            if (percent>previous) {
                activity(s->activity,sending ? MI_CLIP_SENDING : MI_CLIP_RECEIVING,percent,0);
                previous=percent;
            }
        }
    }
    crypto_wipe(buf,FILE_CHUNK);
    free(buf);
    return result;
}
static int send_stream(Stream *s,const FileList *list,const uint8_t *manifest,size_t n,
                       void *ctx,MIClipFileRead reader) {
    const Config *c=s->config;
    activity(s->activity,MI_CLIP_SENDING,-1,0);
    no_delay(s->sock);
    memcpy(s->wire,"MIF2",4);
    int result=handshake(s->sock,c,s->wire,n);
    if (result) return result;
    if (!still_current(s)) return MI_CLIP_SKIPPED;
    uint8_t names[MANIFEST_MAX];
    memcpy(names,manifest,n);
    crypto_aead_init_x(&s->cipher,c->data,s->wire+REQUEST);
    int sent=record_io(s,1,names,n);
    crypto_wipe(names,n);
    if (!sent) return MI_CLIP_UNREACHABLE;
    result=get_reply(s->sock,c,s->wire,STAGED,0);
    if (result) return result;
    activity(s->activity,MI_CLIP_SENDING,0,0);
    result=stream_body(s,list,ctx,reader,NULL);
    if (result) return result;
    activity(s->activity,MI_CLIP_WAITING,-1,0);
    return get_reply(s->sock,c,s->wire,APPLIED,MI_CLIP_SENT_FILES);
}
int mi_clip_offer_files(uint64_t expected,const uint8_t *manifest,size_t n,void *ctx,MIClipFileRead reader) {
    const Config *c=source_config;
    if (!c || !preparing || offer_result || expected!=preparing_sequence ||
        !(c->enabled&MI_CLIP_FILES)) return 1;
    mi_clip_preparing(expected,MI_CLIP_FILES);
    FileList list;
    if (!file_list(&list,manifest,n)) { offer_result=MI_CLIP_UNSUPPORTED; return 1; }
    if (list.total>MI_CLIP_MAX_BATCH) { offer_result=MI_CLIP_BATCH_LIMIT; return 1; }
    if (n+list.total<=MI_CLIP_AUTO_FILES) return 0;
    offer_result=MI_CLIP_CANCELLED;
    if (!reader || !valid(c) || c->sequence()!=expected) return 1;
    if (list.total>MI_CLIP_AUTO_FILES && !approved(c,expected,&list,preparing)) return 1;
    Stream stream={.config=c,.seq=expected,.activity=preparing};
    if (!still_current(&stream)) return 1;
    stream.sock=socket(AF_INET,SOCK_STREAM,0);
    offer_result=MI_CLIP_UNREACHABLE;
    if (stream.sock!=BAD_SOCKET) {
        offer_result=send_stream(&stream,&list,manifest,n,ctx,reader);
        close_socket(stream.sock);
        crypto_wipe(&stream,sizeof stream);
    }
    return 1;
}

static void receive_stream(Stream *s,size_t n,FileSink sink) {
    const Config *c=s->config;
    uint8_t names[MANIFEST_MAX];
    FileList list;
    crypto_aead_init_x(&s->cipher,c->data,s->wire+REQUEST);
    int ok=record_io(s,0,names,n) && file_list(&list,names,n) &&
           list.total<=MI_CLIP_MAX_BATCH && list.total+n>MI_CLIP_AUTO_FILES && still_current(s);
    void *ctx=NULL;
    if (ok) {
        acquire();
        committed_sequence=0;
        write_epoch=c->epoch;
        release();
        if (mi_clip_can_write()) ctx=sink.begin(s->seq,names,n);
    }
    crypto_wipe(names,n);
    int result=MI_CLIP_SKIPPED;
    if (ok && still_current(s)) {
        if (!ctx) result=MI_CLIP_NO_SPACE;
        else if (!send_reply(s->sock,c,s->wire,STAGED)) result=MI_CLIP_UNREACHABLE;
        else result=stream_body(s,&list,ctx,NULL,sink.write);
    }
    if (ctx) {
        if (!result && !still_current(s)) result=MI_CLIP_SKIPPED;
        if (!result) activity(s->activity,MI_CLIP_APPLYING,-1,0);
        int committed=sink.end(ctx,!result);
        if (!result) result=committed==1 ? MI_CLIP_RECEIVED_FILES : MI_CLIP_SKIPPED;
    }
    acquire();
    write_epoch=0;
    release();
    activity(s->activity,MI_CLIP_DONE,-1,result);
    send_reply(s->sock,c,s->wire,result==MI_CLIP_RECEIVED_FILES ? APPLIED :
                                  result==MI_CLIP_NO_SPACE ? NO_SPACE : SKIPPED);
}

static void receive_item(Socket server,Socket sock,const Config *c) {
    no_delay(sock);
    uint8_t wire[TOTAL],tag[16];
    uint64_t expected=c->sequence(),started=millis(),end=started+4000;
    if (!transfer(sock,0,wire,REQUEST,end,c) ||
        !verify_prefix(c,wire,HELLO) || !random_nonce(wire+REQUEST)) return;
    int streaming=!memcmp(wire,"MIF2",4);
    int kind=!memcmp(wire,"MIC1",4) ? MI_CLIP_IMAGE : !memcmp(wire,"MIT1",4) ? MI_CLIP_TEXT :
             (streaming || !memcmp(wire,"MIF1",4)) ? MI_CLIP_FILES : 0;
    size_t n=number(wire+28);
    if (!kind || !n) return;
    // Refuse unsupported types and oversized items before allocation or upload.
    acquire();
    FileSink sink=file_sink;
    release();
    int accepted=(c->enabled&kind) && (!streaming || (sink.begin && sink.write && sink.end));
    size_t limit=streaming ? MANIFEST_MAX : item_limit(c,kind);
    int watching=kind==MI_CLIP_IMAGE && c->replacement;
    wire[ANSWER-1]=!accepted ? NOT_ENABLED : n>limit ? OVER_LIMIT : ACCEPT_ITEM;
    sign_prefix(c,wire,ANSWER);
    if (!transfer(sock,1,wire+REQUEST,RESPONSE-REQUEST,end,c) || !accepted) return;
    Activity a={c->epoch,0,kind};
    if (n>limit) {
        activity(&a,MI_CLIP_DONE,-1,MI_CLIP_LIMIT);
        return;
    }
    if (streaming) {
        Stream stream={.config=c,.sock=sock,.seq=expected,.activity=&a};
        memcpy(stream.wire,wire,RESPONSE);
        activity(&a,MI_CLIP_RECEIVING,0,0);
        receive_stream(&stream,n,sink);
        crypto_wipe(&stream,sizeof stream);
        return;
    }
    uint8_t *payload=malloc(n);
    if (!payload) return;
    activity(&a,MI_CLIP_RECEIVING,0,0);
    end=millis()+25000;
    if (transfer(sock,0,tag,16,end,c) && transfer_bytes(sock,0,payload,n,end,c,&a) &&
        !crypto_aead_unlock(payload,tag,c->data,wire+REQUEST,wire,RESPONSE,payload,n)) {
        activity(&a,MI_CLIP_APPLYING,-1,0);
        int ok=0,repaired=0,no_space=0;
        uint64_t written=0;
        uint8_t digest[16];
        if (valid_item(kind,payload,n) && valid(c)) {
            crypto_blake2b_keyed(digest,16,c->auth,32,payload,n);
            ok=publish(c,expected,kind,payload,n);
            if (!ok && watching && millis()-started<3000)
                ok=repaired=repair(c,expected,c->sequence(),payload,n);
            if (ok<0) { no_space=1; ok=0; }
            if (ok) {
                if (watching) {
                    acquire();
                    written=committed_sequence;
                    release();
                    if (!written) written=c->sequence();
                }
                suppress_echo(c,kind,digest);
            }
        }
        int result=repaired ? MI_CLIP_RECOVERED : ok ? result_for(kind,0) :
                   no_space ? MI_CLIP_NO_SPACE : MI_CLIP_SKIPPED;
        activity(&a,MI_CLIP_DONE,-1,result);
        send_reply(sock,c,wire,ok ? APPLIED : no_space ? NO_SPACE : SKIPPED);
        if (ok && !repaired && watching)
            watch_paste(server,c,written,payload,n,digest,&a);
    } else {
        activity(&a,MI_CLIP_DONE,-1,MI_CLIP_UNREACHABLE);
    }
    crypto_wipe(payload,n);
    free(payload);
}

static WORKER sender(void *unused) {
    (void)unused;
    for (;;) {
        acquire();
        while (!has_work) wait_work();
        Config c=active;
        uint64_t seq=latest;
        has_work=0;
        release();
        size_t n=0;
        int kind=0,result=0;
        Activity a={c.epoch,0,0};
        source_config=&c;
        offer_result=0;
        preparing=&a;
        preparing_sequence=seq;
        uint8_t *payload=c.readAny(seq,c.limit,c.enabled,&kind,&n);
        preparing=NULL;
        source_config=NULL;
        a.kind=kind ? kind : a.kind;
        if (offer_result) {
            result=offer_result;
        } else if (n==SIZE_MAX-1) {
            result=MI_CLIP_BATCH_LIMIT;
        } else if (n==SIZE_MAX-2) {
            result=MI_CLIP_FILE_UNAVAILABLE;
        } else if (n==SIZE_MAX) {
            result=MI_CLIP_UNSUPPORTED;
        } else if (n>item_limit(&c,kind)) {
            result=MI_CLIP_LIMIT;
        } else if (payload && (c.enabled&kind) && valid_item(kind,payload,n) && valid(&c) && c.sequence()==seq) {
            // Avoid hashing large outgoing screenshots unless there is a
            // recent receipt of the same kind that could actually echo.
            acquire();
            Echo snapshot[sizeof received/sizeof *received];
            memcpy(snapshot,received,sizeof snapshot);
            release();
            int echo=0,hashed=0;
            uint8_t digest[16];
            uint64_t now=millis();
            for (size_t i=0;i<sizeof snapshot/sizeof *snapshot;i++) {
                if (snapshot[i].kind!=kind || now>=snapshot[i].until) continue;
                if (!hashed) {
                    crypto_blake2b_keyed(digest,16,c.auth,32,payload,n);
                    hashed=1;
                }
                if (!crypto_verify16(snapshot[i].digest,digest)) { echo=1; break; }
            }
            if (!echo) {
                Socket sock=socket(AF_INET,SOCK_STREAM,0);
                result=MI_CLIP_UNREACHABLE;
                if (sock!=BAD_SOCKET) {
                    result=upload(sock,&c,seq,kind,payload,n,&a);
                    close_socket(sock);
                }
            }
        }
        if (result) {
            activity(&a,MI_CLIP_DONE,-1,result);
        } else if (a.token) activity(&a,MI_CLIP_HIDE,-1,0);
        if (payload) {
            if (n<=item_limit(&c,kind)) crypto_wipe(payload,n);
            free(payload);
        }
        crypto_wipe(&c,sizeof c);
    }
    return 0;
}

static Socket start_listener(const Config *c) {
    Socket sock=socket(AF_INET,SOCK_STREAM,0);
    if (sock==BAD_SOCKET) return BAD_SOCKET;
    struct sockaddr_in local=c->peer;
    local.sin_addr.s_addr=htonl(INADDR_ANY);
#ifdef MI_CLIP_TEST_PORT
    // Allow two isolated test instances with different loopback ports.
    local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    local.sin_port=htons(MI_CLIP_TEST_PORT);
#endif
    int one=1;
#ifdef _WIN32
    setsockopt(sock,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(char *)&one,sizeof one);
#else
    setsockopt(sock,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
#endif
    if (!prepare(sock) || bind(sock,(struct sockaddr *)&local,sizeof local) || listen(sock,3)) {
        close_socket(sock);
        return BAD_SOCKET;
    }
    return sock;
}
static WORKER listener(void *unused) {
    (void)unused;
    for (;;) {
        acquire();
        while (!active.sequence) wait_work();
        Config c=active;
        release();
        Socket server=start_listener(&c);
        acquire();
        if (active.epoch==c.epoch) bind_failed=server==BAD_SOCKET;
        release();
        if (server==BAD_SOCKET) {
#ifdef _WIN32
            Sleep(1500);
#else
            usleep(1500000);
#endif
        } else {
            for (;;) {
                // Toggling another type must not tear down the listening
                // socket while a new copy is connecting to the same port.
                acquire();
                int keep=active.sequence && active.peer.sin_port==c.peer.sin_port;
                if (keep && c.epoch!=active.epoch) c=active;
                release();
                if (!keep) break;
                if (!ready(server,0,millis()+1000,&c) || !valid(&c)) continue;
                struct sockaddr_in from;
                AddrLen len=sizeof from;
                Socket sock=accept(server,(struct sockaddr *)&from,&len);
                if (sock==BAD_SOCKET) continue;
                if (from.sin_addr.s_addr==c.peer.sin_addr.s_addr && valid(&c) && prepare(sock))
                    receive_item(server,sock,&c);
                close_socket(sock);
            }
            close_socket(server);
        }
        crypto_wipe(&c,sizeof c);
    }
    return 0;
}

static int workers(void) {
    static int sending,listening;
#ifdef _WIN32
    static int started;
    WSADATA wsa;
    if (!started) started=WSAStartup(MAKEWORD(2,2),&wsa)==0;
    if (!started) return 0;
#endif
    if (!sending) sending=launch(sender);
    if (!listening) listening=launch(listener);
    return sending && listening;
}
static void reset(void) {
    uint64_t next=active.epoch+1;
    crypto_wipe(&active,sizeof active);
    active.epoch=next;
    pending_token=0;
    has_work=seen=bind_failed=0;
    next_echo=write_epoch=committed_sequence=0;
    crypto_wipe(received,sizeof received);
    status=MI_CLIP_OFF;
}
void mi_clip_disable(void) {
    acquire();
    if (active.sequence || status!=MI_CLIP_OFF) reset();
    release();
}
void mi_clip_configure_content(const char *code,const char *ip,int port,int limitMB,int enabled,
                               MIClipSequence sequence,MIClipReadAny readAny,MIClipWriteAny writeAny) {
    struct sockaddr_in peer={0};
    peer.sin_family=AF_INET;
    peer.sin_port=htons((uint16_t)port);
    if (!code || !mi_valid(code) || !ip || inet_pton(AF_INET,ip,&peer.sin_addr)!=1 ||
        !peer.sin_addr.s_addr || port<=0 || port>65535 ||
        (limitMB!=10 && limitMB!=30 && limitMB!=50) || !sequence || !readAny || !writeAny ||
        !enabled || (enabled&~(MI_CLIP_IMAGE|MI_CLIP_TEXT|MI_CLIP_FILES))) {
        mi_clip_disable();
        return;
    }
    // Preserve the v2.4 key derivation and MIC1 image interoperability.
    static const uint8_t context[]="MonitorInput/image/v1";
    uint8_t keys[64];
    crypto_blake2b_keyed(keys,sizeof keys,(const uint8_t *)code,20,context,sizeof context-1);
    size_t limit=(size_t)limitMB*1024*1024;
    acquire();
    if (active.enabled!=enabled || active.sequence!=sequence || active.readAny!=readAny || active.writeAny!=writeAny ||
        active.peer.sin_port!=peer.sin_port || active.peer.sin_addr.s_addr!=peer.sin_addr.s_addr ||
        active.limit!=limit || active.replacement!=replacement_check || crypto_verify32(active.auth,keys)!=0) {
        reset();
        if (workers()) {
            active.peer=peer;
            active.limit=limit;
            active.sequence=sequence;
            active.enabled=enabled;
            active.readAny=readAny;
            active.writeAny=writeAny;
            active.replacement=replacement_check;
            memcpy(active.auth,keys,32);
            memcpy(active.data,keys+32,32);
            status=MI_CLIP_READY;
            notify();
        } else status=MI_CLIP_PORT;
    }
    release();
    crypto_wipe(keys,sizeof keys);
}
