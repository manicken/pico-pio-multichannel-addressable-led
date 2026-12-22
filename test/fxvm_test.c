// PC test of the FX VM (fxvm.c), not part of the Pico build:
//   gcc -O2 -Wall -I.. -o fxvm_test fxvm_test.c ../fxvm.c ../fx_core.c && ./fxvm_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "fxvm.h"
#include "fx_core.h"
#include "fxb_build.h"

#define NLEDS 100
#define NCH 16

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t fxb[16384];
static fxb_t B;

// loads a container in pieces of `piece` bytes (0 = random sizes)
static fxvm_prog_t* load(const uint8_t* d, uint32_t n, uint32_t piece, int32_t N, int32_t NC, uint32_t maxAlloc, fxvm_loader_t* L) {
    fxvm_loader_begin(L, N, NC, maxAlloc);
    uint32_t off = 0;
    while (off < n) {
        uint32_t k = piece ? piece : 1 + (uint32_t)(rand() % 37);
        if (k > n - off) k = n - off;
        if (fxvm_loader_feed(L, d + off, k)) return NULL;
        off += k;
    }
    return fxvm_loader_end(L);
}
static fxvm_prog_t* load1(const uint8_t* d, uint32_t n) {
    fxvm_loader_t L;
    fxvm_prog_t* p = load(d, n, 0, NLEDS, NCH, 48 * 1024, &L);
    if (!p) printf("  load error %u record %u\n", L.err, L.errRecord);
    return p;
}
// the error of a load (0 = loaded)
static uint8_t load_err(const uint8_t* d, uint32_t n, uint16_t* rec) {
    fxvm_loader_t L;
    fxvm_prog_t* p = load(d, n, 0, NLEDS, NCH, 48 * 1024, &L);
    if (p) { fxvm_free(p); return 0; }
    if (rec) *rec = L.errRecord;
    return L.err;
}

// ---- the built-in rainbow as an FXB program ----
enum { S_SPEED = 11, S_SPREAD, S_ROTATE, S_SAT, S_VAL, S_BASE, S_H, S_TMP, S_COUNT };
static uint32_t build_rainbow(uint8_t* out) {
    fxb_init(&B, "rainbow", S_COUNT);
    fxb_param(&B, S_SPEED, 6554, -65535, 65535, "speed");
    fxb_param(&B, S_SPREAD, 655, -32768, 32767, "spread");
    fxb_param(&B, S_ROTATE, 0, -32768, 32767, "rotate");
    fxb_param(&B, S_SAT, 255, 0, 255, "sat");
    fxb_param(&B, S_VAL, 255, 0, 255, "val");
    FX_F(&B, "beat16", S_BASE, FXVM_T, S_SPEED);
    FX_P(&B, "mul", S_H, FXVM_I, S_SPREAD);
    FX_P(&B, "mul", S_TMP, FXVM_C, S_ROTATE);
    FX_P(&B, "add", S_H, S_H, S_TMP);
    FX_P(&B, "add", S_H, S_H, S_BASE);
    FX_P(&B, "hsv16", FXVM_R, FXVM_G, FXVM_B, S_H, S_SAT, S_VAL);
    return fxb_finish(&B, out);
}

static uint8_t rgbA[NCH * NLEDS * 3], rgbB[NCH * NLEDS * 3];

