// Build settings of the 16 channel LED driver (flagpole tree). See README.md.
#pragma once

// ---- LEDs ----
#define FX_CHANNELS          16      // strands, one GPIO each (PIO out pins, consecutive)
#define FX_LEDS_PER_CH       100     // LEDs per strand
#define FX_BYTES_PER_LED     3       // RGB strips
// the byte order of the strips until the ESP32 sends SETTINGS with orders (and for the channels it sends none
// for): an FX_ORDER_* code of fx_core.h, 0 = GRB (WS2812(B)). Per channel from the DALHAL cfg ("colorOrder").
#define FX_DEFAULT_COLOR_ORDER  0

// ---- brightness cap (FX_LINK_PROTOCOL.md 5.5.1) ----
// The strands are never run at full brightness: the wiring and the supplies would not take it.
// FX_MAX_BRIGHTNESS_HARD: the RP2040 never goes above this, whatever the ESP32 sends.
//   Worst case = every LED of a supply full white: 5 strands x 100 LEDs x 60 mA = 30 A at 255,
//   a 6.5 A supply -> 255 * 6.5 / 30 = 55.
// FX_DEFAULT_MAX_BRIGHTNESS: the cap from the boot until the ESP32 sends SETTINGS.
#define FX_MAX_BRIGHTNESS_HARD     55
#define FX_DEFAULT_MAX_BRIGHTNESS  32
#define FX_DEFAULT_FPS             50
#define FX_MAX_FPS                 100

// ---- WS28xx output (PIO + DMA) ----
#define WS_PIO               pio0
#define WS_PIO_SM            0
#define WS_DMA_CH            0
#define WS_FIRST_PIN         0       // GPIO 0..15
#define WS_BIT_HZ            800000  // 800 kHz strips
#define WS_PIO_CYCLES_PER_BIT 10     // ws28xx-16ch.pio: 10 PIO cycles per bit
// the bit timing from the boot until the ESP32 sends SETTINGS (flags bit 2), for all 16 channels (one PIO program):
// 0 = WS2812 (800 kHz, program ws28xx_16ch), 1 = APA106 / PT9823 (T1H 1.36 us, program ws28xx_16ch_apa106)
#define WS_DEFAULT_TIMING    0
#define WS_APA106_PIO_HZ     10000000  // ws28xx_16ch_apa106: 0.1 us per PIO cycle
// low time after a frame: WS2812B V5 needs > 280 us (older parts 50 us)
#define WS_LATCH_US          320

// debug outputs (a logic analyser): FRAME toggles at every buffer swap, PIXEL pulses every 12 words.
// Comment out to free the pins.
#define WS_DEBUG_FRAME_PIN   22
#define WS_DEBUG_PIXEL_PIN   21
#define WS_DEBUG_PIXEL_SM    1

// ---- link to the ESP32 (FX_LINK_PROTOCOL.md) ----
#define LINK_UART            uart0
#define LINK_UART_IRQ        UART0_IRQ
#define LINK_TX_PIN          16
#define LINK_RX_PIN          17
#define LINK_BAUD            2000000

// ---- firmware ----
#define FW_NAME              "dalhal-fx-rp2040"
#define FW_VERSION           0x00000200u   // 0.2.0 as major<<16 | minor<<8 | patch
#define STATUS_LED_PIN       25            // Pico on-board LED
#define WATCHDOG_MS          3000
