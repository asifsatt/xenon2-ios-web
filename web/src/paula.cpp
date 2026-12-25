// The Amiga's sound: each channel with DMA on plays its sample from chip
// memory, taking the pointer and length again at each end, as Paula does.
// Rendered line by line in the game's time into a ring that the speakers
// empty in theirs; the small difference in pace is taken up by resampling.
#include "paula.h"

#include "runtime/chipset.h"

#include <cstring>

namespace {

int frame_samples = 48000 / 50;
constexpr double kClock = 3546895.0;     // PAL: a sample every `period` of these
struct Channel {
    bool on;
    u32 at, bytes;                       // the block playing
    double pos;                          // in it
};
Channel channels[4];

constexpr u32 kRing = 1 << 13;
constexpr double kTarget = 2400;         // samples kept ahead (50 ms)
float ring[kRing][2];
u32 made;
double taken;
int line, line_samples;
bool playing;                            // the ring has filled up to the target

void reload(Channel &c, int n) {
    c.at = (u32(chipset_reg(0xA0 + 16 * n)) << 16 | chipset_reg(0xA2 + 16 * n)) & 0x1FFFFE;
    const u32 words = chipset_reg(0xA4 + 16 * n);
    c.bytes = (words ? words : 0x10000) * 2;
}

float sample(const Channel &c, u32 i) {
    const u32 a = (c.at + i) & (kChipSize - 1);
    return float(s8(MEM[a]));
}

void render() {
    float side[2] = {};
    for (int n = 0; n < 4; ++n) {
        Channel &c = channels[n];
        if (!c.on) continue;
        const u32 i = u32(c.pos);
        const float a = sample(c, i), b = i + 1 < c.bytes ? sample(c, i + 1) : a, f = float(c.pos - i);
        const u32 volume = chipset_reg(0xA8 + 16 * n) & 0x7F;
        side[n == 1 || n == 2] += (a + (b - a) * f) * float(volume > 64 ? 64 : volume);
        const u32 period = chipset_reg(0xA6 + 16 * n);
        c.pos += kClock / 48000 / (period < 124 ? 124 : period);
        if (c.pos >= c.bytes) {
            c.pos -= c.bytes;
            reload(c, n);
            if (c.pos >= c.bytes) c.pos = 0;
        }
    }
    // The Amiga's sides are fully apart, which is hard on headphones: some of each in the other.
    float *out = ring[made++ % kRing];
    out[0] = side[0] * 1.5f + side[1] * .5f;
    out[1] = side[1] * 1.5f + side[0] * .5f;
}

} // namespace

void paula_reset() {
    std::memset(channels, 0, sizeof(channels));
    made = 0;
    taken = 0;
    line = line_samples = 0;
    playing = false;
}

void paula_rate(int hz) { frame_samples = 48000 / hz; }

void paula_line() {
    const u32 dma = chip_read16(0xDFF002);
    for (int n = 0; n < 4; ++n) {
        const bool on = dma & 0x200 && dma >> n & 1;
        if (on && !channels[n].on) {
            reload(channels[n], n);
            channels[n].pos = 0;
        }
        channels[n].on = on;
    }
    if (++line >= kFrameLines) line = line_samples = 0;
    for (const int want = frame_samples * (line + 1) / kFrameLines; line_samples < want; ++line_samples) render();
}

void paula_mix(s16 *out, int frames) {
    double ahead = double(made) - taken;
    if (ahead > kRing / 2) taken = double(made) - kTarget, ahead = kTarget;     // too far ahead (the speakers paused)
    if (!playing && ahead >= kTarget) playing = true;
    double pace = 1 + (ahead - kTarget) / kTarget * 0.01;
    for (int i = 0; i < frames; ++i) {
        const u32 at = u32(taken);
        if (!playing || at + 1 >= made) {
            playing = false;             // run dry: silence until it has filled again
            out[2 * i] = out[2 * i + 1] = 0;
            continue;
        }
        const float f = float(taken - at);
        for (int s = 0; s < 2; ++s) {
            const float a = ring[at % kRing][s], v = a + (ring[(at + 1) % kRing][s] - a) * f;
            out[2 * i + s] = s16(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
        }
        taken += pace;
    }
}
