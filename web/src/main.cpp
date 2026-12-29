// The web platform (runtime/platform.h): js/app.js drives it. It hands over
// the game's files, asks for a frame when one is due and for sound when the
// speakers need it, and shows and plays what comes back. All on one thread,
// so the audio locks have nothing to do.
#include "interp.h"
#include "paula.h"
#include "whdload.h"

#include "runtime/chipset.h"
#include "runtime/cpu.h"
#include "runtime/highscores.h"
#include "runtime/platform.h"
#include "runtime/sound.h"

#include <emscripten.h>

#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>

// Module.host is app.js's object: log, fatal, readFile, readSave, writeSave, music.
EM_JS_DEPS(host, "$UTF8ToString");
EM_JS(void, host_log, (const char *text), { Module.host.log(UTF8ToString(text)); });
EM_JS(void, host_fatal, (const char *text), { throw new Error(UTF8ToString(text)); });
// A file's bytes, malloc'd (0: missing); its size goes to *size.
EM_JS(u8 *, host_read, (const char *name, int save, u32 *size), {
    const data = Module.host[save ? "readSave" : "readFile"](UTF8ToString(name));
    if (!data) return 0;
    const at = _malloc(data.length || 1);
    HEAPU8.set(data, at);
    HEAPU32[size >> 2] = data.length;
    return at;
});
EM_JS(int, host_write_save, (const char *name, const void *data, int bytes), {
    return Module.host.writeSave(UTF8ToString(name), HEAPU8.slice(data, data + bytes)) ? 1 : 0;
});
EM_JS(int, host_read_disk, (int disk, u32 offset, u32 bytes, u8 *to), {
    const image = Module.host.disk(disk);
    if (!image || offset + bytes > image.length) return 0;
    HEAPU8.set(image.subarray(offset, offset + bytes), to);
    return 1;
});
EM_JS(void, host_music, (int track), { Module.host.music(track); });

