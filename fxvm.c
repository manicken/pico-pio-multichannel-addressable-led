// FX VM: loader, ops and runtime (dalhalla-iot docs/FX_VM_SPEC.md). No Pico SDK code, see fxvm.h.
#include "fxvm.h"

#include <stdlib.h>
#include <string.h>

#include "fxvm_tables.h"

// =====================================================================================================================
// ops
// =====================================================================================================================
// A step is cells: s[0] = the function, s[1..n] = the operands in signature order. Every op reads all its inputs
// before it writes, so an output may be the same slot as an input. All math is on int32 with wrap-around through
// uint32 (no undefined behaviour), and every op is total (FX_VM_SPEC.md rule 6, the exact definitions in 7.1).

#define OP(name) static const fxvm_cell* op_##name(const fxvm_cell* s)
#define I(k)     (*s[k].i)
#define A(k)     (s[k].a)
#define CI(k)    (s[k].c)
#define NEXT(n)  return s + 1 + (n)

// the program and frame the ops work in (one frame runs at a time on one core)
static fxvm_prog_t*   g_cur;
static const uint8_t* g_prev;
static uint32_t       g_prevCount;

static inline int32_t wadd(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
static inline int32_t wsub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
static inline int32_t wmul(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }

OP(end) { (void)s; return NULL; }

// ---- core ----
OP(mov)    { I(1) = I(2); NEXT(2); }
OP(ldi)    { I(1) = CI(2); NEXT(2); }
OP(add)    { I(1) = wadd(I(2), I(3)); NEXT(3); }
OP(sub)    { I(1) = wsub(I(2), I(3)); NEXT(3); }
OP(mul)    { I(1) = wmul(I(2), I(3)); NEXT(3); }
OP(div)    {
    int32_t a = I(2), b = I(3);
    I(1) = b == 0 ? 0 : (b == -1 ? (int32_t)(0u - (uint32_t)a) : a / b);   // INT32_MIN / -1 = INT32_MIN
    NEXT(3);
}
OP(mod)    {
    int32_t a = I(2), b = I(3);
    I(1) = (b == 0 || b == -1) ? 0 : a % b;   // the sign of a (C)
    NEXT(3);
}
OP(neg)    { I(1) = (int32_t)(0u - (uint32_t)I(2)); NEXT(2); }
OP(abs)    { int32_t a = I(2); I(1) = a < 0 ? (int32_t)(0u - (uint32_t)a) : a; NEXT(2); }
OP(min)    { int32_t a = I(2), b = I(3); I(1) = a < b ? a : b; NEXT(3); }
OP(max)    { int32_t a = I(2), b = I(3); I(1) = a > b ? a : b; NEXT(3); }
OP(clamp)  { int32_t x = I(2), lo = I(3), hi = I(4); I(1) = x < lo ? lo : (x > hi ? hi : x); NEXT(4); }
OP(select) { int32_t c = I(2), a = I(3), b = I(4); I(1) = c ? a : b; NEXT(4); }
OP(lt)     { I(1) = I(2) <  I(3); NEXT(3); }
OP(le)     { I(1) = I(2) <= I(3); NEXT(3); }
OP(gt)     { I(1) = I(2) >  I(3); NEXT(3); }
OP(ge)     { I(1) = I(2) >= I(3); NEXT(3); }
OP(eq)     { I(1) = I(2) == I(3); NEXT(3); }
OP(ne)     { I(1) = I(2) != I(3); NEXT(3); }
OP(and)    { I(1) = I(2) & I(3); NEXT(3); }
OP(or)     { I(1) = I(2) | I(3); NEXT(3); }
OP(xor)    { I(1) = I(2) ^ I(3); NEXT(3); }
OP(not)    { I(1) = ~I(2); NEXT(2); }
OP(shl)    { I(1) = (int32_t)((uint32_t)I(2) << (I(3) & 31)); NEXT(3); }
OP(shr)    {   // arithmetic: the sign is kept (written without >> on a negative number)
    int32_t a = I(2); uint32_t k = (uint32_t)I(3) & 31;
    I(1) = a < 0 ? (int32_t)~(~(uint32_t)a >> k) : (int32_t)((uint32_t)a >> k);
    NEXT(3);
}
OP(shru)   { I(1) = (int32_t)((uint32_t)I(2) >> (I(3) & 31)); NEXT(3); }
OP(mulshr) {   // (a * b) >> c with a 64-bit product, arithmetic shift, c = 0..63
    int64_t p = (int64_t)I(2) * (int64_t)I(3); uint32_t k = (uint32_t)CI(4) & 63;
    I(1) = (int32_t)(p < 0 ? ~(int64_t)(~(uint64_t)p >> k) : (int64_t)((uint64_t)p >> k));
    NEXT(4);
}

// ---- led math (FastLED style, 8 bit values) ----
static inline uint32_t scale8(uint32_t i, uint32_t sc) { return ((i & 255) * (1 + (sc & 255))) >> 8; }
static inline uint32_t tri8(uint32_t x) { x &= 255; if (x & 0x80) x = 255 - x; return x << 1; }
static uint32_t ease8_quad(uint32_t i) {
    uint32_t j = i & 255;
    if (j & 0x80) j = 255 - j;
    uint32_t jj2 = scale8(j, j) << 1;
    if (i & 0x80) jj2 = 255 - jj2;
    return jj2 & 255;
}
static uint32_t ease8_cubic(uint32_t i) {
    i &= 255;
    uint32_t ii = scale8(i, i), iii = scale8(ii, i);
    uint32_t r1 = (3 * ii - 2 * iii) & 0xFFFF;
    return (r1 & 0x100) ? 255 : (r1 & 255);
}
static inline int32_t sin16(uint32_t x) {
    uint32_t idx = (x >> 8) & 255, f = x & 255;
    int32_t a = FXVM_SIN16[idx], b = FXVM_SIN16[(idx + 1) & 255];
    int32_t d = (b - a) * (int32_t)f;    // |d| < 2^24
    return a + (d < 0 ? -((-d + 255) >> 8) : (d >> 8));   // floor division by 256
}
static inline uint32_t lerp8(uint32_t a, uint32_t b, uint32_t f) {
    a &= 255; b &= 255; f &= 255;
    int32_t d = ((int32_t)b - (int32_t)a) * (int32_t)f;
    return (uint32_t)((int32_t)a + (d < 0 ? -((-d + 255) >> 8) : (d >> 8)));
}
static uint32_t isqrt32(uint32_t x) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > x) bit >>= 2;
    while (bit) {
        if (x >= r + bit) { x -= r + bit; r = (r >> 1) + bit; } else r >>= 1;
        bit >>= 2;
    }
    return r;
}
static inline int32_t beat(int32_t t, int32_t speed, uint32_t mask) {
    int64_t p = (int64_t)t * speed / 1000;   // truncates toward 0
    return (int32_t)((uint64_t)p & mask);
}

