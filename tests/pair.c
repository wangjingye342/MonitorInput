// Drive the same receiver queue and timer as the two apps. No network or UI.
#include "../shared/wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    MIPair *ctx;
    char identity[65],pin[65],models[96],key[21],messages[5][180];
    int count,unicast[5];
} Device;

static void init(Device *d,const char *models) {
    memset(d,0,sizeof *d);
    d->ctx=mi_pair_new();
    assert(d->ctx && mi_identity(d->identity));
    strcpy(d->models,models);
}

static void step(Device *d,int now) {
    mi_pair_tick(d->ctx,d->identity,d->models,d->pin,now);
    d->count=0;
    const char *packet;
    while((packet=mi_pair_next(d->ctx))) {
        assert(d->count<5 && !strstr(packet,d->identity));
        d->unicast[d->count]=!!*mi_pair_target(d->ctx);
        strcpy(d->messages[d->count++],packet);
    }
    if(mi_pair_key(d->ctx)) {
        if(*d->pin) assert(!strcmp(d->pin,mi_pair_pin(d->ctx)));
        strcpy(d->pin,mi_pair_pin(d->ctx));
        strcpy(d->key,mi_pair_key(d->ctx));
        strcpy(d->models,mi_pair_screen(d->ctx));
    }
}

static void deliver(const Device *sender,int onlyDirect) {
    for(int i=0;i<sender->count;i++) {
        if(!onlyDirect || sender->unicast[i])
            assert(mi_pair_enqueue("192.0.2.10",sender->messages[i]));
    }
}

static void connection(int asymmetric) {
    Device a,b,c;
    init(&a,"HKM2900,LHC907D");
    init(&b,"LHC907D");
    init(&c,"LHC907D");
    for(int t=1;t<=40;t++) {
        if(t>10 && t%5) deliver(&b,asymmetric);
        step(&a,t);
        if(t<10) continue; // late start
        if(t%4) deliver(&a,0);
        step(&b,t);
        if(t<13) assert(!*a.key && !*b.key);
    }
    assert(*a.key && !strcmp(a.key,b.key));
    assert(!strcmp(a.models,"LHC907D") && strcmp(a.pin,b.pin));
    char packet[MI_CAP],body[MI_CAP];
    const char *msg="MONITORINPUT/2 HELLO 10 2.2.0 1";
    assert(mi_pack(a.key,a.models,msg,packet));
    assert(!mi_unpack(b.key,"HKM2900",packet,body));
    assert(mi_unpack(b.key,b.models,packet,body) && !strcmp(body,msg));
    assert(mi_pack(b.key,b.models,msg,packet) && mi_unpack(a.key,a.models,packet,body));

    // An interruption between saves must converge to the same credential.
    mi_pair_reset(b.ctx);
    b.key[0]=b.pin[0]=0;
    for(int t=60;t<85;t++) {
        deliver(&b,0); step(&a,t);
        deliver(&a,0); step(&b,t);
    }
    assert(!strcmp(a.key,b.key));
    for(int t=100;t<125;t++) {
        deliver(&c,0); step(&a,t);
        deliver(&a,0); step(&c,t);
    }
    assert(!*c.key && !mi_pair_key(a.ctx));
    mi_pair_free(a.ctx);mi_pair_free(b.ctx);mi_pair_free(c.ctx);
}

static void isolation(void) {
    Device a,b,c;
    init(&a,"LHC907D");
    init(&b,"LHC907D");
    init(&c,"LHC907D");
    for(int t=1;t<16;t++) {
        step(&b,t);step(&c,t);
        deliver(&b,0);deliver(&c,0);step(&a,t);
        assert(!*a.key);
    }
    assert(mi_pair_conflict(a.ctx));
    for(int t=16;t<35;t++) {
        deliver(&a,0);step(&b,t);
        deliver(&b,0);step(&a,t);
    }
    assert(!mi_pair_conflict(a.ctx) && *a.key && !strcmp(a.key,b.key));
    mi_pair_free(a.ctx);mi_pair_free(b.ctx);mi_pair_free(c.ctx);
}

static void negative(void) {
    Device a,b;
    init(&a,"HKM2900");init(&b,"LHC907D");
    assert(!mi_pair_enqueue("192.0.2.10","MONITORINPUT/2 SWITCH LHC907D 10"));
    for(int t=1;t<15;t++) {
        deliver(&b,0);deliver(&a,0);step(&a,t);
        deliver(&a,0);step(&b,t);
    }
    assert(!*a.key && !*b.key);
    strcpy(a.models,"LHC907D");
    for(int t=15;t<30;t++) {
        for(int i=0;i<b.count;i++) {
            if(b.unicast[i]) b.messages[i][99]^=1;
        }
        deliver(&b,0);step(&a,t);
        deliver(&a,0);step(&b,t);
        assert(!*a.key);
    }
    *a.models=0;
    step(&a,30);
    assert(!a.count && !mi_pair_key(a.ctx));
    mi_pair_free(a.ctx);mi_pair_free(b.ctx);
}
int main(void) {
    connection(0);
    connection(1);
    isolation();
    negative();
    puts("Background discovery, reconnect, pinning, packet loss and display isolation passed.");
}
