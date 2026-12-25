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
void web_frame() { cpu_frame(); }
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