namespace {

constexpr u32 kStack = 0xC5FF0;          // the top of the slave's base memory
u32 picture[kScreenW * kScreenH];        // the finished frame, as canvas RGBA
int picture_top, picture_bottom = kScreenH;
Joystick joystick;

// Infinite lives: where the game takes one (subq.w #1,lives; bsr; tst.w
// lives; bne) the subq becomes nops. Looked for in memory now and then, as
// the game loads its code when it likes.
bool endless;
u32 lives_at, lives;                     // the subq, and the counter's address (0: not found yet)
int look;

bool takes_life(u32 at, u32 first) {
    return rl(at) == first && rw(at + 4) == 0x6100 && rw(at + 8) == 0x4A78 && rw(at + 12) == 0x6600;
}
void endless_lives() {
    if (lives_at && !takes_life(lives_at, 0x4E714E71)) lives_at = 0;      // the code was loaded again
    if (!endless) {
        if (lives_at) wl(lives_at, 0x53780000 | lives);
        lives_at = 0;
        return;
    }
    if (lives_at) return;
    for (u32 at = 0x400; at + 16 < 0x80000; at += 2) {
        if (MEM[at] != 0x53 || MEM[at + 1] != 0x78 || !takes_life(at, rl(at)) || rw(at + 2) != rw(at + 10)) continue;
        lives = rw(at + 2);
        lives_at = at;
        wl(at, 0x4E714E71);
        platform_log("infinite lives: on, at $%06X\n", at);
        return;
    }
}

// No damage: where a hit takes from the shield (st redraw; sub.w d0,shield;
// bhi.s *+6; bsr.w dies) the sub becomes an rts. Being crushed by the scenery
// still ends the life: the game holds the ship where it is until it does.
bool shielded;
u32 hit_at;                              // the sub.w (0: not found yet)
constexpr int kFullShield = 39;

bool takes_shield(u32 at, u32 first) {
    return rw(at) == first && rw(at - 4) == 0x50F8 && rl(at + 4) == 0x62046100;
}
void no_damage() {
    if (hit_at && !takes_shield(hit_at, 0x4E75)) hit_at = 0;
    if (!shielded) {
        if (hit_at) ww(hit_at, 0x9178);
        hit_at = 0;
        return;
    }
    if (hit_at) return;
    for (u32 at = 0x400; at + 8 < 0x80000; at += 2) {
        if (MEM[at] != 0x91 || MEM[at + 1] != 0x78 || !takes_shield(at, 0x9178)) continue;
        hit_at = at;
        ww(at, 0x4E75);
        ww(rw(at + 2), kFullShield);
        platform_log("no damage: on, at $%06X\n", at);
        return;
    }
}

// A ship that can't be shot out of a dead end has to be able to leave it, so
// pulling back scrolls back a screen's height or so rather than the game's 16
// lines. Known by: add.w back,d3; cmp.w limit,d3; bgt.s *+6; move.w d3,limit.
constexpr int kBack = 16, kFarBack = 224;
u32 back_code;

bool scrolls_back(u32 at) {
    return rw(at) == 0xD678 && rw(at + 4) == 0xB678 && rl(at + 8) == 0x6E0431C3 && rw(at + 6) == rw(at + 12);
}
void back_out() {
    if (!back_code || !scrolls_back(back_code)) {
        back_code = 0;
        for (u32 at = 0x400; at + 16 < 0x80000 && !back_code; at += 2) if (MEM[at] == 0xD6 && MEM[at + 1] == 0x78 && scrolls_back(at)) back_code = at;
        if (!back_code) return;
    }
    const u32 back = rw(back_code + 2);
    if (rw(back) == (shielded ? kBack : kFarBack)) ww(back, shielded ? kFarBack : kBack);
}

// Money: topped up whenever it falls below kCash. Known by where a restart
// point is kept: move.l cash,kept; move.w #1,..; clr.w ..
bool rich;
u32 cash_code;
constexpr u32 kCash = 900000;

bool keeps_cash(u32 at) { return rw(at) == 0x21F8 && rl(at + 6) == 0x31FC0001 && rw(at + 12) == 0x4278 && rw(at + 16) == 0x4278; }
void money() {
    if (!rich) return;
    if (!cash_code || !keeps_cash(cash_code)) {
        cash_code = 0;
        for (u32 at = 0x400; at + 20 < 0x80000 && !cash_code; at += 2) if (MEM[at] == 0x21 && MEM[at + 1] == 0xF8 && keeps_cash(at)) cash_code = at;
        if (!cash_code) return;
    }
    const u32 cash = rw(cash_code + 2);
    if (rl(cash) < kCash) wl(cash, kCash);
}

// The level a new game begins at: move.w #1,level; move.b #'1',its name's last
// letter; and the game loads that one.
int first_level = 1;
u32 level_at;

bool sets_level(u32 at) {
    return rw(at) == 0x31FC && rw(at + 2) >= 1 && rw(at + 2) <= 5 && rw(at + 6) == 0x13FC && rw(at + 8) == '0' + rw(at + 2);
}
void begin_at() {
    if (!level_at || !sets_level(level_at)) {
        level_at = 0;
        for (u32 at = 0x400; at + 16 < 0x80000 && !level_at; at += 2) if (MEM[at] == 0x31 && MEM[at + 1] == 0xFC && sets_level(at)) level_at = at;
        if (!level_at) return;
    }
    ww(level_at + 2, first_level);
    ww(level_at + 8, '0' + first_level);
}

// Ship speed: the game counts the speed-ups bought (0 to 2). A ship has at
// least `speedups` of them. The counter is known by the code that uses it:
// tst.w n; bne *+4; asr.w #1,d0; cmpi.w #2,n.
int speedups, given;
u32 speed_code, speed_at;

bool uses_speed(u32 at) {
    return rw(at) == 0x4A78 && rl(at + 4) == 0x6602E240 && rl(at + 8) == 0x0C780002 && rw(at + 2) == rw(at + 12);
}
void ship_speed() {
    if (!speed_code || !uses_speed(speed_code)) {
        speed_code = 0;
        for (u32 at = 0x400; at + 16 < 0x80000 && !speed_code; at += 2) if (MEM[at] == 0x4A && MEM[at + 1] == 0x78 && uses_speed(at)) speed_code = at;
        if (!speed_code) return;
        speed_at = rw(speed_code + 2);
        given = 0;
    }
    const int now = rw(speed_at);
    if (now < speedups || (now == given && now > speedups && now <= 2)) ww(speed_at, speedups);
    if (now != speedups && rw(speed_at) == speedups) given = speedups;
}

constexpr u32 kRingFrames = 1 << 17;     // 3 s of CD audio, fed by app.js
u32 ring[kRingFrames], ring_read, ring_write;

bool read(const char *name, bool save, std::vector<uint8_t> &out) {
    u32 size = 0;
    u8 *data = host_read(name, save, &size);
    if (!data) return false;
    out.assign(data, data + size);
    std::free(data);
    return true;
}

} // namespace

