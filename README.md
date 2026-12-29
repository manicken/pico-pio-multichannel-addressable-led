# pico-pio-multichannel-addressable-led

RP2040 firmware that drives 16 WS28xx LED strands in parallel. It is built for a multicolour flagpole Christmas
tree with 16 strands of 100 LEDs each, hanging from the top of the pole.

An ESP32 running DALHAL sits next to it. The ESP32 is on WiFi and sends effects and settings over a UART link. Two
documents in the dalhalla-iot repo describe this:

- `docs/FX_VM_SPEC.md`: the effect bytecode (FXB) and the RP2040 target.
- `docs/FX_LINK_PROTOCOL.md`: the link between the ESP32 and the RP2040.

**Status:** the firmware runs on hardware (16 × 100 LEDs): the built-in rainbow under a fixed brightness cap, the
link (`PING`, `PARAM_SET`, `PARAM_GET`, `SETTINGS`, `STATUS`, `STATS_RESET`), and firmware updates over SWD from the
ESP32. New and not yet run on hardware: the FX VM, which loads effects (FXB programs) sent by the ESP32
(`FX_BEGIN`, `FX_DATA`, `FX_END`, `FX_DEFAULT`, `OPS_GET`). It is tested on a PC.

## Pins

| GPIO | use |
|---|---|
| 0..15 | LED data, channel 0..15 (PIO0 SM0) |
| 16 | UART0 TX → ESP32 RX |
| 17 | UART0 RX ← ESP32 TX (pulled up) |
| 21 | debug: a pulse every 12 words (PIO0 SM1). Remove `WS_DEBUG_PIXEL_PIN` in config.h to free the pin |
| 22 | debug: toggles at every frame buffer swap. Remove `WS_DEBUG_FRAME_PIN` to free the pin |
| 25 | status LED: blinks at 1 Hz while the link is up (a request within 3 s), at 4 Hz with no link |
| SWDIO, SWCLK, RUN | to ESP32 GPIOs, for a firmware update from the ESP32 and a hard reset |

## How it works

- **core1, render loop** (`render.c`), at `fps` (default 50):
  1. Runs the effect for all channels into an RGB buffer (`fx_core.c`).
  2. Applies brightness and the cap.
  3. Rotates the bits into 16-bit bit times (one bit per channel).
  4. Hands the buffer to the output.
- **Output** (`ws_out.c`): DMA feeds the PIO program (`ws28xx-16ch.pio`) from a double buffer. The front buffer is
  sent continuously, about 3.3 ms per frame including a 320 µs latch. A new buffer is swapped in at the next latch.
- **core0** (`main`, `link.c`) handles the UART link, the watchdog and the status LED. The watchdog (3 s) is fed
  only while core1 keeps producing frames.
- The whole program runs from RAM (`copy_to_ram`).

## Brightness cap

The strands never run at full brightness, because the wiring and the supplies would not take it. One strand at full
white draws about 6 A, and the tree runs on 5 V 6.5 A supplies with 5–6 strands each. Two settings in `config.h`
control the cap:

- **`FX_MAX_BRIGHTNESS_HARD` (55):** the firmware never goes above this, whatever the ESP32 sends. 55 is the worst
  case: every LED on a supply at full white must stay within 6.5 A.
- **`FX_DEFAULT_MAX_BRIGHTNESS` (32):** the cap from boot until the ESP32 sends `SETTINGS`.

The output value of each color is `value × min(brightness, maxBrightness, HARD) / 255`. To choose the cap, compare
with the original controller.

## Color order (LED type)

Each strand has its own byte order: GRB (WS2812, the default), RGB, RBG, GBR, BRG or BGR. The ESP32 sends the order
per strand in `SETTINGS` (DALHAL cfg `"colorOrder"`). It is applied where the bit planes are built
(`fx_bitplanes16`), so every effect works in r, g, b. `FX_DEFAULT_COLOR_ORDER` in `config.h` (0 = GRB) is the order
from boot, and for every strand the ESP32 does not name.

## Bit timing

All 16 strands share one PIO state machine, so the bit timing is the same for all of them. `ws28xx-16ch.pio` has
two programs, both loaded at boot:

