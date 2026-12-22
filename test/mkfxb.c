// Writes a few test effects as .fxb files (until the compiler of the web UI exists):
//   gcc -O2 -I.. -o mkfxb mkfxb.c ../fxvm.c && ./mkfxb <folder>
// rainbow.fxb  the built-in rainbow as an FXB program (the same params, bit exact)
// sparkle.fxb  random white sparkles that fade out through the previous frame (prev), on a dim hue background
// bad.fxb      a program that writes the runtime slot I: the RP2040 must reject it (check 8)
#include <stdio.h>
#include <string.h>
#include "fxb_build.h"

static fxb_t B;
static uint8_t out[16384];

static int save(const char* dir, const char* name) {
    uint32_t n = fxb_finish(&B, out);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); return 1; }
    fwrite(out, 1, n, f);
    fclose(f);
    printf("%s: %u bytes, crc32 %08X\n", path, n, fxvm_crc32(0, out, n));
    return 0;
}

int main(int argc, char** argv) {
    const char* dir = argc > 1 ? argv[1] : ".";
    int err = 0;

    // rainbow: hue = T * speed / 1000 + I * spread + C * rotate
    enum { SPEED = 11, SPREAD, ROTATE, SAT, VAL, BASE, H, TMP, RB_SLOTS };
    fxb_init(&B, "rainbow", RB_SLOTS);
    fxb_param(&B, SPEED, 6554, -65535, 65535, "speed");
    fxb_param(&B, SPREAD, 655, -32768, 32767, "spread");
    fxb_param(&B, ROTATE, 0, -32768, 32767, "rotate");
    fxb_param(&B, SAT, 255, 0, 255, "sat");
    fxb_param(&B, VAL, 255, 0, 255, "val");
    FX_F(&B, "beat16", BASE, FXVM_T, SPEED);
    FX_P(&B, "mul", H, FXVM_I, SPREAD);
    FX_P(&B, "mul", TMP, FXVM_C, ROTATE);
    FX_P(&B, "add", H, H, TMP);
    FX_P(&B, "add", H, H, BASE);
    FX_P(&B, "hsv16", FXVM_R, FXVM_G, FXVM_B, H, SAT, VAL);
    err |= save(dir, "rainbow.fxb");

    // sparkle: out = max(prev * fade / 256, background); a new sparkle where random8 < density
    enum { DENSITY = 11, FADE, HUESPEED, IDX, PR, PG, PB, PW, BR, BG, BB, HUE, RND, HIT, K255, K40, SP_SLOTS };
    fxb_init(&B, "sparkle", SP_SLOTS);
    fxb_param(&B, DENSITY, 3, 0, 255, "density");
    fxb_param(&B, FADE, 230, 0, 255, "fade");
    fxb_param(&B, HUESPEED, 2000, 0, 65535, "huespeed");
    fxb_const(&B, K255, 255);
    fxb_const(&B, K40, 40);
    FX_F(&B, "beat16", HUE, FXVM_T, HUESPEED);
    FX_P(&B, "mul", IDX, FXVM_C, FXVM_N);
    FX_P(&B, "add", IDX, IDX, FXVM_I);
    FX_P(&B, "prev", PR, PG, PB, PW, IDX);
    FX_P(&B, "scale8", PR, PR, FADE);
    FX_P(&B, "scale8", PG, PG, FADE);
    FX_P(&B, "scale8", PB, PB, FADE);
    FX_P(&B, "hsv16", BR, BG, BB, HUE, K255, K40);
    FX_P(&B, "max", FXVM_R, PR, BR);
    FX_P(&B, "max", FXVM_G, PG, BG);
    FX_P(&B, "max", FXVM_B, PB, BB);
    FX_P(&B, "random8", RND);
    FX_P(&B, "lt", HIT, RND, DENSITY);
    FX_P(&B, "select", FXVM_R, HIT, K255, FXVM_R);
    FX_P(&B, "select", FXVM_G, HIT, K255, FXVM_G);
    FX_P(&B, "select", FXVM_B, HIT, K255, FXVM_B);
    err |= save(dir, "sparkle.fxb");

    // bad: writes slot I
    fxb_init(&B, "bad", 12);
    FX_P(&B, "mov", FXVM_I, FXVM_N);
    err |= save(dir, "bad.fxb");
    return err;
}
