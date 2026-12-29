// Difftest for src/native/m2_bones.h: runs the original x86 machine code of mafia2.exe f_01463ae0 (copied from the
// user's exe at test time by bones_test.sh, never stored in the repo) and M2UpdateBones on the same random models; then
// f_00fe73d0 (with its callees) and M2ModelBones.
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <chrono>
#include <initializer_list>
#include "../../src/native/m2_bones.h"
#include "bones_orig.h"  // generated: kCodes, kConsts

typedef __attribute__((thiscall)) void (*OrigFn)(void*, uint32_t, uint32_t, uint32_t);

static uint32_t rng = 12345;
static uint32_t Rand() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float RandFloat(bool wild) {
    uint32_t b = Rand();
    float v;
    if (wild && Rand() % 25 == 0) {
        static const uint32_t odd[] = {0x7fc00000, 0x7f800000, 0xff800000, 0, 0x80000000, 1, 0x7f7fffff, 0xff7fffff};
        b = odd[b % 8];
        memcpy(&v, &b, 4);
        return v;
    }
    return float(int32_t(b)) / 2147483648.0f * 50.0f;
}
static void MapAt(uint32_t va, uint32_t size) {
    const uint32_t page = va & ~0xfffu;
    void* p = mmap((void*)uintptr_t(page), (va + size - page + 0xfff) & ~0xfffu, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(2); }
}
constexpr int kBones = 60, kSlots = 90;
struct Data {
    uint32_t obj[32], in[20], lod, count, side, last_lod[2];
    float world[12], bones[kBones * 12], bind[kBones * 12], boxes[kBones * 6], out[2][kSlots * 12], total[2][6];
    uint8_t frame, first_slot[kBones + 1], slots[kSlots], lod_mask[kBones], changes[kBones], shown[kBones], state[2][kSlots * 2];
};
static uint32_t U(const void* p) { return uint32_t(uintptr_t(p)); }
static void Fill(Data& d) {
    const bool wild = Rand() & 1;
    memset(&d, 0, sizeof d);
    d.lod = Rand() % 4; d.count = Rand() % 12 ? 1 + Rand() % kBones : 0; d.side = Rand() & 1;
    for (uint32_t& v : d.last_lod) v = Rand() % 4 ? d.lod : Rand() % 4;
    for (float* p = d.world; p < &d.total[0][0]; ++p) *p = RandFloat(wild);
    for (int i = 0; i < kBones; ++i) if (Rand() % 8 == 0) memset(&d.boxes[i * 6], 0, 24), memcpy(&d.boxes[i * 6], "\xff\xff\x7f\x7f", 4);
    d.frame = Rand() % 3;
    for (int i = 0, s = 0; i <= kBones; ++i) { d.first_slot[i] = uint8_t(s); if (s < kSlots - 3) s += Rand() % 3; }
    for (int i = 0; i < kSlots; ++i) d.slots[i] = uint8_t(Rand() % kSlots);
    for (int i = 0; i < kBones; ++i) d.lod_mask[i] = uint8_t(Rand() | Rand()), d.changes[i] = Rand() % 2, d.shown[i] = Rand() % 4;
    for (auto& half : d.state) for (int i = 0; i < kSlots; ++i) half[i * 2] = Rand() % 2, half[i * 2 + 1] = Rand() % 3;
}
static void Link(Data& d) {  // pointers into this copy
    d.obj[0x30 / 4] = U(&d.count); d.obj[0x34 / 4] = U(d.lod_mask); d.obj[0x38 / 4] = U(d.bind);
    for (int l = 0; l < 4; ++l) d.obj[0x3c / 4 + l] = U(d.boxes), d.obj[0x50 / 4 + l] = U(d.first_slot), d.obj[0x64 / 4 + l] = U(d.slots);
    const uint32_t in[] = {0, 0, U(&d.lod), U(d.world), U(&d.frame), U(d.bones), U(d.changes), U(d.shown), U(&d.side),
                           U(d.out[0]), U(d.out[1]), U(&d.last_lod[0]), U(&d.last_lod[1]), U(d.state[0]), U(d.state[1]),
                           U(d.total[0]), U(d.total[1])};
    memcpy(d.in, in, sizeof in);
}
static bool SameFloats(const float* a, const float* b, const float* end) {
    for (; a < end; ++a, ++b) if (memcmp(a, b, 4) && !(*a != *a && *b != *b)) return false;
    return true;
}
struct Skeleton {
    uint32_t self[20], obj[60], ref[4], pose[24];
    struct { float m[12]; uint32_t pad[3]; uint8_t parent, rest[3]; } local[kBones];
    float out[kBones][12];
    uint8_t version[kBones + 32];
};
static long TestModelBones(long n) {
    const auto orig = (__attribute__((thiscall)) void (*)(void*))uintptr_t(0xfe73d0u);
    static Skeleton d, a, b;
    long bad = 0;
    for (long it = 0; it < n; ++it) {
        const bool wild = Rand() & 1;
        const uint32_t count = 1 + Rand() % kBones, skew = Rand() % 16;
        for (int i = 0; i < kBones; ++i) {
            for (float& f : d.local[i].m) f = RandFloat(wild);
            for (float& f : d.out[i]) f = RandFloat(false);
            d.local[i].parent = uint8_t(i ? Rand() % i : 0);
        }
        for (uint8_t& v : d.version) v = uint8_t(Rand());
        for (Skeleton* s : {&a, &b}) {
            *s = d;
            s->self[0x3c / 4] = U(s->obj); s->self[0x1c / 4] = U(s->local); s->self[0x40 / 4] = count;
            s->obj[0xc8 / 4] = U(s->ref); s->obj[0xcc / 4] = U(s->pose);
            s->ref[1] = 5;
            s->pose[0x24 / 4] = U(s->out); s->pose[0x28 / 4] = U(s->version) + skew;
        }
        orig(a.self);
        M2ModelBones(nullptr, U(b.self), U(b.pose));
        if ((!SameFloats(a.out[0], b.out[0], a.out[0] + kBones * 12) || memcmp(a.version, b.version, sizeof a.version)) && ++bad <= 5)
            printf("MISMATCH skeleton %ld bones %u\n", it, count);
    }
    printf("%ld skeletons, %ld mismatches\n", n, bad);
    return bad;
}
int main(int argc, char** argv) {
    const long n = argc > 1 ? atol(argv[1]) : 200000;
    for (const auto& k : kCodes) MapAt(k.va, k.size), memcpy((void*)uintptr_t(k.va), k.bytes, k.size);
    MapAt(0x18f0000, 0x2000);
    for (const auto& k : kConsts) memcpy((void*)uintptr_t(k.va), k.bytes, 16);
    const OrigFn orig = OrigFn(uintptr_t(0x1463ae0u));
    static Data d, a, b;
    long bad = 0;
    double ta = 0, tb = 0;
    const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    for (long it = 0; it < n; ++it) {
        Fill(d);
        a = d; b = d;
        Link(a); Link(b);
        const uint32_t box = Rand() & 1;
        double t = now(); orig(nullptr, U(a.obj), U(a.in), box); ta += now() - t;
        t = now(); M2UpdateBones(nullptr, U(b.obj), U(b.in), uint8_t(box)); tb += now() - t;
        const bool same = SameFloats(a.world, b.world, &a.total[0][0] + 12) && !memcmp(a.last_lod, b.last_lod, 8) &&
                          !memcmp(&a.frame, &b.frame, sizeof(Data) - offsetof(Data, frame));
        if (!same && ++bad <= 5) printf("MISMATCH case %ld lod %u count %u box %u\n", it, d.lod, d.count, box);
    }
    printf("%ld cases, %ld mismatches; original %.2f s, native %.2f s\n", n, bad, ta, tb);
    bad += TestModelBones(n);
    return bad != 0;
}
