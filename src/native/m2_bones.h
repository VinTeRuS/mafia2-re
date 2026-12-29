// Native version of mafia2.exe f_01463ae0 (~60% of the busiest worker thread, 7% of all the game's CPU time in the
// tutorial): updates the bones of one skinned model and, when asked, the box around them.
//   void f(ecx unused, obj, in, uint8_t with_box)  (callee pops 12 bytes)
// For every bone of the current LOD: when its skinning matrix is out of date (frame counter, visibility or LOD changed),
// world * bone * bind goes to each output slot of the bone (zeros for a hidden bone) and the slot gets the new state.
// With with_box, the bone's own box (skipped when its min.x is FLT_MAX) turned by the bone's matrix joins the total box.
// Bit-exact with the SSE original: same order of sums, minps/maxps order for NaN and signed zero, no fused
// multiply-adds. Checked by tools/difftest/bones_test.sh against the original machine code.
#pragma once
#include <stdint.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

typedef float M2V4 __attribute__((vector_size(16)));
typedef int32_t M2I4 __attribute__((vector_size(16)));

static inline M2V4 M2Load(const uint8_t* p) { M2V4 v; memcpy(&v, p, 16); return v; }
static inline void M2Store(uint8_t* p, M2V4 v) { memcpy(p, &v, 16); }
static inline M2V4 M2Splat(float f) { return M2V4{f, f, f, f}; }
static inline M2V4 M2Min(M2V4 a, M2V4 b) { return a < b ? a : b; }  // minps a, b
static inline M2V4 M2Max(M2V4 a, M2V4 b) { return a > b ? a : b; }  // maxps a, b

// One row of a 3x4 matrix product: r = m.x * a + m.y * b + m.z * c + (0, 0, 0, m.w)
static inline M2V4 M2MulRow(M2V4 m, M2V4 a, M2V4 b, M2V4 c) {
    M2V4 r = {0.0f, 0.0f, 0.0f, m[3]};
    r = r + M2Splat(m[0]) * a;
    r = r + M2Splat(m[1]) * b;
    r = r + M2Splat(m[2]) * c;
    return r;
}

// Adds the box at `box` (min xyz, max xyz) turned by the matrix rows r0..r2 to mn / mx.
static inline void M2AddBox(const uint8_t* box, M2V4 r0, M2V4 r1, M2V4 r2, M2V4* mn, M2V4* mx) {
    float b[6];
    memcpy(b, box, 24);
    const M2V4 X = {r0[0], r1[0], r2[0], 0}, Y = {r0[1], r1[1], r2[1], 0}, Z = {r0[2], r1[2], r2[2], 0},
               W = {r0[3], r1[3], r2[3], 0};
    const M2V4 ax = M2Splat(b[0]) * X, ay = M2Splat(b[1]) * Y, az = M2Splat(b[2]) * Z + W;
    const M2V4 bx = M2Splat(b[3]) * X, by = M2Splat(b[4]) * Y, bz = M2Splat(b[5]) * Z + W;
    const M2V4 aybz = bz + ay, ayaz = ay + az, byaz = by + az, bybz = by + bz;
    const M2V4 p1 = aybz + ax, p2 = bybz + ax, p3 = ax + ayaz, p4 = bx + ayaz;
    const M2V4 p5 = byaz + ax, p6 = bx + aybz, p7 = bx + byaz, p8 = bx + bybz;
    const M2V4 lo = M2Min(M2Min(M2Min(p4, p6), *mn), M2Min(p7, p8));
    *mn = M2Min(M2Min(M2Min(p3, p1), M2Min(p5, p2)), lo);
    const M2V4 hi = M2Max(M2Max(M2Max(p4, p6), *mx), M2Max(p7, p8));
    *mx = M2Max(M2Max(M2Max(p3, p1), M2Max(p5, p2)), hi);
}

