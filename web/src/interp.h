// The web build's 68000 interpreter (interp.cpp), beyond runtime/cpu.h.
#pragma once

#include "runtime/m68k.h"

// One of config/xenon2.json's patches (web/build.py writes the table).
struct Patch {
    enum Kind : u8 { kSkip, kProbe, kLoad, kHook } kind;
    u32 at;
    u32 resume;              // where the code goes on (0: as an rts)
    u32 buffer, pointer;     // kLoad: the address to load at, or where it is held
    void (*fn)();
};
#include "patches.h"

void cpu_step();             // one instruction
void cpu_frame();            // up to the end of the frame
void cpu_frame_done();       // from platform_frame: a frame is finished
