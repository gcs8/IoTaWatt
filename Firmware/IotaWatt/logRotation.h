#pragma once

// Close both handles before any rename. The caller must restart after
// attempting rotation: writers, readers and the logger cache their cursors.
inline bool rotateLogs(uint32_t utc){
  const char* current = IOTA_CURRENT_LOG_PATH;
  const char* history = IOTA_HISTORY_LOG_PATH;
  char c[52], h[52];
  snprintf_P(c, sizeof c, PSTR("%s.ahead-%u"), current, unsigned(utc));
  snprintf_P(h, sizeof h, PSTR("%s.ahead-%u"), history, unsigned(utc));
  bool haveCurrent = SD.exists(current), haveHistory = SD.exists(history);
  if((!haveCurrent && !haveHistory) || (!haveCurrent && Current_log.isOpen()) ||
     (!haveHistory && History_log.isOpen()) || SD.exists(c) || SD.exists(h)) return false;
  if(!Current_log.closeForRotation() || !History_log.closeForRotation()) return false;
  // History first: a reset between renames cannot seed a new Current
  // from future History. On failure attempt rollback, never unlink either.
  if(haveHistory && !IotaLog::quarantine(history, h)) return false;
  if(haveCurrent && !IotaLog::quarantine(current, c)){
    if(haveHistory && !IotaLog::quarantine(h, history)) log("History retained at %s", h);
    return false;
  }
  log("Clock recovery: logs quarantined with suffix .ahead-%u", unsigned(utc));
  return true;
}
