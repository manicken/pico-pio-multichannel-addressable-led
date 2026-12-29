#include "link.h"

#include <string.h>
#include "pico/stdlib.h"
#include "pico/rand.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "hardware/watchdog.h"
#include "hardware/structs/vreg_and_chip_reset.h"

#include "hardware/sync.h"

#include "config.h"
#include "ws_out.h"   // the output stats (STATUS)
#include "link_frame.h"
#include "render.h"
#include "fxvm.h"

#define PROTO_VERSION 1
#define FXB_MAX_SIZE  16384          // the largest .fxb accepted (FX_BEGIN answer)
#define FXVM_MAX_ALLOC (48 * 1024)   // the largest program in RAM (slots, steps, arrays); two can exist at a swap

enum {
    MSG_PING = 0x01, MSG_OPS_GET = 0x02,
    MSG_FX_BEGIN = 0x10, MSG_FX_DATA = 0x11, MSG_FX_END = 0x12, MSG_FX_DEFAULT = 0x13,
    MSG_PARAM_SET = 0x20, MSG_PARAM_GET = 0x21, MSG_SETTINGS = 0x22, MSG_POWER = 0x23, MSG_TEST = 0x24,
    MSG_STATUS = 0x30, MSG_STATS_RESET = 0x31,
    MSG_NAK = 0xFF,
};
enum { NAK_UNKNOWN_TYPE = 1, NAK_BAD_LENGTH = 2, NAK_TOO_BIG = 3, NAK_BAD_OFFSET = 4, NAK_NO_TRANSFER = 5,
       NAK_FXB_REJECTED = 6, NAK_CRC = 7, NAK_BAD_INDEX = 8 };
enum { RESET_POWER_ON = 0, RESET_WATCHDOG = 1, RESET_RUN_PIN = 2, RESET_SWD = 3, RESET_UNKNOWN = 255 };

// ---- receive: UART IRQ -> ring buffer ----
#define RX_RING_SIZE 2048   // power of two
static uint8_t rxRing[RX_RING_SIZE];
static volatile uint32_t rxHead = 0, rxTail = 0;
static volatile uint32_t rxOverflows = 0, rxLineErrors = 0;

static void on_uart_irq(void) {
    uart_hw_t* hw = uart_get_hw(LINK_UART);
    while (!(hw->fr & UART_UARTFR_RXFE_BITS)) {
        uint32_t dr = hw->dr;
        uint8_t b = (uint8_t)dr;
        if (dr & (UART_UARTDR_FE_BITS | UART_UARTDR_BE_BITS | UART_UARTDR_OE_BITS | UART_UARTDR_PE_BITS)) {
            rxLineErrors++;
            b = 0;   // a broken byte ends the frame, the CRC of a frame cut short fails
        }
        uint32_t next = (rxHead + 1) & (RX_RING_SIZE - 1);
        if (next == rxTail) { rxOverflows++; continue; }
        rxRing[rxHead] = b;
        rxHead = next;
    }
}

// ---- state ----
static uint8_t  enc[LINK_MAX_ENCODED];
static int      encLen = 0;
static bool     encOverflow = false;
static uint8_t  raw[LINK_MAX_FRAME];
static uint8_t  tx[LINK_MAX_ENCODED];
static int      txLen = 0;
static int      lastSeq = -1, lastType = -1;
static uint16_t bootId;
static uint8_t  resetReason;
static uint16_t crcErrors = 0;
static uint8_t  lastErr[4];       // code, section, record u16
static uint32_t lastRxMs = 0;

// ---- FX VM: the transfer that is going on, and the loaded program ----
static fxvm_loader_t loader;
static bool     xferActive = false;
static uint32_t xferSize, xferCrc, xferNext;
static uint8_t  effectLoaded = 0;   // an FXB was loaded since the boot (and FX_DEFAULT not sent after it)
static uint32_t effectCrc = 0;
static uint32_t opHash;

// frees a program core1 has put aside (swapped out or stopped by the run guard)
static void vm_reclaim(void) {
    fxvm_prog_t* r = g_vmRetired;
    if (r) { g_vmRetired = NULL; fxvm_free(r); }
}

// hands a program (NULL = the built-in effect) to core1, which swaps it in at its next frame
static void vm_swap(fxvm_prog_t* p) {
    while (g_vmReq) tight_loop_contents();   // a swap from the last request is not taken yet: at most one frame
    vm_reclaim();
    g_vmNext = p;
    __dmb();
    g_vmReq = 1;
}

