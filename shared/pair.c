// Background discovery for two computers on a trusted LAN. A model is a
// routing hint, not proof of ownership. Pin the first unique responder.
#include "wire.h"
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

// A fixed-size queue prevents untrusted discovery traffic from flooding the UI loop.
typedef struct { char ip[16], packet[180]; } Incoming;
static Incoming queue[32];
static atomic_uint head,tail;
static atomic_int accepting;
static void listenForDiscovery(int enabled) {
    atomic_store(&accepting,enabled);
    if(!enabled) atomic_store(&tail,atomic_load(&head));
}
int mi_pair_enqueue(const char *ip,const char *s) {
    if(strncmp(s,"MIA2 ",5)) return 0;
    if(!atomic_load(&accepting)) return 1;
    unsigned i=atomic_load(&head);
    if(i-atomic_load(&tail)<32 && strlen(ip)<16 && strlen(s)<180) {
        strcpy(queue[i%32].ip,ip);
        strcpy(queue[i%32].packet,s);
        atomic_store(&head,i+1);
    }
    return 1;
}

struct MIPair {
    char models[128], pin[65], pub[65], challenge[21];
    uint8_t sk[32], pk[32];
    double nextBroadcast, seen, since, blockedUntil;
    char screen[8], peer[16], remote[65], theirs[21], key[21];
    uint8_t proof[32];
    int verified, sendProof, offset;
    char packet[180], target[16];
};

MIPair *mi_pair_new(void) { return calloc(1,sizeof(MIPair)); }
void mi_pair_reset(MIPair *p) {
    listenForDiscovery(0);
    if(p) crypto_wipe(p,sizeof *p);
}
void mi_pair_free(MIPair *p) { mi_pair_reset(p); free(p); }
int mi_pair_conflict(const MIPair *p) { return p && p->blockedUntil>0; }
const char *mi_pair_pin(const MIPair *p) { return p->remote; }
const char *mi_pair_screen(const MIPair *p) { return p->screen; }
const char *mi_pair_key(const MIPair *p) { return p && p->verified && !p->blockedUntil ? p->key : NULL; }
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

int mi_identity(char out[65]) {
    uint8_t raw[32];
#ifdef _WIN32
    if(BCryptGenRandom(NULL,raw,32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return 0;
#else
    arc4random_buf(raw,32);
#endif
    encode(out,raw,32);
    crypto_wipe(raw,32);
    return 1;
}

// Keep credentials stable across restarts, including a crash between the
// two saves. A fresh challenge in each discovery round proves liveness.
static int derive(MIPair *p,const uint8_t other[32]) {
    uint8_t input[107], material[64], zero[32]={0};
    int order=memcmp(p->pk,other,32);
    if(!order) return 0;
    crypto_x25519(input,p->sk,other);
    if(!crypto_verify32(input,zero)) return 0;
    memcpy(input+32,order<0?p->pk:other,32);
    memcpy(input+64,order<0?other:p->pk,32);
    memcpy(input+96,"MIA2",4);
    memcpy(input+100,p->screen,7);
    crypto_blake2b(material,64,input,sizeof input);
    crypto_wipe(input,sizeof input);
    encode(p->remote,other,32);
    memcpy(p->proof,material,32);
    encode(p->key,material+32,10);

    crypto_wipe(material,sizeof material);
    return 1;
}

static void tag(const MIPair *p,const uint8_t sender[32],const char *first,const char *second,uint8_t out[16]) {
    uint8_t data[72];
    memcpy(data,sender,32);
    memcpy(data+32,first,20);
    memcpy(data+52,second,20);
    crypto_blake2b_keyed(out,16,p->proof,32,data,sizeof data);
}

// MIA2 MODEL PUBLIC_KEY CHALLENGE [PROOF]. A unicast reply includes the
// complete announcement so discovery works with one-way broadcast delivery.
static void receive(MIPair *p,const Incoming *msg,double now) {
    const char *s=msg->packet;
    size_t n=strlen(s);
    if((n!=98 && n!=131) || s[12]!=' ' || s[77]!=' ' || !msg->ip[0]) return;
    char model[8]={0},nonce[21]={0};
    memcpy(model,s+5,7);
    memcpy(nonce,s+78,20);
    if(!valid(model) || !strstr(p->models,model) || !mi_valid(nonce)) return;
    if(!memcmp(p->pub,s+13,64) || (*p->pin && memcmp(p->pin,s+13,64))) return;
    uint8_t other[32],got[16],expected[16];
    if(!decode(other,s+13,32)) return;
    if(p->remote[0] && (memcmp(p->remote,s+13,64) || strcmp(p->screen,model))) {
        p->blockedUntil=now+6;
        p->verified=0;
        return;
    }
    if(!p->remote[0]) {
        strcpy(p->screen,model);
        if(!derive(p,other)) return;
        p->since=now;
    }
    if(n==131) {
        if(s[98]!=' ' || !decode(got,s+99,16)) return;
        tag(p,other,nonce,p->challenge,expected);
        if(crypto_verify16(expected,got)) return;
        p->verified=1;
    } else if(strcmp(nonce,p->theirs)) p->verified=0;
    strcpy(p->theirs,nonce);
    strcpy(p->peer,msg->ip);
    p->seen=now;
}

void mi_pair_tick(MIPair *p,const char *id,const char *models,const char *pin,double now) {
    if(!p || !*models || strlen(models)>=sizeof p->models || strlen(id)!=64 ||
       (*pin && strlen(pin)!=64)) { mi_pair_reset(p); return; }
    if(strcmp(p->models,models) || strcmp(p->pin,pin) ||
       (p->remote[0] && now-p->seen>=7)) {
        mi_pair_reset(p);
        if(!decode(p->sk,id,32) || !mi_generate(p->challenge)) return;
        crypto_x25519_public_key(p->pk,p->sk);
        encode(p->pub,p->pk,32);
        strcpy(p->models,models);
        strcpy(p->pin,pin);
        listenForDiscovery(1);
    }
    for(int count=0;count<32;count++) {
        unsigned i=atomic_load(&tail);
        if(i==atomic_load(&head)) break;
        Incoming msg=queue[i%32];
        atomic_store(&tail,i+1);
        receive(p,&msg,now);
    }
    if(now>=p->blockedUntil) p->blockedUntil=0;
    int stable=*pin || now-p->since>=3;
    if(!stable || p->blockedUntil) p->verified=0;
    p->sendProof=stable && !p->blockedUntil && *p->peer;
    p->offset=-1;
    if(now>=p->nextBroadcast) {
        p->offset=0;
        p->nextBroadcast=now+2;
    }
}

const char *mi_pair_next(MIPair *p) {
    if(!p) return NULL;
    while(p->offset>=0) {
        const char *start=p->models+p->offset;
        size_t len=strcspn(start,",");
        p->offset=start[len] ? p->offset+(int)len+1 : -1;
        if(len!=7) continue;
        char model[8]={0};
        memcpy(model,start,7);
        if(!valid(model)) continue;
        snprintf(p->packet,sizeof p->packet,"MIA2 %s %s %s",model,p->pub,p->challenge);
        p->target[0]=0;
        return p->packet;
    }
    if(!p->sendProof) return NULL;
    p->sendProof=0;
    uint8_t mac[16];
    char proof[33];
    tag(p,p->pk,p->challenge,p->theirs,mac);
    encode(proof,mac,16);
    snprintf(p->packet,sizeof p->packet,"MIA2 %s %s %s %s",p->screen,p->pub,p->challenge,proof);
    strcpy(p->target,p->peer);
    return p->packet;
}
