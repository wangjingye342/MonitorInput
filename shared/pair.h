#pragma once
#include <stdint.h>

// One context per UI thread. Time is monotonic, in seconds.
// F/R exchange a commitment and an ephemeral key. P/Y/A/D/X are authenticated.
typedef struct MIPair MIPair;
enum { MI_IDLE, MI_SEARCH, MI_OFFER, MI_COMPARE, MI_WAIT, MI_FINISH, MI_DONE, MI_TIMEOUT, MI_DECLINED };
MIPair *mi_pair_new(void);
void mi_pair_free(MIPair *p);
void mi_pair_reset(MIPair *p);
int mi_pair_state(const MIPair *p);
const char *mi_pair_peer(const MIPair *p);
const char *mi_pair_words(const MIPair *p);
const char *mi_pair_key(const MIPair *p);

// Each successful call produces one datagram. Empty target = discovery broadcast.
int mi_pair_start(MIPair *p, const char *screen, double now);
int mi_pair_step(MIPair *p, double now);
int mi_pair_accept(MIPair *p, double now);
int mi_pair_cancel(MIPair *p);
int mi_pair_input(MIPair *p, const char *screen, const char *ip, const char *packet, double now);
const char *mi_pair_packet(const MIPair *p);
const char *mi_pair_target(const MIPair *p);

// Bounded handoff from the UDP listener to the UI. No control traffic enters here.
void mi_pair_listen(int enabled);
int mi_pair_enqueue(const char *ip, const char *packet);
int mi_pair_poll(MIPair *p, const char *screen, double now);
