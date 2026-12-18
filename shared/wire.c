// Shared authenticated datagram codec. One receiver thread per process.
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
static int random_bytes(unsigned char *p, int n) {
    return BCryptGenRandom(NULL,p,n,BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0;
}
static int sign_data(const char *key,const char *data,unsigned char *out) {
    BCRYPT_ALG_HANDLE alg=NULL;
    if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,BCRYPT_ALG_HANDLE_HMAC_FLAG)) return 0;
    BCRYPT_HASH_HANDLE hash=NULL;
    NTSTATUS result=BCryptCreateHash(alg,&hash,NULL,0,(PUCHAR)key,20,0);
    if(!result)result=BCryptHashData(hash,(PUCHAR)data,(ULONG)strlen(data),0);
    if(!result)result=BCryptFinishHash(hash,out,32,0);
    if(hash)BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg,0);
    return result==0;
}
#else
#include <CommonCrypto/CommonHMAC.h>
static int random_bytes(unsigned char *p,int n){arc4random_buf(p,n);return 1;}
static int sign_data(const char *key,const char *data,unsigned char *out) {
    CCHmac(kCCHmacAlgSHA256,key,20,data,strlen(data),out);
    return 1;
}
#endif
static void hex(const unsigned char *src,int n,char *out) {
    for(int i=0;i<n;i++) sprintf(out+2*i,"%02X",src[i]);
}
int mi_generate(char *code) {
    unsigned char raw[10];
    if(!random_bytes(raw,10))return 0;
    hex(raw,10,code);
    return 1;
}
int mi_valid(const char *code) {
    return strlen(code)==20 && strspn(code,"0123456789ABCDEF")==20;
}
static int valid_screen(const char *s) {
    return strlen(s)==7 && strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==7;
}
static int valid_body(const char *s) {
    return !strncmp(s,"MONITORINPUT/2 ",15) && strlen(s)<512 && !strpbrk(s,"\r\n");
}
int mi_pack(const char *key,const char *screen,const char *body,char *out) {
    char nonce[21], payload[MI_CAP];
    unsigned char tag[32];
    if(!mi_valid(key)||!valid_screen(screen)||!valid_body(body)||!mi_generate(nonce))return 0;
    int n=snprintf(payload,sizeof payload,"%lld %s %s %s",(long long)time(NULL),nonce,screen,body);
    if(n<0||n>=MI_CAP-65||!sign_data(key,payload,tag))return 0;
    hex(tag,32,out);
    out[64]=' ';
    memcpy(out+65,payload,n+1);
    return 1;
}
int mi_unpack(const char *key,const char *screen,const char *packet,char *body) {
    static char seen[256][21];
    static unsigned next;
    unsigned char tag[32];
    char auth[65];
    size_t n=strlen(packet);
    if(!mi_valid(key)||!valid_screen(screen)||n<115||n>=MI_CAP||packet[64]!=' ')return 0;
    if(!sign_data(key,packet+65,tag))return 0;
    hex(tag,32,auth);
    volatile unsigned mismatch=0;
    for(int i=0;i<64;i++) mismatch|=packet[i]^auth[i];
    if(mismatch)return 0;
    char *end;
    long long stamp=strtoll(packet+65,&end,10),now=(long long)time(NULL);
    if(stamp<now-60||stamp>now+60||*end!=' '||strlen(end)<45)return 0;
    const char *nonce=end+1;
    if(nonce[20]!=' '||memcmp(nonce+21,screen,7)||nonce[28]!=' '||!valid_body(nonce+29))return 0;
    for(int i=0;i<256;i++) if(!memcmp(seen[i],nonce,20))return 0;
    memcpy(seen[next++%256],nonce,20);
    strcpy(body,nonce+29);
    return 1;
}