OP(sin8)    { I(1) = FXVM_SIN8[I(2) & 255]; NEXT(2); }
OP(cos8)    { I(1) = FXVM_SIN8[(I(2) + 64) & 255]; NEXT(2); }
OP(sin16)   { I(1) = sin16((uint32_t)I(2)); NEXT(2); }
OP(cos16)   { I(1) = sin16((uint32_t)I(2) + 16384); NEXT(2); }
OP(tri8)    { I(1) = (int32_t)tri8((uint32_t)I(2)); NEXT(2); }
OP(quad8)   { I(1) = (int32_t)ease8_quad(tri8((uint32_t)I(2))); NEXT(2); }
OP(cubic8)  { I(1) = (int32_t)ease8_cubic(tri8((uint32_t)I(2))); NEXT(2); }
OP(scale8)  { I(1) = (int32_t)scale8((uint32_t)I(2), (uint32_t)I(3)); NEXT(3); }
OP(scale16) { I(1) = (int32_t)(((uint32_t)I(2) & 0xFFFF) * (1 + ((uint32_t)I(3) & 0xFFFF)) >> 16); NEXT(3); }
OP(lerp8)   { I(1) = (int32_t)lerp8((uint32_t)I(2), (uint32_t)I(3), (uint32_t)I(4)); NEXT(4); }
OP(qadd8)   { uint32_t v = ((uint32_t)I(2) & 255) + ((uint32_t)I(3) & 255); I(1) = v > 255 ? 255 : (int32_t)v; NEXT(3); }
OP(qsub8)   { int32_t v = (I(2) & 255) - (I(3) & 255); I(1) = v < 0 ? 0 : v; NEXT(3); }
OP(sqrt16)  { int32_t x = I(2); I(1) = x <= 0 ? 0 : (int32_t)isqrt32((uint32_t)x); NEXT(2); }
OP(beat8)   { I(1) = beat(I(2), I(3), 0xFF); NEXT(3); }
OP(beat16)  { I(1) = beat(I(2), I(3), 0xFFFF); NEXT(3); }

