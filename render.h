// The render loop on core1: effect -> brightness cap -> bit rotation -> ws_out.
// core0 (the link) only writes the settings and params below; single 8/32 bit stores, read once per frame.
//
// FX VM programs (fxvm.h) are handed over without locks; core0 does every malloc/free:
//   core0: waits for g_vmReq == 0, frees g_vmRetired, sets g_vmNext, then g_vmReq = 1
//   core1: at the start of a frame, when g_vmReq: g_vmActive = g_vmNext, the old one -> g_vmRetired, g_vmReq = 0
//   run guard (core1): a program too slow for 8 frames in a row -> g_vmRetired (when it is free), the built-in
//   rainbow at a quarter of the brightness, g_guardTripped = 1 until the next program
#pragma once

#include <stdint.h>
#include "fx_core.h"
#include "fxvm.h"

typedef struct {
    volatile uint8_t brightness;      // 0..255
    volatile uint8_t maxBrightness;   // the cap, never above FX_MAX_BRIGHTNESS_HARD
    volatile uint8_t fps;             // 1..FX_MAX_FPS
    volatile uint8_t flags;           // bit 0: output on, bit 1: reverse (the wiring, fx_bitplanes16), bit 2: APA106 timing (ws_out)
    volatile uint16_t skip;           // the first LEDs of every strand kept dark (the wiring), < FX_LEDS_PER_CH
    volatile uint8_t order[16];       // the byte order of every strand (the LED type): FX_ORDER_* of fx_core.h
    volatile uint8_t settingsSet;     // 0 = the built-in defaults since the boot
} render_settings_t;

typedef struct {
    volatile uint32_t frames;         // frames rendered since the boot (the watchdog looks at it)
    volatile uint16_t frameUsAvg;     // effect + bit rotation, us
    volatile uint16_t frameUsMax;
    volatile uint8_t  fps;            // frames in the last second
} render_stats_t;

extern render_settings_t g_settings;
extern render_stats_t    g_stats;
extern volatile int32_t  g_params[FX_MAX_PARAMS];
extern const fx_effect_t* volatile g_effect;

extern fxvm_prog_t* volatile g_vmNext;      // core0 -> core1: the program to swap in (NULL = the built-in effect)
extern volatile uint8_t      g_vmReq;       // 1 = swap g_vmNext in at the next frame
extern fxvm_prog_t* volatile g_vmActive;    // the program that runs, NULL = the built-in effect
extern fxvm_prog_t* volatile g_vmRetired;   // core1 -> core0: a program to free
extern volatile uint8_t      g_guardTripped;

void render_init(void);          // core0, before core1 starts
void render_core1_main(void);    // core1 entry
void render_stats_reset(void);
