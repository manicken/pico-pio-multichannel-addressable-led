// The FX link to the ESP32 on core0 (dalhalla-iot docs/FX_LINK_PROTOCOL.md).
// Implemented: PING, OPS_GET, FX_BEGIN/DATA/END/DEFAULT (the FX VM, fxvm.h), PARAM_SET, PARAM_GET, SETTINGS,
// STATUS, STATS_RESET. POWER and TEST (FX_LINK_PROTOCOL.md 5.5.2) answer NAK unknown_type.
#pragma once

#include <stdint.h>

void link_init(void);
void link_poll(void);              // core0 main loop
uint32_t link_last_rx_ms(void);    // time of the last good request, 0 = none yet
