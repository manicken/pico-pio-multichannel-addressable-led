# pico-pio-multichannel-addressable-led

RP2040 firmware that drives 16 WS28xx LED strands in parallel. It is built for a multicolour flagpole Christmas
tree with 16 strands of 100 LEDs each, hanging from the top of the pole.

An ESP32 running DALHAL sits next to it. The ESP32 is on WiFi and sends effects and settings over a UART link. Two
documents in the dalhalla-iot repo describe this:

- `docs/FX_VM_SPEC.md`: the effect bytecode (FXB) and the RP2040 target.
- `docs/FX_LINK_PROTOCOL.md`: the link between the ESP32 and the RP2040.

**Status (first version):** the firmware runs a built-in rainbow under a fixed brightness cap. The link handles
`PING`, `PARAM_SET`, `PARAM_GET`, `SETTINGS`, `STATUS` and `STATS_RESET`. Effect loading (the FX VM) comes later.
The firmware builds, and its effect core is tested on a PC. It has not been run on hardware yet.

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

## Rainbow parameters

You can set these with `PARAM_SET` (index in brackets):

| | name | default | range | meaning |
|---|---|---|---|---|
| 0 | speed | 6554 | ±65535 | hue change per second; 65536 is one turn, so the default turns once every 10 s |
| 1 | spread | 655 | ±32767 | hue change per LED along a strand; the default gives one rainbow over 100 LEDs |
| 2 | rotate | 0 | ±32767 | hue change per strand around the pole; 0 gives the same rainbow on every strand, 4096 gives a spiral that turns |
| 3 | sat | 255 | 0..255 | saturation |
| 4 | val | 255 | 0..255 | value, applied before the brightness cap |

## Build

Use the Raspberry Pi Pico VS Code extension (SDK 2.2.0, toolchain 14_2_Rel1), as before. Then flash the `.uf2`.

PC test of the effect core, the bit rotation and the link framing:

```
cd test
gcc -O2 -I.. -o host_test host_test.c ../fx_core.c ../link_frame.c
./host_test
```
