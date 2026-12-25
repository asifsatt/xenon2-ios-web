// The picture at four times its size, edges smoothed: Hyllian's xBR (2x, level
// 2), run twice. Each pixel's corners take on a neighbour's colour where the
// 5x5 pixels around it show an edge running diagonally past that corner.
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {

constexpr int W = 320, H = 256, kPad = 2;

struct Yuv { int16_t y, u, v; };
uint32_t out2[W * 2 * H * 2], out4[W * 4 * H * 4];
uint32_t src[(W * 2 + kPad * 2) * (H * 2 + kPad * 2)];       // the picture with its edges repeated
Yuv yuv[(W * 2 + kPad * 2) * (H * 2 + kPad * 2)];

Yuv to_yuv(uint32_t p) {
    const int r = p & 255, g = p >> 8 & 255, b = p >> 16 & 255;
    return {int16_t((299 * r + 587 * g + 114 * b) / 1000), int16_t((-169 * r - 331 * g + 500 * b) / 1000),
            int16_t((500 * r - 419 * g - 81 * b) / 1000)};
}
inline int diff(int a, int b) {
    return abs(yuv[a].y - yuv[b].y) + abs(yuv[a].u - yuv[b].u) + abs(yuv[a].v - yuv[b].v);
}

inline void blend(uint32_t &to, uint32_t with, uint32_t part) {     // part of 256
    const uint32_t rb = to & 0xFF00FF, g = to >> 8 & 0xFF;
    to = 0xFF000000 | ((rb * (256 - part) + (with & 0xFF00FF) * part) >> 8 & 0xFF00FF)
       | ((g * (256 - part) + (with >> 8 & 0xFF) * part) >> 8) << 8;
}

// How much each pixel differs from the one diagonally below it, to the right
// and to the left: all that finding the edges takes.
uint16_t right[(W * 2 + kPad * 2) * (H * 2 + kPad * 2)], left_[(W * 2 + kPad * 2) * (H * 2 + kPad * 2)];

struct Diagonal {                    // differences of p and p + step
    const uint16_t *table;
    Diagonal(int step, int s) {
        const int size = abs(step);
        table = (size == s + 1 ? right : left_) + (step < 0 ? step : 0);
    }
    int operator()(int p) const { return table[p]; }
};

// The corner towards r and d (steps to the right and down, as turned) of the
// pixel at e. n3 is that corner's pixel, n1 the one above it, n2 the one left.
struct Corner {
    int r, d;
    Diagonal A, B;                   // differences up and to the right, down and to the right
    Corner(int r, int d, int s) : r(r), d(d), A(r - d, s), B(r + d, s) {}

    inline void operator()(int e, uint32_t &n1, uint32_t &n2, uint32_t &n3) const {
        const int f = e + r, h = e + d;
        if (src[e] == src[h] || src[e] == src[f]) return;
        const int c = f - d, g = h - r, b = e - d, l = e - r, i = f + d;
        const int across = A(e) + A(g) + A(h + d) + A(i) + 4 * A(h);
        const int along = B(l) + B(h) + B(f) + B(b) + 4 * B(e);
        if (across > along) return;
        const uint32_t with = diff(e, f) <= diff(e, h) ? src[f] : src[h];
        constexpr int kLike = 32;
        if (across < along && ((B(b) >= kLike && B(l) >= kLike) || (B(e) < kLike && B(f) >= kLike && B(h) >= kLike) || A(g) < kLike || A(e) < kLike)) {
            const int flat = diff(f, g), steep = diff(h, c);
            const bool left = flat * 2 <= steep && src[e] != src[g] && src[l] != src[g];
            const bool up = flat >= steep * 2 && src[e] != src[c] && src[b] != src[c];
            if (left) blend(n2, with, 64);
            if (up) blend(n1, with, 64);
            blend(n3, with, left && up ? 224 : left || up ? 192 : 128);
        } else {
            blend(n3, with, 128);
        }
    }
};

void twice(const uint32_t *in, int w, int h, uint32_t *out) {
    const int s = w + kPad * 2;
    for (int y = -kPad; y < h + kPad; ++y) {
        const uint32_t *row = in + (y < 0 ? 0 : y >= h ? h - 1 : y) * w;
        uint32_t *to = src + (y + kPad) * s;
        Yuv *t = yuv + (y + kPad) * s;
        for (int x = -kPad; x < w + kPad; ++x) {
            const uint32_t p = row[x < 0 ? 0 : x >= w ? w - 1 : x];
            to[x + kPad] = p;
            t[x + kPad] = x > -kPad && p == to[x + kPad - 1] ? t[x + kPad - 1] : to_yuv(p);
        }
    }
    const int all = s * (h + kPad * 2 - 1);
    for (int p = 1; p < all; ++p) {
        right[p] = src[p] == src[p + s + 1] ? 0 : diff(p, p + s + 1);
        left_[p] = src[p] == src[p + s - 1] ? 0 : diff(p, p + s - 1);
    }
    const Corner c1(1, s, s), c2(-s, 1, s), c3(-1, -s, s), c4(s, -1, s);
    for (int y = 0; y < h; ++y) {
        uint32_t *a = out + y * 2 * w * 2, *b = a + w * 2;
        int e = (y + kPad) * s + kPad;
        for (int x = 0; x < w; ++x, ++e, a += 2, b += 2) {
            const uint32_t p = src[e];
            a[0] = a[1] = b[0] = b[1] = p;
            if (p == src[e - 1] && p == src[e + 1]) continue;          // no corner without an edge on both its sides
            if (p == src[e - s] && p == src[e + s]) continue;
            c1(e, a[1], b[0], b[1]);
            c2(e, a[0], b[1], a[1]);
            c3(e, b[0], a[1], a[0]);
            c4(e, b[1], a[0], b[0]);
        }
    }
}

} // namespace

// Is this another picture than the last one asked about?
extern "C" int web_changed(const uint32_t *pixels, int rows) {
    static uint32_t last[W * H];
    if (rows > H) rows = H;
    if (!memcmp(last, pixels, W * rows * 4)) return 0;
    memcpy(last, pixels, W * rows * 4);
    return 1;
}

// `rows` rows of 320 RGBA pixels, `scale` 2 or 4 times as large.
extern "C" const uint32_t *web_upscale(const uint32_t *pixels, int rows, int scale) {
    if (rows > H) rows = H;
    twice(pixels, W, rows, out2);
    if (scale < 4) return out2;
    twice(out2, W * 2, rows * 2, out4);
    return out4;
}
