// A small WHDLoad: what the Xenon 2 floppy slaves ask of it. The slave (from
// the player's own install) loads the game from its disk images, patches it
// and starts it; its calls to the resload functions end up here.
#include "whdload.h"

#include "interp.h"

#include "runtime/cpu.h"
#include "runtime/platform.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

bool host_disk(int disk, u32 offset, u32 bytes, u8 *to);      // main.cpp

bool g_whdload;
u32 g_custom[2];

namespace {

std::string_view text_at(u32 a) { return reinterpret_cast<const char *>(MEM + (a & 0xFFFFF)); }

// The player's saves: apart from the CDTV version's.
std::string save_name(u32 a) { return "floppy-" + std::string(text_at(a)); }

bool fits(u32 at, u32 bytes) { return at <= kChipSize && bytes <= kChipSize - at; }

u32 crc16(u32 at, u32 bytes) {
    u32 c = 0;
    for (u32 i = 0; i < bytes; ++i) {
        c ^= rb(at + i);
        for (int b = 0; b < 8; ++b) c = c & 1 ? c >> 1 ^ 0xA001 : c >> 1;
    }
    return c;
}

// A patch list (whdload.i's PL_ macros): a command word, whose top bit says
// the address after it is a word, then the command's data.
void patch_list(const u32 list, const u32 base) {
    u32 p = list;
    const auto word = [&] { p += 2; return rw(p - 2); };
    const auto lng = [&] { p += 4; return rl(p - 4); };
    int depth = 0, off = 0;              // PL_IF nesting, and the level that is switched off
    for (;;) {
        const u32 command = word(), kind = command & 0x3FFF;
        if (kind == 0) return;
        if (kind >= 29 && kind <= 40) {
            if (kind <= 38) {            // IFC1-IFC5, then IFCxX (a bit of CustomX)
                const int n = (kind - 29) % 5;
                const u32 v = n < 2 ? g_custom[n] : 0, bit = kind >= 34 ? word() : 0;
                ++depth;
                if (!off && !(kind >= 34 ? v >> bit & 1 : v)) off = depth;
            } else if (kind == 39) {
                if (off == depth) off = 0;
                else if (!off) off = depth;
            } else {
                if (off == depth) off = 0;
                --depth;
            }
            continue;
        }
        const u32 at = base + (command & 0x8000 ? word() : lng());
        const bool on = !off;
        const auto put16 = [&](u32 a, u32 v) { if (on) ww(a, v); };
        const auto put32 = [&](u32 a, u32 v) { if (on) wl(a, v); };
        switch (kind) {
            case 1: put16(at, 0x4E75); break;                                             // R: rts
            case 2: put16(at, 0x4EF9); put32(at + 2, list + word()); break;               // P: jmp into the slave
            case 3: put16(at, 0x4EB9); put32(at + 2, list + word()); break;               // PS: jsr into the slave
            case 4: {                                                                     // S: skip n bytes
                const u32 n = word();
                if (n == 2) put16(at, 0x4E71);
                else if (n <= 128) put16(at, 0x6000 | (n - 2));
                else put16(at, 0x6000), put16(at + 2, n - 2);
                break;
            }
            case 5: put16(at, 0x4AFC); break;                                             // I: illegal
            case 6: { const u32 v = word(); if (on) wb(at, v); break; }                   // B
            case 7: put16(at, word()); break;                                             // W
            case 8: put32(at, lng()); break;                                              // L
            case 9: put32(at, base + lng()); break;                                       // A
            case 10: put32(at, list + word()); break;                                     // PA
            case 11: for (u32 n = word(), i = 0; i < n; i += 2) put16(at + i, 0x4E71); break;   // NOP
            case 12: for (u32 n = word(), i = 0; i < n; ++i) if (on) wb(at + i, 0); break;      // C
            case 13: if (on) wb(at, 0); break;                                            // CB
            case 14: put16(at, 0); break;                                                 // CW
            case 15: put32(at, 0); break;                                                 // CL
            case 16: {                                                                    // PSS: jsr, then n bytes of nop
                put16(at, 0x4EB9);
                put32(at + 2, list + word());
                for (u32 n = word(), i = 0; i < n; i += 2) put16(at + 6 + i, 0x4E71);
                break;
            }
            case 18: { const u32 v = word(); if (on) wb(at, rb(at) + v); break; }         // AB
            case 19: put16(at, rw(at) + word()); break;                                   // AW
            case 20: put32(at, rl(at) + lng()); break;                                    // AL
            case 21: {                                                                    // DATA
                const u32 n = word();
                for (u32 i = 0; i < n; ++i) if (on) wb(at + i, rb(p + i));
                p += (n + 1) & ~1u;
                break;
            }
            default: platform_fatal("whdload: patch command %u isn't supported", kind);
        }
    }
}

} // namespace

