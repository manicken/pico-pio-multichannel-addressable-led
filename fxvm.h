// FX VM: loader, ops and runtime of FXB effect programs (dalhalla-iot docs/FX_VM_SPEC.md).
//
// Plain C, no Pico SDK code: built and tested on a PC too (test/fxvm_test.c). The same three files (fxvm.h,
// fxvm.c, fxvm_tables.h) are in dalhalla-iot src/DALHAL/FX (the pc_sim model of the RP2040, later the WS2812
// device): keep both copies the same.
//
//   fxvm_loader_begin()  -> fxvm_loader_feed() any piece size, as the bytes arrive -> fxvm_loader_end()
//   = one program (one allocation, free with fxvm_free), or an error with the check number and the record index
//   fxvm_render()        one frame of a program into an RGB buffer
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FXVM_VERSION      1      // the FXB container version this loader reads
#define FXVM_HEADER_SIZE  40
#define FXVM_MAX_ARITY    10     // blend: 3 written + 7 read
#define FXVM_NAME_MAX     31

// fixed slots (FX_VM_SPEC.md 5.3)
enum { FXVM_I = 0, FXVM_N, FXVM_C, FXVM_NC, FXVM_T, FXVM_DT, FXVM_F, FXVM_R, FXVM_G, FXVM_B, FXVM_W, FXVM_FIRST_FREE };
#define FXVM_RUNTIME_SLOTS 7     // 0..6 are written by the runtime only

// op flags (FX_VM_SPEC.md 2.2)
#define FXVM_PURE     0x01
#define FXVM_STATEFUL 0x02
#define FXVM_ARRAY    0x04

// array types
enum { FXVM_ARR_U8 = 0, FXVM_ARR_U16 = 1, FXVM_ARR_I32 = 2 };

typedef struct fxvm_array {
    void*    data;
    uint32_t len;          // entries
    uint8_t  type;
} fxvm_array_t;

// one cell of a step: the function, or one resolved operand
typedef union fxvm_cell fxvm_cell;
typedef const fxvm_cell* (*fxvm_fn)(const fxvm_cell* s);
union fxvm_cell {
    fxvm_fn             fn;
    int32_t*            i;     // 'i' operand: the slot
    const fxvm_array_t* a;     // 'a' operand: the array
    int32_t             c;     // 'c' operand: the immediate (0..65535)
};

typedef struct {
    const char* name;      // "sin8"
    const char* sig;       // "i=i"
    uint8_t     flags;
    fxvm_fn     fn;        // NULL = reserved
} fxvm_opdef_t;

typedef struct {
    uint16_t    slot;
    int32_t     def, min, max;
    const char* name;
} fxvm_param_t;

typedef struct fxvm_prog {
    const char*   name;        // the effect name
    uint32_t      fileCrc;     // CRC-32 of the whole .fxb (STATUS effectCrc)
    uint8_t       flags;       // header flags: bit 1 = pixel pass from n-1 down to 0
    uint16_t      nSlots;
    int32_t*      slots;
    uint8_t       nArr;
    fxvm_array_t* arrays;
    uint8_t       nParam;
    fxvm_param_t* params;
    fxvm_cell*    frame;       // steps, ended by an end step
    fxvm_cell*    pixel;
    uint32_t      rng;         // xorshift32 state of the random ops
    uint32_t      allocSize;   // bytes of the one allocation
} fxvm_prog_t;

// ---- op table ----
uint32_t            fxvm_op_count(void);              // table size (index 0 .. count-1)
const fxvm_opdef_t* fxvm_op(uint32_t index);          // NULL for a reserved index or out of range
uint16_t            fxvm_op_fp(const char* name, const char* sig);   // fingerprint (2.3)
uint32_t            fxvm_op_hash(void);               // FNV-1a over (index u8, fp u16 LE) of every real op
uint32_t            fxvm_op_arity(const char* sig);

