#pragma once
#include "bootLedger.h"
#include "monotonic.h"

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