// the program the params refer to: the one being swapped in, else the one that runs (NULL = the built-in effect)
static fxvm_prog_t* vm_current(void) { return g_vmReq ? g_vmNext : g_vmActive; }

uint32_t link_last_rx_ms(void) { return lastRxMs; }

// ---- answer building ----
static uint8_t ans[LINK_MAX_PAYLOAD];
static int ansLen;
static void put8(uint32_t v)  { if (ansLen < LINK_MAX_PAYLOAD) ans[ansLen++] = (uint8_t)v; }
static void put16(uint32_t v) { put8(v); put8(v >> 8); }
static void put32(uint32_t v) { put16(v); put16(v >> 16); }
static void putstr(const char* s) {
    size_t n = strlen(s);
    if (n > 255) n = 255;
    put8((uint32_t)n);
    for (size_t i = 0; i < n; i++) put8((uint8_t)s[i]);
}
static uint32_t get16(const uint8_t* p) { return p[0] | ((uint32_t)p[1] << 8); }
static uint32_t get32(const uint8_t* p) { return get16(p) | (get16(p + 2) << 16); }

static void send_answer(uint8_t type, uint8_t seq) {
    txLen = link_build_frame(type, seq, ans, ansLen, tx);
    uart_write_blocking(LINK_UART, tx, (size_t)txLen);
}

static void nak(uint8_t seq, uint8_t code, uint8_t section, uint16_t record) {
    ansLen = 0;
    put8(code); put8(section); put16(record);
    memcpy(lastErr, ans, 4);
    send_answer(MSG_NAK, seq);
}

static int32_t clamp32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---- requests ----
static void xfer_drop(void) {
    if (xferActive) { fxvm_loader_abort(&loader); xferActive = false; }
}

