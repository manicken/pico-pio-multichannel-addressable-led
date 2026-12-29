#include "fx_core.h"

void fx_hsv16(uint32_t h, uint32_t s, uint32_t v, uint8_t rgb[3]) {
    uint32_t h6 = (h & 0xFFFF) * 6;     // 0 .. 6 * 65535
    uint32_t sector = h6 >> 16;         // 0..5
    uint32_t f = (h6 >> 8) & 0xFF;      // position in the sector, 0..255
    uint32_t p = v * (255 - s) / 255;
    uint32_t q = v * (255 - s * f / 255) / 255;
    uint32_t t = v * (255 - s * (255 - f) / 255) / 255;
    uint32_t r, g, b;
    switch (sector) {
        case 0:  r = v; g = t; b = p; break;
        case 1:  r = q; g = v; b = p; break;
        case 2:  r = p; g = v; b = t; break;
        case 3:  r = p; g = q; b = v; break;
        case 4:  r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    rgb[0] = (uint8_t)r; rgb[1] = (uint8_t)g; rgb[2] = (uint8_t)b;
}

// ---- rainbow ----
// hue = time * speed + pixel * spread + channel * rotate
//   rotate 0: the same rainbow on every strand (mirrored); rotate 65536 / 16: one turn around the tree, a spiral
//   that turns while the rainbow moves. Negative values reverse the direction.
enum { RB_SPEED, RB_SPREAD, RB_ROTATE, RB_SAT, RB_VAL };
static const fx_param_def_t rainbow_params[] = {
    { "speed",  6554,   -65535, 65535 },   // hue per second, 65536 = one turn (6554 = one turn in 10 s)
    { "spread", 655,    -32768, 32767 },   // hue per LED along a strand (655 = one rainbow on 100 LEDs)
    { "rotate", 0,      -32768, 32767 },   // hue per strand around the pole
    { "sat",    255,    0,      255   },
    { "val",    255,    0,      255   },
};

static void rainbow_frame(fx_slots_t* s, const int32_t* p) {
    // once per frame: the base hue from the time (64 bit: no overflow within the 49 days of T)
    s->v[0] = (int32_t)(((int64_t)(uint32_t)s->T * p[RB_SPEED]) / 1000);
}

static void rainbow_pixel(fx_slots_t* s, const int32_t* p) {
    uint32_t h = (uint32_t)(s->v[0] + s->I * p[RB_SPREAD] + s->C * p[RB_ROTATE]);
    uint8_t rgb[3];
    fx_hsv16(h, (uint32_t)p[RB_SAT], (uint32_t)p[RB_VAL], rgb);
    s->R = rgb[0]; s->G = rgb[1]; s->B = rgb[2];
}

const fx_effect_t fx_rainbow = {
    "rainbow", sizeof(rainbow_params) / sizeof(rainbow_params[0]), rainbow_params, rainbow_frame, rainbow_pixel
};

// ---- render ----
void fx_render(const fx_effect_t* fx, fx_slots_t* s, const int32_t* params, uint8_t* rgb) {
    fx->frame(s, params);
    uint8_t* o = rgb;
    for (int32_t c = 0; c < s->NC; c++) {
        s->C = c;
        for (int32_t i = 0; i < s->N; i++) {
            s->I = i;
            s->R = s->G = s->B = s->W = 0;
            fx->pixel(s, params);
            *o++ = (uint8_t)fx_clamp255(s->R);
            *o++ = (uint8_t)fx_clamp255(s->G);
            *o++ = (uint8_t)fx_clamp255(s->B);
        }
    }
    s->F++;
}

// ---- bit rotation ----
// 8x8 bit matrix transpose (Hacker's Delight, transpose8rS32): row r = a[r], column 0 = the MSB.
// b[j] = column j: bit (7 - r) of b[j] = bit (7 - j) of a[r].
static inline void transpose8(const uint8_t a[8], uint8_t b[8]) {
    uint32_t x = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
    uint32_t y = ((uint32_t)a[4] << 24) | ((uint32_t)a[5] << 16) | ((uint32_t)a[6] << 8) | a[7];
    uint32_t t;
    t = (x ^ (x >> 7)) & 0x00AA00AAu;  x = x ^ t ^ (t << 7);
    t = (y ^ (y >> 7)) & 0x00AA00AAu;  y = y ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCCu; x = x ^ t ^ (t << 14);
    t = (y ^ (y >> 14)) & 0x0000CCCCu; y = y ^ t ^ (t << 14);
    t = (x & 0xF0F0F0F0u) | ((y >> 4) & 0x0F0F0F0Fu);
    y = ((x << 4) & 0xF0F0F0F0u) | (y & 0x0F0F0F0Fu);
    x = t;
    b[0] = (uint8_t)(x >> 24); b[1] = (uint8_t)(x >> 16); b[2] = (uint8_t)(x >> 8); b[3] = (uint8_t)x;
    b[4] = (uint8_t)(y >> 24); b[5] = (uint8_t)(y >> 16); b[6] = (uint8_t)(y >> 8); b[7] = (uint8_t)y;
}

const uint8_t fx_color_orders[FX_ORDER_COUNT][3] = {
    {1, 0, 2},   // GRB: WS2812(B), SK6812
    {0, 1, 2},   // RGB
    {0, 2, 1},   // RBG
    {1, 2, 0},   // GBR
    {2, 0, 1},   // BRG
    {2, 1, 0},   // BGR
};

void fx_bitplanes16(const uint8_t* rgb, uint32_t nLog, uint32_t nPhys, uint32_t skip, uint32_t reverse,
                    uint32_t scale, const uint8_t* const order[16], uint32_t* out) {
    const uint32_t stride = nLog * 3;    // from one channel to the next
    const uint32_t mul = scale + 1;      // (v * mul) >> 8: 255 keeps v, 0 gives 0
    uint8_t lo[8], hi[8], blo[8], bhi[8];
    for (uint32_t j = 0; j < nPhys; j++) {   // j = the LED on the strand, i = the LED of the effect
        const uint32_t i = reverse ? nPhys - 1 - j : j - skip;
        if (j < skip || i >= nLog) {     // dark
            for (uint32_t w = 0; w < 12; w++) *out++ = 0;
            continue;
        }
        const uint8_t* p = rgb + i * 3;
        for (uint32_t k = 0; k < 3; k++) {
            // row r = channel 7 - r, so that channel c lands on bit c of every column; byte k of a channel is the
            // color its LED type wants k-th
            for (uint32_t r = 0; r < 8; r++) {
                lo[r] = (uint8_t)((p[(7 - r) * stride + order[7 - r][k]] * mul) >> 8);
                hi[r] = (uint8_t)((p[(15 - r) * stride + order[15 - r][k]] * mul) >> 8);
            }
            transpose8(lo, blo);
            transpose8(hi, bhi);
            // blo[j] / bhi[j] = bit j (MSB first) of channels 0..7 / 8..15
            for (uint32_t w = 0; w < 4; w++) {
                uint32_t first  = blo[2 * w]     | ((uint32_t)bhi[2 * w] << 8);
                uint32_t second = blo[2 * w + 1] | ((uint32_t)bhi[2 * w + 1] << 8);
                *out++ = first | (second << 16);
            }
        }
    }
}