static void test_rainbow(void) {
    uint32_t n = build_rainbow(fxb);
    fxvm_prog_t* p = load1(fxb, n);
    CHECK(p != NULL, "rainbow does not load");
    if (!p) return;
    CHECK(!strcmp(p->name, "rainbow") && p->nParam == 5 && !strcmp(p->params[2].name, "rotate"), "names");
    CHECK(p->fileCrc == fxvm_crc32(0, fxb, n), "file crc");

    int32_t prm[FX_MAX_PARAMS];
    for (int i = 0; i < fx_rainbow.nParam; i++) prm[i] = fx_rainbow.params[i].def;
    fx_slots_t s; memset(&s, 0, sizeof(s)); s.N = NLEDS; s.NC = NCH;
    int32_t rotations[] = {0, 65536 / NCH, -1234};
    int32_t speeds[] = {6554, -6554, 65535};
    int32_t times[] = {0, 1, 999, 12345, 86400000, 2000000000};
    for (int r = 0; r < 3; r++) for (int sp = 0; sp < 3; sp++) for (int t = 0; t < 6; t++) {
        prm[2] = rotations[r]; prm[0] = speeds[sp];
        fxvm_param_set(p, 2, rotations[r]); fxvm_param_set(p, 0, speeds[sp]);
        s.T = times[t];
        fx_render(&fx_rainbow, &s, prm, rgbA);
        fxvm_render(p, NLEDS, NCH, times[t], 20, NULL, rgbB);
        CHECK(!memcmp(rgbA, rgbB, sizeof(rgbA)), "rainbow differs: rotate %d speed %d T %d", rotations[r], speeds[sp], times[t]);
    }
    CHECK(p->slots[FXVM_F] == 54, "frame counter %d", p->slots[FXVM_F]);
    CHECK(fxvm_param_set(p, 3, 999) == 255 && fxvm_param_get(p, 3) == 255, "param clamp");
    CHECK(fxvm_param_set(p, 0, -70000) == -65535, "param clamp low");
    fxvm_free(p);

    // the same program loaded byte by byte, in 7 byte pieces and whole
    uint32_t pieces[] = {1, 7, n};
    for (int k = 0; k < 3; k++) {
        fxvm_loader_t L;
        fxvm_prog_t* q = load(fxb, n, pieces[k], NLEDS, NCH, 48 * 1024, &L);
        CHECK(q != NULL, "load in pieces of %u", pieces[k]);
        if (q) fxvm_free(q);
    }
}