// ---- color ----
// h: 0..65535 = one turn, s and v 0..255 (the same as fx_hsv16 in fx_core.c)
static void hsv16(uint32_t h, uint32_t sat, uint32_t v, uint32_t* r, uint32_t* g, uint32_t* b) {
    uint32_t h6 = (h & 0xFFFF) * 6, sector = h6 >> 16, f = (h6 >> 8) & 0xFF;
    uint32_t p = v * (255 - sat) / 255;
    uint32_t q = v * (255 - sat * f / 255) / 255;
    uint32_t t = v * (255 - sat * (255 - f) / 255) / 255;
    switch (sector) {
        case 0:  *r = v; *g = t; *b = p; break;
        case 1:  *r = q; *g = v; *b = p; break;
        case 2:  *r = p; *g = v; *b = t; break;
        case 3:  *r = p; *g = q; *b = v; break;
        case 4:  *r = t; *g = p; *b = v; break;
        default: *r = v; *g = p; *b = q; break;
    }
}
OP(hsv) {
    uint32_t r, g, b;
    hsv16(((uint32_t)I(4) & 255) << 8, (uint32_t)I(5) & 255, (uint32_t)I(6) & 255, &r, &g, &b);
    I(1) = (int32_t)r; I(2) = (int32_t)g; I(3) = (int32_t)b;
    NEXT(6);
}
OP(hsv16) {
    uint32_t r, g, b;
    hsv16((uint32_t)I(4), (uint32_t)I(5) & 255, (uint32_t)I(6) & 255, &r, &g, &b);
    I(1) = (int32_t)r; I(2) = (int32_t)g; I(3) = (int32_t)b;
    NEXT(6);
}
OP(wheel) {   // 0..255: red -> green -> blue -> red
    uint32_t x = 255 - ((uint32_t)I(4) & 255), r, g, b;
    if (x < 85)       { r = 255 - x * 3; g = 0; b = x * 3; }
    else if (x < 170) { x -= 85;  r = 0; g = x * 3; b = 255 - x * 3; }
    else              { x -= 170; r = x * 3; g = 255 - x * 3; b = 0; }
    I(1) = (int32_t)r; I(2) = (int32_t)g; I(3) = (int32_t)b;
    NEXT(4);
}
OP(blend) {   // r1 g1 b1 r2 g2 b2 f: lerp8 of every channel
    uint32_t f = (uint32_t)I(10);
    uint32_t r = lerp8((uint32_t)I(4), (uint32_t)I(7), f);
    uint32_t g = lerp8((uint32_t)I(5), (uint32_t)I(8), f);
    uint32_t b = lerp8((uint32_t)I(6), (uint32_t)I(9), f);
    I(1) = (int32_t)r; I(2) = (int32_t)g; I(3) = (int32_t)b;
    NEXT(10);
}
OP(pack)   { I(1) = ((I(2) & 255) << 16) | ((I(3) & 255) << 8) | (I(4) & 255); NEXT(4); }
OP(unpack) { int32_t v = I(4); I(1) = (v >> 16) & 255; I(2) = (v >> 8) & 255; I(3) = v & 255; NEXT(4); }
OP(gamma8) { I(1) = FXVM_GAMMA8[I(2) & 255]; NEXT(2); }
OP(prev) {    // the last shown frame at LED index C * N + I (before brightness); w is 0 on RGB
    int32_t idx = I(5);
    int32_t r = 0, g = 0, b = 0;
    if (g_prev != NULL && idx >= 0 && (uint32_t)idx < g_prevCount) {
        const uint8_t* p = g_prev + (uint32_t)idx * 3;
        r = p[0]; g = p[1]; b = p[2];
    }
    I(1) = r; I(2) = g; I(3) = b; I(4) = 0;
    NEXT(5);
}

// ---- random ----
static inline uint32_t rng_next(void) {
    uint32_t x = g_cur->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_cur->rng = x;
    return x;
}
static inline uint32_t mix32(uint32_t x) {   // lowbias32
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}
static inline uint32_t smooth8(uint32_t f) { return (f * f * (768 - 2 * f)) >> 16; }   // smoothstep, 0..255
OP(random8)   { I(1) = (int32_t)(rng_next() >> 24); NEXT(1); }
OP(random16)  { I(1) = (int32_t)(rng_next() >> 16); NEXT(1); }
OP(randrange) {   // lo .. hi-1, lo when hi <= lo
    int32_t lo = I(2), hi = I(3);
    uint32_t r = rng_next() >> 16;
    I(1) = hi > lo ? wadd(lo, (int32_t)(((uint64_t)r * (uint32_t)wsub(hi, lo)) >> 16)) : lo;
    NEXT(3);
}
OP(hash)    { I(1) = (int32_t)(mix32((uint32_t)I(2) ^ ((uint32_t)I(3) * 0x9E3779B9u)) & 0xFFFF); NEXT(3); }
OP(noise8)  {   // 2D value noise, x and y in Q8 (256 = one cell), 0..255
    int32_t x = I(2), y = I(3);
    uint32_t cx = (uint32_t)(x >> 8), cy = (uint32_t)(y >> 8);   // floor (arithmetic shift on gcc/clang and in JS)
    uint32_t fx = smooth8((uint32_t)x & 255), fy = smooth8((uint32_t)y & 255);
#define NV(a, b) (mix32((a) * 0x8DA6B343u ^ (b) * 0xD8163841u) & 255)
    uint32_t top = lerp8(NV(cx, cy), NV(cx + 1, cy), fx);
    uint32_t bot = lerp8(NV(cx, cy + 1), NV(cx + 1, cy + 1), fx);
#undef NV
    I(1) = (int32_t)lerp8(top, bot, fy);
    NEXT(3);
}