static void handle(uint8_t type, uint8_t seq, const uint8_t* p, int n) {
    const fx_effect_t* fx = g_effect;
    fxvm_prog_t* vm = vm_current();
    ansLen = 0;
    switch (type) {
        case MSG_PING:
            if (n != 0) break;
            put8(PROTO_VERSION); put8(FXVM_VERSION); put8(FX_CHANNELS); put16(FX_LEDS_PER_CH);
            put16(fxvm_op_count()); put32(opHash);
            put32(FW_VERSION); putstr(FW_NAME);
            send_answer(type | 0x80, seq);
            return;

        case MSG_OPS_GET: {   // rows from `first` on, as many as fit; the next request starts after the last row
            if (n != 2) break;
            uint32_t first = get16(p), count = fxvm_op_count();
            if (first >= count) { nak(seq, NAK_BAD_INDEX, 0, (uint16_t)first); return; }
            put16(count);
            int rowsAt = ansLen;
            put8(0);
            uint8_t rows = 0;
            for (uint32_t i = first; i < count; i++) {
                const fxvm_opdef_t* d = fxvm_op(i);
                if (!d) continue;   // reserved rows are left out
                if (ansLen + 6 + (int)strlen(d->name) + (int)strlen(d->sig) > LINK_MAX_PAYLOAD) break;
                put8(i); put8(d->flags); put16(fxvm_op_fp(d->name, d->sig)); putstr(d->name); putstr(d->sig);
                rows++;
            }
            ans[rowsAt] = rows;
            send_answer(type | 0x80, seq);
            return;
        }

        case MSG_FX_BEGIN: {
            if (n != 8) break;
            uint32_t size = get32(p);
            xfer_drop();
            if (size == 0 || size > FXB_MAX_SIZE) { nak(seq, NAK_TOO_BIG, 0, 0); return; }
            fxvm_loader_begin(&loader, FX_LEDS_PER_CH, FX_CHANNELS, FXVM_MAX_ALLOC);
            xferActive = true;
            xferSize = size;
            xferCrc = get32(p + 4);
            xferNext = 0;
            put32(FXB_MAX_SIZE);
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_FX_DATA: {
            if (n < 4) break;
            if (!xferActive) { nak(seq, NAK_NO_TRANSFER, 0, 0); return; }
            uint32_t off = get32(p), len = (uint32_t)n - 4;
            if (off != xferNext) { nak(seq, NAK_BAD_OFFSET, 0, (uint16_t)xferNext); return; }
            if (off + len > xferSize) { nak(seq, NAK_BAD_LENGTH, 0, (uint16_t)n); return; }
            uint8_t e = fxvm_loader_feed(&loader, p + 4, len);   // the checks run while the data arrives
            if (e) { xferActive = false; nak(seq, NAK_FXB_REJECTED, e, loader.errRecord); return; }
            xferNext += len;
            put32(xferNext);
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_FX_END: {
            if (n != 0) break;
            if (!xferActive) { nak(seq, NAK_NO_TRANSFER, 0, 0); return; }
            xferActive = false;
            if (xferNext != xferSize) { fxvm_loader_abort(&loader); nak(seq, NAK_BAD_LENGTH, 0, (uint16_t)xferNext); return; }
            fxvm_prog_t* prog = fxvm_loader_end(&loader);
            if (!prog) { nak(seq, NAK_FXB_REJECTED, loader.err, loader.errRecord); return; }
            if (prog->fileCrc != xferCrc) { fxvm_free(prog); nak(seq, NAK_CRC, 0, 0); return; }
            vm_swap(prog);   // the old effect runs until core1 takes it
            effectLoaded = 1;
            effectCrc = prog->fileCrc;
            put8(prog->nParam); putstr(prog->name);
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_FX_DEFAULT:
            if (n != 0) break;
            xfer_drop();
            vm_swap(NULL);
            effectLoaded = 0;
            effectCrc = 0;
            send_answer(type | 0x80, seq);
            return;

        case MSG_PARAM_SET: {
            if (n != 5) break;
            uint8_t idx = p[0];
            int32_t v = (int32_t)get32(p + 1);
            if (vm) {
                if (idx >= vm->nParam) { nak(seq, NAK_BAD_INDEX, 0, idx); return; }
                v = fxvm_param_set(vm, idx, v);
            } else {
                if (idx >= fx->nParam) { nak(seq, NAK_BAD_INDEX, 0, idx); return; }
                v = clamp32(v, fx->params[idx].min, fx->params[idx].max);
                g_params[idx] = v;
            }
            put32((uint32_t)v);
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_PARAM_GET: {
            if (n != 1) break;
            uint8_t idx = p[0];
            if (vm) {
                if (idx >= vm->nParam) { nak(seq, NAK_BAD_INDEX, 0, idx); return; }
                const fxvm_param_t* d = &vm->params[idx];
                put32((uint32_t)fxvm_param_get(vm, idx)); put32((uint32_t)d->min); put32((uint32_t)d->max);
                putstr(d->name);
            } else {
                if (idx >= fx->nParam) { nak(seq, NAK_BAD_INDEX, 0, idx); return; }
                put32((uint32_t)g_params[idx]);
                put32((uint32_t)fx->params[idx].min); put32((uint32_t)fx->params[idx].max);
                putstr(fx->params[idx].name);
            }
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_SETTINGS: {   // 4 bytes, or 6 + k: + skip u16 (the wiring; flags bit 1 = reverse, bit 2 = APA106 timing) + k byte orders
            // (FX_ORDER_* of channel 0..k-1, k <= 16; the channels after them FX_DEFAULT_COLOR_ORDER)
            if (n != 4 && (n < 6 || n > 6 + 16)) break;
            uint8_t maxB = p[1] > FX_MAX_BRIGHTNESS_HARD ? FX_MAX_BRIGHTNESS_HARD : p[1];
            uint8_t fps = p[2] < 1 ? 1 : (p[2] > FX_MAX_FPS ? FX_MAX_FPS : p[2]);
            g_settings.maxBrightness = maxB;
            g_settings.brightness = p[0];
            g_settings.fps = fps;
            uint16_t skip = n >= 6 ? (uint16_t)(p[4] | (p[5] << 8)) : 0;
            if (skip > FX_LEDS_PER_CH - 1) skip = FX_LEDS_PER_CH - 1;
            g_settings.skip = skip;
            for (uint32_t c = 0; c < 16; c++) {
                const uint8_t o = 6 + c < n ? p[6 + c] : FX_DEFAULT_COLOR_ORDER;
                g_settings.order[c] = o < FX_ORDER_COUNT ? o : FX_DEFAULT_COLOR_ORDER;
            }
            g_settings.flags = p[3] & 0x07;   // bit 0 on, bit 1 reverse, bit 2 APA106 timing (ws_out_set_timing)
            g_settings.settingsSet = 1;
            put8(g_settings.brightness); put8(g_settings.maxBrightness); put8(g_settings.fps); put8(g_settings.flags);
            if (n >= 6) put16(g_settings.skip);
            for (uint32_t c = 0; 6 + c < n; c++) put8(g_settings.order[c]);   // the orders as applied
            send_answer(type | 0x80, seq);
            return;
        }
        case MSG_STATUS:
            if (n != 0) break;
            put16(bootId); put8(resetReason);
            put8(g_vmActive ? 1 : (g_guardTripped ? 2 : 0));   // state: default, effect, stopped by the run guard
            put8(effectLoaded);
            put32(effectCrc);
            put16(g_stats.frameUsAvg); put16(g_stats.frameUsMax); put8(g_stats.fps);
            put8(0);                            // limited (5.5.2, later)
            put8(g_settings.settingsSet);
            put16(crcErrors);
            for (int i = 0; i < 4; i++) put8(lastErr[i]);
            put32(to_ms_since_boot(get_absolute_time()) / 1000);
            put32(ws_out_stalls());             // frames where the PIO ran out of data mid-frame (glitch)
            put32(ws_out_frames());             // frames sent out since the boot / STATS_RESET
            send_answer(type | 0x80, seq);
            return;

        case MSG_STATS_RESET:
            if (n != 0) break;
            render_stats_reset();
            ws_out_stats_reset();
            crcErrors = 0;
            memset(lastErr, 0, sizeof(lastErr));
            send_answer(type | 0x80, seq);
            return;

        default:
            nak(seq, NAK_UNKNOWN_TYPE, 0, 0);
            return;
    }
    nak(seq, NAK_BAD_LENGTH, 0, (uint16_t)n);
}

static void on_frame(void) {
    int n = link_cobs_decode(enc, encLen, raw, LINK_MAX_FRAME);
    if (n < 4) { if (encLen > 0) crcErrors++; return; }
    uint16_t crc = (uint16_t)(raw[n - 2] | (raw[n - 1] << 8));
    if (link_crc16(raw, (uint32_t)(n - 2)) != crc) { crcErrors++; return; }
    uint8_t type = raw[0], seq = raw[1];
    lastRxMs = to_ms_since_boot(get_absolute_time());
    if (lastRxMs == 0) lastRxMs = 1;
    // a repeat (the ESP32 lost the answer): the same answer again, the request is not done twice
    if (seq == lastSeq && type == lastType && txLen > 0) {
        uart_write_blocking(LINK_UART, tx, (size_t)txLen);
        return;
    }
    handle(type, seq, raw + 2, n - 4);
    lastSeq = seq;
    lastType = type;
}

void link_poll(void) {
    vm_reclaim();
    while (rxTail != rxHead) {
        uint8_t b = rxRing[rxTail];
        rxTail = (rxTail + 1) & (RX_RING_SIZE - 1);
        if (b == 0) {
            if (!encOverflow && encLen > 0) on_frame();
            encLen = 0;
            encOverflow = false;
        } else if (encLen < (int)sizeof(enc)) {
            enc[encLen++] = b;
        } else {
            encOverflow = true;   // too long: dropped up to the next 0x00
        }
    }
}

static uint8_t read_reset_reason(void) {
    if (watchdog_caused_reboot()) return RESET_WATCHDOG;
    uint32_t r = vreg_and_chip_reset_hw->chip_reset;
    if (r & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_PSM_RESTART_BITS) return RESET_SWD;
    if (r & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_RUN_BITS) return RESET_RUN_PIN;
    if (r & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_POR_BITS) return RESET_POWER_ON;
    return RESET_UNKNOWN;
}

void link_init(void) {
    resetReason = read_reset_reason();
    bootId = (uint16_t)get_rand_32();
    opHash = fxvm_op_hash();

    uart_init(LINK_UART, LINK_BAUD);
    gpio_set_function(LINK_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(LINK_RX_PIN, GPIO_FUNC_UART);
    gpio_pull_up(LINK_RX_PIN);   // an unconnected RX stays idle (no line errors)
    uart_set_format(LINK_UART, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(LINK_UART, false, false);
    uart_set_fifo_enabled(LINK_UART, true);
    irq_set_exclusive_handler(LINK_UART_IRQ, on_uart_irq);
    irq_set_enabled(LINK_UART_IRQ, true);
    uart_set_irq_enables(LINK_UART, true, false);   // RX (FIFO level + RX timeout)
}
