#pragma once
#include <windows.h>

// Call from the display worker only. Leave unknown/temporary layouts alone.
enum {
    HDR_UNKNOWN,    // Transient read failure or rescan
    HDR_LOCAL,      // Confirmed local input, sampled on each poll
    HDR_AWAY,       // Confirmed remote input
    HDR_RETURNING,  // Hand-back requested, wait for confirmed HDR_LOCAL
    HDR_LEAVING     // Last local sample immediately before an input write
};
void Hdr_Tick(const WCHAR *model, int state);
