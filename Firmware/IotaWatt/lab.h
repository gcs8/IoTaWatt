#pragma once
#ifndef IOTAWATT_LAB
#error "lab.h requires IOTAWATT_LAB"
#else
#include <stdint.h>

namespace Lab {
  // Latched only on a successful selector read and scratch directory open.
  extern bool scratch;
  bool readOnly();
  void setReadOnly(bool on);
  // Only an intact, positive clearance permits an image change. The external
  // battery-backed RTC can outlive all of the ESP's RTC user memory.
  constexpr uint32_t verified = 0x4e545032, injectedMarker = 0x52544321;
  inline bool rtcInjected(){
    return RTC_USER_MEM[92] != verified || RTC_USER_MEM[93] != ~verified;
  }
  inline void setRtcInjected(bool injected){
    const uint32_t state = injected ? injectedMarker : verified;
    RTC_USER_MEM[92] = state;
    RTC_USER_MEM[93] = ~state;
  }
  int writeRTC(bool restore, uint32_t epoch);
  void dnsBoot();
  uint32_t dnsPoll();
}
#endif
