// Exercise the shared state machine without network traffic or user preferences.
#include "../shared/wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *screen="LHC907D";
static MIPair *a,*b;
static double now=100;
static int deliver(MIPair *src,MIPair *dst) {
    const char *ip=src==a?"192.0.2.1":"192.0.2.2";
    const char *to=mi_pair_target(src);
    assert(!*to || !strcmp(to,src==a?"192.0.2.2":"192.0.2.1"));
    return mi_pair_input(dst,screen,ip,mi_pair_packet(src),now);
}
static void discover(void) {
    mi_pair_reset(b);
    assert(mi_pair_start(a,screen,now));
    assert(!mi_pair_input(b,"XYZ1234","192.0.2.1",mi_pair_packet(a),now));
    assert(deliver(a,b));
    assert(deliver(b,a));
    assert(!deliver(a,b));
    assert(mi_pair_state(a)==MI_COMPARE && mi_pair_state(b)==MI_COMPARE);
    assert(*mi_pair_words(a) && !strcmp(mi_pair_words(a),mi_pair_words(b)));
    assert(!mi_pair_key(a) && !mi_pair_key(b));
}
int main(void) {
    a=mi_pair_new(); b=mi_pair_new();
    assert(!mi_pair_start(a,"",now));
    assert(mi_pair_start(a,screen,now));
    assert(!mi_pair_enqueue("192.0.2.1","MONITORINPUT/2"));
    assert(mi_pair_enqueue("192.0.2.1",mi_pair_packet(a)));
    assert(mi_pair_poll(b,screen,now)<0); // not listening
    mi_pair_listen(1);
    assert(mi_pair_enqueue("192.0.2.1",mi_pair_packet(a)));
    assert(mi_pair_poll(b,screen,now)==1);
    mi_pair_listen(0);
    discover();
    assert(mi_pair_accept(a,now));
    assert(!deliver(a,b));
    assert(mi_pair_cancel(b));
    deliver(b,a);
    assert(mi_pair_state(a)==MI_DECLINED && !mi_pair_key(a) && !mi_pair_key(b));
    discover();
    assert(!mi_pair_accept(a,now+91) && mi_pair_state(a)==MI_TIMEOUT);
    discover();
    assert(mi_pair_accept(a,now));
    char old[180];
    strcpy(old,mi_pair_packet(a));
    discover();
    assert(!mi_pair_input(b,screen,"192.0.2.1",old,now));
    assert(mi_pair_accept(b,now));
    assert(!deliver(b,a));
    assert(!mi_pair_key(a) && !mi_pair_key(b));
    assert(mi_pair_accept(a,now));
    assert(!mi_pair_input(b,screen,"192.0.2.3",mi_pair_packet(a),now));
    char changed[180];
    strcpy(changed,mi_pair_packet(a));
    changed[80]=changed[80]=='A'?'B':'A';
    assert(!mi_pair_input(b,screen,"192.0.2.1",changed,now));
    assert(mi_pair_state(b)==MI_WAIT);
    assert(deliver(a,b));
    assert(mi_pair_state(b)==MI_FINISH);
    assert(mi_pair_step(b,++now)); // retry lost acknowledgement
    assert(deliver(b,a));
    assert(mi_pair_step(a,++now));
    assert(deliver(a,b));
    assert(mi_pair_key(a) && mi_pair_key(b) && !strcmp(mi_pair_key(a),mi_pair_key(b)));
    for(int i=0;i<40;i++) {
        assert(mi_pair_start(a,screen,now) && mi_pair_start(b,screen,now));
        for(int j=0;j<15;j++) {
            if(mi_pair_state(a)==MI_COMPARE) mi_pair_accept(a,now);
            if(mi_pair_state(b)==MI_COMPARE) mi_pair_accept(b,now);
            if(mi_pair_step(a,now) && j!=3 && deliver(a,b)) deliver(b,a);
            if(mi_pair_step(b,now) && j!=1 && deliver(b,a)) deliver(a,b);
            if(mi_pair_key(a) && mi_pair_key(b)) break;
            now++;
        }
        assert(mi_pair_key(a) && mi_pair_key(b) && !strcmp(mi_pair_key(a),mi_pair_key(b)));
    }
    // The credentials installed on both sides must work with the shipping v2 codec.
    char packet[MI_CAP],body[MI_CAP];
    assert(mi_pack(mi_pair_key(a),screen,"MONITORINPUT/2 HELLO 10 2.1.0 1",packet));
    assert(mi_unpack(mi_pair_key(b),screen,packet,body));
    assert(!strcmp(body,"MONITORINPUT/2 HELLO 10 2.1.0 1"));
    assert(mi_pack(mi_pair_key(b),screen,"MONITORINPUT/2 HELLO 0F 2.1.0 0",packet));
    assert(mi_unpack(mi_pair_key(a),screen,packet,body));
    assert(!strcmp(body,"MONITORINPUT/2 HELLO 0F 2.1.0 0"));
    mi_pair_free(a);mi_pair_free(b);
    puts("Pairing passed: screen isolation, two approvals, expiry, cancellation, simultaneous search and loss.");
}
