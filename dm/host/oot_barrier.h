// Ocarina of Time (v131072, build e0f3ccfa) job barriers: a waiting thread woken by the work it waits for instead of by its 20 µs sleep (DM_OOT_BARRIER, hle_thread.c case 0x0B).
// Three parallel-for jobs (main+0x798a0, main+0x538e0, main+0x5e200) run on several threads over one job block P: a thread ORs each item's bit into a mask word of P, and one with nothing
// left to take calls SleepThread(20 µs) and looks again until the masks are full. From Longshot's HOS_OOT_BARRIER_WAIT (PR #1662 there: game/oot_barrier.h, locations.toml "barrier."),
// which replaces the five sleeps and hooks the seven ORs. Here nothing in the game is patched: the host knows the five calls by their return address on the guest's stack, takes P and the
// masks the pass saw from the caller's registers (x19-x28, kept across the SDK's sleep), and waits on the mask word itself: a load-exclusive arms the monitor and WFE sleeps the core until
// another core writes the line (or the event stream ticks), so the OR is the wake. It holds the core for at most DM_OOT_BARRIER µs, then the game's sleep runs as before. Whatever does
// not fit (another build, other code at a site, a P that cannot be read, a mask that lost bits) is the game's sleep too
#ifndef DM_OOT_BARRIER_H
#define DM_OOT_BARRIER_H
#include <stdint.h>
#include <string.h>

typedef struct {
    const char *name; uint32_t call;     // the bl to SleepThread, main+call; it returns to call + 4
    uint8_t p; uint16_t w[2];            // register of P; the polled words' offsets in it (0: one word)
    int8_t seen[2];                      // the registers that hold what the pass read of them; -1: read at the call
    int8_t full;                         // register of the full mask, when the words are read at the call; -1
    struct { uint32_t off, mask, val; } chk[5];   // code that has to be there (main+off)
} oot_bsite;
static const oot_bsite g_oot_bsites[] = {
    {"claim",  0x7a474, 24, {0x1f4, 0x1fc}, {-1, -1}, 22, {{0x7a474, 0xfc000000, 0x94000000}, {0x7a478, 0xfc000000, 0x14000000}, {0x7a424, ~0u, 0xb941f708}, {0x7a6f0, ~0u, 0xb941ff08}}},
    {"done",   0x7afec, 24, {0x208, 0}, {19, -1}, -1, {{0x7afec, 0xfc000000, 0x94000000}, {0x7aff0, 0xfc000000, 0x14000000}, {0x7aff4, ~0u, 0xd5033bbf}, {0x7aa1c, ~0u, 0xb9420b13}}},
    {"gather", 0x7b230, 24, {0x200, 0}, {25, -1}, -1, {{0x7b230, 0xfc000000, 0x94000000}, {0x7b234, ~0u, 0x5280002b}, {0x7a768, ~0u, 0xb9420319}}},
    {"second", 0x547a8, 19, {0x210, 0x218}, {25, 28}, -1, {{0x547a8, 0xfc000000, 0x94000000}, {0x547ac, 0xfc000000, 0x14000000}, {0x547b0, ~0u, 0xa9474ff4}, {0x53e38, ~0u, 0xb9421279}, {0x53e40, ~0u, 0xb9421a7c}}},
    {"third",  0x5e908, 26, {0x220, 0}, {21, -1}, -1, {{0x5e908, 0xfc000000, 0x94000000}, {0x5e90c, 0xfc000000, 0x14000000}, {0x5e910, ~0u, 0x5285e01b}, {0x5e6c0, ~0u, 0xb9422355}}},
};
enum { OOT_BSITES = sizeof g_oot_bsites / sizeof *g_oot_bsites };

// The first check that fails at a site in the main at base, or -1
static inline int oot_bsite_bad(const oot_bsite *s, const uint8_t *base) {
    for (int i = 0; i < 5 && s->chk[i].off; i++) { uint32_t v; memcpy(&v, base + s->chk[i].off, 4); if ((v & s->chk[i].mask) != s->chk[i].val) return i; }
    return -1;
}
// The site (index) a SleepThread came from, or -1. gsp: the gate block's sp, where it pushed the guest's x29 and x30, the guest's stack after them. The return address into main is x30 when
// the SDK's function jumps to its SVC wrapper, else in that function's frame or the one after it. A frame pointer is followed only within FP_SPAN above gsp. Pointer signatures are dropped
#define OOT_FP_SPAN 0x1000
static inline int oot_bsite_find(const uint64_t *gsp, uint64_t base, unsigned ok) {
    uint64_t lo = (uint64_t)(uintptr_t)gsp, fp = gsp[0], lr = gsp[1];
    for (int k = 0; k < 3; k++) {
        uint64_t r = (lr & 0x7fffffffffffull) - base;
        for (int i = 0; i < OOT_BSITES; i++) if (r == g_oot_bsites[i].call + 4u) return ok >> i & 1 ? i : -1;
        if ((fp & 7) || fp < lo + 16 || fp - lo > OOT_FP_SPAN) return -1;
        const uint64_t *f = (const uint64_t *)(uintptr_t)fp; lo = fp; fp = f[0]; lr = f[1];
    }
    return -1;
}

// Where a wait starts. OOT_B_WAIT: nothing moved yet (seen filled in); OOT_B_MOVED: look again at once; OOT_B_ODD: not what this file knows (the game's sleep).
// now: the words' values, read by the caller. An OR only adds bits, so a mask that lost one means the registers are not the job's
enum { OOT_B_WAIT, OOT_B_MOVED, OOT_B_ODD };
static inline int oot_barrier_start(const oot_bsite *s, const uint64_t *regs, const uint32_t now[2], uint32_t seen[2]) {
    int n = s->w[1] ? 2 : 1, moved = 0;
    if (s->full >= 0) {   // read at the call: the pass is over, only full masks end the loop
        uint32_t full = (uint32_t)regs[s->full]; int all = 1;
        for (int i = 0; i < n; i++) { seen[i] = now[i]; all &= now[i] == full; if (now[i] & ~full) return OOT_B_ODD; }
        return all ? OOT_B_MOVED : OOT_B_WAIT;
    }
    for (int i = 0; i < n; i++) { seen[i] = (uint32_t)regs[s->seen[i]]; if (seen[i] & ~now[i]) return OOT_B_ODD; moved |= seen[i] != now[i]; }
    return moved ? OOT_B_MOVED : OOT_B_WAIT;
}
// Waits until a word differs from what was seen (1) or the clock passes end (0). The two words of a site lie in one line, so the monitor on the first covers both; when a P puts them in two,
// a move of the second is seen at the next event
static inline int oot_barrier_watch(const uint32_t *a, uint32_t sa, const uint32_t *b, uint32_t sb, uint64_t end, uint64_t (*clock)(void)) {
    for (;;) {
#if defined(__aarch64__) && defined(__clang__)
        uint32_t v = __builtin_arm_ldaex((uint32_t *)(uintptr_t)a);
#else
        uint32_t v = __atomic_load_n(a, __ATOMIC_ACQUIRE);
#endif
        int moved = v != sa || (b && __atomic_load_n(b, __ATOMIC_ACQUIRE) != sb);
        if (moved || clock() >= end) {
#if defined(__aarch64__) && defined(__clang__)
            __builtin_arm_clrex();
#endif
            return moved;
        }
#if defined(__aarch64__) && defined(__clang__)
        __builtin_arm_wfe();
#endif
    }
}
#endif
