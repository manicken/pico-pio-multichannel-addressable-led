#include "render.h"

#include "pico/stdlib.h"
#include "hardware/sync.h"   // __dmb
#include "config.h"
#include "ws_out.h"

render_settings_t g_settings;
render_stats_t    g_stats;
volatile int32_t  g_params[FX_MAX_PARAMS];
const fx_effect_t* volatile g_effect = &fx_rainbow;

fxvm_prog_t* volatile g_vmNext = NULL;
volatile uint8_t      g_vmReq = 0;
fxvm_prog_t* volatile g_vmActive = NULL;
fxvm_prog_t* volatile g_vmRetired = NULL;
volatile uint8_t      g_guardTripped = 0;

// two RGB buffers before brightness: the frame being rendered and the last one (the prev op of the FX VM)
static uint8_t rgbBuf[2][FX_CHANNELS * FX_LEDS_PER_CH * 3];
#define GUARD_FRAMES 8   // frames in a row over half the frame time (FX_VM_SPEC.md 5.7)
static volatile uint8_t stats_reset_req = 0;

void render_init(void) {
    g_settings.brightness = 255;
    g_settings.maxBrightness = FX_DEFAULT_MAX_BRIGHTNESS;
    g_settings.fps = FX_DEFAULT_FPS;
    g_settings.flags = 1 | (WS_DEFAULT_TIMING ? 4 : 0);
    g_settings.skip = 0;
    for (uint32_t c = 0; c < 16; c++) g_settings.order[c] = FX_DEFAULT_COLOR_ORDER;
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
    if (g_guardTripped) b >>= 2;   // the run guard stopped a program: the default effect, dimmed
    return b;
}

void render_core1_main(void) {
    fx_slots_t s = {0};
    s.N = FX_LEDS_PER_CH;   // per frame: minus the skipped LEDs
    s.NC = FX_CHANNELS;
    int32_t p[FX_MAX_PARAMS];

    uint64_t start = time_us_64(), last = start, next = start;
    uint64_t secStart = start;
    uint32_t secFrames = 0, avg = 0;
    uint32_t cur = 0, guardCount = 0;

    while (true) {
        uint32_t fps = g_settings.fps;
        if (fps < 1) fps = 1;
        if (fps > FX_MAX_FPS) fps = FX_MAX_FPS;
        uint32_t period = 1000000u / fps;

        while ((int64_t)(time_us_64() - next) < 0) tight_loop_contents();
        uint64_t now = time_us_64();
        next += period;
        if ((int64_t)(now - next) > 0) next = now + period;   // late (e.g. stopped in the debugger): no catch up

        // a new program from core0 (or back to the built-in effect)
        if (g_vmReq) {
            fxvm_prog_t* old = g_vmActive;
            g_vmActive = g_vmNext;
            g_vmNext = NULL;
            if (old) g_vmRetired = old;   // core0 made sure the slot is free
            g_guardTripped = 0;
            guardCount = 0;
            start = now;                  // T counts from the start of the effect
            __dmb();
            g_vmReq = 0;
        }

        // the wiring: the effect renders the LEDs after the skipped ones (read once, used for the whole frame)
        uint32_t skip = g_settings.skip;
        if (skip > FX_LEDS_PER_CH - 1) skip = FX_LEDS_PER_CH - 1;
        const uint32_t reverse = (g_settings.flags >> 1) & 1;
        s.N = (int32_t)(FX_LEDS_PER_CH - skip);

        s.T = (int32_t)((now - start) / 1000);
        s.DT = (int32_t)((now - last) / 1000);
        last = now;
        uint8_t* rgb = rgbBuf[cur];
        fxvm_prog_t* vm = g_vmActive;
        if (vm) {
            fxvm_render(vm, s.N, FX_CHANNELS, s.T, s.DT, rgbBuf[cur ^ 1], rgb);
            uint32_t vmUs = (uint32_t)(time_us_64() - now);
            guardCount = vmUs > period / 2 ? guardCount + 1 : 0;
            if (guardCount >= GUARD_FRAMES && g_vmRetired == NULL) {   // too slow: stop it (FX_VM_SPEC.md 9.1)
                g_vmActive = NULL;
                g_vmRetired = vm;
                g_guardTripped = 1;
                guardCount = 0;
            }
        } else {
            const fx_effect_t* fx = g_effect;
            for (uint32_t i = 0; i < FX_MAX_PARAMS; i++) p[i] = g_params[i];
            fx_render(fx, &s, p, rgb);
        }
        cur ^= 1;
        uint32_t scale = current_scale();
        uint32_t used = (uint32_t)(time_us_64() - now);

        uint32_t* out = ws_out_back();           // may wait for the last frame to be swapped in, not counted
        uint64_t t1 = time_us_64();
        const uint8_t* order[16];                // read once per frame (core0 may change it meanwhile)
        for (uint32_t c = 0; c < 16; c++) {
            const uint8_t o = g_settings.order[c];
            order[c] = fx_color_orders[o < FX_ORDER_COUNT ? o : FX_ORDER_GRB];
        }
        fx_bitplanes16(rgb, (uint32_t)s.N, FX_LEDS_PER_CH, skip, reverse, scale, order, out);
        ws_out_submit();
        ws_out_set_timing((g_settings.flags >> 2) & 1);   // applied at the next latch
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
