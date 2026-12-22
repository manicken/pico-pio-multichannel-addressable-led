// A tiny FXB assembler for the tests: builds a container (FX_VM_SPEC.md section 4) from C calls.
// Ops are named; the used-ops section, the counts and the CRC are filled in by fxb_finish.
#pragma once

#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include "fxvm.h"

typedef struct {
    uint8_t  used[256];          // op -> 1
    uint8_t  arr[32 * 6];   uint8_t nArr;
    uint8_t  cst[64 * 6];   uint16_t nConst;
    uint8_t  par[16 * 14];  uint8_t nParam;
    uint8_t  names[512];    uint16_t nameBytes;
    uint8_t  frame[4096];   uint32_t frameBytes; uint16_t nFrame;
    uint8_t  pixel[4096];   uint32_t pixelBytes; uint16_t nPixel;
    uint8_t  data[4096];    uint32_t dataBytes;
    uint16_t iSlots;
    uint8_t  flags, minLeds;
} fxb_t;

static inline void fxb_w16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void fxb_w32(uint8_t* p, uint32_t v) { fxb_w16(p, v); fxb_w16(p + 2, v >> 16); }

static inline void fxb_name(fxb_t* b, const char* s) {
    size_t n = strlen(s);
    b->names[b->nameBytes++] = (uint8_t)n;
    memcpy(b->names + b->nameBytes, s, n);
    b->nameBytes += (uint16_t)n;
}

static inline void fxb_init(fxb_t* b, const char* name, uint16_t iSlots) {
    memset(b, 0, sizeof(*b));
    b->iSlots = iSlots;
    b->minLeds = 1;
    fxb_name(b, name);
}

static inline void fxb_const(fxb_t* b, uint16_t slot, int32_t v) {
    uint8_t* r = b->cst + 6 * b->nConst++;
    fxb_w16(r, slot); fxb_w32(r + 2, (uint32_t)v);
}

static inline void fxb_param(fxb_t* b, uint16_t slot, int32_t def, int32_t mn, int32_t mx, const char* name) {
    uint8_t* r = b->par + 14 * b->nParam++;
    fxb_w16(r, slot); fxb_w32(r + 2, (uint32_t)def); fxb_w32(r + 6, (uint32_t)mn); fxb_w32(r + 10, (uint32_t)mx);
    fxb_name(b, name);
}

// returns the array id; data/dataLen: initial contents (lenMul must be 0)
static inline uint8_t fxb_array(fxb_t* b, uint8_t type, uint16_t lenMul, uint16_t lenAdd, const void* data, uint32_t dataLen) {
    uint8_t* r = b->arr + 6 * b->nArr;
    r[0] = type; r[1] = data ? 1 : 0;
    fxb_w16(r + 2, lenMul); fxb_w16(r + 4, lenAdd);
    if (data) { memcpy(b->data + b->dataBytes, data, dataLen); b->dataBytes += dataLen; }
    return b->nArr++;
}

static inline int fxb_find_op(const char* name) {
    for (uint32_t i = 0; i < fxvm_op_count(); i++) {
        const fxvm_opdef_t* d = fxvm_op(i);
        if (d && !strcmp(d->name, name)) return (int)i;
    }
    return -1;
}

// one instruction: the op by name and its operands (as many as its signature has)
static inline void fxb_emit(fxb_t* b, int pixel, const char* name, ...) {
    int op = fxb_find_op(name);
    if (op < 0) { memset(b, 0xEE, 1); return; }   // a typo in a test: breaks the container on purpose
    const fxvm_opdef_t* d = fxvm_op((uint32_t)op);
    uint32_t n = fxvm_op_arity(d->sig);
    uint8_t* code = pixel ? b->pixel : b->frame;
    uint32_t* len = pixel ? &b->pixelBytes : &b->frameBytes;
    code[(*len)++] = (uint8_t)op;
    code[(*len)++] = (uint8_t)n;
    va_list ap;
    va_start(ap, name);
    for (uint32_t k = 0; k < n; k++) { fxb_w16(code + *len, (uint32_t)va_arg(ap, int)); *len += 2; }
    va_end(ap);
    if (pixel) b->nPixel++; else b->nFrame++;
    b->used[op] = 1;
}
#define FX_F(b, ...) fxb_emit(b, 0, __VA_ARGS__)
#define FX_P(b, ...) fxb_emit(b, 1, __VA_ARGS__)

// the container into out, returns its size
static inline uint32_t fxb_finish(fxb_t* b, uint8_t* out) {
    uint8_t* p = out + FXVM_HEADER_SIZE;
    uint8_t nUsed = 0;
    for (int op = 0; op < 256; op++) {
        if (!b->used[op]) continue;
        const fxvm_opdef_t* d = fxvm_op((uint32_t)op);
        p[0] = (uint8_t)op; p[1] = (uint8_t)fxvm_op_arity(d->sig);
        fxb_w16(p + 2, fxvm_op_fp(d->name, d->sig));
        p += 4; nUsed++;
    }
    memcpy(p, b->arr, 6u * b->nArr); p += 6u * b->nArr;
    memcpy(p, b->cst, 6u * b->nConst); p += 6u * b->nConst;
    memcpy(p, b->par, 14u * b->nParam); p += 14u * b->nParam;
    memcpy(p, b->names, b->nameBytes); p += b->nameBytes;
    memcpy(p, b->frame, b->frameBytes); p += b->frameBytes;
    memcpy(p, b->pixel, b->pixelBytes); p += b->pixelBytes;
    memcpy(p, b->data, b->dataBytes); p += b->dataBytes;
    uint32_t size = (uint32_t)(p - out);

    uint8_t* h = out;
    memset(h, 0, FXVM_HEADER_SIZE);
    h[0] = 'F'; h[1] = 'X'; h[2] = 'B'; h[3] = 0;
    h[4] = FXVM_VERSION;
    h[5] = (uint8_t)(b->flags | (b->dataBytes ? 1 : 0));
    fxb_w16(h + 6, FXVM_HEADER_SIZE);
    fxb_w16(h + 8, fxvm_op_count());
    fxb_w16(h + 10, b->iSlots);
    h[12] = b->nArr; h[13] = nUsed;
    fxb_w16(h + 14, b->nConst);
    h[16] = b->nParam; h[17] = b->minLeds;
    fxb_w16(h + 18, b->nFrame); fxb_w16(h + 20, b->nPixel);
    fxb_w16(h + 22, b->nameBytes);
    fxb_w32(h + 24, b->frameBytes + b->pixelBytes);
    fxb_w32(h + 28, b->dataBytes);
    fxb_w32(h + 36, fxvm_crc32(0, out + FXVM_HEADER_SIZE, size - FXVM_HEADER_SIZE));
    return size;
}

// fixes the header CRC after a test changed bytes of the sections
static inline void fxb_recrc(uint8_t* out, uint32_t size) {
    fxb_w32(out + 36, fxvm_crc32(0, out + FXVM_HEADER_SIZE, size - FXVM_HEADER_SIZE));
}
