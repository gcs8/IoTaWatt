#pragma once
#include <stdint.h>
#include <stddef.h>

namespace Boot {
// ESP8266 SDK reset reasons (user_interface.h). A tag applies to a software restart only.
enum Reason : uint8_t { PowerOn, HardwareWDT, Exception, SoftWDT, Software, Wake, External };
enum Tag : uint8_t { None, Admin, Update, Wifi, Calendar, DataStall, Heap, Http, Supervisor, Fragmentation };
enum Tier : uint8_t { Normal, Restricted, QueryTrial, UploadTrial };
enum Phase : uint8_t { Probation, Healthy };

// Optional RTC extension for planned updates. Words 0..31 belong to eboot,
// 32..63 to the two ledgers, 64..76 to the update receipt, 88..89 to
// the SD rate hint, 90..95 to the lab, and 96..127 to the trace.
struct UpdateIntent {
  uint32_t epoch;
  char build[12];
  uint8_t fingerprint[32];
  enum Source : uint8_t { Upload, SDCard = 2 } source;
  enum Mode : uint8_t { Signed, Pinned, Unsigned } mode; // Unsigned => no fingerprint
  uint8_t pressureCounts, recoveryFlags; // previously zero padding
};
static_assert(sizeof(UpdateIntent) == 52, "update intent layout");

struct Ledger {
  uint32_t magic;                       // includes schema version
  uint32_t generation;
  char build[12];
  Phase phase;
  Tag intent;
  uint8_t streak;
  Tier tier;
  uint8_t reason;
  Tag lastTag;
  uint8_t failures;
  uint8_t priorTrace;
  uint32_t uptimeMs, minHeap, minBlock;
  uint32_t uptimeHigh, rtcLowMarker, wifiBackoff, reserved[2];
  uint32_t crc;

  uint64_t uptime() const { return (uint64_t(uptimeHigh) << 32) | uptimeMs; }

  uint32_t checksum() const { return checksum(this, offsetof(Ledger, crc)); }
  static uint32_t checksum(const void* data, size_t length){
    uint32_t c = UINT32_MAX;
    auto bytes = reinterpret_cast<const uint8_t*>(data);
    for(size_t i = 0; i < length; i++){
      c ^= bytes[i];
      for(int bit = 0; bit < 8; bit++) c = (c >> 1) ^ ((c & 1) ? 0xedb88320U : 0);
    }
    return ~c;
  }

  static constexpr uint32_t schema = 0x49545701;  // ITW, version 1
  bool valid() const { return magic == schema && crc == checksum(); }
  bool trial() const { return tier == QueryTrial || tier == UploadTrial; }
  bool uploads() const { return tier == Normal || tier == UploadTrial; }

  // The first trial failure waits 30 minutes, then 60, 120, 240 and finally 360.
  uint32_t waitMinutes() const {
    if(failures >= 5) return 360;
    return failures ? 30U << (failures - 1) : 30;
  }

  // Schema 1: four saturating byte counters and recovery latches. The high
  // byte of each word stays zero: they can never mimic an OTA checksum pair.
  enum Flag : uint32_t { ScriptFault = 1, HeapHeld = 2, FragmentHeld = 4, StorageTried = 8, StorageHeld = 16 };
  bool updatePair() const { return reserved[0] == ~reserved[1]; }
  uint8_t restarts(Tag tag) const {
    if(updatePair()) return 0;
    if(tag == Fragmentation) return reserved[1] >> 8;
    if(tag < DataStall || tag > Http) return 0;
    return reserved[0] >> (8 * (tag - DataStall));
  }
  static constexpr uint8_t restartLimit = 3;
  // Bit mask for status and metrics. Independent of the crash recovery tier.
  uint8_t pressureDegraded() const {
    return (restarts(Heap) >= restartLimit ? 1 : 0) |
           (restarts(Fragmentation) >= restartLimit ? 2 : 0);
  }
  void rearm(Tag cause, bool recoveredDay){
    // Heap and Fragmentation each occupy byte 1 of their respective word.
    if(recoveredDay) reserved[cause == Heap ? 0 : 1] &= ~(0xffU << 8);
    if(restarts(cause) < restartLimit) clear(cause == Heap ? HeapHeld : FragmentHeld);
  }
  bool held(Flag flag) const { return !updatePair() && (reserved[1] & flag); }
  void clear(Flag flag){ reserved[1] &= ~flag; }
  bool suppressOutputs() const { return tier == Restricted && held(ScriptFault); }

