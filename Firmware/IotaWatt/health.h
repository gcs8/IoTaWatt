#pragma once
#include "bootLedger.h"
#include "monotonic.h"

// Count wall time inside samplePower, including unsuccessful visits. The
// denominator is uptime, not the number of loop passes (web work stalls them).
struct SamplerHealth {
  uint64_t sampleUs = 0;
  uint32_t maxLoopGapMs = 0;       // /status: since boot
  uint32_t scrapeGapMs = 0;        // /metrics: since last completed scrape
  uint32_t last = 0;
  bool started = false;
  void visit(uint32_t now){
    uint32_t gap = now-last;
    last = now;
    if(started){
      if(gap > maxLoopGapMs) maxLoopGapMs = gap;
      if(gap > scrapeGapMs) scrapeGapMs = gap;
    }
    started = true;
  }
  double duty() const {
    auto uptime = micros64();
    return uptime ? double(sampleUs)/uptime : 0;
  }
};
inline SamplerHealth samplerHealth;

// Snapshot for both endpoints. Never open, sync or read a file to report health.
struct LogHealth {
  enum State : uint8_t { Waiting, Recording, Stalled, Degraded, Offline };
  bool stalled;
  uint32_t writeErrors, durableKey;
  State storage;
};

inline LogHealth logHealth(){
  const auto& p = Boot::progress;
  const bool capped = Boot::ledger.held(Boot::Ledger::StorageHeld);
  const bool stalled = logFailed || capped ||
    (p.logExpected && monotonicMillis() - p.logWatch > Boot::Progress::recent);
  const auto state = !hasSD ? LogHealth::Offline : capped || logFailed ? LogHealth::Degraded :
                     stalled ? LogHealth::Stalled : p.haveRecord ? LogHealth::Recording : LogHealth::Waiting;
  return {stalled, p.logWriteErrors, Current_log.durableKey(), state};
}
