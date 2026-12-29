#pragma once

// Renew on a retry, never on a status poll. A service can go away without
// another dispatch. Current takes precedence over a concurrent gap check.
struct LogHold {
  enum Reason : uint8_t { None, Clock, History, Rename, Gap } reason = None, announced = None;
  static constexpr uint32_t ttl = 180000, hour = 3600000;
  uint32_t since = 0, detail = 0, renewed = 0, current = 0, notice = 0, ended = 0;
  Reason active() const {
    const uint32_t now = millis();
    if(!reason || now - renewed >= ttl) return None;
    return now - current < ttl ? reason : Gap;
  }
  void expire(){
    if(!reason || active()) return;
    reason = None;
    if(announced && millis() - ended >= hour){
      ended = millis();
      log("Logs: wait ended");
    }
    announced = None;
  }
  void renew(Reason next, uint32_t value = 0){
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
};
inline LogHold logHold;

constexpr uint32_t longGapSeconds = 360 * 86400u;

// A dispute can last all boot. Count 24 h of Current slots across restarts,
// or almost one lap if the ring is smaller: five minutes are left to read the
// first rows before they are overwritten. Never authorize a future tail.
inline bool waitForLogClock(int32_t start){
  uint32_t rows = Current_log.lastSerial() - start + 1u;
  uint32_t capacity = Current_log.ringCapacity();
  bool waiting = rows < 24 * 3600 / Current_log.interval() && (!capacity || rows + 60 < capacity);
  bool wait = Current_log.lastKey() > UTCtime() || (waiting && (!ntpSynced || timeStatus().conflict));
  if(wait) logHold.renew(LogHold::Gap);
  return wait;
}
