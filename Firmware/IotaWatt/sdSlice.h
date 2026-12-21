#pragma once
#include <Arduino.h>

// Also included in the build-local copy of the pinned SPI driver. The
// deadline belongs to the whole dispatch, NOT each wait or each sector.
namespace SdSlice {
// Defined by the patched driver: a missing middleware pass fails the link
// instead of silently restoring multi-second waits.
#if defined(IOTAWATT_HOST_TEST) && !defined(IOTA_TEST_SDFAT)
inline uint32_t speed;
#else
extern uint32_t speed;
#endif
inline uint32_t deadline;
inline bool active, polling, expired;
inline bool answered; // valid CMD0 response in this attempt, including across ACMD41 polls
inline bool over(){
  if(active && int32_t(micros() - deadline) >= 0) expired = true;
  return active && expired;
}
struct Budget {
  explicit Budget(uint32_t us){
    deadline = micros() + us;
    expired = false;
    active = true;
  }
  ~Budget(){ active = false; }
};
}
