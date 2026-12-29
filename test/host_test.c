// PC test of fx_core.c (not part of the Pico build):
//   gcc -O2 -I.. -o host_test host_test.c ../fx_core.c ../link_frame.c && ./host_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fx_core.h"
#include "link_frame.h"

#define NLEDS 100
#define NCH 16

static uint8_t rgb[NCH * NLEDS * 3];
static uint32_t fast[NLEDS * 3 * 4], ref[NLEDS * 3 * 4];

// the plain definition: bit time j of byte k of LED i = bit (7 - j) of every channel's byte
static void ref_bitplanes(const uint8_t* src, uint32_t scale, const uint8_t* const order[16], uint32_t* out) {
    for (int i = 0; i < NLEDS; i++)
        for (int k = 0; k < 3; k++) {
            uint16_t plane[8] = {0};
            for (int c = 0; c < NCH; c++) {
                uint32_t v = (src[(c * NLEDS + i) * 3 + order[c][k]] * (scale + 1)) >> 8;
                for (int j = 0; j < 8; j++)
                    if (v & (0x80u >> j)) plane[j] |= (uint16_t)(1u << c);
            }
            for (int w = 0; w < 4; w++) *out++ = plane[2 * w] | ((uint32_t)plane[2 * w + 1] << 16);
        }
}

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    const uint8_t* grb[16];   // every channel GRB (WS2812)
    for (int c = 0; c < NCH; c++) grb[c] = fx_color_orders[FX_ORDER_GRB];

    // bit rotation: random data, several scales
    srand(1);
    uint32_t scales[] = {255, 0, 32, 55, 128};
    for (int t = 0; t < 5; t++) {
        for (size_t i = 0; i < sizeof(rgb); i++) rgb[i] = (uint8_t)rand();
        fx_bitplanes16(rgb, NLEDS, NLEDS, 0, 0, scales[t], grb, fast);
        ref_bitplanes(rgb, scales[t], grb, ref);
        CHECK(memcmp(fast, ref, sizeof(fast)) == 0, "bitplanes differ at scale %u", scales[t]);
    }
    // one bit set: channel 5, LED 0, green MSB -> first word, low half, bit 5
    memset(rgb, 0, sizeof(rgb));
    rgb[(5 * NLEDS + 0) * 3 + 1] = 0x80;
    fx_bitplanes16(rgb, NLEDS, NLEDS, 0, 0, 255, grb, fast);
    CHECK(fast[0] == (1u << 5), "single bit: word0 = %08x", fast[0]);
    for (int i = 1; i < NLEDS * 12; i++) CHECK(fast[i] == 0, "single bit: word %d = %08x", i, fast[i]);

    // the wiring: skip 30, the effect renders 70 LEDs; its LED 0 = strand LED 30, reversed = strand LED 99
    {
        const uint32_t SKIP = 30, NL = NLEDS - SKIP;
        memset(rgb, 0, sizeof(rgb));
        rgb[(5 * NL + 0) * 3 + 1] = 0x80;        // channel 5, effect LED 0, green MSB
        rgb[(6 * NL + NL - 1) * 3 + 1] = 0x80;   // channel 6, effect LED 69
        fx_bitplanes16(rgb, NL, NLEDS, SKIP, 0, 255, grb, fast);
        for (int i = 0; i < NLEDS * 12; i++) {
            uint32_t want = i == (int)SKIP * 12 ? (1u << 5) : (i == (NLEDS - 1) * 12 ? (1u << 6) : 0);
            CHECK(fast[i] == want, "skip: word %d = %08x, want %08x", i, fast[i], want);
        }
        fx_bitplanes16(rgb, NL, NLEDS, SKIP, 1, 255, grb, fast);
        for (int i = 0; i < NLEDS * 12; i++) {
            uint32_t want = i == (NLEDS - 1) * 12 ? (1u << 5) : (i == (int)SKIP * 12 ? (1u << 6) : 0);
            CHECK(fast[i] == want, "skip+reverse: word %d = %08x, want %08x", i, fast[i], want);
        }
    }

    // a byte order per channel: random data against the plain definition, every order on some channel
    {
        const uint8_t* mixed[16];
        for (int c = 0; c < NCH; c++) mixed[c] = fx_color_orders[c % FX_ORDER_COUNT];
        for (size_t i = 0; i < sizeof(rgb); i++) rgb[i] = (uint8_t)rand();
        fx_bitplanes16(rgb, NLEDS, NLEDS, 0, 0, 255, mixed, fast);
        ref_bitplanes(rgb, 255, mixed, ref);
        CHECK(memcmp(fast, ref, sizeof(fast)) == 0, "bitplanes differ with mixed orders");
        // pure red on channel 2 (RBG) and channel 0 (GRB): red is the first byte of RBG, the second of GRB
        memset(rgb, 0, sizeof(rgb));
        rgb[(0 * NLEDS) * 3 + 0] = 0x80;   // channel 0, LED 0, red MSB
        rgb[(2 * NLEDS) * 3 + 0] = 0x80;   // channel 2, LED 0, red MSB
        fx_bitplanes16(rgb, NLEDS, NLEDS, 0, 0, 255, mixed, fast);
        // byte 0 = words 0..3, byte 1 = words 4..7: the MSB is the low half of the first word of a byte
        CHECK(fast[0] == (1u << 2), "RBG red: byte 0 word 0 = %08x", fast[0]);
        CHECK(fast[4] == (1u << 0), "GRB red: byte 1 word 0 = %08x", fast[4]);
    }

    // HSV corners
    uint8_t c[3];
    fx_hsv16(0, 255, 255, c);           CHECK(c[0] == 255 && c[1] == 0 && c[2] == 0, "hsv red %u %u %u", c[0], c[1], c[2]);
    fx_hsv16(65536 / 3, 255, 255, c);   CHECK(c[1] >= 250 && c[0] <= 5 && c[2] == 0, "hsv green %u %u %u", c[0], c[1], c[2]);
    fx_hsv16(2 * 65536 / 3, 255, 255, c); CHECK(c[2] >= 250 && c[1] <= 5 && c[0] == 0, "hsv blue %u %u %u", c[0], c[1], c[2]);
    fx_hsv16(12345, 0, 200, c);         CHECK(c[0] == 200 && c[1] == 200 && c[2] == 200, "hsv grey %u %u %u", c[0], c[1], c[2]);

    // rainbow: mirrored (rotate 0) = every strand the same; rotate != 0 = strands differ
    int32_t p[FX_MAX_PARAMS];
    for (int i = 0; i < fx_rainbow.nParam; i++) p[i] = fx_rainbow.params[i].def;
    fx_slots_t s; memset(&s, 0, sizeof(s)); s.N = NLEDS; s.NC = NCH; s.T = 1234;
    fx_render(&fx_rainbow, &s, p, rgb);
    int same = 1;
    for (int ch = 1; ch < NCH; ch++) if (memcmp(rgb, rgb + ch * NLEDS * 3, NLEDS * 3)) same = 0;
    CHECK(same, "rainbow rotate 0 is not mirrored");
    CHECK(s.F == 1, "frame counter %d", s.F);
    p[2] = 65536 / NCH;
    fx_render(&fx_rainbow, &s, p, rgb);
    CHECK(memcmp(rgb, rgb + NLEDS * 3, NLEDS * 3) != 0, "rainbow rotate: strands 0 and 1 equal");

    // time: 10 s at the default speed = one turn, the same picture again
    p[2] = 0;
    s.T = 0;     fx_render(&fx_rainbow, &s, p, rgb);
    uint8_t first[NLEDS * 3]; memcpy(first, rgb, sizeof(first));
    s.T = 10000; fx_render(&fx_rainbow, &s, p, rgb);
    int diff = 0; for (int i = 0; i < NLEDS * 3; i++) { int d = first[i] - rgb[i]; if (d < 0) d = -d; if (d > diff) diff = d; }
    CHECK(diff <= 8, "rainbow after one turn differs by %d", diff);

    // link framing: CRC check value, COBS round trip, no 0x00 inside a frame
    CHECK(link_crc16((const uint8_t*)"123456789", 9) == 0x29B1, "crc16 check value %04x", link_crc16((const uint8_t*)"123456789", 9));
    static uint8_t payload[LINK_MAX_PAYLOAD], frame[LINK_MAX_ENCODED], dec[LINK_MAX_FRAME];
    for (int t = 0; t < 2000; t++) {
        int len = rand() % (LINK_MAX_PAYLOAD + 1);
        for (int i = 0; i < len; i++) payload[i] = (t & 1) ? (uint8_t)(rand() % 3) : (uint8_t)rand();   // many zeros
        if (t == 0) { len = LINK_MAX_PAYLOAD; memset(payload, 0x55, (size_t)len); }   // long runs without 0x00
        int n = link_build_frame(0x22, (uint8_t)t, payload, len, frame);
        int zeros = 0; for (int i = 0; i < n - 1; i++) if (!frame[i]) zeros++;
        CHECK(n <= LINK_MAX_ENCODED && frame[n - 1] == 0 && zeros == 0, "frame %d: bad encoding", t);
        int d = link_cobs_decode(frame, n - 1, dec, LINK_MAX_FRAME);
        CHECK(d == len + 4 && dec[0] == 0x22 && dec[1] == (uint8_t)t && !memcmp(dec + 2, payload, (size_t)len), "frame %d: round trip", t);
        uint16_t crc = (uint16_t)(dec[d - 2] | (dec[d - 1] << 8));
        CHECK(link_crc16(dec, (uint32_t)(d - 2)) == crc, "frame %d: crc", t);
    }

    printf(fails ? "%d FAILED\n" : "all OK\n", fails);
    return fails != 0;
}
