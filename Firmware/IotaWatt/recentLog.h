#pragma once
#include <stdint.h>

struct IotaLogRecord;
namespace RecentLog {
// The seed and undrained buckets are owned by the logger. Keep a private
// double baseline so floats only have to represent recent changes.
struct Window {
  const IotaLogRecord* seed;
  double first[15], second[15];
  uint32_t newest;
  struct Row {
    uint64_t elapsed;
    uint32_t UNIXtime;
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
