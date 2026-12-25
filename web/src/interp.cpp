// The 68000 for the web build: an interpreter in place of the recompiled
// code (src/runtime/cpu.cpp), behind the same runtime/cpu.h. The page can
// then hold no game code: it runs the player's own files from memory.
// config/xenon2.json's patches (build/web/patches.h) apply by address.
//
// It runs a frame at a time (cpu_frame), as a browser needs: the runtime's
// cpu_run never returns.
#include "interp.h"
#include "paula.h"
#include "whdload.h"

#include "runtime/chipset.h"
#include "runtime/cpu.h"
#include "runtime/platform.h"

#include <cstring>

M68K R;
alignas(16) u8 MEM[kChipSize + 16];
u8 CODEMAP[kChipSize / 8];       // unused here (no compiled code to go stale): always clear
u32 g_last_resume;

namespace {

bool stopped;                    // in a stop instruction, until an interrupt
bool frame_ready;                // the chipset finished a frame
u8 patched[kChipSize / 8];       // a bit per patched address
u32 recent[32], recent_at;       // the last jumps, for crash reports

[[noreturn]] void illegal(u32 at, u16 op) { platform_fatal("68k: can't run instruction %04X at $%06X", op, at); }

inline void jump(u32 to) {
    recent[recent_at++ & 31] = to;
    R.pc = to & 0xFFFFFF;
}

inline u32 fetch16() { const u32 v = rw(R.pc); R.pc += 2; R.cyc += 4; return v; }
inline u32 fetch32() { const u32 v = rl(R.pc); R.pc += 4; R.cyc += 8; return v; }
inline u32 sext8(u32 v) { return u32(s32(s8(v))); }
inline u32 sext16(u32 v) { return u32(s32(s16(v))); }

// ---- memory and registers by size (1, 2 or 4 bytes) -----------------------
inline u32 mask(int size) { return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
inline u32 load(u32 a, int size) {
    R.cyc += size == 4 ? 8 : 4;
    return size == 1 ? rb(a) : size == 2 ? rw(a) : rl(a);
}
inline void store(u32 a, int size, u32 v) {
    R.cyc += size == 4 ? 8 : 4;
    if (size == 1) wb(a, v);
    else if (size == 2) ww(a, v);
    else wl(a, v);
}
inline void set_d(int r, int size, u32 v) { R.d[r] = size == 4 ? v : (R.d[r] & ~mask(size)) | (v & mask(size)); }

#define BY_SIZE(NAME, OP)                                                                      \
    inline u32 NAME(int size, u32 d, u32 s) {                                                  \
        return size == 1 ? OP##8(d & 0xFF, s & 0xFF) : size == 2 ? OP##16(d & 0xFFFF, s & 0xFFFF) : OP##32(d, s); \
    }
BY_SIZE(do_add, add)
BY_SIZE(do_sub, sub)
BY_SIZE(do_addx, addx)
BY_SIZE(do_subx, subx)
inline void do_cmp(int size, u32 d, u32 s) {
    if (size == 1) cmp8(d & 0xFF, s & 0xFF);
    else if (size == 2) cmp16(d & 0xFFFF, s & 0xFFFF);
    else cmp32(d, s);
}
inline void do_logic(int size, u32 v) {
    if (size == 1) logic8(v);
    else if (size == 2) logic16(v);
    else logic32(v);
}

// ---- operands ---------------------------------------------------------------
u32 indexed(u32 base) {
    const u32 ext = fetch16();
    const int r = ext >> 12 & 7;
    const u32 x = ext & 0x8000 ? R.a[r] : R.d[r];
    R.cyc += 2;
    return base + sext8(ext) + (ext & 0x800 ? x : sext16(x));
}

// The address of a memory operand (modes 2 to 7.3), stepping its register.
u32 address(int mode, int reg, int size) {
    const int step = size == 1 && reg == 7 ? 2 : size;
    switch (mode) {
        case 2: return R.a[reg];
        case 3: { const u32 a = R.a[reg]; R.a[reg] += step; return a; }
        case 4: R.cyc += 2; return R.a[reg] -= step;
        case 5: { const u32 d = sext16(fetch16()); return R.a[reg] + d; }
        case 6: return indexed(R.a[reg]);
        case 7:
            switch (reg) {
                case 0: return sext16(fetch16());
                case 1: return fetch32();
                case 2: { const u32 pc = R.pc; return pc + sext16(fetch16()); }
                case 3: { const u32 pc = R.pc; return indexed(pc); }
            }
    }
    illegal(R.pc, 0);
}

u32 read_ea(int mode, int reg, int size) {
    if (mode == 0) return R.d[reg] & mask(size);
    if (mode == 1) return R.a[reg] & mask(size);
    if (mode == 7 && reg == 4) return size == 4 ? fetch32() : fetch16() & mask(size);
    return load(address(mode, reg, size), size);
}

// A read-modify-write operand: a data register or memory.
struct Target {
    int mode, reg, size;
    u32 at;
    Target(int m, int r, int s) : mode(m), reg(r), size(s), at(m ? address(m, r, s) : 0) {}
    u32 get() const { return mode ? load(at, size) : R.d[reg] & mask(size); }
    void set(u32 v) const {
        if (mode) store(at, size, v);
        else set_d(reg, size, v);
    }
};

bool condition(int cc) {
    switch (cc) {
        case 0: return true;
        case 1: return false;
        case 2: return !R.c && !R.z;
        case 3: return R.c || R.z;
        case 4: return !R.c;
        case 5: return R.c;
        case 6: return !R.z;
        case 7: return R.z;
        case 8: return !R.v;
        case 9: return R.v;
        case 10: return !R.n;
        case 11: return R.n;
        case 12: return R.n == R.v;
        case 13: return R.n != R.v;
        case 14: return !R.z && R.n == R.v;
        default: return R.z || R.n != R.v;
    }
}

void exception(int vector, u32 resume, int level) {
    const u32 handler = rl(u32(vector) * 4) & 0xFFFFFF;
    if (!handler) platform_fatal("68k: exception %d at $%06X has no handler", vector, resume);
    const u32 sr = rt_get_sr();
    rt_set_sr((sr | 0x2000) & ~0x8000u);
    if (level >= 0) R.sr_high = u16((R.sr_high & ~0x0700) | level << 8);
    push32(resume);
    push16(sr);
    R.cyc += 34;
    jump(handler);
}

// ---- instructions -------------------------------------------------------------
u32 shift(int kind, bool left, int size, u32 v, u32 n) {
#define S(OP) (size == 1 ? OP##8(v, n) : size == 2 ? OP##16(v, n) : OP##32(v, n))
    switch (kind) {
        case 0: return left ? S(asl) : S(asr);
        case 1: return left ? S(lsl) : S(lsr);
        case 2: return left ? S(roxl) : S(roxr);
        default: return left ? S(rol) : S(ror);
    }
#undef S
}

void bit_op(int kind, u32 bit, int mode, int reg) {
    const int size = mode ? 1 : 4;
    bit &= mode ? 7 : 31;
    if (kind == 0) {                      // btst also takes immediates and pc-relative
        R.z = !(read_ea(mode, reg, size) >> bit & 1);
        return;
    }
    const Target t(mode, reg, size);
    const u32 v = t.get(), m = 1u << bit;
    R.z = !(v & m);
    t.set(kind == 1 ? v ^ m : kind == 2 ? v & ~m : v | m);
}

void group0(u16 op) {
    const int mode = op >> 3 & 7, reg = op & 7;
    if (op & 0x100) {
        const int dn = op >> 9 & 7;
        if (mode == 1) {                  // movep
            u32 a = R.a[reg] + sext16(fetch16());
            const int bytes = op & 0x40 ? 4 : 2;
            R.cyc += 4 * bytes;
            if (op & 0x80) {
                for (int i = bytes - 1; i >= 0; --i, a += 2) wb(a, R.d[dn] >> 8 * i);
            } else {
                u32 v = 0;
                for (int i = 0; i < bytes; ++i, a += 2) v = v << 8 | rb(a);
                set_d(dn, bytes, v);
            }
            return;
        }
        bit_op(op >> 6 & 3, R.d[dn], mode, reg);
        return;
    }
    const int kind = op >> 9 & 7;
    if (kind == 4) {
        const u32 bit = fetch16();
        bit_op(op >> 6 & 3, bit, mode, reg);
        return;
    }
    if (kind == 7 || (op >> 6 & 3) == 3) illegal(R.pc - 2, op);
    const int size = 1 << (op >> 6 & 3);
    const u32 imm = size == 4 ? fetch32() : fetch16() & mask(size);
    if (mode == 7 && reg == 4) {          // to ccr or sr
        const u32 sr = rt_get_sr(), v = kind == 0 ? sr | imm : kind == 1 ? sr & (size == 1 ? imm | 0xFF00 : imm) : sr ^ imm;
        if (kind != 0 && kind != 1 && kind != 5) illegal(R.pc - 4, op);
        if (size == 1) rt_set_ccr(v);
        else rt_set_sr(v);
        R.cyc += 12;
        return;
    }
    if (kind == 6) {
        do_cmp(size, read_ea(mode, reg, size), imm);
        return;
    }
    const Target t(mode, reg, size);
    const u32 v = t.get();
    u32 r;
    switch (kind) {
        case 0: r = v | imm; do_logic(size, r); break;
        case 1: r = v & imm; do_logic(size, r); break;
        case 2: r = do_sub(size, v, imm); break;
        case 3: r = do_add(size, v, imm); break;
        default: r = v ^ imm; do_logic(size, r); break;
    }
    t.set(r);
}

void move(u16 op, int size) {
    const u32 v = read_ea(op >> 3 & 7, op & 7, size);
    const int mode = op >> 6 & 7, reg = op >> 9 & 7;
    if (mode == 1) {
        R.a[reg] = size == 2 ? sext16(v) : v;
        return;
    }
    if (mode) store(address(mode, reg, size), size, v);
    else set_d(reg, size, v);
    do_logic(size, v);
}

void movem(u16 op) {
    const u32 list = fetch16();
    const int mode = op >> 3 & 7, reg = op & 7, size = op & 0x40 ? 4 : 2;
    const auto r = [](int i) -> u32 & { return i < 8 ? R.d[i] : R.a[i - 8]; };
    if (op & 0x400) {                     // from memory
        u32 a = mode == 3 ? R.a[reg] : address(mode, reg, size);
        for (int i = 0; i < 16; ++i)
            if (list >> i & 1) {
                const u32 v = load(a, size);
                r(i) = size == 2 ? sext16(v) : v;
                a += size;
            }
        if (mode == 3) R.a[reg] = a;
    } else if (mode == 4) {               // to -(an): the list and the order reversed
        u32 a = R.a[reg];
        for (int i = 0; i < 16; ++i)
            if (list >> i & 1) {
                a -= size;
                store(a, size, r(15 - i));
            }
        R.a[reg] = a;
    } else {
        u32 a = address(mode, reg, size);
        for (int i = 0; i < 16; ++i)
            if (list >> i & 1) {
                store(a, size, r(i));
                a += size;
            }
    }
}

void group4(u16 op) {
    const int mode = op >> 3 & 7, reg = op & 7;
    const u32 at = R.pc - 2;
    if ((op & 0x1C0) == 0x1C0) {          // lea
        R.a[op >> 9 & 7] = address(mode, reg, 4);
        return;
    }
    if ((op & 0x1C0) == 0x180) {          // chk
        const s16 bound = s16(read_ea(mode, reg, 2));
        R.cyc += 6;
        // Z, V and C are undefined; the 68000 clears V and C, and tests Dn.
        const s16 d = s16(R.d[op >> 9 & 7]);
        R.z = d == 0;
        R.v = R.c = 0;
        if (chk(d, bound)) exception(6, R.pc, -1);
        return;
    }
    if (op & 0x100) illegal(at, op);
    const int code = op >> 9 & 7, sz = op >> 6 & 3;
    switch (code) {
        case 0: case 1: case 2: case 3: {
            if (sz == 3) {
                if (code == 0) Target(mode, reg, 2).set(rt_get_sr());
                else if (code == 2) rt_set_ccr(read_ea(mode, reg, 2)), R.cyc += 8;
                else if (code == 3) rt_set_sr(read_ea(mode, reg, 2)), R.cyc += 8;
                else illegal(at, op);
                return;
            }
            const int size = 1 << sz;
            const Target t(mode, reg, size);
            const u32 v = t.get();
            if (code == 0) t.set(do_subx(size, 0, v));
            else if (code == 1) t.set(0), do_logic(size, 0);
            else if (code == 2) t.set(do_sub(size, 0, v));
            else t.set(~v), do_logic(size, ~v);
            return;
        }
        case 4:
            if (sz == 0) {                // nbcd
                const Target t(mode, reg, 1);
                t.set(sbcd(0, t.get()));
            } else if (sz == 1) {
                if (mode == 0) R.d[reg] = R.d[reg] >> 16 | R.d[reg] << 16, logic32(R.d[reg]);     // swap
                else { const u32 a = address(mode, reg, 4); push32(a); R.cyc += 8; }                // pea
            } else if (mode == 0) {       // ext
                if (sz == 2) set_d(reg, 2, sext8(R.d[reg])), logic16(R.d[reg]);
                else R.d[reg] = sext16(R.d[reg]), logic32(R.d[reg]);
            } else {
                movem(op);
            }
            return;
        case 5:
            if (sz == 3) {
                if (op == 0x4AFC) illegal(at, op);
                const Target t(mode, reg, 1);      // tas
                const u32 v = t.get();
                logic8(v);
                t.set(v | 0x80);
            } else {
                do_logic(1 << sz, read_ea(mode, reg, 1 << sz));
            }
            return;
        case 6:
            if (sz >= 2 && mode >= 2) { movem(op); return; }
            illegal(at, op);
        case 7: break;
    }
    if (sz >= 2) {                        // jsr, jmp
        if (mode < 2 || mode == 3 || mode == 4) illegal(at, op);
        const u32 to = address(mode, reg, 4);
        if (sz == 2) push32(R.pc), R.cyc += 8;
        jump(to);
        return;
    }
    if (sz == 0) illegal(at, op);
    switch (op >> 3 & 7) {
        case 0: case 1: exception(32 + (op & 15), R.pc, -1); return;
        case 2: {                         // link
            const u32 d = sext16(fetch16());
            push32(R.a[reg]);
            R.a[reg] = R.a[7];
            R.a[7] += d;
            R.cyc += 8;
            return;
        }
        case 3: {                         // unlk
            R.a[7] = R.a[reg];
            const u32 v = pop32();
            R.a[reg] = v;
            R.cyc += 8;
            return;
        }
        case 4: R.usp = R.a[reg]; return;
        case 5: R.a[reg] = R.usp; return;
        case 6:
            switch (reg) {
                case 0: case 1: return;   // reset, nop
                case 2: rt_set_sr(fetch16()); stopped = true; return;
                case 3: { const u32 sr = pop16(), pc = pop32(); rt_set_sr(sr); R.cyc += 16; jump(pc); return; }
                case 5: R.cyc += 12; jump(pop32()); return;
                case 6: if (R.v) exception(7, R.pc, -1); return;
                case 7: { const u32 cc = pop16(), pc = pop32(); rt_set_ccr(cc); R.cyc += 16; jump(pc); return; }
            }
    }
    illegal(at, op);
}

void group5(u16 op) {
    const int mode = op >> 3 & 7, reg = op & 7;
    if ((op & 0xC0) == 0xC0) {
        const bool yes = condition(op >> 8 & 15);
        if (mode == 1) {                  // dbcc
            const u32 base = R.pc, d = sext16(fetch16());
            if (yes) return;
            const u16 n = u16(R.d[reg] - 1);
            set_d(reg, 2, n);
            R.cyc += 2;
            if (n != 0xFFFF) R.pc = (base + d) & 0xFFFFFF;
            return;
        }
        Target(mode, reg, 1).set(yes ? 0xFF : 0);
        return;
    }
    const u32 n = op >> 9 & 7 ? op >> 9 & 7 : 8;
    if (mode == 1) {                      // the whole address register, no flags
        R.a[reg] += op & 0x100 ? 0 - n : n;
        R.cyc += 4;
        return;
    }
    const int size = 1 << (op >> 6 & 3);
    const Target t(mode, reg, size);
    const u32 v = t.get();
    t.set(op & 0x100 ? do_sub(size, v, n) : do_add(size, v, n));
}

void branch(u16 op) {
    const u32 base = R.pc;
    const u32 d = op & 0xFF ? sext8(op) : sext16(fetch16());
    const int cc = op >> 8 & 15;
    if (cc == 1) push32(R.pc), R.cyc += 8;
    else if (!condition(cc)) return;
    R.cyc += 2;
    if (cc == 1) jump(base + d);
    else R.pc = (base + d) & 0xFFFFFF;
}

// add, sub, and, or, cmp/eor: the dn/ea forms share their encoding.
void arith(u16 op) {
    const int group = op >> 12, dn = op >> 9 & 7, sz = op >> 6 & 3, mode = op >> 3 & 7, reg = op & 7;
    const bool to_ea = op & 0x100;
    if (sz == 3) {
        const int size = to_ea ? 4 : 2;
        if (group == 0x8 || group == 0xC) {
            const u32 s = read_ea(mode, reg, 2);
            u32 &d = R.d[dn];
            if (group == 0xC) {           // muls, mulu
                R.cyc += 38;
                d = to_ea ? u32(s32(s16(d)) * s32(s16(s))) : (d & 0xFFFF) * s;
                logic32(d);
            } else {                      // divs, divu
                R.cyc += 120;
                if (to_ea ? divs(&d, s) : divu(&d, s)) exception(5, R.pc, -1);
            }
            return;
        }
        u32 s = read_ea(mode, reg, size);     // adda, suba, cmpa
        if (size == 2) s = sext16(s);
        if (group == 0xD) R.a[dn] += s;
        else if (group == 0x9) R.a[dn] -= s;
        else cmp32(R.a[dn], s);
        return;
    }
    const int size = 1 << sz;
    if (to_ea && mode < 2) {
        if (group == 0xD || group == 0x9 || (group != 0xB && sz == 0)) {      // addx, subx, abcd, sbcd
            const Target s(mode ? 4 : 0, reg, size);
            const u32 sv = s.get();
            const Target t(mode ? 4 : 0, dn, size);
            const u32 tv = t.get();
            t.set(group == 0xD ? do_addx(size, tv, sv) : group == 0x9 ? do_subx(size, tv, sv)
                  : group == 0xC ? abcd(tv, sv) : sbcd(tv, sv));
            return;
        }
        if (group == 0xC) {               // exg
            u32 &x = op & 0x80 || !mode ? R.d[dn] : R.a[dn], &y = mode ? R.a[reg] : R.d[reg];
            const u32 v = x;
            x = y;
            y = v;
            return;
        }
        if (group == 0xB && mode == 1) {  // cmpm
            const u32 s = read_ea(3, reg, size), d = read_ea(3, dn, size);
            do_cmp(size, d, s);
            return;
        }
        if (group == 0x8) illegal(R.pc - 2, op);
    }
    if (to_ea) {
        const Target t(mode, reg, size);
        const u32 v = t.get(), s = R.d[dn] & mask(size);
        u32 r;
        switch (group) {
            case 0x8: r = v | s; do_logic(size, r); break;
            case 0x9: r = do_sub(size, v, s); break;
            case 0xB: r = v ^ s; do_logic(size, r); break;
            case 0xC: r = v & s; do_logic(size, r); break;
            default: r = do_add(size, v, s); break;
        }
        t.set(r);
        return;
    }
    const u32 s = read_ea(mode, reg, size), d = R.d[dn] & mask(size);
    u32 r;
    switch (group) {
        case 0x8: r = d | s; do_logic(size, r); break;
        case 0x9: r = do_sub(size, d, s); break;
        case 0xB: do_cmp(size, d, s); return;
        case 0xC: r = d & s; do_logic(size, r); break;
        default: r = do_add(size, d, s); break;
    }
    set_d(dn, size, r);
}

void shifts(u16 op) {
    const bool left = op & 0x100;
    if ((op >> 6 & 3) == 3) {             // memory, by one
        if (op & 0x800) illegal(R.pc - 2, op);
        const Target t(op >> 3 & 7, op & 7, 2);
        t.set(shift(op >> 9 & 3, left, 2, t.get(), 1));
        return;
    }
    const int size = 1 << (op >> 6 & 3), reg = op & 7, c = op >> 9 & 7;
    const u32 n = op & 0x20 ? R.d[c] & 63 : c ? c : 8;
    R.cyc += 2 + 2 * n;
    set_d(reg, size, shift(op >> 3 & 3, left, size, R.d[reg] & mask(size), n));
}

// The game's own routines replaced or watched (config/xenon2.json). True when
// the instruction at this address is not to run.
bool patch() {
    for (const Patch &p : kPatches) {
        if (p.at != R.pc) continue;
        switch (p.kind) {
            case Patch::kSkip: jump(p.resume); return true;
            case Patch::kProbe: p.fn(); return false;
            case Patch::kLoad: hook_load_file(p.buffer ? p.buffer : rl(p.pointer)); break;
            case Patch::kHook: p.fn(); break;
        }
        jump(p.resume ? p.resume : pop32());
        return true;
    }
    return false;
}

// The chipset's time up to now, then the interrupt it asks for, if any.
void events() {
    while (R.cyc >= R.event) {
        chipset_advance();
        if (g_whdload) paula_line();
    }
    for (int guard = 0; guard < 8; ++guard) {
        const int level = chipset_irq_level();
        if (level <= int(R.sr_high >> 8 & 7)) return;
        if (!rl(u32(24 + level) * 4)) {
            // No handler yet (the slave's own acknowledged and returned).
            chipset_ack_level(level);
            continue;
        }
        stopped = false;
        exception(24 + level, R.pc, level);
        return;
    }
}

} // namespace

void cpu_step() {
    const u32 at = R.pc;
    if (at < kChipSize && patched[at >> 3] >> (at & 7) & 1 && patch()) return;
    if (g_whdload && at >= kResload && at < kResloadEnd) {
        whdload_call(at - kResload);
        jump(pop32());
        return;
    }
    if (at == kNativeVblank) {
        // The WHDLoad slave's level 3 handler (the game chains to the vector
        // it found): acknowledge the vertical blank and return.
        chip_write16(0xDFF09C, 0x0020);
        const u32 sr = pop16(), pc = pop32();
        rt_set_sr(sr);
        jump(pc);
        return;
    }
#ifndef XENON2_CPU_TEST        // the CPU tests run code anywhere in 24 bits
    if (at < 0x100 || at >= kChipSize || at & 1) platform_fatal("68k: ran off to $%06X", at);
#endif
    g_last_resume = at;
    const u16 op = u16(fetch16());
    switch (op >> 12) {
        case 0x0: group0(op); break;
        case 0x1: move(op, 1); break;
        case 0x2: move(op, 4); break;
        case 0x3: move(op, 2); break;
        case 0x4: group4(op); break;
        case 0x5: group5(op); break;
        case 0x6: branch(op); break;
        case 0x7: R.d[op >> 9 & 7] = sext8(op); logic32(sext8(op)); break;
        case 0x8: case 0x9: case 0xB: case 0xC: case 0xD: arith(op); break;
        case 0xE: shifts(op); break;
        default: exception(op >> 12 == 0xA ? 10 : 11, at, -1); break;
    }
}

void cpu_frame() {
    frame_ready = false;
    while (!frame_ready) {
        if (stopped && R.cyc < R.event) R.cyc = R.event;
        events();
        if (!stopped) cpu_step();
    }
}

void cpu_frame_done() { frame_ready = true; }

void cpu_run() {
    for (;;) cpu_frame();
}

void cpu_reset(u32 pc, u32 stack) {
    std::memset(&R, 0, sizeof(R));
    R.a[7] = stack;
    R.ssp = stack;
    R.usp = stack - 0x400;
    R.sr_high = 0x2000;        // supervisor, interrupts enabled (the WHDLoad slave's state)
    R.pc = pc;
    stopped = false;
    std::memset(patched, 0, sizeof(patched));
    if (!g_whdload) for (const Patch &p : kPatches) patched[p.at >> 3] |= u8(1u << (p.at & 7));
}

void cpu_set_overlay(const char *) {}     // the overlay's code runs from memory like the rest
void cpu_watch(u32) {}

void cpu_dump() {
    platform_log("68k: d0-d7");
    for (u32 v : R.d) platform_log(" %08X", v);
    platform_log("\n68k: a0-a7");
    for (u32 v : R.a) platform_log(" %08X", v);
    platform_log("\n68k: pc %06X sr %04X; last jumps:", R.pc, rt_get_sr());
    for (int i = 0; i < 32; ++i) platform_log(" %06X", recent[(recent_at + i) & 31]);
    platform_log("\n");
}

// ---- the status register (as in cpu.cpp) --------------------------------------
u32 rt_get_sr() {
    return u32(R.sr_high) | u32(R.x) << 4 | u32(R.n) << 3 | u32(R.z) << 2 | u32(R.v) << 1 | R.c;
}

void rt_set_ccr(u32 ccr) {
    R.x = ccr >> 4 & 1;
    R.n = ccr >> 3 & 1;
    R.z = ccr >> 2 & 1;
    R.v = ccr >> 1 & 1;
    R.c = ccr & 1;
}

void rt_set_sr(u32 sr) {
    const bool was = R.sr_high & 0x2000, now = sr & 0x2000;
    if (was && !now) {
        R.ssp = R.a[7];
        R.a[7] = R.usp;
    } else if (!was && now) {
        R.usp = R.a[7];
        R.a[7] = R.ssp;
    }
    R.sr_high = u16(sr & 0xA700);
    rt_set_ccr(sr);
}

void rt_smc(u32) {}
