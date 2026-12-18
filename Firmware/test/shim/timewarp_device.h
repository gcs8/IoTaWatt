#pragma once
// Inject only in project sources (build_src_flags), NEVER via build_flags.
// Read core declarations and Ticker before redirecting calls. Leave micros64(),
// core timers, interrupt scheduling and the six-week restart on real uptime.
#ifdef IOTAWATT_TIME_WARP
#include <Arduino.h>
#include <Ticker.h>
#include <ESP8266WiFi.h> // lwIP also declares millis(void)
#define millis() (uint32_t(::millis()) - 600000u)
#define micros() (uint32_t(::micros()) - 600000000u)
#endif