// ---- arrays ----
static inline int32_t arr_get(const fxvm_array_t* a, uint32_t i) {
    switch (a->type) {
        case FXVM_ARR_U8:  return ((const uint8_t*)a->data)[i];
        case FXVM_ARR_U16: return ((const uint16_t*)a->data)[i];
        default:           return ((const int32_t*)a->data)[i];
    }
}
static inline void arr_set(const fxvm_array_t* a, uint32_t i, int32_t v) {
    switch (a->type) {
        case FXVM_ARR_U8:  ((uint8_t*)a->data)[i] = (uint8_t)v; break;
        case FXVM_ARR_U16: ((uint16_t*)a->data)[i] = (uint16_t)v; break;
        default:           ((int32_t*)a->data)[i] = v; break;
    }
}
static inline uint32_t wrap_idx(int32_t i, uint32_t len) {
    int32_t m = (int32_t)(i % (int32_t)len);
    return (uint32_t)(m < 0 ? m + (int32_t)len : m);
}
OP(rd)  { const fxvm_array_t* a = A(2); int32_t i = I(3); I(1) = (i >= 0 && (uint32_t)i < a->len) ? arr_get(a, (uint32_t)i) : 0; NEXT(3); }
OP(wr)  { const fxvm_array_t* a = A(1); int32_t i = I(2); if (i >= 0 && (uint32_t)i < a->len) arr_set(a, (uint32_t)i, I(3)); NEXT(3); }
OP(rdw) { const fxvm_array_t* a = A(2); I(1) = arr_get(a, wrap_idx(I(3), a->len)); NEXT(3); }
OP(wrw) { const fxvm_array_t* a = A(1); arr_set(a, wrap_idx(I(2), a->len), I(3)); NEXT(3); }
OP(fill) { const fxvm_array_t* a = A(1); int32_t v = I(2); for (uint32_t i = 0; i < a->len; i++) arr_set(a, i, v); NEXT(2); }
OP(shift) {   // a[i] = a[i - k], the places that open up become 0
    const fxvm_array_t* a = A(1); int32_t k = I(2); uint32_t n = a->len;
    if (k > 0) {
        uint32_t uk = (uint32_t)k;
        for (uint32_t i = n; i-- > 0;) arr_set(a, i, i >= uk ? arr_get(a, i - uk) : 0);
    } else if (k < 0) {
        uint32_t uk = k == INT32_MIN ? 0x80000000u : (uint32_t)(-k);
        for (uint32_t i = 0; i < n; i++) arr_set(a, i, (uk < n && i < n - uk) ? arr_get(a, i + uk) : 0);
    }
    NEXT(2);
}
OP(len) { I(1) = (int32_t)A(2)->len; NEXT(2); }

// ---- the table (FX_VM_SPEC.md 7): index = opcode, a missing index is reserved ----
#define P  FXVM_PURE
#define ST FXVM_STATEFUL
#define AR FXVM_ARRAY
#define E(idx, nm, sg, fl) [idx] = { #nm, sg, fl, op_##nm }
static const fxvm_opdef_t OPS[] = {
    // core (1)
    E(1, mov, "i=i", P),     E(2, add, "i=ii", P),    E(3, sub, "i=ii", P),     E(4, mul, "i=ii", P),
    E(5, div, "i=ii", P),    E(6, mod, "i=ii", P),    E(7, neg, "i=i", P),      E(8, abs, "i=i", P),
    E(9, min, "i=ii", P),    E(10, max, "i=ii", P),   E(11, clamp, "i=iii", P), E(12, select, "i=iii", P),
    E(13, lt, "i=ii", P),    E(14, le, "i=ii", P),    E(15, gt, "i=ii", P),     E(16, ge, "i=ii", P),
    E(17, eq, "i=ii", P),    E(18, ne, "i=ii", P),    E(19, and, "i=ii", P),    E(20, or, "i=ii", P),
    E(21, xor, "i=ii", P),   E(22, not, "i=i", P),    E(23, shl, "i=ii", P),    E(24, shr, "i=ii", P),
    E(25, shru, "i=ii", P),  E(26, mulshr, "i=iic", P), E(27, ldi, "i=c", P),
    // led math (32)
    E(32, sin8, "i=i", P),   E(33, cos8, "i=i", P),   E(34, sin16, "i=i", P),   E(35, cos16, "i=i", P),
    E(36, tri8, "i=i", P),   E(37, quad8, "i=i", P),  E(38, cubic8, "i=i", P),  E(39, scale8, "i=ii", P),
    E(40, scale16, "i=ii", P), E(41, lerp8, "i=iii", P), E(42, qadd8, "i=ii", P), E(43, qsub8, "i=ii", P),
    E(44, sqrt16, "i=i", P), E(45, beat8, "i=ii", P), E(46, beat16, "i=ii", P),
    // color (64)
    E(64, hsv, "iii=iii", P), E(65, hsv16, "iii=iii", P), E(66, wheel, "iii=i", P),
    E(67, blend, "iii=iiiiiii", P), E(68, pack, "i=iii", P), E(69, unpack, "iii=i", P),
    E(70, gamma8, "i=i", P), E(71, prev, "iiii=i", ST),
    // random (96)
    E(96, random8, "i=", ST), E(97, random16, "i=", ST), E(98, randrange, "i=ii", ST),
    E(99, hash, "i=ii", P),  E(100, noise8, "i=ii", P),
    // arrays (128)
    E(128, rd, "i=ai", ST | AR), E(129, wr, "=aii", ST | AR), E(130, rdw, "i=ai", ST | AR),
    E(131, wrw, "=aii", ST | AR), E(132, fill, "=ai", ST | AR), E(133, shift, "=ai", ST | AR),
    E(134, len, "i=a", P | AR),
};
#undef E
#undef P
#undef ST
#undef AR
#define OP_COUNT ((uint32_t)(sizeof(OPS) / sizeof(OPS[0])))

uint32_t fxvm_op_count(void) { return OP_COUNT; }
const fxvm_opdef_t* fxvm_op(uint32_t index) { return (index < OP_COUNT && OPS[index].fn) ? &OPS[index] : NULL; }

uint32_t fxvm_op_arity(const char* sig) {
    uint32_t n = 0;
    for (; *sig; sig++) if (*sig != '=') n++;
    return n;
}