void whdload_start() {
    g_whdload = true;
    if (std::memcmp(MEM + kSlave + 4, "WHDLOADS", 8)) platform_fatal("whdload: not a WHDLoad slave");
    const u32 memory = rl(kSlave + 16), exec = rl(kSlave + 20), expansion = rl(kSlave + 32);
    if (memory > 0x80000 || exec || expansion) platform_fatal("whdload: this slave needs more than this page has");
    // As WHDLoad starts a slave: supervisor, the stack at the end of its memory.
    cpu_reset(kSlave + rw(kSlave + 24), memory);
    R.a[0] = kResload;
}

void whdload_call(u32 offset) {
    u32 &d0 = R.d[0], &d1 = R.d[1];
    switch (offset) {
        case 4: {                        // Abort(reason, ...)
            const u32 reason = rl(R.a[7] + 4);
            if (reason == 0xFFFFFFFF) platform_fatal("The game ended.");
            platform_fatal("whdload: the slave gave up (reason %u%s)", reason, reason == 9 ? ": it doesn't know this version" : "");
        }
        case 8: case 28: {               // LoadFile, LoadFileDecrunch(name, to)
            std::vector<uint8_t> data;
            const u32 to = R.a[1];
            if (!platform_save_read(save_name(R.a[0]).c_str(), data) || !fits(to, u32(data.size()))) { d0 = 0; d1 = 205; break; }
            std::memcpy(MEM + to, data.data(), data.size());
            d0 = u32(data.size());
            d1 = 0;
            break;
        }
        case 12: {                       // SaveFile(size, name, from)
            const u32 from = R.a[1];
            const bool ok = fits(from, d0) && platform_save_write(save_name(R.a[0]).c_str(), MEM + from, d0);
            platform_log("whdload: saved %s: %s\n", text_at(R.a[0]).data(), ok ? "ok" : "failed");
            d0 = ok ? 0xFFFFFFFF : 0;
            d1 = 0;
            break;
        }
        case 24:                         // Decrunch(from, to)
            platform_fatal("whdload: this version's files are packed as %.4s, which isn't supported yet", text_at(R.a[0]).data());
        case 16: case 32: break;         // SetCACR, FlushCache
        case 36: {                       // GetFileSize(name)
            std::vector<uint8_t> data;
            d0 = platform_save_read(save_name(R.a[0]).c_str(), data) ? u32(data.size()) : 0;
            break;
        }
        case 40: {                       // DiskLoad(offset, size, disk, to)
            const u32 to = R.a[0];
            if (!fits(to, d1) || !host_disk(int(R.d[2] & 0xFF), d0, d1, MEM + to))
                platform_fatal("whdload: can't load %u bytes at %u of disk %u to $%06X", d1, d0, R.d[2] & 0xFF, to);
            platform_log("whdload: disk %u, %u bytes at %u to $%06X\n", R.d[2] & 0xFF, d1, d0, to);
            d0 = 0xFFFFFFFF;
            d1 = 0;
            break;
        }
        case 48: d0 = crc16(R.a[0], d0); break;                // CRC16(size, at)
        case 52: d0 = 0xFFFFFFFF; break;                       // Control(tags): these slaves don't use the answers
        case 100: patch_list(R.a[0], R.a[1]); d0 = 0xFFFFFFFF; break;    // Patch(list, base)
        default: platform_fatal("whdload: function %u isn't supported", offset);
    }
}
