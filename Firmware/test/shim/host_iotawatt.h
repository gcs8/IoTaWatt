// Host test stand-in for IotaWatt.h: the globals and helpers that units under test use, without the
// ESP8266, WiFi, web server or hardware. Selected in device sources by IOTAWATT_HOST_TEST (native env).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include "Arduino.h"
#include "host_string.h"
#include "host_fs.h"
#define IOTA_CURRENT_LOG_PATH "/iotawatt/iotalog.log"
#define IOTA_HISTORY_LOG_PATH "/iotawatt/histlog.log"
#define IOTA_MESSAGE_LOG_PATH "/iotawatt/iotamsgs.txt"

using std::max;
using std::min;
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define PSTR(s) (s)
#define PROGMEM
#define PGM_P const char*
#define strlen_P strlen
#define strcpy_P strcpy
#define memcpy_P memcpy
#define sprintf_P sprintf
#define snprintf_P snprintf
#define vsnprintf_P vsnprintf
#define pgm_read_byte(p) (*(const uint8_t*)(p))
#define pgm_read_word(p) (*(const uint16_t*)(p))
#define pgm_read_ptr(p) (*(const void* const*)(p))
#define sscanf_P sscanf
#define strchr_P strchr
#define constrain(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#ifndef F
#define F(s) (s)
#endif
class __FlashStringHelper;                      // only named by overloads in the real utilities
#define FPSTR(s) (reinterpret_cast<const __FlashStringHelper*>(s))
#define strstr_P strstr

// Messages the firmware logs: tests can inspect them.
inline std::vector<std::string> hostLog;
inline void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
inline void log(const char* fmt, ...) {
  char b[512]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a); hostLog.push_back(b);
}

struct HostSerial {
  std::string input;                    // bytes typed on the USB console, consumed by read()
  int available() { return (int)input.size(); }
  int read() { if (input.empty()) return -1; int c = (uint8_t)input[0]; input.erase(0, 1); return c; }
  int printf(const char*, ...) { return 0; }
  int printf_P(const char*, ...) { return 0; }
  template <class... A> void print(A&&...) {}
  template <class... A> void println(A&&...) {}
};
inline void delay(unsigned long ms) { hostMillis += ms; }
#define strcmp_P strcmp
#define strncmp_P strncmp
#define strcasecmp_P strcasecmp
#define strncasecmp_P strncasecmp
#define memcmp_P memcmp
#define strncpy_P strncpy
inline HostSerial Serial;

