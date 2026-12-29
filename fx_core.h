// Effect core: no Pico SDK code, so it is built and tested on a PC too (test/host_test.c).
//
// An effect has the same shape as an FXB program (dalhalla-iot docs/FX_VM_SPEC.md): a `frame` part run once per
// frame and a `pixel` part run for every LED, with the same runtime slots. The built-in effects are native C;
// the FX VM will be one more effect whose frame/pixel run the loaded program.
#pragma once

#include <stdint.h>

#define FX_MAX_PARAMS 8
#define FX_MAX_VARS   16

typedef struct {
    // runtime slots (FX_VM_SPEC.md 5.3), set by the render loop
    int32_t I;   // pixel index within the channel (pixel part)
    int32_t N;   // LEDs per channel
    int32_t C;   // channel (pixel part)
    int32_t NC;  // channel count
    int32_t T;   // ms since the effect started
    int32_t DT;  // ms since the last frame
    int32_t F;   // frame counter
    // outputs of the pixel part, clamped to 0..255 by the render loop
    int32_t R, G, B, W;
    // effect variables: kept between frames, `frame` can compute values once for all pixels
    int32_t v[FX_MAX_VARS];
} fx_slots_t;

typedef struct {
    const char* name;
    int32_t     def, min, max;
} fx_param_def_t;

typedef struct {
    const char*           name;
    uint8_t               nParam;
    const fx_param_def_t* params;
    void (*frame)(fx_slots_t* s, const int32_t* p);
    void (*pixel)(fx_slots_t* s, const int32_t* p);
} fx_effect_t;

// built-in effects
extern const fx_effect_t fx_rainbow;

// HSV to RGB, h: 0..65535 = one turn, s and v 0..255
void fx_hsv16(uint32_t h, uint32_t s, uint32_t v, uint8_t rgb[3]);

static inline int32_t fx_clamp255(int32_t x) { return x < 0 ? 0 : (x > 255 ? 255 : x); }

// Runs one frame of an effect into rgb (channel major: rgb[(c * N + i) * 3 + 0..2] = R, G, B).
void fx_render(const fx_effect_t* fx, fx_slots_t* s, const int32_t* params, uint8_t* rgb);

// The byte order a strand wants (the LED type, the wiring; never the effect): a code per channel.
// fx_color_orders[code] = the three color indexes (0 = R, 1 = G, 2 = B) in the order they are sent.
// 0 must stay GRB: the default of WS2812(B) and of a SETTINGS without orders.
enum { FX_ORDER_GRB = 0, FX_ORDER_RGB, FX_ORDER_RBG, FX_ORDER_GBR, FX_ORDER_BRG, FX_ORDER_BGR, FX_ORDER_COUNT };
extern const uint8_t fx_color_orders[FX_ORDER_COUNT][3];

// RGB buffer to the PIO bitplanes (the bit rotation), with the brightness scale (0..255) applied.
// For every LED and every color byte in the order of its channel (order[c], MSB first) 8 bit times; one bit time
// is a 16 bit word with bit c = channel c, and two bit times are packed in one 32 bit word (the first one in the
// low half). order[c] points to a row of fx_color_orders (channels with different LED types on one RP2040).
// rgb holds nLog LEDs per channel (what the effect rendered), the strands have nPhys (out: nPhys * 3 * 4 words).
// The wiring: the first `skip` LEDs of a strand (from the RP2040) stay dark, the effect gets the rest; reverse =
// the effect's i = 0 is the far end of the strand (fed from the ground, i = 0 still the top). nLog = nPhys - skip.
// Exactly 16 channels.
void fx_bitplanes16(const uint8_t* rgb, uint32_t nLog, uint32_t nPhys, uint32_t skip, uint32_t reverse,
                    uint32_t scale, const uint8_t* const order[16], uint32_t* out);
