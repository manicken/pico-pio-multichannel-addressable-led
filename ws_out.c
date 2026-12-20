#include "ws_out.h"

#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"

#include "ws28xx-16ch.pio.h"

static uint32_t buffers[2][WS_WORDS];
static volatile uint32_t front = 0;     // the buffer DMA reads
static volatile uint32_t pending = 0;   // 1 = the back buffer is filled, swap at the next latch
#ifdef WS_DEBUG_FRAME_PIN
static bool frame_pin_state = false;
#endif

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
    dma_channel_set_read_addr(WS_DMA_CH, buffers[front], true);
    return 0;
}

static void __isr dma_irq_handler(void) {
    dma_hw->ints0 = 1u << WS_DMA_CH;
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
    uint offset = pio_add_program(WS_PIO, &ws28xx_16ch_program);
    ws28xx_16ch_program_init(WS_PIO, WS_PIO_SM, offset, WS_FIRST_PIN, clkdiv);
    pio_sm_set_enabled(WS_PIO, WS_PIO_SM, true);

#ifdef WS_DEBUG_PIXEL_PIN
    uint dbg = pio_add_program(WS_PIO, &ws28xx_16ch_pixel_trigger_debug_program);
    ws28xx_16ch_pixel_trigger_debug_program_init(WS_PIO, WS_DEBUG_PIXEL_SM, dbg, WS_DEBUG_PIXEL_PIN);
    pio_sm_set_enabled(WS_PIO, WS_DEBUG_PIXEL_SM, true);
#endif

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
