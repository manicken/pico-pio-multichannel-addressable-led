#include "link_frame.h"

uint16_t link_crc16(const uint8_t* data, uint32_t len) {
    uint16_t crc = 0xFFFF;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

int link_cobs_encode(const uint8_t* in, int len, uint8_t* out) {
    int o = 1, codeIdx = 0;
    uint8_t code = 1;
    for (int i = 0; i < len; i++) {
        if (in[i] == 0) {
            out[codeIdx] = code; codeIdx = o++; code = 1;
        } else {
            out[o++] = in[i];
            if (++code == 0xFF) { out[codeIdx] = code; codeIdx = o++; code = 1; }
        }
    }
    out[codeIdx] = code;
    return o;
}

int link_cobs_decode(const uint8_t* in, int len, uint8_t* out, int outMax) {
    int i = 0, o = 0;
    while (i < len) {
        uint8_t code = in[i++];
        if (code == 0) return -1;
        for (int k = 1; k < code; k++) {
            if (i >= len || o >= outMax) return -1;
            out[o++] = in[i++];
        }
        if (code != 0xFF && i < len) {
            if (o >= outMax) return -1;
            out[o++] = 0;
        }
    }
    return o;
}

int link_build_frame(uint8_t type, uint8_t seq, const uint8_t* payload, int len, uint8_t* out) {
    uint8_t raw[LINK_MAX_FRAME];
    if (len < 0 || len > LINK_MAX_PAYLOAD) return 0;
    raw[0] = type;
    raw[1] = seq;
    for (int i = 0; i < len; i++) raw[2 + i] = payload[i];
    uint16_t crc = link_crc16(raw, (uint32_t)(2 + len));
    raw[2 + len] = (uint8_t)crc;
    raw[3 + len] = (uint8_t)(crc >> 8);
    int n = link_cobs_encode(raw, 4 + len, out);
    out[n++] = 0;
    return n;
}
