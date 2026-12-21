#pragma once
#include <stdint.h>

struct IotaLogRecord;
namespace RecentLog {
// The logger's seed stays frozen throughout a blocked generation. Keep
// only deltas in float; never round the cumulative energy or time base.
struct Window {
  const IotaLogRecord* seed;
  uint32_t newest;
  struct Row {
    uint32_t UNIXtime, elapsed;
    float first[15], second[15];
  } rows[8];
};
inline Window* window;
inline uint32_t owner; // also records a failed attempt, until recovery
inline void reset(){
  delete window;
  window = nullptr;
  owner = 0;
}
}