  void begin(uint8_t reset, bool known, bool inScript = false){
    if(!known || reset == PowerOn){
      // Do not let a stale but valid second slot win on the next warm reset.
      uint32_t gen = generation;
      *this = {};
      generation = gen;
    }
    // planUpdate borrows both words. Old builds could also carry the pair
    // forward after consuming the intent. Never interpret it as restart data.
    if(updatePair()) reserved[0] = reserved[1] = 0;
    reason = reset;
    lastTag = reset == Software ? intent : None;
    // Consecutive planned radio restarts are not crash streaks.
    if(lastTag != Wifi) wifiBackoff = 0;
    else if(wifiBackoff < 5) wifiBackoff++;
    intent = None;
    if(lastTag >= DataStall && lastTag <= Http && restarts(lastTag) != UINT8_MAX)
      reserved[0] += 1U << (8 * (lastTag - DataStall));
    // Keep lifetime counters separate from consecutive stalls without durable progress.
    if(lastTag == DataStall) reserved[1] |= held(StorageTried) ? StorageHeld : StorageTried;
    if(lastTag == Heap) reserved[1] |= HeapHeld;
    if(lastTag == Fragmentation){
      reserved[1] |= FragmentHeld;
      if(restarts(Fragmentation) != UINT8_MAX) reserved[1] += 1U << 8;
    }
    bool fault = reset == HardwareWDT || reset == Exception || reset == SoftWDT ||
                 (reset == Software && (lastTag == None || lastTag == Supervisor));
    if(known && fault){
      if(streak < UINT8_MAX) streak++;
      if(trial() && failures < 5) failures++;
      if(trial() || streak >= 3) tier = Restricted;
      if(tier == Restricted && inScript) reserved[1] |= ScriptFault;
    }
    phase = Probation;
    uptimeHigh = uptimeMs = 0;
    minHeap = minBlock = UINT32_MAX;
  }
};
static_assert(sizeof(Ledger) == 64 && offsetof(Ledger, crc) == 60, "RTC slot layout");

inline int newest(const Ledger& a, const Ledger& b){
  if(!a.valid()) return b.valid() ? 1 : -1;
  if(!b.valid()) return 0;
  return int32_t(b.generation - a.generation) > 0 ? 1 : 0;
}

// Advance only on completed dispatches. A gap in either stream starts a new interval.
struct Progress {
  uint64_t since, dispatched, written;
  uint64_t logWatch;                        // independent of unrelated dispatch progress
  uint32_t logWriteErrors, feedStart;
  bool tracking, haveRecord, logPending, logExpected, feeding;
  bool logSeeded, reportStorageHeld, logHeld;
  static constexpr uint32_t minute = 60000;
  static constexpr uint32_t healthyInterval = 10 * minute;
  static constexpr uint32_t recent = 30000;     // normally one record every five seconds

  void watch(uint64_t now){
    logWatch = now;
    logExpected = true;
    feeding = false;
  }

  void record(uint64_t now){
    watch(now);
    if(now - written > recent) tracking = false;
    written = now;
    haveRecord = true;
  }

  void advance(Ledger& state){
    if(state.tier == Restricted){
      state.clear(Ledger::ScriptFault);
      state.tier = QueryTrial;
    }
    else if(state.tier == QueryTrial) state.tier = UploadTrial;
    else if(state.tier == UploadTrial){
      state.tier = Normal;
      state.failures = 0;
    }
    if(state.trial()) state.phase = Probation;
    tracking = false;
  }

  bool healthy() const { return tracking && dispatched - since >= healthyInterval; }

  bool dispatch(Ledger& state, uint64_t now){
    if(now - dispatched > recent) tracking = false;
    dispatched = now;
    if(!haveRecord || now - written > recent){
      tracking = false;                  // retain the last write for status even when stale
      return false;
    }
    if(!tracking){
      since = now;
      tracking = true;
    }
    uint64_t elapsed = now - since;
    bool changed = false;
    if(state.phase == Probation && elapsed >= healthyInterval){
      state.phase = Healthy;
      state.streak = 0;
      changed = true;
    }
    if((state.tier == Restricted && elapsed >= state.waitMinutes() * minute) ||
       (state.trial() && elapsed >= 10 * minute)){
      advance(state);
      changed = true;
    }
    return changed;
  }
};

extern Progress progress;
extern Ledger ledger;
extern Ledger previous;                   // zero if no valid warm-boot snapshot
void begin(uint8_t reason, const char* build);
void dispatched();
void recorded(bool durable = false);
void retry();
void restart(Tag tag, void (*acknowledge)(bool synced) = nullptr);
void planUpdate(const UpdateIntent& record);
bool updateIntent(const Ledger& snapshot, UpdateIntent& record);
void supervise();
void storageEvents();
void rememberRate(uint8_t rate);
bool rtcLow();
void setRtcLow(bool low);
}
