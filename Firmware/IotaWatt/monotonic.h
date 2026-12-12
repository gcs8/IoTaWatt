#pragma once
#include <Arduino.h>

// Core 3 extends system_get_time() in its own timer and accounts for a wrap
// since the last tick. No shared read-modify-write between loop and SYS.
inline uint64_t monotonicMillis(){ return micros64() / 1000; }