// ---- rejections: each check of FX_VM_SPEC.md section 6 ----
static void test_reject(void) {
    uint32_t n = build_rainbow(fxb);
    static uint8_t bad[16384];
    uint16_t rec;
#define MUT(stmt) do { memcpy(bad, fxb, n); stmt; } while (0)

    MUT(bad[0] = 'X');                         CHECK(load_err(bad, n, NULL) == FXVM_E_HEADER, "magic");
    MUT(bad[4] = 2);                           CHECK(load_err(bad, n, NULL) == FXVM_E_HEADER, "version");
    MUT(fxb_w16(bad + 8, 300));                CHECK(load_err(bad, n, NULL) == FXVM_E_OPCOUNT, "opCount");
    MUT(bad[FXVM_HEADER_SIZE + 2] ^= 1; fxb_recrc(bad, n)); CHECK(load_err(bad, n, &rec) == FXVM_E_USEDOP && rec == 0, "fingerprint");
    MUT(bad[FXVM_HEADER_SIZE + 1] = 5; fxb_recrc(bad, n));  CHECK(load_err(bad, n, NULL) == FXVM_E_USEDOP, "arity");
    // a byte that only the CRC can catch: a letter of the effect name ("rainbow" -> "sainbow")
    MUT(for (uint32_t i = 0; i + 7 <= n; i++) if (!memcmp(bad + i, "rainbow", 7)) { bad[i] = 's'; break; });
    CHECK(load_err(bad, n, NULL) == FXVM_E_CRC, "crc");
    CHECK(load_err(fxb, n - 1, NULL) == FXVM_E_SIZE, "truncated");
    MUT(bad[n] = 0);                           CHECK(load_err(bad, n + 1, NULL) == FXVM_E_SIZE, "one byte too many");
    MUT(fxb_w16(bad + 10, 5));                 CHECK(load_err(bad, n, NULL) == FXVM_E_SLOT, "iSlots below 11");

    // memory: too small a limit, N below minLeds
    { fxvm_loader_t L; CHECK(load(fxb, n, 0, NLEDS, NCH, 64, &L) == NULL && L.err == FXVM_E_MEMORY, "maxAlloc"); }
    MUT(bad[17] = 200);                        CHECK(load_err(bad, n, NULL) == FXVM_E_MEMORY, "minLeds");

    // a param default outside its range (the 2nd param: record = nConst + 1)
    fxb_init(&B, "x", 13);
    fxb_param(&B, 11, 1, 0, 10, "a");
    fxb_param(&B, 12, 11, 0, 10, "b");
    n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, &rec) == FXVM_E_SLOT && rec == 1, "param default");
    // a constant in a fixed slot
    fxb_init(&B, "x", 13); fxb_const(&B, 9, 1); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_SLOT, "const in a fixed slot");
    // a bad name
    fxb_init(&B, "bad-name", 12); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_NAME, "name char");
    // writing a runtime slot
    fxb_init(&B, "x", 12); FX_P(&B, "mov", FXVM_I, FXVM_N); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_INSTR, "write slot I");
    // reading a runtime slot is fine, writing R is fine
    fxb_init(&B, "x", 12); FX_P(&B, "mov", FXVM_R, FXVM_I); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == 0, "write R");
    // a slot out of range
    fxb_init(&B, "x", 12); FX_P(&B, "mov", FXVM_R, 12); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_INSTR, "slot out of range");
    // an array with initial data and lenMul 1
    { uint8_t d[1] = {1}; fxb_init(&B, "x", 12); fxb_array(&B, FXVM_ARR_U8, 1, 0, d, 1); n = fxb_finish(&B, fxb); }
    CHECK(load_err(fxb, n, NULL) == FXVM_E_ARRAY, "array data with lenMul");
    // an array operand out of range
    fxb_init(&B, "x", 12); fxb_array(&B, FXVM_ARR_U8, 0, 4, NULL, 0); FX_P(&B, "rd", FXVM_R, 1, FXVM_I); n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_INSTR, "array out of range");
    // an op that is not in the used ops
    fxb_init(&B, "x", 12); FX_P(&B, "mov", FXVM_R, FXVM_I); B.used[fxb_find_op("mov")] = 0; B.used[fxb_find_op("add")] = 1;
    n = fxb_finish(&B, fxb);
    CHECK(load_err(fxb, n, NULL) == FXVM_E_INSTR, "op not in used ops");
#undef MUT
}

// ---- op semantics (FX_VM_SPEC.md 7.1) ----
static fxvm_prog_t* P;
static int32_t* SL;
static void run_frame_only(void) {
    uint32_t n = fxb_finish(&B, fxb);
    P = load1(fxb, n);
    if (!P) { SL = NULL; return; }
    fxvm_render(P, 1, 1, 0, 0, NULL, rgbA);
    SL = P->slots;
}

