#pragma once
#include "liveLogs.h"
#include <memory>

// The caller restarts after rotation: every writer caches its cursor. Build
// all paths first so rollback needs no new strings, even on a low heap.
inline bool rotateLogs(uint32_t utc){
  struct Move { String live, backup; IotaLog* file; bool present; };
  const size_t last = 1 + (integrations ? integrations->count() : 0);
  std::unique_ptr<Move[]> moves(new (std::nothrow) Move[last+1]);
  if(!moves) return false;
  char suffix[20];
  snprintf_P(suffix, sizeof suffix, PSTR(".ahead-%u"), unsigned(utc));

  // History, configured integrations (including logs not yet open), then
  // Current. A reset in between cannot seed a new Current from future data.
  moves[0].live = LIVE_HISTORY_F;
  moves[0].file = &History_log;
  moves[last].live = LIVE_CURRENT_F;
  moves[last].file = &Current_log;
  size_t index = 1;
  for(auto s = integrations ? integrations->first() : nullptr; s; s = s->next()){
    if(strchr(s->name(), '/') || strchr(s->name(), '\\')) return false;
    auto& m = moves[index++];
    auto in = static_cast<integrator*>(s->getParm());
    m.file = in ? in->get_log() : nullptr;
    if(!m.live.concat(LIVE_INTEGRATIONS_F) || !m.live.concat(s->name()) || !m.live.concat(F(".log"))) return false;
  }
  for(size_t i=0; i<=last; ++i){
    auto& m = moves[i];
    if(!m.live.length() || !m.backup.concat(m.live.c_str()) || !m.backup.concat(suffix)) return false;
    m.present = SdMedia::exists(m.live);
    if((!m.present && m.file && m.file->isOpen()) || SdMedia::exists(m.backup)) return false;
  }
  if(!moves[0].present && !moves[last].present) return false;
  for(size_t i=0; i<=last; ++i){
    if(moves[i].file && !moves[i].file->closeForRotation()) return false;
  }
  for(size_t i=0; i<=last; ++i){
    auto& m = moves[i];
    if(!m.present || IotaLog::quarantine(m.live.c_str(), m.backup.c_str())) continue;
    while(i){
      auto& prior = moves[--i];
      if(prior.present && !IotaLog::quarantine(prior.backup.c_str(), prior.live.c_str()))
        log("Log retained at %s", prior.backup.c_str());
    }
    return false;
  }
  if(moves[last].present && !IotaLog::retireCurrent()) return false;
  log("Clock recovery: logs quarantined with suffix .ahead-%u", unsigned(utc));
  return true;
}
