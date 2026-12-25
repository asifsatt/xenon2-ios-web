// Paula's four channels (paula.cpp), for the versions of the game whose own
// sound code runs; the CDTV version's is replaced (runtime/sound.cpp).
#pragma once

#include "runtime/m68k.h"

void paula_reset();
void paula_rate(int hz);                 // frames a second: 50 or 60
void paula_line();                       // after each line of the frame
void paula_mix(s16 *out, int frames);    // 48 kHz stereo, for the speakers