// EEPROM and the two auth mirror sectors: NOR writes only clear bits.
// hostFlashCut stops after that many 4-byte words have been programmed (PowerCut), the
// last one torn (some of its bits cleared); an erase counts as one step that blanks the sector.
inline uint8_t* const hostFlash = [] { static uint8_t b[4096]; memset(b, 0xff, sizeof b); return b; }();
inline uint8_t hostMirror[2][4096];
#define FS_PHYS_ADDR 0x300000u
#define FS_PHYS_SIZE 0xfa000u
inline int hostFlashCut = -1;
inline bool hostFlashReadFail = false;
inline uint32_t hostFlashFailRead = 0;           // fail just this address, independent of marker reads
inline uint32_t hostFlashFailWrite = 0;          // a flashWrite() starting at this address fails (0: none)
inline unsigned hostFlashErases = 0, hostFlashWrites = 0;
inline void hostFlashReset() { memset(hostMirror, 0xff, sizeof hostMirror); memset(hostFlash, 0xff, 4096); hostFlashCut = -1; hostFlashReadFail = false; hostFlashFailRead = hostFlashFailWrite = 0; hostFlashErases = hostFlashWrites = 0; }
#define EEPROM_start (0x40200000u + 0x3fb000u)
struct HostESP {
  uint8_t getFlashChipMode() const { return 2; } // esp12e DIO
  uint32_t getFlashChipRealSize() const { return 0x400000; }
  static uint8_t* flashAt(uint32_t a, size_t n){
    if(a % 4 || n % 4 || n > 4096 - (a % 4096)) return nullptr;
    switch(a / 4096){
      case 0x3fb: return hostFlash + a % 4096;
      case 0x3fa: return hostMirror[0] + a % 4096;
      case 0x1ff: return hostMirror[1] + a % 4096;
      default: return nullptr;
    }
  }
  bool flashRead(uint32_t a, uint32_t* d, size_t n) { if (hostFlashReadFail || a == hostFlashFailRead || !flashAt(a,n)) return false; memcpy(d,flashAt(a,n),n); return true; }
  bool flashWrite(uint32_t a, const uint32_t* d, size_t n);
  bool flashEraseSector(uint32_t sector);
  void wdtFeed() {}
  uint8_t getCpuFreqMHz() const { return F_CPU / 1000000; }
  uint32_t cycles = 0;
  uint32_t getCycleCount() { return cycles += F_CPU / 1000000; }
  uint32_t maxBlock = UINT32_MAX;
  uint32_t getMaxFreeBlockSize() { return std::min(maxBlock, freeHeap); }
  int restarts = 0;
  void restart() { restarts++; }       // the device never returns from this; tests check the count
  uint32_t freeHeap = 40000;            // tests may lower it (webGuard)
  uint32_t getFreeHeap() { return freeHeap; }
  uint32_t getFreeContStack() { return 1536; }
  uint32_t randomCalls = 0;
  uint8_t* (*randomFill)(uint8_t*, size_t) = nullptr;
  uint8_t* random(uint8_t* buf, size_t len) {
    randomCalls++;
    if (randomFill) return randomFill(buf, len);
    for (size_t i = 0; i < len; ++i) buf[i] = uint8_t(i);
    return buf;
  }
};
inline HostESP ESP;
inline bool HostESP::flashWrite(uint32_t a, const uint32_t* d, size_t n) {
  if (!flashAt(a, n) || (hostFlashFailWrite && a == hostFlashFailWrite)) return false;
  for (size_t i = 0; i < n; i += 4) {
    uint32_t w; memcpy(&w, (const uint8_t*)d + i, 4);
    uint8_t* at = flashAt(a,n) + i;
    uint32_t old; memcpy(&old, at, 4);
    if (hostFlashCut == 0) { hostFlashCut = -1; old &= w | 0x0f0f0f0fu; memcpy(at, &old, 4); throw PowerCut{}; }   // torn
    if (hostFlashCut > 0) hostFlashCut--;
    old &= w; memcpy(at, &old, 4); hostFlashWrites++;
  }
  return true;
}
inline bool HostESP::flashEraseSector(uint32_t sector) {
  if (!flashAt(sector*4096,4096)) return false;
  if (hostFlashCut == 0) { hostFlashCut = -1; throw PowerCut{}; }   // cut before the erase
  if (hostFlashCut > 0) hostFlashCut--;
  memset(flashAt(sector*4096,4096), 0xff, 4096); hostFlashErases++;
  return true;
}

#define LED_DUMPING_LOG 0
inline void setLedCycle(int) {}
inline void endLedCycle() {}

#ifndef IOTAWATT_HOST_TIMEWARP
inline uint32_t hostLocalTime = 1795561084;
inline uint32_t localTime() { return hostLocalTime; }
struct DateTime {
  explicit DateTime(uint32_t t) { time_t tt = t; gmtime_r(&tt, &_tm); }
  int year() const { return _tm.tm_year + 1900; }
  int month() const { return _tm.tm_mon + 1; }
  int day() const { return _tm.tm_mday; }
  int hour() const { return _tm.tm_hour; }
  int minute() const { return _tm.tm_min; }
  int second() const { return _tm.tm_sec; }
  struct tm _tm{};
};
#else
#include "RTC.h"
#include "timeServices.h"
#endif

#include "host_utilities_fakes.h"            // charstar, strcmp_ci (unless the real utilities.cpp is built)

// ---- used by IotaScript, IotaInputChannel and the units under test that need time ----
typedef uint32_t uint32;
#define trace(...) ((void)0)
#ifndef IOTAWATT_HOST_TIMEWARP
inline int32_t hostLocalOffset = 0;                 // seconds east of UTC
inline uint32_t localTime(uint32_t utc) { return utc + hostLocalOffset; }
#endif
