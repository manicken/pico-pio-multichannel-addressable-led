// The FX link to the ESP32 on core0 (dalhalla-iot docs/FX_LINK_PROTOCOL.md).
// Implemented: PING, PARAM_SET, PARAM_GET, SETTINGS, STATUS, STATS_RESET. The FX_* load messages, OPS_GET,
// POWER and TEST answer NAK unknown_type until the FX VM is built.
#pragma once

#include <stdint.h>

void link_init(void);
void link_poll(void);              // core0 main loop
uint32_t link_last_rx_ms(void);    // time of the last good request, 0 = none yet