static uint32_t fnv1a(uint32_t h, const uint8_t* p, uint32_t n) {
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}
uint16_t fxvm_op_fp(const char* name, const char* sig) {
    uint32_t h = fnv1a(2166136261u, (const uint8_t*)name, (uint32_t)strlen(name) + 1);   // the name and its 0x00
    h = fnv1a(h, (const uint8_t*)sig, (uint32_t)strlen(sig));
    return (uint16_t)((h >> 16) ^ (h & 0xFFFF));
}
uint32_t fxvm_op_hash(void) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < OP_COUNT; i++) {
        if (!OPS[i].fn) continue;
        uint16_t fp = fxvm_op_fp(OPS[i].name, OPS[i].sig);
        uint8_t row[3] = { (uint8_t)i, (uint8_t)fp, (uint8_t)(fp >> 8) };
        h = fnv1a(h, row, 3);
    }
    return h;
}

// =====================================================================================================================
// CRC-32 (IEEE, reflected 0xEDB88320), nibble table
// =====================================================================================================================
static const uint32_t CRC_NIB[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};
uint32_t fxvm_crc32(uint32_t crc, const uint8_t* p, uint32_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ CRC_NIB[crc & 15];
        crc = (crc >> 4) ^ CRC_NIB[crc & 15];
    }
    return ~crc;
}

// =====================================================================================================================
// loader
// =====================================================================================================================
enum { S_HDR, S_HDR_EXTRA, S_USED, S_ARR, S_CONST, S_PARAM, S_NAMES, S_CODE, S_DATA, S_DONE, S_ERR };

#define MAX_ARRAY_ENTRIES 65536u

static uint32_t rd16(const uint8_t* p) { return p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | (rd16(p + 2) << 16); }
static size_t   align8(size_t v) { return (v + 7) & ~(size_t)7; }
static uint32_t arr_esize(uint8_t type) { return type == FXVM_ARR_U8 ? 1 : (type == FXVM_ARR_U16 ? 2 : 4); }

static uint8_t fail(fxvm_loader_t* L, uint8_t err, uint32_t record) {
    if (L->state != S_ERR) {
        L->err = err;
        L->errRecord = (uint16_t)(record > 0xFFFF ? 0xFFFF : record);
        L->state = S_ERR;
        if (L->prog) { free(L->prog); L->prog = NULL; }
    }
    return L->err;
}

void fxvm_loader_begin(fxvm_loader_t* L, int32_t N, int32_t NC, uint32_t maxAlloc) {
    memset(L, 0, sizeof(*L));
    L->N = N; L->NC = NC; L->maxAlloc = maxAlloc;
    L->state = S_HDR;
    L->bufNeed = FXVM_HEADER_SIZE;   // the header is collected in hdr, not buf
}

void fxvm_loader_abort(fxvm_loader_t* L) {
    if (L->prog) { free(L->prog); L->prog = NULL; }
    L->state = S_ERR;
}

void fxvm_free(fxvm_prog_t* p) { free(p); }

// ---- the one allocation, after the arrays section (check 5) ----
static uint8_t alloc_prog(fxvm_loader_t* L) {
    if (L->N < (int32_t)L->minLeds || L->N < 1 || L->NC < 1) return fail(L, FXVM_E_MEMORY, 0);
    uint32_t nInstr = (uint32_t)L->nFrame + L->nPixel;
    if (L->codeBytes < 2 * nInstr || (L->codeBytes & 1)) return fail(L, FXVM_E_INSTR, 0);
    uint32_t nCells = nInstr + (L->codeBytes - 2 * nInstr) / 2 + 2;
    uint32_t dataNeed = 0;
    size_t size = align8(sizeof(fxvm_prog_t));
    size_t offSlots = size;   size += align8((size_t)L->iSlots * 4);
    size_t offArr = size;     size += align8((size_t)L->nArr * sizeof(fxvm_array_t));
    size_t offPar = size;     size += align8((size_t)L->nParam * sizeof(fxvm_param_t));
    size_t offNames = size;   size += align8((size_t)L->nameBytes + 1);
    size_t offCells = size;   size += (size_t)nCells * sizeof(fxvm_cell);
    size_t offData[FXVM_MAX_ARRAYS];
    for (uint32_t k = 0; k < L->nArr; k++) {
        size = align8(size);
        offData[k] = size;
        uint32_t bytes = L->arr[k].len * arr_esize(L->arr[k].type);
        size += bytes;
        if (L->arr[k].flags & 1) dataNeed += bytes;
    }
    size = align8(size);
    if (size > L->maxAlloc) return fail(L, FXVM_E_MEMORY, 0);
    if (dataNeed != L->dataBytes) return fail(L, FXVM_E_ARRAY, L->nArr);   // the data section must fill them exactly

    uint8_t* m = (uint8_t*)calloc(1, size);
    if (!m) return fail(L, FXVM_E_MEMORY, 1);
    fxvm_prog_t* p = (fxvm_prog_t*)m;
    p->allocSize = (uint32_t)size;
    p->flags = L->hflags;
    p->nSlots = L->iSlots;
    p->slots = (int32_t*)(m + offSlots);
    p->nArr = L->nArr;
    p->arrays = (fxvm_array_t*)(m + offArr);
    p->nParam = L->nParam;
    p->params = (fxvm_param_t*)(m + offPar);
    for (uint32_t k = 0; k < L->nArr; k++) {
        p->arrays[k].data = m + offData[k];
        p->arrays[k].len = L->arr[k].len;
        p->arrays[k].type = L->arr[k].type;
    }
    L->namePtr = (char*)(m + offNames);
    L->cell = (fxvm_cell*)(m + offCells);
    L->cellEnd = L->cell + nCells;
    L->prog = p;
    return FXVM_OK;
}

