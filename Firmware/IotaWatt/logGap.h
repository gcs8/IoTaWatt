#pragma once

#include "logHold.h"

inline void LogHold::renew(Reason next, uint32_t value){
  expire();
  renewed = millis();
  if(next == Gap && reason && reason != Gap && renewed - current < ttl) return;
  if(next != Gap) current = renewed;
  if(!since) notice = ended = renewed - hour;
  // A gap check lets Current record. Its start is not when recording stopped.
  if(!reason || (reason == Gap && next != Gap)) since = UTCtime();
  reason = next;
  detail = value;
  if(renewed - notice < (reason == announced ? 24 * hour : hour)) return;
  announced = reason;
  notice = renewed;
  if(reason == Clock) log("dataLog: clock is %us behind the last log entry, logging resumes at %s", detail - UTCtime(),
                          datef(UTC2Local(detail + Current_log.interval())).c_str());
  if(reason == History) log("dataLog: Current held: History baseline unreadable (%u), retrying.", detail);
  if(reason == Rename) log("dataLog: cannot set History aside (%u), Current still waiting.", detail);
  if(reason == Gap) log("Logs: year-long gap. Check UTC and NTP. Offline wait: 24 h of records or one short ring.");
}

constexpr uint32_t longGapSeconds = 360 * 86400u;

// A dispute can last all boot. Count 24 h of Current slots across restarts,
// or almost one lap if the ring is smaller. Both end five minutes early: a ring of
// one day has no capacity yet in its first lap, and the first rows must still be
// read before they are overwritten. Never authorize a future tail.
inline bool waitForLogClock(int32_t start){
  uint32_t rows = Current_log.lastSerial() - start + 1u;
  uint32_t capacity = Current_log.ringCapacity();
  bool waiting = rows + 60 < 24 * 3600 / Current_log.interval() && (!capacity || rows + 60 < capacity);
  bool wait = Current_log.lastKey() > UTCtime() || (waiting && (!ntpSynced || timeStatus().conflict));
  if(wait) logHold.renew(LogHold::Gap);
  return wait;
}
