#ifndef IOTAWATT_HOST_TEST
#include "IotaWatt.h"
#endif
#include "bootLedger.h"
#include "monotonic.h"
#include "webGuard.h"
#include "IotaLog.h"

WebGuard webGuard;

#ifdef IOTAWATT_LAB
#include "labSd.h"
#endif

namespace Boot {
Ledger ledger;
Ledger previous;
Progress progress;
static int slot;
static volatile bool restarting;
static Tag deferred;
static uint32_t deferredSince, syncFailedAt;
static uint64_t nextDeferralLog;

static volatile uint32_t* address(int index){ return RTC_USER_MEM + 32 + 16 * index; }

// Also called in Ticker/SYS context. No allocation, logging, yielding or peripheral I/O.
static void save(){
  ledger.magic = Ledger::schema;
  ledger.generation++;
  const uint64_t now = monotonicMillis();
  ledger.uptimeMs = now;
  ledger.uptimeHigh = now >> 32;
  ledger.crc = ledger.checksum();
  uint32_t words[16];
  memcpy(words, &ledger, sizeof words);
  slot ^= 1;
  volatile uint32_t* dest = address(slot);
  for(int i = 0; i < 16; i++) dest[i] = words[i];    // CRC last; previous slot remains valid
#ifdef IOTAWATT_LAB
  RTC_USER_MEM[90] = __crc_val;
  RTC_USER_MEM[91] = ledger.crc;
#endif
}

// Use an existing CRC-covered spare. Cleared by Ledger::begin on power-on.
static constexpr uint32_t lowMarker = 0x4c4f5701;
bool rtcLow(){ return ledger.rtcLowMarker == lowMarker; }
void setRtcLow(bool low){
  if(restarting || low == rtcLow()) return;
  ledger.rtcLowMarker = low ? lowMarker : 0;
  save();
}

// RTC 64..76: update receipt. 90..95: lab. 88..89 are a disposable
// hint, not authority to clear a restart, choose a card or skip a check.
static constexpr uint32_t rateMagic = 0x53445200;
void rememberRate(uint8_t rate){
  RTC_USER_MEM[88] = rateMagic + rate;
  RTC_USER_MEM[89] = ~(rateMagic + rate);
  SdMedia::rateHint = rate;
}

void begin(uint8_t reason, const char* build){
  Ledger slots[2];
  for(int i = 0; i < 2; i++){
    uint32_t words[16];
    for(int k = 0; k < 16; k++) words[k] = address(i)[k];
    memcpy(&slots[i], words, sizeof words);
  }
  slot = newest(slots[0], slots[1]);
  bool known = slot >= 0;
  if(!known) slot = 1;
  ledger = known ? slots[slot] : Ledger{};
  // Preserve the last checkpoint before this boot starts reusing both RTC slots.
  previous = reason == PowerOn ? Ledger{} : ledger;
  const uint32_t hint = RTC_USER_MEM[88];
  const bool validHint = hint == ~RTC_USER_MEM[89] && hint - rateMagic < 3;
  SdMedia::rateHint = previous.magic && validHint ? hint - rateMagic : 0;
  // Do not claim or rewrite unrelated RTC contents during ledger init.
  // Invalidate a stale, recognizable hint even if no card mounts this boot.
  if(!previous.magic && validHint) rememberRate(0);
#ifdef IOTAWATT_LAB
  Lab::dnsBoot();
  if(reason != Software || !known || RTC_USER_MEM[90] != __crc_val || RTC_USER_MEM[91] != previous.crc){
    Lab::setReadOnly(false);
    Lab::setRtcInjected(true); // unknown provenance: require a new pair, never trust a power cycle
  }
#endif
  const uint8_t start = traceStart(RTC_USER_MEM + 96);
  traceUnion last;
  last.traceWord = RTC_USER_MEM[96 + ((start + 31) % 32)];
  // A rejected update can boot this same image. Recover the budgets from
  // the validated receipt before consuming the intent (including on a fault).
  UpdateIntent receipt;
  if(updateIntent(previous, receipt)){
    ledger.reserved[0] = uint32_t(receipt.pressureCounts & 0xf) << 8;
    ledger.reserved[1] = (uint32_t(receipt.pressureCounts >> 4) << 8) | receipt.recoveryFlags;
  }
  ledger.begin(reason, known, last.mod == T_Script && last.id == T_ScriptRun);
  if(known && strncmp(previous.build, build, sizeof previous.build - 1) != 0){
    // A replacement image gets a fresh trial, but keep the reset reason and consumed tag.
    ledger.tier = Normal;
    ledger.failures = ledger.streak = 0;
    ledger.reserved[0] = 0;
    ledger.reserved[1] = 0;
  }
  strncpy(ledger.build, build, sizeof ledger.build - 1);
  ledger.build[sizeof ledger.build - 1] = 0;
  ledger.priorTrace = start;
  ledger.minHeap = ESP.getFreeHeap();
  ledger.minBlock = ESP.getMaxFreeBlockSize();
  progress = {};
  progress.reportStorageHeld = ledger.held(Ledger::StorageHeld);
  webGuard = {};
  deferred = None;
  nextDeferralLog = 0;
  restarting = false;
  save();
}

// Rearm in loop context after a full good interval, not a boot-time spike.
static void checkHeap(bool afterWrite){
  if(ledger.intent != None) return; // do not modify an in-flight update receipt
  const uint32_t heap = ESP.getFreeHeap(), block = ESP.getMaxFreeBlockSize();
  const uint32_t now = millis();
  ledger.minHeap = min(ledger.minHeap, heap);
  ledger.minBlock = min(ledger.minBlock, block);
  webGuard.observe(heap, block, now);
  const auto& critical = webGuard.critical;
  const auto& ota = webGuard.ota;
  // Warm boots cannot replenish either budget. Require a full day of
  // observed recovery for that cause, without depending on wall time.
  constexpr uint32_t day = 24 * 60 * Progress::minute;
  if(ledger.phase == Healthy && progress.healthy()){
    if(!critical.low && now - critical.since >= Progress::healthyInterval)
      ledger.rearm(Heap, now - critical.since >= day);
    if(!ota.low && now - ota.since >= 30 * Progress::minute)
      ledger.rearm(Fragmentation, now - ota.since >= day);
  }
  if(critical.low && now - critical.since >= 30000 && !ledger.held(Ledger::HeapHeld))
    return restart(Heap);
  // A write must initiate maintenance, but the card may fail during deferral.
  if((afterWrite || deferred == Fragmentation) && ota.low && now - ota.since >= 30 * Progress::minute &&
     !critical.shed && !ledger.held(Ledger::FragmentHeld)) return restart(Fragmentation);
  deferred = None; // pressure cleared or the observation streak broke
}

void recorded(bool durable){
  progress.record(monotonicMillis());
  if(!restarting && ledger.intent == None){
    // Cached fills feed the watchdog even on a card that rejects every flush.
    if(durable){
      SdMedia::durable = true;
      ledger.clear(Ledger::StorageTried);
      ledger.clear(Ledger::StorageHeld);
    }
    checkHeap(true);
  }
}

void dispatched(){
  uint64_t now = monotonicMillis();
  bool changed = progress.dispatch(ledger, now);
  if(!restarting && (changed || now - ledger.uptime() >= 1000)){
    checkHeap(false);
    if(!restarting) save();
  }
}

void retry(){
  if(ledger.tier == Restricted || ledger.tier == QueryTrial){
    progress.advance(ledger);
    save();
  }
}

// Publish the extension first, then bind its checksum in the CRC-protected
// ledger. An interrupted write must never attribute an old record to a new boot.
void planUpdate(const UpdateIntent& input){
  UpdateIntent record = input;
  // Reuse the two zero padding bytes of the checksum-covered receipt.
  // One nibble per policy is enough to retain its entire restart budget.
  static_assert(Ledger::restartLimit <= 15, "receipt budget width");
  record.pressureCounts = min(ledger.restarts(Heap), Ledger::restartLimit) |
                          (min(ledger.restarts(Fragmentation), Ledger::restartLimit) << 4);
  record.recoveryFlags = ledger.reserved[1] & 0xff;
  uint32_t words[sizeof record / 4];
  memcpy(words, &record, sizeof words);
  volatile uint32_t* dest = RTC_USER_MEM + 64;
  for(size_t i=0; i<sizeof words/4; ++i) dest[i] = words[i];
  ledger.reserved[0] = Ledger::checksum(words, sizeof words);
  ledger.reserved[1] = ~ledger.reserved[0];
  ledger.intent = Update;
  save();
}

bool updateIntent(const Ledger& snapshot, UpdateIntent& record){
  if(snapshot.intent != Update || !snapshot.valid() || !snapshot.updatePair()) return false;
  uint32_t words[sizeof record / 4];
  volatile uint32_t* src = RTC_USER_MEM + 64;
  for(size_t i=0; i<sizeof words/4; ++i) words[i] = src[i];
  if(Ledger::checksum(words, sizeof words) != snapshot.reserved[0]) return false;
  memcpy(&record, words, sizeof words);
  return true;
}

// Called only from loop context while pressure is still eligible. A good
// observation cancels the whole grace period in checkHeap, not the log limit.
static bool pressureReady(Tag tag, bool& synced){
  const uint32_t now = millis();
  if(deferred == tag){
    // Never start another blocking wait once the grace period is over.
    if(now - deferredSince >= Progress::minute) return true;
    if(now - syncFailedAt < 5000) return false;
  }
  // Remount detaches handles. An empty list or a read-only handle is not
  // proof of a successful flush. An initially cardless boot has no log.
  const bool cardless = SdMedia::phase == SdMedia::Offline && SdMedia::stage == SdMedia::Idle;
  synced = (cardless || SdMedia::canWrite()) && IotaLog::syncAll();
  if(synced || restarting) return true;
  syncFailedAt = millis(); // leave five seconds after even a slow failure
  if(deferred == tag) return syncFailedAt - deferredSince >= Progress::minute;
  deferred = tag;
  deferredSince = syncFailedAt;
  const auto uptime = monotonicMillis();
  if(uptime >= nextDeferralLog){
    nextDeferralLog = uptime + 10 * Progress::minute;
    // Don't try the failing card again via the message log.
    const bool quiet = SdMedia::quiet;
    SdMedia::quiet = true;
    log("Log sync failed, deferring restart %u for up to 60 s", unsigned(tag));
    SdMedia::quiet = quiet;
  }
  return false;
}

void restart(Tag tag, void (*acknowledge)(bool)){
  if(restarting) return;
  if(tag == DataStall && (ledger.held(Ledger::StorageHeld) || ledger.intent == Update)) return;
  const bool fromSys = tag == DataStall || tag == Supervisor;
  // Don't inhibit the supervisor or publish an intent while SD can stall.
  // Only pressure policies may wait. A sticky SD error must never veto
  // operator, radio, clock, HTTP or already committed update restarts.
  bool synced = fromSys;
  if(tag == Heap || tag == Fragmentation){
    if(!pressureReady(tag, synced)) return;
  } else if(!fromSys) synced = IotaLog::syncAll();
  if(restarting) return;
  restarting = true;                     // a SYS timer can run during ESP.restart()'s suspend
  ledger.intent = tag;
  save();
  // ESP.restart() calls esp_suspend() after system_restart(). SYS callbacks must return instead.
  if(fromSys){ system_restart(); return; }
  if(acknowledge) acknowledge(synced);
  ESP.restart();
}

// Called outside SdFat and messageLog. A stop during setup can leave us
// without a logger or even a valid clock. Never postpone an existing watch.
void storageEvents(){
  static bool reportedMount;
  if(SdMedia::reportCid){
    --SdMedia::reportCid;
    SdMedia::quiet = true;
    log("SD: no CID response (CMD10), refusing I/O.");
    SdMedia::quiet = false;
  }
  if(!SdMedia::mountCidFailed) reportedMount = false;
  if(SdMedia::mountCidFailed && !reportedMount){
    reportedMount = true;
    log("SD mount failed: no CID response (CMD10).");
  }
  if(SdMedia::phase != SdMedia::Stopped) return;
  if(!progress.logExpected) progress.watch(monotonicMillis());
  auto cause = SdMedia::stopped;
  SdMedia::stopped = SdMedia::None;
  if(cause == SdMedia::Changed) log("SD quiesced: card CID changed.");
  else if(cause == SdMedia::Unresponsive) log("SD quiesced: CMD10 failed for 30 s.");
  else if(cause == SdMedia::Requested) log("SD quiesced.");
}

void supervise(){
  // Cover setup and yielding handlers even before logging starts. Allow the bounded OTA lease.
  const uint64_t now = monotonicMillis();
  if(now - progress.dispatched >= 15 * Progress::minute) restart(Supervisor);
  else if(progress.logExpected && now - progress.logWatch >= 5 * Progress::minute) restart(DataStall);
}
}