bool host_disk(int disk, u32 offset, u32 bytes, u8 *to) { return host_read_disk(disk, offset, bytes, to); }

void platform_log(const char *format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    host_log(line);
}

void platform_fatal(const char *format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    cpu_dump();
    host_fatal(line);
    __builtin_unreachable();
}

bool platform_read(const char *name, std::vector<uint8_t> &out) { return read(name, false, out); }
bool platform_save_read(const char *name, std::vector<uint8_t> &out) { return read(name, true, out); }
bool platform_save_write(const char *name, const void *data, size_t bytes) {
    // runtime/highscores.cpp watches where the CDTV version keeps its table,
    // which is something else here; a floppy version's slave saves by itself.
    if (g_whdload && !std::strncmp(name, "highs", 6)) return false;
    return host_write_save(name, data, int(bytes));
}

Joystick platform_joystick() { return joystick; }

void platform_audio_start() {}
void platform_audio_lock() {}
void platform_audio_unlock() {}

void platform_music_play(int track) { host_music(track); }
void platform_music_read(int16_t *out, int frames) {
    int i = 0;
    for (; i < frames && ring_read != ring_write; ++i) std::memcpy(out + 2 * i, &ring[ring_read++ % kRingFrames], 4);
    std::memset(out + 2 * i, 0, size_t(frames - i) * 4);     // not read yet: silence, not a wait
}

void platform_frame(const uint32_t *pixels, int width, int height, int top, int bottom) {
    for (int i = 0; i < width * height; ++i) {
        const u32 p = pixels[i];
        picture[i] = 0xFF000000 | (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF);
    }
    picture_top = top;
    picture_bottom = bottom;
    cpu_frame_done();
}

extern "C" {

// MEM: app.js puts the game's X2 there, relocated at $400, then starts it.
u8 *web_memory() { return MEM; }
void web_start() {
    chipset_reset();
    cpu_reset(0x400, kStack);
    wl(0x6C, kNativeVblank);
    highscores_load();
}
// Or a floppy version: its WHDLoad slave, at web_slave() in MEM.
u8 *web_slave() { return MEM + kSlave; }
void web_start_slave(int custom1, int custom2) {
    g_custom[0] = u32(custom1);
    g_custom[1] = u32(custom2);
    chipset_reset();
    paula_reset();
    whdload_start();
}
void web_rate(int hz) { paula_rate(hz); }
void web_endless_lives(int on) { endless = on; look = 0; }
void web_no_damage(int on) { shielded = on; look = 0; }
void web_money(int on) { rich = on; look = 0; }
void web_first_level(int n) { first_level = n < 1 || n > 5 ? 1 : n; look = 0; }
void web_ship_speed(int n) { speedups = n; look = 0; }
void web_frame() {
    if (look-- <= 0) endless_lives(), no_damage(), money(), begin_at(), back_out(), ship_speed(), look = 25;
    cpu_frame();
}
u32 *web_screen() { return picture; }
int web_top() { return picture_top; }
int web_bottom() { return picture_bottom; }

// Bits: up, down, left, right, fire, fire 2.
void web_joystick(int bits) {
    joystick = {bool(bits & 1), bool(bits & 2), bool(bits & 4), bool(bits & 8), bool(bits & 16), bool(bits & 32)};
}

// The next frames of sound (up to 4800), interleaved 16-bit stereo at 48 kHz.
s16 *web_mix(int frames) {
    static s16 out[4800 * 2];
    if (frames > 4800) frames = 4800;
    if (g_whdload) paula_mix(out, frames);
    else sound_mix(out, frames);
    return out;
}

// The CD music's ring: 16-bit stereo frames at 44.1 kHz.
int web_music_space() { return int(kRingFrames - (ring_write - ring_read)); }
void web_music_push(const u8 *data, int frames) {
    for (int i = 0; i < frames; ++i) std::memcpy(&ring[ring_write++ % kRingFrames], data + 4 * i, 4);
}
void web_music_flush() { ring_read = ring_write; }

} // extern "C"
