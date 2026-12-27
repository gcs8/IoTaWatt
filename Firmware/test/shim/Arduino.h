// Minimal Arduino.h for host (native) unit tests. Only what the code under test needs;
// add to it as more units come under test. Not used for device builds.
#ifndef ARDUINO_SHIM_H
#define ARDUINO_SHIM_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <type_traits>
typedef uint8_t byte;
typedef bool boolean;
inline uint64_t hostMillis = 0;                    // tests advance this
inline uint32_t hostMillisOffset = 0;              // same clock in tests and linked libraries
inline uint32_t millis() { return hostMillis + hostMillisOffset; }
inline uint64_t micros64() { return hostMillis * 1000; }
inline uint32_t hostMicros = 0;                    // tests advance this across the 71.58-min wrap
inline uint32_t micros() { return hostMicros; }
inline long hostYields = 0;   // counted: long loops must yield (B111)
inline uint32_t hostYieldUs = 0; // optional elapsed time per cooperative step
inline void yield() { hostYields++; hostMicros += hostYieldUs; hostMillis += hostYieldUs/1000; }
#include "host_string.h"                 // ::String, which ArduinoJson uses (ARDUINOJSON_ENABLE_ARDUINO_STRING)

struct ip_addr;                                    // lwIP's address: test/alloc/test_transport/fake/lwip
struct IPAddress {
  uint8_t b[4] = {0, 0, 0, 0};
  IPAddress() {}
  template <class A, typename std::enable_if<std::is_same<A, ip_addr>::value, int>::type = 0>
  IPAddress(const A* ip) : IPAddress(uint32_t(ip->addr)) {}   // as the core's (from lwIP's ip_addr_t)
  IPAddress(uint32_t addr) { memcpy(b, &addr, sizeof b); }
  IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) { b[0] = a; b[1] = c; b[2] = d; b[3] = e; }
  bool isSet() const { return uint32_t(*this) != 0; }
  String toString() const { char s[16]; snprintf(s, sizeof s, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); return String(s); }
  operator uint32_t() const { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
};

#ifndef F
#define F(s) (s)
#endif
#endif
