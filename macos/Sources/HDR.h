#pragma once
#include <stdint.h>

// Main thread only. The display ID must identify an online external screen.
// Read the system's preference: -1 unavailable, 0 SDR, 1 HDR.
int mi_hdr_read(uint32_t displayID);
// 1 if submitted or already set. Verify after the display has settled.
int mi_hdr_write(uint32_t displayID, int enabled);
