#pragma once

// One context per app. The main loop supplies monotonic seconds and a list
// of locally unique display models. An empty list disables discovery.
typedef struct MIPair MIPair;
MIPair *mi_pair_new(void);
void mi_pair_free(MIPair *p);
void mi_pair_reset(MIPair *p);
int mi_identity(char out[65]);
void mi_pair_tick(MIPair *p, const char *identity, const char *screens, const char *pin, double now);
const char *mi_pair_next(MIPair *p); // NULL when drained
const char *mi_pair_target(const MIPair *p); // empty for broadcast
const char *mi_pair_key(const MIPair *p); // NULL until proof verified
const char *mi_pair_pin(const MIPair *p);
const char *mi_pair_screen(const MIPair *p);
int mi_pair_conflict(const MIPair *p);

// Single producer (UDP receiver), single consumer (main loop).
int mi_pair_enqueue(const char *ip, const char *packet);