static uint8_t put_end(fxvm_loader_t* L) {
    if (L->cell >= L->cellEnd) return fail(L, FXVM_E_INSTR, L->instr);
    (L->cell++)->fn = op_end;
    return FXVM_OK;
}

// frame end / pixel end once their instruction counts are reached (bit 0 frame ended, bit 1 pixel ended)
static uint8_t code_bounds(fxvm_loader_t* L) {
    if (!(L->codeFlags & 1) && L->instr == L->nFrame) {
        if (put_end(L)) return L->err;
        L->prog->pixel = L->cell;
        L->codeFlags |= 1;
    }
    if ((L->codeFlags & 1) && !(L->codeFlags & 2) && L->instr == (uint32_t)L->nFrame + L->nPixel) {
        if (put_end(L)) return L->err;
        L->codeFlags |= 2;
    }
    return FXVM_OK;
}

static void first_data_array(fxvm_loader_t* L, uint32_t from) {
    L->dataArr = from;
    while (L->dataArr < L->nArr && !(L->arr[L->dataArr].flags & 1)) L->dataArr++;
    L->dataPos = 0;
}

// leaves the finished section and enters the next one (skipping empty ones, with their entry and exit checks)
static uint8_t advance(fxvm_loader_t* L) {
    for (;;) {
        // exit actions
        switch (L->state) {
            case S_ARR:   if (alloc_prog(L)) return L->err; break;
            case S_NAMES: if (L->nameLeft != 0 || L->nameIdx != 1u + L->nParam) return fail(L, FXVM_E_NAME, L->nameIdx); break;
            case S_CODE:
                if (L->bufLen != 0 || L->instr != (uint32_t)L->nFrame + L->nPixel || (L->codeFlags & 3) != 3)
                    return fail(L, FXVM_E_INSTR, L->instr);
                break;
            default: break;
        }
        // the next section
        uint32_t count = 0;
        L->rec = 0; L->bufLen = 0;
        switch (L->state) {
            case S_HDR:
            case S_HDR_EXTRA: L->state = S_USED;  count = L->nUsedOps; L->bufNeed = 4;  break;
            case S_USED:      L->state = S_ARR;   count = L->nArr;     L->bufNeed = 6;  break;
            case S_ARR:       L->state = S_CONST; count = L->nConst;   L->bufNeed = 6;  break;
            case S_CONST:     L->state = S_PARAM; count = L->nParam;   L->bufNeed = 14; break;
            case S_PARAM:
                L->state = S_NAMES; count = L->secLeft = L->nameBytes;
                if (count == 0) return fail(L, FXVM_E_NAME, 0);
                break;
            case S_NAMES:
                L->state = S_CODE; count = L->secLeft = L->codeBytes; L->bufNeed = 2;
                L->prog->frame = L->cell;
                if (code_bounds(L)) return L->err;
                break;
            case S_CODE:
                L->state = S_DATA; count = L->secLeft = L->dataBytes;
                first_data_array(L, 0);
                break;
            default:          L->state = S_DONE; return FXVM_OK;
        }
        if (count) return FXVM_OK;
    }
}

// ---- records ----
static uint8_t on_used(fxvm_loader_t* L, const uint8_t* r) {
    uint32_t op = r[0], arity = r[1], fp = rd16(r + 2);
    const fxvm_opdef_t* d = fxvm_op(op);
    if (op >= L->opCount || d == NULL) return fail(L, FXVM_E_USEDOP, L->rec);
    if (arity != fxvm_op_arity(d->sig) || fp != fxvm_op_fp(d->name, d->sig)) return fail(L, FXVM_E_USEDOP, L->rec);
    L->used[op >> 3] |= (uint8_t)(1u << (op & 7));
    L->usedArity[op] = (uint8_t)arity;
    return FXVM_OK;
}

static uint8_t on_array(fxvm_loader_t* L, const uint8_t* r) {
    uint32_t k = L->rec, type = r[0], flags = r[1], lenMul = rd16(r + 2), lenAdd = rd16(r + 4);
    if (type > FXVM_ARR_I32 || ((flags & 1) && lenMul != 0)) return fail(L, FXVM_E_ARRAY, k);
    uint64_t len = (uint64_t)lenMul * (uint64_t)L->N * (uint64_t)L->NC + lenAdd;
    if (len == 0 || len > MAX_ARRAY_ENTRIES) return fail(L, FXVM_E_ARRAY, k);
    L->arr[k].type = (uint8_t)type;
    L->arr[k].flags = (uint8_t)flags;
    L->arr[k].len = (uint32_t)len;
    return FXVM_OK;
}

static uint8_t on_const(fxvm_loader_t* L, const uint8_t* r) {
    uint32_t slot = rd16(r);
    if (slot < FXVM_FIRST_FREE || slot >= L->iSlots) return fail(L, FXVM_E_SLOT, L->rec);
    L->prog->slots[slot] = (int32_t)rd32(r + 2);
    return FXVM_OK;
}

