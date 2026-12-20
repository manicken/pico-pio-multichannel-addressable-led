// 16 channel WS28xx LED driver for a flagpole Christmas tree (RP2040).
//
// core1: render loop (effect -> brightness cap -> bit rotation -> PIO/DMA), render.c
// core0: the UART link to the ESP32 that runs DALHAL (link.c), the watchdog and the status LED
//
// Without an ESP32 it runs the built-in rainbow at the built-in brightness cap (config.h).
// See README.md, and docs/FX_VM_SPEC.md + docs/FX_LINK_PROTOCOL.md in dalhalla-iot.

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/watchdog.h"

#include "config.h"
#include "ws_out.h"
#include "render.h"
#include "link.h"

int main(void) {
    gpio_init(STATUS_LED_PIN);
    gpio_set_dir(STATUS_LED_PIN, true);

    render_init();
    ws_out_init();      // DMA IRQ and the latch alarms run on core0
    link_init();
    multicore_launch_core1(render_core1_main);

    watchdog_enable(WATCHDOG_MS, true);   // paused while a debugger halts the chip

    uint32_t lastFrames = g_stats.frames;
    while (true) {
        link_poll();

        // the watchdog is fed only while core1 renders frames: a hung core resets the chip
        uint32_t frames = g_stats.frames;
        if (frames != lastFrames) {
            lastFrames = frames;
            watchdog_update();
        }

        // status LED: slow blink (1 Hz) = the ESP32 talked within 3 s, fast (4 Hz) = no link
        uint32_t now = to_ms_since_boot(get_absolute_time());
        uint32_t rx = link_last_rx_ms();
        bool linked = rx != 0 && (now - rx) < 3000;
        gpio_put(STATUS_LED_PIN, ((now / (linked ? 500 : 125)) & 1) != 0);
    }
}