// g + address = the guest's memory at that address.
static inline void M2UpdateBones(uint8_t* g, uint32_t obj, uint32_t in, uint8_t with_box) {
    const auto r32 = [g](uint32_t a) { uint32_t v; memcpy(&v, g + a, 4); return v; };
    const uint32_t lod = r32(r32(in + 8)), count = r32(r32(obj + 0x30));
    const uint8_t lod_bit = uint8_t((lod & 31) < 8 ? 1u << (lod & 31) : 0u);
    const uint32_t side = 1 - r32(r32(in + 0x20));  // the double-buffered half to write
    const uint32_t out = r32(in + side * 4 + 0x24), state = r32(in + side * 4 + 0x34);
    const uint32_t last_lod = r32(in + side * 4 + 0x2c);
    const bool lod_changed = r32(last_lod) != lod;
    if (lod_changed) memcpy(g + last_lod, &lod, 4);
    const uint32_t first_slot = r32(obj + lod * 4 + 0x50), slots = r32(obj + lod * 4 + 0x64), bind = r32(obj + 0x38);
    const uint8_t frame = g[r32(in + 0x10)];
    const uint32_t world = r32(in + 0xc);
    const M2V4 w0 = M2Load(g + world), w1 = M2Load(g + world + 16), w2 = M2Load(g + world + 32);
    const uint32_t bones = r32(in + 0x14), lod_mask = r32(obj + 0x34), changes = r32(in + 0x18), shown = r32(in + 0x1c);
    const uint32_t boxes = r32(obj + lod * 4 + 0x3c);
    M2V4 mn = M2Splat(3.402823466e+38f), mx = M2Splat(-3.402823466e+38f);
    for (uint32_t i = 0; i < count; ++i) {
        if (!(g[lod_mask + i] & lod_bit)) continue;
        const uint8_t change = g[changes + i];
        uint32_t slot = slots + g[first_slot + i];
        const uint32_t st = state + g[slot] * 2u;
        const bool stale = g[st + 1] != frame || g[st] != change || lod_changed;
        const bool visible = g[shown + i] != 0;
        if (!stale && !visible) continue;
        M2V4 o0 = {}, o1 = {}, o2 = {};
        if (visible) {
            const uint8_t* bone = g + bones + i * 0x30;
            const M2V4 r0 = M2Load(bone), r1 = M2Load(bone + 16), r2 = M2Load(bone + 32);
            if (stale) {
                const uint8_t* b = g + bind + i * 0x30;
                const M2V4 b0 = M2Load(b), b1 = M2Load(b + 16), b2 = M2Load(b + 32);
                o0 = M2MulRow(M2MulRow(w0, r0, r1, r2), b0, b1, b2);
                o1 = M2MulRow(M2MulRow(w1, r0, r1, r2), b0, b1, b2);
                o2 = M2MulRow(M2MulRow(w2, r0, r1, r2), b0, b1, b2);
            }
            if (with_box && r32(boxes + i * 0x18) != 0x7f7fffffu) M2AddBox(g + boxes + i * 0x18, r0, r1, r2, &mn, &mx);
        }
        if (!stale) continue;
        for (int n = int(g[first_slot + i + 1]) - int(g[first_slot + i]); n > 0; --n, ++slot) {
            const uint32_t s = g[slot];
            M2Store(g + out + s * 0x30, o0);
            M2Store(g + out + s * 0x30 + 16, o1);
            M2Store(g + out + s * 0x30 + 32, o2);
            g[state + s * 2] = change;
            g[state + s * 2 + 1] = frame;
        }
    }
    if (with_box) {
        const uint32_t box = r32(in + side * 4 + 0x3c);
        memcpy(g + box, &mn, 12);
        memcpy(g + box + 12, &mx, 12);
    }
}

// Native version of the work in f_00fe73d0 (4-10% of the main and worker threads): the model-space matrix of every bone
// from its parent's one and its own local one (64 bytes: 3x4 matrix, parent index at +0x3c); the root is copied. Then
// every bone's version byte goes up (f_00fd04c0). `pose` = [[self + 0x3c] + 0xcc].
static inline void M2ModelBones(uint8_t* g, uint32_t self, uint32_t pose) {
    const auto r32 = [g](uint32_t a) { uint32_t v; memcpy(&v, g + a, 4); return v; };
    const uint32_t count = r32(self + 0x40);
    const uint8_t* local = g + r32(self + 0x1c);
    uint8_t* out = g + r32(pose + 0x24);
    uint8_t* version = g + r32(pose + 0x28);
    memcpy(out, local, 0x30);
    for (uint32_t i = 1; i < count; ++i) {
        const uint8_t* l = local + i * 0x40;
        const uint8_t* parent = out + l[0x3c] * 0x30;
        const M2V4 l0 = M2Load(l), l1 = M2Load(l + 16), l2 = M2Load(l + 32);
        const M2V4 p0 = M2Load(parent), p1 = M2Load(parent + 16), p2 = M2Load(parent + 32);
        M2Store(out + i * 0x30, M2MulRow(p0, l0, l1, l2));
        M2Store(out + i * 0x30 + 16, M2MulRow(p1, l0, l1, l2));
        M2Store(out + i * 0x30 + 32, M2MulRow(p2, l0, l1, l2));
    }
    for (uint32_t i = 0; i < count; ++i) ++version[i];
}