static uint8_t on_param(fxvm_loader_t* L, const uint8_t* r) {
    uint32_t slot = rd16(r);
    int32_t def = (int32_t)rd32(r + 2), mn = (int32_t)rd32(r + 6), mx = (int32_t)rd32(r + 10);
    if (slot < FXVM_FIRST_FREE || slot >= L->iSlots || mn > mx || def < mn || def > mx)
        return fail(L, FXVM_E_SLOT, L->nConst + L->rec);   // record: constants first, then params
    fxvm_param_t* p = &L->prog->params[L->rec];
    p->slot = (uint16_t)slot; p->def = def; p->min = mn; p->max = mx;
    L->prog->slots[slot] = def;
    return FXVM_OK;
}

static uint8_t on_name_byte(fxvm_loader_t* L, uint8_t b) {
    if (L->nameLeft == 0) {   // the length byte of the next name
        if (b < 1 || b > FXVM_NAME_MAX || L->nameIdx >= 1u + L->nParam) return fail(L, FXVM_E_NAME, L->nameIdx);
        if (L->nameIdx == 0) L->prog->name = L->namePtr;
        else L->prog->params[L->nameIdx - 1].name = L->namePtr;
        L->nameLeft = b;
        return FXVM_OK;
    }
    int ok = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '_';
    if (!ok) return fail(L, FXVM_E_NAME, L->nameIdx);
    *L->namePtr++ = (char)b;
    if (--L->nameLeft == 0) { *L->namePtr++ = '\0'; L->nameIdx++; }
    return FXVM_OK;
}

// an instruction in buf: op, n, operands; resolved into one step
static uint8_t on_instr(fxvm_loader_t* L) {
    const uint8_t* r = L->buf;
    uint32_t op = r[0], n = r[1];
    const fxvm_opdef_t* d = fxvm_op(op);
    if (L->cell + 1 + n > L->cellEnd) return fail(L, FXVM_E_INSTR, L->instr);
    (L->cell++)->fn = d->fn;
    const char* sig = d->sig;
    int written = 1;   // the operands before '=' are written
    for (uint32_t k = 0; k < n; k++, sig++) {
        if (*sig == '=') { written = 0; sig++; }
        uint32_t v = rd16(r + 2 + 2 * k);
        switch (*sig) {
            case 'i':
                if (v >= L->iSlots || (written && v < FXVM_RUNTIME_SLOTS)) return fail(L, FXVM_E_INSTR, L->instr);
                (L->cell++)->i = &L->prog->slots[v];
                break;
            case 'a':
                if (v >= L->nArr) return fail(L, FXVM_E_INSTR, L->instr);
                (L->cell++)->a = &L->prog->arrays[v];
                break;
            default:   // 'c'
                (L->cell++)->c = (int32_t)v;
                break;
        }
    }
    L->instr++;
    return code_bounds(L);
}

static uint8_t on_byte(fxvm_loader_t* L, uint8_t b) {
    switch (L->state) {
        case S_HDR: {
            L->hdr[L->bufLen++] = b;
            if (L->bufLen < FXVM_HEADER_SIZE) return FXVM_OK;
            const uint8_t* h = L->hdr;
            L->hflags = h[5];
            L->headerSize = (uint16_t)rd16(h + 6);
            L->opCount = (uint16_t)rd16(h + 8);
            L->iSlots = (uint16_t)rd16(h + 10);
            L->nArr = h[12];
            L->nUsedOps = h[13];
            L->nConst = (uint16_t)rd16(h + 14);
            L->nParam = h[16];
            L->minLeds = h[17];
            L->nFrame = (uint16_t)rd16(h + 18);
            L->nPixel = (uint16_t)rd16(h + 20);
            L->nameBytes = (uint16_t)rd16(h + 22);
            L->codeBytes = rd32(h + 24);
            L->dataBytes = rd32(h + 28);
            L->crc32 = rd32(h + 36);
            if (h[0] != 'F' || h[1] != 'X' || h[2] != 'B' || h[3] != 0 || h[4] != FXVM_VERSION ||
                L->headerSize < FXVM_HEADER_SIZE) return fail(L, FXVM_E_HEADER, 0);
            if (L->opCount > OP_COUNT) return fail(L, FXVM_E_OPCOUNT, 0);
            if (L->nArr > FXVM_MAX_ARRAYS) return fail(L, FXVM_E_ARRAY, FXVM_MAX_ARRAYS);
            if (L->iSlots < FXVM_FIRST_FREE) return fail(L, FXVM_E_SLOT, 0xFFFF);
            if (L->headerSize > FXVM_HEADER_SIZE) { L->state = S_HDR_EXTRA; L->secLeft = L->headerSize - FXVM_HEADER_SIZE; return FXVM_OK; }
            return advance(L);
        }
        case S_HDR_EXTRA:
            if (--L->secLeft == 0) return advance(L);
            return FXVM_OK;

        case S_USED: case S_ARR: case S_CONST: case S_PARAM: {
            L->buf[L->bufLen++] = b;
            if (L->bufLen < L->bufNeed) return FXVM_OK;
            L->bufLen = 0;
            uint8_t e = L->state == S_USED ? on_used(L, L->buf) : L->state == S_ARR ? on_array(L, L->buf)
                      : L->state == S_CONST ? on_const(L, L->buf) : on_param(L, L->buf);
            if (e) return e;
            uint32_t count = L->state == S_USED ? L->nUsedOps : L->state == S_ARR ? L->nArr
                           : L->state == S_CONST ? L->nConst : L->nParam;
            if (++L->rec == count) return advance(L);
            return FXVM_OK;
        }
        case S_NAMES:
            if (on_name_byte(L, b)) return L->err;
            if (--L->secLeft == 0) return advance(L);
            return FXVM_OK;

        case S_CODE:
            L->buf[L->bufLen++] = b;
            if (L->bufLen == 2) {   // op and n: checked before the operands arrive
                uint32_t op = L->buf[0], n = L->buf[1];
                if (L->instr >= (uint32_t)L->nFrame + L->nPixel || !(L->used[op >> 3] & (1u << (op & 7))) ||
                    n != L->usedArity[op]) return fail(L, FXVM_E_INSTR, L->instr);
                L->bufNeed = (uint8_t)(2 + 2 * n);
            }
            if (L->bufLen >= 2 && L->bufLen == L->bufNeed) {
                L->bufLen = 0;
                if (on_instr(L)) return L->err;
            }
            if (--L->secLeft == 0) return advance(L);
            return FXVM_OK;

        case S_DATA: {
            fxvm_array_t* a = &L->prog->arrays[L->dataArr];   // dataBytes == the sum of their sizes (alloc_prog)
            ((uint8_t*)a->data)[L->dataPos++] = b;            // little-endian bytes = the RP2040, ESP32 and PC layout
            if (L->dataPos == a->len * arr_esize(a->type)) first_data_array(L, L->dataArr + 1);
            if (--L->secLeft == 0) return advance(L);
            return FXVM_OK;
        }
        case S_DONE:
            return fail(L, FXVM_E_SIZE, 0);
        default:
            return L->err ? L->err : FXVM_E_SIZE;
    }
}

