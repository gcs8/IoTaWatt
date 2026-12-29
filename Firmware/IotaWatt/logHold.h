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
  void renew(Reason next, uint32_t value = 0); // logGap.h, for the services that wait
};
inline LogHold logHold;
