#pragma once

// Report an observed wait, never decide whether to wait. UTC can step either way.
struct LogHold {
  enum Reason { None, Clock, History, Rename, Gap } reason = None;
  uint32_t since = 0, notice = 0;
  void set(Reason next, uint32_t due = 0){
    if(next == None && reason == None) return;
    uint32_t now = millis();
    if(next != reason){
      if(reason == Gap) log("Year-long gap: wait ended");
      else if(reason != None) log("dataLog: Current wait ended");
      reason = next;
      if(next == None) return;
      since = UTCtime();
    } else if(now - notice < 86400000u) return;
    notice = now;
    if(next == Clock) log("dataLog: clock behind the last log entry, logging resumes at %s",
                          datef(UTC2Local(due)).c_str());
    if(next == History) log("dataLog: Current held: History baseline unreadable, retrying.");
    if(next == Rename) log("dataLog: cannot set History aside, Current still waiting.");
    if(next == Gap) log("Logs: year-long gap. Check UTC and NTP. Offline wait: 24 h of records or one short ring.");
  }
};
inline LogHold currentHold, gapHold;

// History and any number of integrations can be waiting on the same clock.
inline bool gapWait(bool& held, bool wait){
  static unsigned waiting;
  if(!held && !wait) return false;
  if(held != wait){
    if(wait) ++waiting; else --waiting;
    held = wait;
  }
  gapHold.set(waiting ? LogHold::Gap : LogHold::None);
  return wait;
}

constexpr uint32_t longGapSeconds = 360 * 86400u;

// A dispute can last all boot. Count 24 h of Current slots across restarts,
// or almost one lap if the ring is smaller: five minutes are left to read the
// first rows before they are overwritten. Never authorize a future tail.
inline bool waitForLogClock(int32_t start){
  uint32_t rows = Current_log.lastSerial() - start + 1u;
  uint32_t capacity = Current_log.ringCapacity();
  bool waiting = rows < 24 * 3600 / Current_log.interval() && (!capacity || rows + 60 < capacity);
  return Current_log.lastKey() > UTCtime() || (waiting && (!ntpSynced || timeStatus().conflict));
}
