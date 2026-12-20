// The render loop on core1: effect -> brightness cap -> bit rotation -> ws_out.
// core0 (the link) only writes the settings and params below; single 8/32 bit stores, read once per frame.
#pragma once

#include <stdint.h>
#include "fx_core.h"

typedef struct {
    volatile uint8_t brightness;      // 0..255
    volatile uint8_t maxBrightness;   // the cap, never above FX_MAX_BRIGHTNESS_HARD
    volatile uint8_t fps;             // 1..FX_MAX_FPS
    volatile uint8_t flags;           // bit 0: output on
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

void render_init(void);          // core0, before core1 starts
void render_core1_main(void);    // core1 entry
void render_stats_reset(void);
