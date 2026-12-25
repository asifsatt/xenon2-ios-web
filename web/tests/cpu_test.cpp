// The interpreter against SingleStepTests/m68000 (cases generated from MAME's
// microcoded core): registers, flags, memory and pc after one instruction.
//
//   cpu_test <tests>/v1/*.json.bin
//
// Left out, as the runtime leaves them out (src/runtime does too): address
// errors, privilege violations, and BCD sums of digits above 9. Flags the 68000 leaves undefined are
// listed by instruction in undefined().
#define XENON2_CPU_TEST
#include "../src/interp.cpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

bool g_whdload;
void whdload_call(u32) {}
void paula_line() {}

static std::vector<u8> high(0x1000000);
u32 chip_read8(u32 a) { a &= 0xFFFFFF; return a < kChipSize ? MEM[a] : high[a]; }
u32 chip_read16(u32 a) { return chip_read8(a) << 8 | chip_read8(a + 1); }
void chip_write8(u32 a, u32 v) { a &= 0xFFFFFF; (a < kChipSize ? MEM[a] : high[a]) = u8(v); }
void chip_write16(u32 a, u32 v) { chip_write8(a, v >> 8); chip_write8(a + 1, v); }
void chipset_advance() {}
int chipset_irq_level() { return 0; }
void chipset_ack_level(int) {}
void platform_log(const char *, ...) {}
void platform_fatal(const char *format, ...) {
    char text[200];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    throw std::string(text);
}
void hook_load_file(u32) {}
void hook_cd_play() {}
void hook_cd_poll() {}
void hook_cd_stop() {}
void hook_cd_fade_in() {}
void hook_cd_fade_out() {}
void hook_sound_voice() {}
void probe_update() {}
void probe_stars() {}
void probe_object() {}
void probe_object_flash() {}
void probe_object_masked() {}

static u32 get32(const u8 *&p) { u32 v; std::memcpy(&v, p, 4); p += 4; return v; }

struct State { u32 r[19]; u32 prefetch[2]; std::vector<std::pair<u32, u16>> ram; };
static State state(const u8 *&p) {
    State s;
    p += 8;
    for (u32 &v : s.r) v = get32(p);
    for (u32 &v : s.prefetch) v = get32(p);
    for (u32 n = get32(p); n; --n) {
        const u32 a = get32(p);
        u16 v;
        std::memcpy(&v, p, 2);
        p += 2;
        s.ram.push_back({a, v});
    }
    return s;
}

static u32 undefined(const std::string &file) {     // ccr bits not compared
    if (file == "ABCD" || file == "SBCD" || file == "NBCD") return 0x0A;     // N, V
    if (file == "CHK") return 0x0F;                                          // N (when it doesn't trap), Z, V, C
    if (file == "DIVU" || file == "DIVS") return 0x0E;                       // N, Z, V: on overflow only (below)
    return 0;
}

