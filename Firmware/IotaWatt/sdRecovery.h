#pragma once
#include "monotonic.h"
#include "liveLogs.h"
#ifdef IOTAWATT_LAB
#include "lab.h"
#endif
// One step per scheduler visit. Never publish the mount between checking
// its selector, loading auth and rebinding services. No wait loops here:
// even a card holding MISO low must give the ADC its next turn.
namespace SdRecovery {
using namespace SdMedia;
static uint32_t since;
static uint8_t target;
static bool replacement, upstream;
// Six successful resets in a rolling hour, including candidates later
// rejected by auth/config. Charge before any session or service teardown.
// Failed bus starts still use the offline ladder and 30 s retry below.
static constexpr uint8_t hourlyLimit = 6;
static uint64_t available[hourlyLimit], retryAt, reportAt;
static uint8_t slot;
static uint32_t cooldown;

static void report(){
  if(monotonicMillis() < reportAt) return;
  reportAt = monotonicMillis() + 60000;
  const char* cause = recoveryCause == Unresponsive ? "CID timeout" :
                      recoveryCause == Changed ? "CID changed" :
                      recoveryCause == IOErrors ? "I/O errors" :
                      recoveryCause == Stalled ? "writer stalled" : "requested";
  log("SD: %s, %s at %u MHz.", cause, replacement ? "replacement" : "same card", unsigned(mhz));
}

// A marginal bus can pass every mount yet lose CMD10 under load. Count
// only uninterrupted same-card recoveries, not a pull followed by a later
// insertion. Three in 15 minutes at one rate trigger one downward step.
// Apply it at Publish via the driver activation hook, never by remounting
// again or bypassing the rolling limit. Keep the two previous deadlines.
static uint64_t older, newer;
static bool firstAttempt;
static void checkRate(){
  const auto now = monotonicMillis();
  if(!firstAttempt || replacement || recoveryCause != Unresponsive || target == 2){
    older = newer = 0;
  } else if(now < older){
    Boot::rememberRate(++target);
    older = newer = 0;
  } else {
    older = newer;
    newer = now + 900000;
  }
}

static uint32_t failed(){
  firstAttempt = false;
  SdSlice::polling = false;
  if(phase != Stopped) rejectProbe();
  hasSD = false;
  quiet = false;
  since = millis();
  // A large config, an unreadable selector or a credential timeout is
  // not evidence of a marginal bus. Never promote a live mount either.
  if(stage == Reset && SdSlice::dataClock && target < 2){
    Boot::rememberRate(++target);
    stage = Reset;
    return 100;
  }
  stage = Backoff;
  return 1000;
}

// Stay mounted and keep the session, log tail and post-snapshot samples.
// Only a successful physical read on the bound card establishes read-only
// service. A failed CMD10 retains its normal 30 s policy. Unreadable media
// goes through the normal offline ladder, not a write probe.
static uint32_t serveReads(){
  static uint32_t owner;
  static uint64_t nextRead, nextWrite;
  const auto now = monotonicMillis();
  if(owner != generation){
    owner = generation;
    nextRead = now;
    nextWrite = now + 30000;
    Current_log.detachMedia(false);
    History_log.detachMedia(false);
    detachSDUsers(false);
    NewService(dataLog,T_datalog); // observe buckets for queries, without draining them
  }
  // Wait one full service interval after create and unlink. Never run a
  // heartbeat or a directory walk ahead of the deferred read-back.
  if(probe != Create){
    if(probeWrite()) quiesce(Requested);
    return 1000;
  }
  if(now < nextRead) return 1000;
  nextRead = now + 5000;
  {
    SdSlice::Budget budget(16000);
    if(!check(card)){ readOnly = false; return 1000; }
    readChecked = true;
    if(!probeRead()){
      readOnly = false;
      if(ready()) quiesce(IOErrors);
      return 1000;
    }
  }
  // Keep the watchdog armed for loss of the card or a failed recovery.
  // A read does not count as a record or clear the persisted restart cap.
  if(!probeStalled && Boot::progress.logExpected) Boot::progress.watch(now);
  readOnly = true;
  // History may be the only log present. Don't wait for the normal
  // one-minute Current startup window, or attempt repairs on either file.
  if(!Current_log.isOpen() && !Current_log.begin(LIVE_CURRENT_F)) logFailed = false;
  if(!History_log.isOpen()) History_log.begin(LIVE_HISTORY_F);
  if(now >= nextWrite && now >= available[slot] && now >= retryAt){
    nextWrite = now + 30000;
    probeWrite(); // only Confirm can quiesce; publication still uses the normal checks
  }
  return 1000;
}

static uint32_t dispatch(serviceBlock*){
  const uint32_t now = millis();
  if(stage == SdMedia::Idle){
    if(cleanupPending && canWrite() && !failing && !ioFault) cleanupProbes();
    if(ready() && blocked) return serveReads();
    // A retry can alternate failure sites (e.g. data, then cache sync).
    // Count that as one stalled writer even if each per-op streak resets.
    const auto& p = Boot::progress;
    const bool wedged = p.logPending && p.logExpected && !failing &&
      monotonicMillis() - p.logWatch >= 30000 && now - since >= 30000;
    if(durable) cooldown = 0;
    if(phase != Stopped && !((ioFault || wedged) && ready() && !failing)) return 1000;
    if(monotonicMillis() < available[slot]) return 1000;
    if(ready()){
      // Leave the UI, sessions and logger running throughout cooldown.
      if(!durable && monotonicMillis() < retryAt) return 1000;
      quiesce(ioFault ? IOErrors : Stalled);
      return 1; // let storageEvents drain the reason and arm DataStall
    }
    firstAttempt = true;
    target = rateHint;
    // A CID timeout alone cannot distinguish a pulled card from a bus fault.
    since = now;
    stage = Reset;
    return 1;
  }
  if(stage == Backoff){
    if(now - since < 30000) return 1000;
    if(monotonicMillis() < available[slot]) return 1000;
    since = now;
    stage = Reset;
    return 1;
  }
  if(stage == Reset){
    if(!SdSlice::polling) since = now;
    else if(now - since >= 2000) return failed();
    phase = Offline;
    SdSlice::Budget budget(8000);
    if(!mountSDAt(target,true)){
      if(SdSlice::polling && !SdSlice::expired) return 2;
      return failed();
    }
    if(SdSlice::over()) return failed();
    available[slot] = monotonicMillis() + 3600000;
    slot = (slot + 1) % hourlyLimit;
    phase = Private;
    stage = Selector;
    return 1;
  }

  if(phase != Private) return failed();
  // Exclusive loop context. Other services see neither Ready nor hasSD
  // between these steps. Recheck the CID even on cache-only steps.
  SdSlice::Budget budget(stage == Configure ? 64000 : 16000);
  phase = SdMedia::Ready;
  quiet = true;
  if(!check(card)) return failed();
  readChecked = true;
  switch(stage){
    case Selector:
      replacement = !attached || memcmp(&published, &identity, sizeof identity);
#ifdef IOTAWATT_XFER
      {
        static bool selected = Xfer::imported;
        if(!Xfer::boot()) return failed();
        replacement |= selected != Xfer::imported;
        selected = Xfer::imported;
      }
#endif
      if(replacement){
        // If activation itself is interrupted, never resume the old seed.
        attached = false;
        ++medium;
      }
      Current_log.detachMedia(replacement);
      History_log.detachMedia(replacement);
      detachSDUsers(replacement);
      stage = replacement ? Inspect : Credentials;
      break;
    case Inspect:
      upstream = IotaLog::upstreamCard();
      stage = Credentials;
      break;
    case Credentials:
      hasSD = true;
      authRetryAfterMount(true);
      hasSD = false;
      stage = replacement ? Configure : Publish;
      break;
    case Configure:
      validConfig = loadConfig(upstream);
      stage = Publish;
      break;
    case Publish:
      if(!ready() || failing || SdSlice::over()) return failed();
      checkRate();
      mounted(target, pgm_read_byte(sdRatesMHz + target));
      LogIO::reset();
      resumed = generation;
      since = now;
      hasSD = true;
      stage = SdMedia::Idle;
      if(remounts != UINT32_MAX) ++remounts;
      cooldown = cooldown ? min(1800000u, cooldown * 4) : 30000;
      retryAt = monotonicMillis() + cooldown;
      SdSlice::speed = SD_SCK_MHZ(mhz);
      quiet = false;
#ifdef IOTAWATT_LAB
      if(!Lab::scratch) Xfer::prepareScratch();
#endif
      authPublishLegacy();
      if(replacement) reportFlashFallback(validConfig);
      if(replacement && validConfig) publishConfigFallback(upstream);
      if(hasSD) webUpdateBegin();
      resumeSDUsers(replacement);
      report();
      return 1000;
    default: return failed();
  }
  if(!ready() || SdSlice::over() || failing) return failed();
  phase = Private;
  quiet = false;
  return 1;
}
}
