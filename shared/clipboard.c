// One image per connection. The existing authenticated link supplies the
// current peer and shared secret. No clipboard traffic on the UDP control path.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#else
#include <arpa/inet.h>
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
    MIClipRead readPNG;
    MIClipWrite writePNG;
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
static uint8_t incoming[16];
static uint64_t echo_until;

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
static void report(const Config *c,int result) {
    acquire();
    if (active.epoch==c->epoch) status=result;
    release();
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
static int transfer(Socket sock,int sending,uint8_t *p,size_t length,uint64_t deadline,const Config *c) {
    while (length && ready(sock,sending,deadline,c)) {
        int size=length>65536 ? 65536 : (int)length;
        int n=sending ? send(sock,(const char *)p,size,0) : recv(sock,(char *)p,size,0);
        if (n<0 && pending()) continue;
        if (n<=0) return 0;
        p+=n;
        length-=n;
    }
    return length==0;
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

// All messages have a fixed layout with no native structure padding.
// Client: MIC1, random challenge (24), big-endian PNG size (4), MAC (16).
// Server: fresh XChaCha20 nonce (24), decision (1), transcript MAC (16).
// Client: AEAD tag (16), ciphertext. Server: result (1), transcript MAC (16).
// Each MAC covers its own, distinct transcript length. No image leaves the
// client until the peer has authenticated the fresh challenge.
enum { HELLO=32, REQUEST=48, ANSWER=73, RESPONSE=89, RESULT=90, TOTAL=106,
       ACCEPT_IMAGE=1, OVER_LIMIT=2, APPLIED=3, SKIPPED=4 };
static void sign_prefix(const Config *c,uint8_t *wire,int end) {
    crypto_blake2b_keyed(wire+end,16,c->auth,32,wire,end);
}
static int verify_prefix(const Config *c,const uint8_t *wire,int end) {
    uint8_t proof[16];
    crypto_blake2b_keyed(proof,16,c->auth,32,wire,end);
    return !crypto_verify16(wire+end,proof);
}
static int upload(Socket sock,const Config *c,uint64_t seq,uint8_t *png,size_t n) {
    uint8_t wire[TOTAL]="MIC1",tag[16];
    uint32_t size=htonl((uint32_t)n);
    if (!prepare(sock) || !random_nonce(wire+4) || !dial(sock,c)) return MI_CLIP_UNREACHABLE;
    memcpy(wire+28,&size,4);
    sign_prefix(c,wire,HELLO);
    uint64_t end=millis()+4000;
    if (!transfer(sock,1,wire,REQUEST,end,c) ||
        !transfer(sock,0,wire+REQUEST,RESPONSE-REQUEST,end,c) ||
        !verify_prefix(c,wire,ANSWER)) return MI_CLIP_UNREACHABLE;
    if (wire[ANSWER-1]==OVER_LIMIT) return MI_CLIP_LIMIT;
    if (wire[ANSWER-1]!=ACCEPT_IMAGE) return MI_CLIP_UNREACHABLE;
    crypto_aead_lock(png,tag,c->data,wire+REQUEST,wire,RESPONSE,png,n);
    if (!valid(c) || c->sequence()!=seq) return MI_CLIP_SKIPPED;
    end=millis()+25000;
    if (!transfer(sock,1,tag,16,end,c) || !transfer(sock,1,png,n,end,c) ||
        !transfer(sock,0,wire+RESPONSE,TOTAL-RESPONSE,millis()+8000,c) ||
        !verify_prefix(c,wire,RESULT)) return MI_CLIP_UNREACHABLE;
    return wire[RESULT-1]==APPLIED ? MI_CLIP_SENT : MI_CLIP_SKIPPED;
}
// Only the receiver thread can publish authenticated images. The native
// adapter rechecks the sequence while it holds the clipboard open.
static int publish(const Config *c,uint64_t expected,const uint8_t *png,size_t n) {
    if (!valid(c) || c->sequence()!=expected) return 0;
    acquire();
    committed_sequence=0;
    write_epoch=c->epoch;
    release();
    int ok=mi_clip_can_write() && c->writePNG(expected,png,n);
    acquire();
    write_epoch=0;
    release();
    return ok;
}

static void suppress_echo(const Config *c,const uint8_t digest[16]) {
    acquire();
    if (active.epoch==c->epoch) {
        memcpy(incoming,digest,16);
        echo_until=millis()+1500;
    }
    release();
}

// Some input methods replace a received bitmap with a file reference. Keep
// the authenticated buffer just through the handoff. No history or disk
// cache. A pending new connection, a different clipboard item, disconnect
// or a settings change immediately ends the watch. Never fight in a loop.
static int repair(const Config *c,uint64_t previous,uint64_t current,
                  const uint8_t *png,size_t n) {
    return c->replacement && previous!=current && valid(c) &&
           c->replacement(previous,current) && publish(c,current,png,n);
}
static void watch_paste(Socket server,const Config *c,uint64_t previous,
                        const uint8_t *png,size_t n,const uint8_t digest[16]) {
    uint64_t deadline=millis()+3000;
    while (valid(c) && millis()<deadline) {
        if (ready(server,0,millis()+70,c) || !valid(c)) return;
        uint64_t current=c->sequence();
        if (current==previous) continue;
        if (repair(c,previous,current,png,n)) {
            suppress_echo(c,digest);
            report(c,MI_CLIP_RECOVERED);
        } else {
            acquire();
            if (active.epoch==c->epoch && status==MI_CLIP_RECEIVED) status=MI_CLIP_REPLACED;
            release();
        }
        return;
    }
}

static void receive_image(Socket server,Socket sock,const Config *c) {
    uint8_t wire[TOTAL],tag[16];
    uint64_t expected=c->sequence(),started=millis(),end=started+4000;
    if (!transfer(sock,0,wire,REQUEST,end,c) ||
        memcmp(wire,"MIC1",4) || !verify_prefix(c,wire,HELLO) ||
        !random_nonce(wire+REQUEST)) return;
    size_t n=number(wire+28);
    if (n<33) return;
    wire[ANSWER-1]=n>c->limit ? OVER_LIMIT : ACCEPT_IMAGE;
    sign_prefix(c,wire,ANSWER);
    if (!transfer(sock,1,wire+REQUEST,RESPONSE-REQUEST,end,c)) return;
    if (n>c->limit) { report(c,MI_CLIP_LIMIT); return; }
    uint8_t *png=malloc(n);
    if (!png) return;
    end=millis()+25000;
    if (transfer(sock,0,tag,16,end,c) && transfer(sock,0,png,n,end,c) &&
        !crypto_aead_unlock(png,tag,c->data,wire+REQUEST,wire,RESPONSE,png,n)) {
        int ok=0,repaired=0;
        uint64_t written=0;
        uint8_t digest[16];
        if (image_header(png,n) && valid(c)) {
            crypto_blake2b(digest,16,png,n);
            ok=publish(c,expected,png,n);
            if (!ok && c->replacement && millis()-started<3000)
                ok=repaired=repair(c,expected,c->sequence(),png,n);
            if (ok) {
                if (c->replacement) {
                    acquire();
                    written=committed_sequence;
                    release();
                    if (!written) written=c->sequence();
                }
                suppress_echo(c,digest);
            }
        }
        report(c,repaired ? MI_CLIP_RECOVERED : ok ? MI_CLIP_RECEIVED : MI_CLIP_SKIPPED);
        wire[RESULT-1]=ok ? APPLIED : SKIPPED;
        sign_prefix(c,wire,RESULT);
        transfer(sock,1,wire+RESPONSE,TOTAL-RESPONSE,millis()+2000,c);
        if (ok && !repaired && c->replacement)
            watch_paste(server,c,written,png,n,digest);
    }
    crypto_wipe(png,n);
    free(png);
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
        uint8_t *png=c.readPNG(seq,c.limit,&n);
        if (n>c.limit) {
            report(&c,MI_CLIP_LIMIT);
        } else if (png && image_header(png,n) && valid(&c) && c.sequence()==seq) {
            uint8_t digest[16];
            crypto_blake2b(digest,16,png,n);
            acquire();
            int echo=millis()<echo_until && !crypto_verify16(digest,incoming);
            release();
            if (!echo) {
                Socket sock=socket(AF_INET,SOCK_STREAM,0);
                int result=MI_CLIP_UNREACHABLE;
                if (sock!=BAD_SOCKET) {
                    result=upload(sock,&c,seq,png,n);
                    close_socket(sock);
                }
                report(&c,result);
            }
        }
        if (png) {
            crypto_wipe(png,n);
            free(png);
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
            while (valid(&c)) {
                if (!ready(server,0,millis()+1000,&c)) continue;
                struct sockaddr_in from;
                AddrLen len=sizeof from;
                Socket sock=accept(server,(struct sockaddr *)&from,&len);
                if (sock==BAD_SOCKET) continue;
                if (from.sin_addr.s_addr==c.peer.sin_addr.s_addr && valid(&c) && prepare(sock))
                    receive_image(server,sock,&c);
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
    has_work=seen=bind_failed=0;
    echo_until=write_epoch=0;
    crypto_wipe(incoming,sizeof incoming);
    status=MI_CLIP_OFF;
}
void mi_clip_disable(void) {
    acquire();
    if (active.sequence || status!=MI_CLIP_OFF) reset();
    release();
}
void mi_clip_configure(const char *code,const char *ip,int port,int limitMB,
                       MIClipSequence sequence,MIClipRead readPNG,MIClipWrite writePNG) {
    struct sockaddr_in peer={0};
    peer.sin_family=AF_INET;
    peer.sin_port=htons((uint16_t)port);
    if (!code || !mi_valid(code) || !ip || inet_pton(AF_INET,ip,&peer.sin_addr)!=1 ||
        !peer.sin_addr.s_addr || port<=0 || port>65535 ||
        (limitMB!=10 && limitMB!=30 && limitMB!=50) || !sequence || !readPNG || !writePNG) {
        mi_clip_disable();
        return;
    }
    static const uint8_t context[]="MonitorInput/image/v1";
    uint8_t keys[64];
    crypto_blake2b_keyed(keys,sizeof keys,(const uint8_t *)code,20,context,sizeof context-1);
    size_t limit=(size_t)limitMB*1024*1024;
    acquire();
    if (active.sequence!=sequence || active.readPNG!=readPNG || active.writePNG!=writePNG ||
        active.peer.sin_port!=peer.sin_port || active.peer.sin_addr.s_addr!=peer.sin_addr.s_addr ||
        active.limit!=limit || active.replacement!=replacement_check || crypto_verify32(active.auth,keys)!=0) {
        reset();
        if (workers()) {
            active.peer=peer;
            active.limit=limit;
            active.sequence=sequence;
            active.readPNG=readPNG;
            active.writePNG=writePNG;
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
