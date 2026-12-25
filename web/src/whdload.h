// The floppy versions of the game, through their WHDLoad install (whdload.cpp).
#pragma once

#include "runtime/m68k.h"

constexpr u32 kResload = 0x0EF000;       // the resload functions' table, called at base + offset
constexpr u32 kResloadEnd = kResload + 0x100;
constexpr u32 kSlave = 0x0F0000;         // the slave's own memory, above the game's 512 KB

void whdload_start();                    // MEM holds the slave at kSlave
void whdload_call(u32 offset);           // the code called a resload function
extern bool g_whdload;                   // this game runs from a slave
extern u32 g_custom[2];                  // the Custom1 and Custom2 tooltypes