static void test_ops(void) {
    // core
    fxb_init(&B, "ops", 40);
    fxb_const(&B, 11, 7); fxb_const(&B, 12, 0); fxb_const(&B, 13, INT32_MIN); fxb_const(&B, 14, -1);
    fxb_const(&B, 15, -7); fxb_const(&B, 16, 2);
    FX_F(&B, "div", 20, 11, 12);        // 7 / 0 = 0
    FX_F(&B, "div", 21, 13, 14);        // INT32_MIN / -1 = INT32_MIN
    FX_F(&B, "mod", 22, 15, 16);        // -7 % 2 = -1
    FX_F(&B, "shr", 23, 15, 16);        // -7 >> 2 = -2
    FX_F(&B, "shru", 24, 14, 16);       // 0xFFFFFFFF >> 2
    FX_F(&B, "mulshr", 25, 13, 16, 1);  // INT32_MIN * 2 >> 1 = INT32_MIN
    FX_F(&B, "add", 26, 13, 14);        // wraps: INT32_MIN - 1 = INT32_MAX
    FX_F(&B, "neg", 27, 13);            // -INT32_MIN = INT32_MIN
    FX_F(&B, "ldi", 28, 65535);
    FX_F(&B, "clamp", 29, 15, 12, 11);  // clamp(-7, 0, 7) = 0
    FX_F(&B, "select", 30, 12, 11, 15); // 0 ? 7 : -7 = -7
    FX_F(&B, "mod", 31, 13, 14);        // INT32_MIN % -1 = 0
    FX_F(&B, "shl", 32, 11, 28);        // shift count masked: 65535 & 31 = 31 -> 7 << 31
    FX_F(&B, "mov", 33, 11);
    FX_F(&B, "add", 33, 33, 33);        // in place: 14
    run_frame_only();
    if (SL) {
        CHECK(SL[20] == 0, "div0 %d", SL[20]);
        CHECK(SL[21] == INT32_MIN, "min/-1 %d", SL[21]);
        CHECK(SL[22] == -1, "mod %d", SL[22]);
        CHECK(SL[23] == -2, "shr %d", SL[23]);
        CHECK(SL[24] == 0x3FFFFFFF, "shru %d", SL[24]);
        CHECK(SL[25] == INT32_MIN, "mulshr %d", SL[25]);
        CHECK(SL[26] == INT32_MAX, "add wrap %d", SL[26]);
        CHECK(SL[27] == INT32_MIN, "neg %d", SL[27]);
        CHECK(SL[28] == 65535, "ldi %d", SL[28]);
        CHECK(SL[29] == 0 && SL[30] == -7 && SL[31] == 0, "clamp/select/mod %d %d %d", SL[29], SL[30], SL[31]);
        CHECK(SL[32] == INT32_MIN, "shl masked %d", SL[32]);
        CHECK(SL[33] == 14, "in place %d", SL[33]);
        fxvm_free(P);
    }

    // led math and color
    fxb_init(&B, "led", 48);
    fxb_const(&B, 11, 0); fxb_const(&B, 12, 64); fxb_const(&B, 13, 16384); fxb_const(&B, 14, 255);
    fxb_const(&B, 15, 128); fxb_const(&B, 16, 1000000); fxb_const(&B, 17, 1500); fxb_const(&B, 18, 65536);
    FX_F(&B, "sin8", 20, 12);           // 255
    FX_F(&B, "cos8", 21, 11);           // 255
    FX_F(&B, "sin16", 22, 13);          // 32767
    FX_F(&B, "cos16", 23, 13);          // 0
    FX_F(&B, "scale8", 24, 14, 14);     // 255
    FX_F(&B, "scale8", 25, 14, 11);     // 0
    FX_F(&B, "lerp8", 26, 14, 11, 14);  // 255 -> 0 at 255 = 0
    FX_F(&B, "qadd8", 27, 14, 15);      // 255
    FX_F(&B, "qsub8", 28, 15, 14);      // 0
    FX_F(&B, "sqrt16", 29, 16);         // 1000
    FX_F(&B, "beat16", 30, 17, 18);     // 1500 ms at 65536/s = 98304 & 0xFFFF = 32768
    FX_F(&B, "tri8", 31, 15);           // 254
    FX_F(&B, "hsv", 32, 33, 34, 11, 14, 14);   // red
    FX_F(&B, "pack", 35, 14, 15, 12);
    FX_F(&B, "unpack", 36, 37, 38, 35);
    FX_F(&B, "gamma8", 39, 14);         // 255
    FX_F(&B, "wheel", 40, 41, 42, 11);  // 0: red
    FX_F(&B, "blend", 43, 44, 45, 14, 11, 11, 11, 14, 11, 15);   // red -> green at 128/255
    FX_F(&B, "quad8", 46, 12);          // quad8(64) = ease8_quad(128) = 129 (FastLED)
    run_frame_only();
    if (SL) {
        CHECK(SL[20] == 255 && SL[21] == 255, "sin8 cos8 %d %d", SL[20], SL[21]);
        CHECK(SL[22] == 32767 && SL[23] == 0, "sin16 cos16 %d %d", SL[22], SL[23]);
        CHECK(SL[24] == 255 && SL[25] == 0 && SL[26] == 0, "scale8 lerp8 %d %d %d", SL[24], SL[25], SL[26]);
        CHECK(SL[27] == 255 && SL[28] == 0, "qadd qsub %d %d", SL[27], SL[28]);
        CHECK(SL[29] == 1000, "sqrt %d", SL[29]);
        CHECK(SL[30] == 32768, "beat16 %d", SL[30]);
        CHECK(SL[31] == 254, "tri8 %d", SL[31]);
        CHECK(SL[32] == 255 && SL[33] == 0 && SL[34] == 0, "hsv red %d %d %d", SL[32], SL[33], SL[34]);
        CHECK(SL[35] == ((255 << 16) | (128 << 8) | 64) && SL[36] == 255 && SL[37] == 128 && SL[38] == 64, "pack/unpack");
        CHECK(SL[39] == 255, "gamma %d", SL[39]);
        CHECK(SL[40] == 255 && SL[41] == 0 && SL[42] == 0, "wheel %d %d %d", SL[40], SL[41], SL[42]);
        CHECK(SL[43] == 127 && SL[44] == 127 && SL[45] == 0, "blend %d %d %d", SL[43], SL[44], SL[45]);
        CHECK(SL[46] == 129, "quad8 %d", SL[46]);
        fxvm_free(P);
    }

    // arrays: bounds, wrap, shift, fill, initial data
    {
        uint8_t init[4] = {10, 20, 30, 40};
        fxb_init(&B, "arr", 30);
        uint8_t a = fxb_array(&B, FXVM_ARR_U8, 0, 4, init, 4);
        uint8_t w = fxb_array(&B, FXVM_ARR_I32, 0, 3, NULL, 0);
        fxb_const(&B, 11, 0); fxb_const(&B, 12, 4); fxb_const(&B, 13, -1); fxb_const(&B, 14, 1); fxb_const(&B, 15, 300);
        FX_F(&B, "rd", 20, a, 12);          // out of range: 0
        FX_F(&B, "rdw", 21, a, 13);         // wraps: a[3] = 40
        FX_F(&B, "wr", a, 11, 15);          // u8 keeps the low bits: 300 -> 44
        FX_F(&B, "rd", 22, a, 11);
        FX_F(&B, "wr", a, 12, 15);          // out of range: nothing
        FX_F(&B, "shift", a, 14);           // {0, 44, 20, 30}
        FX_F(&B, "rd", 23, a, 14);          // 44
        FX_F(&B, "rd", 24, a, 11);          // 0
        FX_F(&B, "fill", w, 13);
        FX_F(&B, "rd", 25, w, 14);          // -1
        FX_F(&B, "len", 26, a);
        FX_F(&B, "shift", a, 13);           // back: {44, 20, 30, 0}
        FX_F(&B, "rd", 27, a, 11);
        run_frame_only();
        if (SL) {
            CHECK(SL[20] == 0 && SL[21] == 40 && SL[22] == 44, "rd/rdw/wr %d %d %d", SL[20], SL[21], SL[22]);
            CHECK(SL[23] == 44 && SL[24] == 0, "shift %d %d", SL[23], SL[24]);
            CHECK(SL[25] == -1 && SL[26] == 4 && SL[27] == 44, "fill/len/shift back %d %d %d", SL[25], SL[26], SL[27]);
            fxvm_free(P);
        }
        // a per-LED array (lenMul 1): N * NC entries
        fxb_init(&B, "arrn", 12);
        fxb_array(&B, FXVM_ARR_U16, 1, 2, NULL, 0);
        uint32_t n = fxb_finish(&B, fxb);
        fxvm_prog_t* q = load1(fxb, n);
        CHECK(q && q->arrays[0].len == NLEDS * NCH + 2, "lenMul length %u", q ? q->arrays[0].len : 0);
        if (q) fxvm_free(q);
    }

    // random: the fixed seed gives the same numbers every load
    {
        fxb_init(&B, "rnd", 20);
        fxb_const(&B, 11, 10); fxb_const(&B, 12, 20);
        FX_F(&B, "random8", 13); FX_F(&B, "random16", 14); FX_F(&B, "randrange", 15, 11, 12);
        FX_F(&B, "hash", 16, 11, 12); FX_F(&B, "noise8", 17, 11, 12);
        run_frame_only();
        if (SL) {
            int32_t a = SL[13], b = SL[14], c = SL[15];
            CHECK(a >= 0 && a < 256 && b >= 0 && b < 65536 && c >= 10 && c < 20, "random ranges %d %d %d", a, b, c);
            CHECK(SL[16] >= 0 && SL[16] < 65536 && SL[17] >= 0 && SL[17] < 256, "hash noise %d %d", SL[16], SL[17]);
            fxvm_free(P);
            run_frame_only();
            CHECK(SL && SL[13] == a && SL[14] == b && SL[15] == c, "random not repeatable");
            if (SL) fxvm_free(P);
        }
    }
}