- `ws28xx_16ch`: WS2812 (800 kHz), a 1-bit high 0.75 µs.
- `ws28xx_16ch_apa106`: APA106 / PT9823 (5/8 mm LEDs), PIO at 10 MHz, a 0-bit high 0.4 µs and a 1-bit high 1.4 µs
  (datasheet 0.35 / 1.36 µs).

The ESP32 chooses with `SETTINGS` flags bit 2 (DALHAL cfg `"timing"`). The state machine switches program at the
next latch, while the output is idle. `WS_DEFAULT_TIMING` in `config.h` is the timing from boot.

## Rainbow parameters

You can set these with `PARAM_SET` (index in brackets):

| | name | default | range | meaning |
|---|---|---|---|---|
| 0 | speed | 6554 | ±65535 | hue change per second; 65536 is one turn, so the default turns once every 10 s |
| 1 | spread | 655 | ±32767 | hue change per LED along a strand; the default gives one rainbow over 100 LEDs |
| 2 | rotate | 0 | ±32767 | hue change per strand around the pole; 0 gives the same rainbow on every strand, 4096 gives a spiral that turns |
| 3 | sat | 255 | 0..255 | saturation |
| 4 | val | 255 | 0..255 | value, applied before the brightness cap |

## FX VM

`fxvm.c` loads and runs FXB effect programs (`docs/FX_VM_SPEC.md` in dalhalla-iot). It is plain C without Pico SDK
code; the same three files (`fxvm.h`, `fxvm.c`, `fxvm_tables.h`) are in dalhalla-iot `src/DALHAL/FX`, keep both
copies the same.

- **Loading (core0, `link.c`):** the ESP32 sends the `.fxb` in pieces. The loader checks every record as it arrives
  and makes one allocation (at most 48 KB). After `FX_END` and the CRC check, core1 swaps the new program in between
  two frames. The old effect runs until then, and goes on running when a load fails.
- **Running (core1, `render.c`):** `frame` once, then `pixel` for every LED of every strand. The last frame is kept
  for the `prev` op (two RGB buffers).
- **Run guard:** a program that needs more than half the frame time for 8 frames in a row is stopped. The built-in
  rainbow then runs at a quarter of the brightness, and `STATUS` reports state 2.
- **No storage:** after a reboot the built-in rainbow runs until the ESP32 sends the effect again.
- **Test effects:** `test/mkfxb.c` writes `rainbow.fxb` (the built-in rainbow as FXB, bit exact), `sparkle.fxb`
  and `bad.fxb` (must be rejected) until the compiler in the web UI exists.

## Build

Use the Raspberry Pi Pico VS Code extension (SDK 2.2.0, toolchain 14_2_Rel1), as before. Then flash the `.uf2`.

### Flash over WiFi through DALHAL

When the RP2040 is wired to the SWD_BRIDGE of a DALHAL device, flash it without a probe or USB cable. Set the
device in `dalhal.json` (in this folder):

```json
{ "host": "192.168.50.29", "swd": "swd" }
```

`swd` is the uid of the SWD_BRIDGE; it can be left out when the device has only one. Then run the VS Code task
**Flash via DALHAL** (Terminal → Run Task). It builds, uploads the `.uf2` to the device and flashes it, and shows the
result. **Probe via DALHAL** only reads the IDs of the RP2040 (a wiring test). From a terminal:

```
python tools/dalhal_flash.py build/pico-pio-multichannel-addressable-led.uf2
python tools/dalhal_flash.py --probe
```

Only the Python standard library is needed. `tools/dalhal_flash.py` is a copy of `dalhalla-iot/tools/dalhal_flash.py`
(keep them identical).

PC test of the effect core, the bit rotation and the link framing:

```
cd test
gcc -O2 -I.. -o host_test host_test.c ../fx_core.c ../link_frame.c
./host_test
gcc -O2 -Wall -I.. -o fxvm_test fxvm_test.c ../fxvm.c ../fx_core.c
./fxvm_test
gcc -O2 -I.. -o mkfxb mkfxb.c ../fxvm.c
./mkfxb <folder>
```