// ---- loader (push parser) ----
// error codes = the check numbers of FX_VM_SPEC.md section 6, 0 = no error
enum {
    FXVM_OK = 0,
    FXVM_E_HEADER = 1,     // magic, version, headerSize
    FXVM_E_OPCOUNT = 2,    // opCount above the firmware table
    FXVM_E_USEDOP = 3,     // a used op: reserved/removed, arity or fingerprint differ
    FXVM_E_ARRAY = 4,      // an array: type, length, initial data with lenMul != 0
    FXVM_E_MEMORY = 5,     // N < minLeds, the memory does not fit, the allocation failed
    FXVM_E_SLOT = 6,       // a constant or param slot, a param default outside its range
    FXVM_E_NAME = 7,       // the names section
    FXVM_E_INSTR = 8,      // an instruction
    FXVM_E_CRC = 9,        // the header CRC-32 over the sections
    FXVM_E_SIZE = 10,      // more bytes than the container has, or fewer at the end
};

typedef struct {
    // set by fxvm_loader_begin
    int32_t  N, NC;            // LEDs per channel, channels
    uint32_t maxAlloc;
    // result
    uint8_t  err;              // FXVM_E_*
    uint16_t errRecord;        // the record (or instruction) index of the error
    // ---- internal ----
    uint8_t  state;
    uint32_t total;            // bytes fed
    uint32_t fileCrc, secCrc;
    uint8_t  hdr[FXVM_HEADER_SIZE];
    uint16_t headerSize, opCount, iSlots, nConst, nFrame, nPixel, nameBytes;
    uint8_t  hflags, nArr, nUsedOps, nParam, minLeds;
    uint32_t codeBytes, dataBytes, crc32;
    uint32_t rec;              // record index within the section
    uint32_t secLeft;          // bytes left in the section (names, code, data, header extra)
    uint8_t  buf[2 + 2 * FXVM_MAX_ARITY];
    uint8_t  bufLen, bufNeed;
    uint8_t  used[32];         // bit set of the used ops
    uint8_t  usedArity[256];
    struct { uint8_t type, flags; uint32_t len; } arr[32];
    fxvm_prog_t* prog;
    fxvm_cell*   cell;         // next step cell to write
    fxvm_cell*   cellEnd;
    char*        namePtr;      // next name byte to write
    uint32_t     nameIdx;      // name being read (0 = the effect name)
    uint32_t     nameLeft;     // bytes left of the current name
    uint32_t     instr;        // instruction index (frame then pixel)
    uint32_t     dataArr;      // array being filled from the data section
    uint32_t     dataPos;      // byte within that array
    uint8_t      codeFlags;    // bit 0: frame end step written, bit 1: pixel end step written
} fxvm_loader_t;

#define FXVM_MAX_ARRAYS 32

void         fxvm_loader_begin(fxvm_loader_t* L, int32_t N, int32_t NC, uint32_t maxAlloc);
// returns FXVM_OK, or the error (L->err, L->errRecord); after an error the loader takes no more bytes
uint8_t      fxvm_loader_feed(fxvm_loader_t* L, const uint8_t* p, uint32_t n);
// the program when everything arrived and checked, else NULL (L->err)
fxvm_prog_t* fxvm_loader_end(fxvm_loader_t* L);
// drops a load that is going on (frees its memory)
void         fxvm_loader_abort(fxvm_loader_t* L);
void         fxvm_free(fxvm_prog_t* p);

// ---- params (FX_VM_SPEC.md 5.6) ----
int32_t fxvm_param_set(fxvm_prog_t* p, uint32_t index, int32_t value);   // clamped, returns the stored value
int32_t fxvm_param_get(const fxvm_prog_t* p, uint32_t index);

// ---- runtime ----
// One frame (FX_VM_SPEC.md 5.2) into rgb (3 bytes per LED, channel major: (c * N + i) * 3), the outputs clamped.
// prev: the last shown frame in the same layout (the prev op), may be NULL (reads 0).
void fxvm_render(fxvm_prog_t* p, int32_t N, int32_t NC, int32_t T, int32_t DT, const uint8_t* prev, uint8_t* rgb);

uint32_t fxvm_crc32(uint32_t crc, const uint8_t* p, uint32_t n);   // IEEE, start with 0

#ifdef __cplusplus
}
#endif