// ---- runtime: reverse order, prev ----
static void test_runtime(void) {
    // R = prev(...).r + 1 at the same LED: counts frames per LED through the previous frame
    fxb_init(&B, "prev", 16);
    FX_P(&B, "mul", 11, FXVM_C, FXVM_N);
    FX_P(&B, "add", 11, 11, FXVM_I);
    FX_P(&B, "prev", 12, 13, 14, 15, 11);
    fxb_const(&B, 15, 0);
    FX_P(&B, "ldi", 15, 1);
    FX_P(&B, "add", FXVM_R, 12, 15);
    FX_P(&B, "mov", FXVM_G, FXVM_C);
    FX_P(&B, "mov", FXVM_B, FXVM_I);
    uint32_t n = fxb_finish(&B, fxb);
    fxvm_prog_t* p = load1(fxb, n);
    if (!p) { CHECK(0, "prev program"); return; }
    memset(rgbA, 0, sizeof(rgbA));
    uint8_t* cur = rgbB; uint8_t* prv = rgbA;
    for (int f = 0; f < 5; f++) { fxvm_render(p, NLEDS, NCH, f * 20, 20, prv, cur); uint8_t* t = cur; cur = prv; prv = t; }
    // prv = the last frame
    CHECK(prv[0] == 5 && prv[(3 * NLEDS + 7) * 3] == 5, "prev counter %u", prv[0]);
    CHECK(prv[(3 * NLEDS + 7) * 3 + 1] == 3 && prv[(3 * NLEDS + 7) * 3 + 2] == 7, "C and I");
    fxvm_free(p);

    // reverse order: a per-channel running value, R = how many pixels ran before this one in the channel
    fxb_init(&B, "rev", 13);
    B.flags = 0x02;
    FX_F(&B, "ldi", 11, 0);
    FX_P(&B, "mov", FXVM_R, 11);
    FX_P(&B, "ldi", 12, 1);
    FX_P(&B, "add", 11, 11, 12);
    n = fxb_finish(&B, fxb);
    p = load1(fxb, n);
    if (!p) { CHECK(0, "reverse program"); return; }
    fxvm_render(p, 10, 1, 0, 0, NULL, rgbA);
    CHECK(rgbA[9 * 3] == 0 && rgbA[0] == 9, "reverse order: last %u first %u", rgbA[9 * 3], rgbA[0]);
    fxvm_free(p);
}

int main(void) {
    srand(2);
    printf("ops: %u, op hash %08x\n", fxvm_op_count(), fxvm_op_hash());
    test_rainbow();
    test_reject();
    test_ops();
    test_runtime();
    printf(fails ? "%d FAILED\n" : "all OK\n", fails);
    return fails != 0;
}