int main(int argc, char **argv) {
    long total = 0, bad = 0, skipped = 0;
    for (int f = 1; f < argc; ++f) {
        std::string name = argv[f];
        name = name.substr(name.rfind('/') + 1);
        name = name.substr(0, name.find(".json"));
        FILE *in = std::fopen(argv[f], "rb");
        if (!in) return std::perror(argv[f]), 1;
        std::fseek(in, 0, SEEK_END);
        std::vector<u8> data(size_t(std::ftell(in)));
        std::rewind(in);
        if (std::fread(data.data(), 1, data.size(), in) != data.size()) return 1;
        std::fclose(in);
        const u8 *p = data.data() + 4;
        long failed = 0, left_out = 0, ran = 0;
        for (u32 n = get32(p); n; --n) {
            p += 8;                                        // test, name
            p += 8;
            const u32 length = get32(p);
            const std::string title(reinterpret_cast<const char *>(p), length);
            p += length;
            const State a = state(p), b = state(p);
            p += 12;                                       // cycles, transactions
            bool address_error = false;
            for (u32 t = get32(p); t; --t) {
                const u8 kind = *p;
                p += kind ? 25 : 5;
                address_error |= kind == 4 || kind == 5;
            }
            // A jump to an odd address, or a vector to one, is also an address error.
            const bool user = !(a.r[17] & 0x2000);
            const u16 op = u16(a.prefetch[0]);
            const bool privileged = (op & 0xFFFF) == 0x4E72 || op == 0x4E73 || op == 0x4E70 || (op & 0xFFF0) == 0x4E60 ||
                                    (op & 0xFFC0) == 0x46C0 || op == 0x007C || op == 0x027C || op == 0x0A7C;
            if (address_error || (user && privileged)) { ++left_out; continue; }

            std::memset(&R, 0, sizeof(R));
            R.event = 0x7FFFFFFF;
            for (int i = 0; i < 8; ++i) R.d[i] = a.r[i];
            for (int i = 0; i < 7; ++i) R.a[i] = a.r[8 + i];
            R.usp = a.r[15];
            R.ssp = a.r[16];
            R.a[7] = user ? R.usp : R.ssp;
            R.sr_high = u16(a.r[17] & 0xFF00);
            rt_set_ccr(a.r[17]);
            R.pc = (a.r[18] - 4) & 0xFFFFFF;
            for (auto [at, v] : a.ram) chip_write16(at, v);
            chip_write16(R.pc, a.prefetch[0]);
            chip_write16(R.pc + 2, a.prefetch[1]);
            if (name == "ABCD" || name == "SBCD") {        // digits above 9: undefined
                const int x = op & 7, y = op >> 9 & 7;
                const auto digits = [](u32 v) { return (v & 15) < 10 && (v & 0xF0) < 0xA0; };
                const auto below = [](int r, int n) { return chip_read8(R.a[r] - n * (r == 7 ? 2 : 1)); };
                const u32 s = op & 8 ? below(x, 1) : R.d[x], d = op & 8 ? below(y, x == y ? 2 : 1) : R.d[y];
                if (!digits(s) || !digits(d)) {
                    for (auto &r : {a, b}) for (auto [at, v] : r.ram) chip_write16(at, 0);
                    ++left_out;
                    continue;
                }
            }
            std::string why;
            try { cpu_step(); } catch (const std::string &s) { why = s; }

            u32 loose = undefined(name);
            if (loose == 0x0E && !(b.r[17] & 2)) loose = 0;   // no overflow: every flag counts
            const u32 sr = rt_get_sr();
            const bool now_user = !(sr & 0x2000);
            if (now_user) R.usp = R.a[7]; else R.ssp = R.a[7];
            for (int i = 0; i < 8 && why.empty(); ++i) if (R.d[i] != b.r[i]) why = "d" + std::to_string(i);
            for (int i = 0; i < 7 && why.empty(); ++i) if (R.a[i] != b.r[8 + i]) why = "a" + std::to_string(i);
            if (why.empty() && R.usp != b.r[15]) why = "usp";
            if (why.empty() && R.ssp != b.r[16]) why = "ssp";
            if (why.empty() && (sr & ~loose) != (b.r[17] & ~loose)) why = "sr";
            if (why.empty() && op != 0x4E72 && R.pc != ((b.r[18] - 4) & 0xFFFFFF)) why = "pc";
            for (auto [at, v] : b.ram) {
                if (!why.empty()) break;
                const u32 got = chip_read16(at);
                // An exception's pushed sr holds the same undefined flags.
                if (got != v && !((got ^ v) <= 0x1F && ((got ^ v) & ~undefined(name)) == 0 && at == ((b.r[16]) & 0xFFFFFF)))
                    why = "memory";
            }
            ++ran;
            if (!why.empty() && failed++ < 3)
                std::printf("  %s: %s (op %04X sr %04X want %04X pc %06X want %06X)\n", title.c_str(), why.c_str(), op, sr,
                            b.r[17], R.pc, b.r[18] - 4);
            for (auto &s : {a, b}) for (auto [at, v] : s.ram) chip_write16(at, 0);
            stopped = false;
        }
        if (failed) std::printf("%s: %ld of %ld FAILED\n", name.c_str(), failed, ran);
        total += ran;
        bad += failed;
        skipped += left_out;
    }
    std::printf("cpu: %ld cases, %ld failed, %ld left out (address errors, privilege, bad BCD)\n", total, bad, skipped);
    return bad != 0;
}
