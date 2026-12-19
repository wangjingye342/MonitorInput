// Short-lived pairing for two devices sharing one explicitly selected display.
// Transport and user approval are separate: a datagram can never approve locally.
#include "pair.h"
#include "monocypher/monocypher.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

struct MIPair {
    int state;
    double expiry;
    char screen[8], peer[16], words[96], key[21];
    uint8_t sk[32], pk[32], commit[32], remote[32], proof[32];
    char packet[180], target[16];
};

MIPair *mi_pair_new(void) { return calloc(1, sizeof(MIPair)); }
void mi_pair_reset(MIPair *p) { if(p) crypto_wipe(p,sizeof *p); }
void mi_pair_free(MIPair *p) { mi_pair_reset(p); free(p); }
int mi_pair_state(const MIPair *p) { return p ? p->state : MI_IDLE; }
const char *mi_pair_peer(const MIPair *p) { return p->peer; }
const char *mi_pair_words(const MIPair *p) { return p->words; }
const char *mi_pair_key(const MIPair *p) { return p->state==MI_DONE ? p->key : NULL; }
const char *mi_pair_packet(const MIPair *p) { return p->packet; }
const char *mi_pair_target(const MIPair *p) { return p->target; }

static const char digits[]="0123456789ABCDEF";
static void encode(char *out,const uint8_t *in,int n) {
    for(int i=0;i<n;i++) { *out++=digits[in[i]>>4]; *out++=digits[in[i]&15]; }
    *out=0;
}
static int decode(uint8_t *out,const char *s,int n) {
    for(int i=0;i<n;i++) {
        const char *h=strchr(digits,*s++), *l=strchr(digits,*s++);
        if(!h || !l || !*h || !*l) return 0;
        out[i]=(uint8_t)((h-digits)*16+(l-digits));
    }
    return 1;
}
static int valid(const char *screen) {
    return screen && strlen(screen)==7 && strspn(screen,"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==7;
}
static int begin(MIPair *p,const char *screen,double now,int state) {
    if(!p || !valid(screen)) return 0;
    mi_pair_reset(p);
#ifdef _WIN32
    if(BCryptGenRandom(NULL,p->sk,32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return 0;
#else
    arc4random_buf(p->sk,32);
#endif
    crypto_x25519_public_key(p->pk,p->sk);
    crypto_blake2b(p->commit,32,p->pk,32);
    strcpy(p->screen,screen);
    p->state=state;
    p->expiry=now+(state==MI_SEARCH ? 45 : 12);
    return 1;
}

// Bind both public keys and the display to the session. Disjoint output bytes
// supply the saved v2 credential, comparison words and directional MAC key.
static int derive(MIPair *p,const uint8_t other[32]) {
    static const char *const words[]={
        "松林","海湾","月亮","风筝","沙丘","白云","星河","山谷",
        "雨滴","竹林","小岛","灯塔","秋叶","珊瑚","溪流","雪山",
        "小鹿","海豚","熊猫","松鼠","海鸥","蝴蝶","白鲸","水母",
        "蜂鸟","绵羊","河马","白兔","海豹","狐狸","水獭","金鱼",
        "青柠","橙子","苹果","西瓜","樱桃","菠萝","蓝莓","葡萄",
        "咖啡","牛奶","蛋糕","面包","蜂蜜","冰糖","桃子","奶酪",
        "吉他","帆船","气球","相机","火车","单车","钢琴","雨伞",
        "邮票","铃铛","木马","画笔","积木","书本","闹钟","风车"
    };
    _Static_assert(sizeof words / sizeof *words == 64,"word list");
    uint8_t input[107], material[64], zero[32]={0};
    int order=memcmp(p->pk,other,32);
    if(!order) return 0;
    crypto_x25519(input,p->sk,other);
    if(!crypto_verify32(input,zero)) return 0;
    memcpy(input+32,order<0?p->pk:other,32);
    memcpy(input+64,order<0?other:p->pk,32);
    memcpy(input+96,"MIP1",4);
    memcpy(input+100,p->screen,7);
    crypto_blake2b(material,64,input,sizeof input);
    crypto_wipe(input,sizeof input);
    memcpy(p->remote,other,32);
    memcpy(p->proof,material,32);
    encode(p->key,material+32,10);
    snprintf(p->words,sizeof p->words,"%s · %s · %s · %s · %s",
        words[material[42]&63],words[material[43]&63],words[material[44]&63],
        words[material[45]&63],words[material[46]&63]);
    crypto_wipe(material,sizeof material);
    return 1;
}
static void tag(const MIPair *p,char type,const uint8_t sender[32],uint8_t out[16]) {
    uint8_t data[33];
    data[0]=(uint8_t)type;
    memcpy(data+1,sender,32);
    crypto_blake2b_keyed(out,16,p->proof,32,data,sizeof data);
}
static int emit(MIPair *p,char type) {
    char pub[65], extra[65]="";
    encode(pub,type=='F'?p->commit:p->pk,32);
    if(type=='R') encode(extra,p->remote,32); // original commitment
    else if(type!='F') {
        uint8_t mac[16];
        tag(p,type,p->pk,mac);
        encode(extra,mac,16);
    }
    snprintf(p->packet,sizeof p->packet,"MIP1 %s %c %s%s%s",p->screen,type,pub,*extra?" ":"",extra);
    strcpy(p->target,type=='F'?"":p->peer);
    return 1;
}
static void expire(MIPair *p,double now) {
    if(!p->expiry || now<p->expiry) return;
    int quiet=p->state==MI_DONE || p->state==MI_OFFER;
    mi_pair_reset(p);
    p->state=quiet?MI_IDLE:MI_TIMEOUT;
}
int mi_pair_step(MIPair *p,double now) {
    if(!p) return 0;
    expire(p,now);
    switch(p->state) {
        case MI_SEARCH: return emit(p,'F');
        case MI_COMPARE: return emit(p,'P');
        case MI_WAIT: return emit(p,'Y');
        case MI_FINISH: return emit(p,'A');
        case MI_DONE: return emit(p,'D');
        default: return 0;
    }
}
int mi_pair_start(MIPair *p,const char *screen,double now) {
    return begin(p,screen,now,MI_SEARCH) && emit(p,'F');
}
int mi_pair_accept(MIPair *p,double now) {
    if(!p) return 0;
    expire(p,now);
    if(p->state!=MI_COMPARE) return 0;
    p->state=MI_WAIT;
    return emit(p,'Y');
}
int mi_pair_cancel(MIPair *p) {
    if(!p || p->state==MI_DONE) return 0;
    int send=p->state==MI_COMPARE || p->state==MI_WAIT;
    if(send) emit(p,'X');
    // Leave only the outgoing cancellation for the transport.
    crypto_wipe(p,offsetof(MIPair,packet));
    return send;
}
int mi_pair_input(MIPair *p,const char *screen,const char *ip,const char *s,double now) {
    if(!p || !valid(screen) || !ip || !*ip || strlen(ip)>15 || !s) return 0;
    expire(p,now);
    if(p->state==MI_DONE || (p->screen[0] && strcmp(screen,p->screen))) return 0;
    size_t n=strlen(s);
    if(n<79 || strncmp(s,"MIP1 ",5) || memcmp(s+5,screen,7) || s[12]!=' ' || s[14]!=' ') return 0;
    char type=s[13];
    uint8_t other[32];
    if(!decode(other,s+15,32)) return 0;
    if(type=='F') {
        if(n!=79 || !memcmp(other,p->commit,32)) return 0;
        if(p->state==MI_SEARCH) {
            // Simultaneous searches elect exactly one initiator.
            if(memcmp(p->commit,other,32)<0) return 0;
        } else if(p->state==MI_OFFER) {
            if(!strcmp(ip,p->peer) && !memcmp(other,p->remote,32)) return emit(p,'R');
            if(strcmp(ip,p->peer)) return 0;
        } else if(p->state>=MI_COMPARE && p->state<=MI_DONE) return 0;
        if(!begin(p,screen,now,MI_OFFER)) return 0;
        memcpy(p->remote,other,32);
        strcpy(p->peer,ip);
        return emit(p,'R');
    }
    if(n<80 || s[79]!=' ') return 0;
    if(type=='R') {
        uint8_t echoed[32];
        if(n!=144 || p->state!=MI_SEARCH || !decode(echoed,s+80,32) ||
           memcmp(echoed,p->commit,32) || !derive(p,other)) return 0;
        strcpy(p->peer,ip);
        p->state=MI_COMPARE;
        p->expiry=now+90;
        crypto_wipe(p->sk,32);
        return emit(p,'P');
    }
    uint8_t got[16], expected[16];
    if(n!=112 || !strchr("PYADX",type) || strcmp(ip,p->peer) || !decode(got,s+80,16)) return 0;
    if(p->state==MI_OFFER) {
        uint8_t check[32];
        crypto_blake2b(check,32,other,32);
        if(memcmp(check,p->remote,32)) return 0;
        MIPair trial=*p;
        if(!derive(&trial,other)) { crypto_wipe(&trial,sizeof trial); return 0; }
        tag(&trial,type,other,expected);
        if(crypto_verify16(expected,got)) { crypto_wipe(&trial,sizeof trial); return 0; }
        *p=trial;
        crypto_wipe(&trial,sizeof trial);
        crypto_wipe(p->sk,32);
        p->state=MI_COMPARE;
        p->expiry=now+90;
    } else {
        if(p->state<MI_COMPARE || p->state>MI_FINISH || memcmp(other,p->remote,32)) return 0;
        tag(p,type,other,expected);
        if(crypto_verify16(expected,got)) return 0;
    }
    if(type=='X' && p->state!=MI_FINISH) {
        mi_pair_reset(p);
        p->state=MI_DECLINED;
    } else if(p->state==MI_WAIT && type=='Y') {
        p->state=MI_FINISH;
        return emit(p,'A');
    } else if((p->state==MI_WAIT || p->state==MI_FINISH) &&
              (type=='A' || (type=='D' && p->state==MI_FINISH))) {
        p->state=MI_DONE;
        p->expiry=now+15;
        return emit(p,'D');
    }
    return 0;
}

// A fixed-size queue prevents untrusted discovery traffic from flooding the UI loop.
typedef struct { char ip[16], packet[180]; } Incoming;
static Incoming queue[32];
static atomic_uint head,tail;
static atomic_int accepting;
void mi_pair_listen(int enabled) {
    atomic_store(&accepting,enabled);
    if(!enabled) atomic_store(&tail,atomic_load(&head));
}
int mi_pair_enqueue(const char *ip,const char *s) {
    if(strncmp(s,"MIP1 ",5)) return 0;
    if(!atomic_load(&accepting)) return 1;
    unsigned i=atomic_load(&head);
    if(i-atomic_load(&tail)<32 && strlen(ip)<16 && strlen(s)<180) {
        strcpy(queue[i%32].ip,ip);
        strcpy(queue[i%32].packet,s);
        atomic_store(&head,i+1);
    }
    return 1;
}
int mi_pair_poll(MIPair *p,const char *screen,double now) {
    unsigned i=atomic_load(&tail);
    if(i==atomic_load(&head)) return -1;
    Incoming msg=queue[i%32];
    atomic_store(&tail,i+1);
    return mi_pair_input(p,screen,msg.ip,msg.packet,now);
}