uint8_t fxvm_loader_feed(fxvm_loader_t* L, const uint8_t* p, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        if (L->state == S_ERR) return L->err;
        uint8_t b = p[k];
        L->fileCrc = fxvm_crc32(L->fileCrc, &b, 1);
        if (L->state != S_HDR && L->state != S_HDR_EXTRA) L->secCrc = fxvm_crc32(L->secCrc, &b, 1);
        L->total++;
        if (on_byte(L, b)) return L->err;
    }
    return L->state == S_ERR ? L->err : FXVM_OK;
}

fxvm_prog_t* fxvm_loader_end(fxvm_loader_t* L) {
    if (L->state == S_ERR) return NULL;
    if (L->state != S_DONE) { fail(L, FXVM_E_SIZE, L->total > 0xFFFF ? 0xFFFF : L->total); return NULL; }
    if (L->secCrc != L->crc32) { fail(L, FXVM_E_CRC, 0); return NULL; }
    fxvm_prog_t* p = L->prog;
    L->prog = NULL;
    p->fileCrc = L->fileCrc;
    p->rng = 0x2545F491u;   // fixed seed: the same random numbers as the JS preview
    return p;
}

// =====================================================================================================================
// params and runtime
// =====================================================================================================================
int32_t fxvm_param_set(fxvm_prog_t* p, uint32_t index, int32_t v) {
    if (index >= p->nParam) return 0;
    const fxvm_param_t* d = &p->params[index];
    if (v < d->min) v = d->min;
    if (v > d->max) v = d->max;
    p->slots[d->slot] = v;   // one 32 bit store: the render core sees the old or the new value
    return v;
}

int32_t fxvm_param_get(const fxvm_prog_t* p, uint32_t index) {
    return index < p->nParam ? p->slots[p->params[index].slot] : 0;
}

static inline void run(const fxvm_cell* s) { while (s) s = s->fn(s); }
static inline uint8_t clamp255(int32_t x) { return (uint8_t)(x < 0 ? 0 : (x > 255 ? 255 : x)); }

void fxvm_render(fxvm_prog_t* p, int32_t N, int32_t NC, int32_t T, int32_t DT, const uint8_t* prev, uint8_t* rgb) {
    int32_t* sl = p->slots;
    g_cur = p;
    g_prev = prev;
    g_prevCount = (uint32_t)N * (uint32_t)NC;
    sl[FXVM_N] = N; sl[FXVM_NC] = NC; sl[FXVM_T] = T; sl[FXVM_DT] = DT;
    sl[FXVM_I] = 0; sl[FXVM_C] = 0;
    run(p->frame);
    const int reverse = (p->flags & 0x02) != 0;
    for (int32_t c = 0; c < NC; c++) {
        sl[FXVM_C] = c;
        uint8_t* row = rgb + (size_t)c * (size_t)N * 3;
        for (int32_t k = 0; k < N; k++) {
            int32_t i = reverse ? N - 1 - k : k;
            sl[FXVM_I] = i;
            sl[FXVM_R] = sl[FXVM_G] = sl[FXVM_B] = sl[FXVM_W] = 0;
            run(p->pixel);
            uint8_t* o = row + (size_t)i * 3;
            o[0] = clamp255(sl[FXVM_R]); o[1] = clamp255(sl[FXVM_G]); o[2] = clamp255(sl[FXVM_B]);
        }
    }
    sl[FXVM_F] = wadd(sl[FXVM_F], 1);
}
