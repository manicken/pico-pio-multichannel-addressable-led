// WS28xx output of 16 channels: PIO (ws28xx-16ch.pio) fed by DMA from double buffered bitplanes.
// The output repeats the front buffer continuously (one frame ~3.3 ms for 100 LEDs); a submitted back buffer is
// swapped in at the next latch.
#pragma once

#include <stdint.h>
#include "config.h"

#define WS_WORDS (FX_LEDS_PER_CH * FX_BYTES_PER_LED * 8 / 2)   // 32 bit words per frame, 2 bit times each

void ws_out_init(void);
// The back buffer to fill (core1). Waits until the last submitted buffer is shown.
uint32_t* ws_out_back(void);
// The back buffer is filled: show it from the next latch.
void ws_out_submit(void);
// The bit timing (WS_TIMING_*): the PIO program changes between two frames (at the latch, the output is idle).
enum { WS_TIMING_WS2812 = 0, WS_TIMING_APA106 = 1 };
void ws_out_set_timing(uint32_t timing);
uint32_t ws_out_timing(void);   // the one in use
// Stats: frames sent out (the front buffer, repeats too), and frames where the PIO ran out of data before the DMA
// was done (TXSTALL: the output stopped mid-frame, LEDs may latch there = a glitch). Reset with ws_out_stats_reset.
uint32_t ws_out_frames(void);
uint32_t ws_out_stalls(void);
void ws_out_stats_reset(void);
