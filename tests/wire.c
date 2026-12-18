#include "../shared/wire.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>
int main(void) {
    char code[21],packet[MI_CAP],decoded[MI_CAP];
    assert(mi_generate(code) && mi_valid(code));
    assert(!mi_valid("short"));
    const char *key="0123456789ABCDEF1234", *display="DEL1234";
    const char *messages[]={
        "MONITORINPUT/2 HELLO 10 1.7.0 1",
        "MONITORINPUT/2 SWITCH DEL1234 0F",
        "MONITORINPUT/2 RESTORE DEL1234 10",
        "MONITORINPUT/2 SYNC_INPUT DEL1234 10 DisplayPort|DP",
        "MONITORINPUT/2 SYNC_MON DEL1234 Shared"
    };
    for(unsigned i=0;i<sizeof messages/sizeof *messages;i++){
        assert(mi_pack(key,display,messages[i],packet));
        assert(!mi_unpack(key,"DEL1235",packet,decoded));
        assert(!mi_unpack(code,display,packet,decoded));
        packet[80]^=1;
        assert(!mi_unpack(key,display,packet,decoded));
        packet[80]^=1;
        assert(mi_unpack(key,display,packet,decoded));
        assert(!strcmp(decoded,messages[i]));
        assert(!mi_unpack(key,display,packet,decoded));
        puts(packet);
    }
    assert(!mi_pack(key,"",messages[0],packet));
    assert(!mi_pack(key,display,"MONITORINPUT/1 SWITCH 10",packet));
    assert(!mi_pack(key,display,"MONITORINPUT/2 HELLO\n",packet));
    return 0;
}
