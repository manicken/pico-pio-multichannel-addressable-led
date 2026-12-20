#include "render.h"

#include "pico/stdlib.h"
#include "config.h"
#include "ws_out.h"

render_settings_t g_settings;
render_stats_t    g_stats;
volatile int32_t  g_params[FX_MAX_PARAMS];
const fx_effect_t* volatile g_effect = &fx_rainbow;

static uint8_t rgb[FX_CHANNELS * FX_LEDS_PER_CH * 3];   // the last frame, before brightness (prev frame later)
static const uint8_t color_order[3] = FX_COLOR_ORDER;
static volatile uint8_t stats_reset_req = 0;

void render_init(void) {
    g_settings.brightness = 255;
    g_settings.maxBrightness = FX_DEFAULT_MAX_BRIGHTNESS;
    g_settings.fps = FX_DEFAULT_FPS;
    g_settings.flags = 1;
    g_settings.settingsSet = 0;
    const fx_effect_t* fx = g_effect;
    for (uint32_t i = 0; i < FX_MAX_PARAMS; i++) g_params[i] = i < fx->nParam ? fx->params[i].def : 0;
}

void render_stats_reset(void) { stats_reset_req = 1; }

static uint32_t current_scale(void) {
    if (!(g_settings.flags & 1)) return 0;
    uint32_t b = g_settings.brightness, m = g_settings.maxBrightness;
    if (b > m) b = m;
    if (b > FX_MAX_BRIGHTNESS_HARD) b = FX_MAX_BRIGHTNESS_HARD;
    return b;
}

void render_core1_main(void) {
    fx_slots_t s = {0};
    s.N = FX_LEDS_PER_CH;
    s.NC = FX_CHANNELS;
    int32_t p[FX_MAX_PARAMS];

    uint64_t start = time_us_64(), last = start, next = start;
    uint64_t secStart = start;
    uint32_t secFrames = 0, avg = 0;

    while (true) {
        uint32_t fps = g_settings.fps;
        if (fps < 1) fps = 1;
        if (fps > FX_MAX_FPS) fps = FX_MAX_FPS;
        uint32_t period = 1000000u / fps;

        while ((int64_t)(time_us_64() - next) < 0) tight_loop_contents();
        uint64_t now = time_us_64();
        next += period;
        if ((int64_t)(now - next) > 0) next = now + period;   // late (e.g. stopped in the debugger): no catch up

        const fx_effect_t* fx = g_effect;
        for (uint32_t i = 0; i < FX_MAX_PARAMS; i++) p[i] = g_params[i];
        s.T = (int32_t)((now - start) / 1000);
        s.DT = (int32_t)((now - last) / 1000);
        last = now;

        fx_render(fx, &s, p, rgb);
        uint32_t scale = current_scale();
        uint32_t used = (uint32_t)(time_us_64() - now);

        uint32_t* out = ws_out_back();           // may wait for the last frame to be swapped in, not counted
        uint64_t t1 = time_us_64();
        fx_bitplanes16(rgb, FX_LEDS_PER_CH, scale, color_order, out);
        ws_out_submit();
        used += (uint32_t)(time_us_64() - t1);

        // stats
        if (stats_reset_req) { stats_reset_req = 0; g_stats.frameUsMax = 0; avg = used << 4; }
        avg = avg ? avg - (avg >> 4) + used : used << 4;   // x16, smoothed over ~16 frames
        g_stats.frameUsAvg = (uint16_t)((avg >> 4) > 0xFFFF ? 0xFFFF : (avg >> 4));
        if (used > g_stats.frameUsMax) g_stats.frameUsMax = (uint16_t)(used > 0xFFFF ? 0xFFFF : used);
        g_stats.frames++;
        secFrames++;
        if (now - secStart >= 1000000u) {
            g_stats.fps = (uint8_t)(secFrames > 255 ? 255 : secFrames);
            secFrames = 0;
            secStart = now;
        }
    }
}
