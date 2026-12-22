#pragma once
#include "bootLedger.h"
#include "monotonic.h"

// Count wall time inside samplePower, including unsuccessful visits. The
// denominator is uptime, not the number of loop passes (web work stalls them).
struct SamplerHealth {
  uint64_t sampleUs = 0;
  uint32_t maxLoopGapMs = 0;       // /status: since boot
  // /metrics reads the current and previous buckets without consuming them.
  static constexpr uint32_t gapBucketMs = 150000;
  uint32_t gapCur = 0, gapPrev = 0, gapBucketStart = 0;
  uint32_t last = 0;
  bool started = false;
  void visit(uint32_t now){
    uint32_t gap = now-last;
    last = now;
    if(!started){
      started = true;
      gapBucketStart = now;
      return;
    }
    // Assign each gap to the bucket in which it ends. Keep boundaries
    // aligned even when a slow pass crosses one or more of them.
    const uint32_t age = now - gapBucketStart;
    if(age >= gapBucketMs){
      gapPrev = age >= 2*gapBucketMs ? 0 : gapCur;
      gapCur = 0;
      gapBucketStart = now - age % gapBucketMs;
    }
    if(gap > maxLoopGapMs) maxLoopGapMs = gap;
    if(gap > gapCur) gapCur = gap;
  }
  uint32_t recentGapMs() const {
    return gapCur > gapPrev ? gapCur : gapPrev;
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
  const bool degraded = SdMedia::servingReadOnly() || logFailed || capped;
  const bool stalled = degraded || p.logHeld || (p.logExpected && monotonicMillis() - p.logWatch > Boot::Progress::recent);
  const auto state = !hasSD ? LogHealth::Offline : degraded ? LogHealth::Degraded :
                     stalled ? LogHealth::Stalled : p.haveRecord ? LogHealth::Recording : LogHealth::Waiting;
  return {stalled, p.logWriteErrors, Current_log.durableKey(), state};
}
