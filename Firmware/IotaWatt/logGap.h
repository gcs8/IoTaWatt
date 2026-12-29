#pragma once

constexpr uint32_t longGapSeconds = 360 * 86400u;

// A dispute can last all boot. Count 24 h of Current slots across restarts,
// or one full lap if the ring is smaller. Never authorize a future tail.
inline bool waitForLogClock(int32_t start){
  uint32_t rows = Current_log.lastSerial() - start + 1u;
  uint32_t capacity = Current_log.ringCapacity();
  bool waiting = rows < 24 * 3600 / Current_log.interval() && (!capacity || rows < capacity);
  return Current_log.lastKey() > UTCtime() || (waiting && (!ntpSynced || timeStatus().conflict));
}
