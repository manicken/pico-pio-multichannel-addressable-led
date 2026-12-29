#include "ws_out.h"

#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "hardware/structs/bus_ctrl.h"

#include "ws28xx-16ch.pio.h"

static uint32_t buffers[2][WS_WORDS];
static volatile uint32_t front = 0;     // the buffer DMA reads
static volatile uint32_t pending = 0;   // 1 = the back buffer is filled, swap at the next latch
#ifdef WS_DEBUG_FRAME_PIN
static bool frame_pin_state = false;
#endif
// the two PIO programs (the bit timings), both in the instruction memory: switched at the latch
static uint offsets[2];
static pio_sm_config configs[2];
static volatile uint32_t timingWanted = WS_DEFAULT_TIMING, timingUsed = WS_TIMING_WS2812;
static volatile uint32_t framesOut = 0, stalls = 0;
#define TXSTALL_BIT (1u << (PIO_FDEBUG_TXSTALL_LSB + WS_PIO_SM))

static void use_timing(uint32_t t) {
    pio_sm_set_enabled(WS_PIO, WS_PIO_SM, false);
    pio_sm_init(WS_PIO, WS_PIO_SM, offsets[t], &configs[t]);   // FIFOs cleared, PC at the program start
    pio_sm_set_enabled(WS_PIO, WS_PIO_SM, true);
    timingUsed = t;
}

void ws_out_set_timing(uint32_t timing) { timingWanted = timing ? WS_TIMING_APA106 : WS_TIMING_WS2812; }
uint32_t ws_out_timing(void) { return timingUsed; }
uint32_t ws_out_frames(void) { return framesOut; }
uint32_t ws_out_stalls(void) { return stalls; }
void ws_out_stats_reset(void) { framesOut = 0; stalls = 0; }

// runs WS_LATCH_US after the DMA is done (timer IRQ, core0): the strips have latched, start the next frame
static int64_t latch_cb(alarm_id_t id, void* user_data) {
    (void)id; (void)user_data;
    if (pending) {
        front ^= 1;
        __dmb();
        pending = 0;
#ifdef WS_DEBUG_FRAME_PIN
        frame_pin_state = !frame_pin_state;
        gpio_put(WS_DEBUG_FRAME_PIN, frame_pin_state);
#endif
    }
    if (timingWanted != timingUsed) use_timing(timingWanted);   // the SM is idle (stalled at pull) since the latch
    dma_channel_set_read_addr(WS_DMA_CH, buffers[front], true);
    // TXSTALL is set while the SM waits at pull (it did since the last frame ended): cleared once the DMA has
    // filled the FIFO, so a stall seen at the end of the DMA happened mid-frame
    for (uint32_t k = 0; k < 2000 && !pio_sm_is_tx_fifo_full(WS_PIO, WS_PIO_SM); k++) tight_loop_contents();
    WS_PIO->fdebug = TXSTALL_BIT;
    return 0;
}

static void __isr dma_irq_handler(void) {
    dma_hw->ints0 = 1u << WS_DMA_CH;
    // the last words are in the FIFO now (8 words, ~22 us): the SM has not run dry at the end yet
    framesOut++;
    if (WS_PIO->fdebug & TXSTALL_BIT) stalls++;
    add_alarm_in_us(WS_LATCH_US, latch_cb, NULL, true);
}

uint32_t* ws_out_back(void) {
    while (pending) tight_loop_contents();
    __dmb();
    return buffers[front ^ 1];
}

void ws_out_submit(void) {
    __dmb();
    pending = 1;
}

void ws_out_init(void) {
    for (uint32_t i = 0; i < WS_WORDS; i++) { buffers[0][i] = 0; buffers[1][i] = 0; }

#ifdef WS_DEBUG_FRAME_PIN
    gpio_init(WS_DEBUG_FRAME_PIN);
    gpio_set_dir(WS_DEBUG_FRAME_PIN, true);
    gpio_put(WS_DEBUG_FRAME_PIN, 0);
#endif

    pio_clear_instruction_memory(WS_PIO);
    float clkdiv = (float)clock_get_hz(clk_sys) / (float)(WS_BIT_HZ * WS_PIO_CYCLES_PER_BIT);
    offsets[WS_TIMING_WS2812] = pio_add_program(WS_PIO, &ws28xx_16ch_program);
    offsets[WS_TIMING_APA106] = pio_add_program(WS_PIO, &ws28xx_16ch_apa106_program);
    configs[WS_TIMING_WS2812] = ws28xx_16ch_out_config(ws28xx_16ch_program_get_default_config(offsets[WS_TIMING_WS2812]), WS_FIRST_PIN, clkdiv);
    configs[WS_TIMING_APA106] = ws28xx_16ch_out_config(ws28xx_16ch_apa106_program_get_default_config(offsets[WS_TIMING_APA106]),
                                                       WS_FIRST_PIN, (float)clock_get_hz(clk_sys) / (float)WS_APA106_PIO_HZ);
    ws28xx_16ch_program_init(WS_PIO, WS_PIO_SM, offsets[WS_TIMING_WS2812], WS_FIRST_PIN, clkdiv);   // the GPIOs
    use_timing(timingWanted);

#ifdef WS_DEBUG_PIXEL_PIN
    uint dbg = pio_add_program(WS_PIO, &ws28xx_16ch_pixel_trigger_debug_program);
    ws28xx_16ch_pixel_trigger_debug_program_init(WS_PIO, WS_DEBUG_PIXEL_SM, dbg, WS_DEBUG_PIXEL_PIN);
    pio_sm_set_enabled(WS_PIO, WS_DEBUG_PIXEL_SM, true);
#endif

    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_R_BITS | BUSCTRL_BUS_PRIORITY_DMA_W_BITS;   // the DMA first on the bus
    dma_channel_config c = dma_channel_get_default_config(WS_DMA_CH);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(WS_PIO, WS_PIO_SM, true));
    dma_channel_configure(WS_DMA_CH, &c, &WS_PIO->txf[WS_PIO_SM], buffers[0], WS_WORDS, false);

    dma_channel_set_irq0_enabled(WS_DMA_CH, true);
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq_handler);
    irq_set_enabled(DMA_IRQ_0, true);

    dma_start_channel_mask(1u << WS_DMA_CH);
}
