// Framing of the FX link (dalhalla-iot docs/FX_LINK_PROTOCOL.md section 3): COBS + 0x00 delimiter, CRC-16.
// No Pico SDK code (tested on a PC in test/host_test.c). The same code can be used on the ESP32 side.
#pragma once

#include <stdint.h>

#define LINK_MAX_PAYLOAD 512
#define LINK_MAX_FRAME   (LINK_MAX_PAYLOAD + 4)                      // type, seq, payload, crc16
#define LINK_MAX_ENCODED (LINK_MAX_FRAME + LINK_MAX_FRAME / 254 + 2)  // COBS overhead + the 0x00

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF
uint16_t link_crc16(const uint8_t* data, uint32_t len);

// COBS, without the 0x00 delimiter; return the output length, decode -1 on a bad encoding or a too small out
int link_cobs_encode(const uint8_t* in, int len, uint8_t* out);
int link_cobs_decode(const uint8_t* in, int len, uint8_t* out, int outMax);

// type, seq, payload -> crc appended, COBS encoded, 0x00 appended; returns the bytes to send
int link_build_frame(uint8_t type, uint8_t seq, const uint8_t* payload, int len, uint8_t* out);
