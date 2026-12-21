#pragma once
#include "monotonic.h"
// One step per scheduler visit. Never publish the mount between checking
// its selector, loading auth and rebinding services. No wait loops here:
// even a card holding MISO low must give the ADC its next turn.
namespace SdRecovery {
using namespace SdMedia;
static uint32_t since;
static uint8_t target;
static bool replacement, upstream;
static constexpr uint32_t cleanInterval = 60 * 60 * 1000;

static void changeRate(uint8_t rate){
  Boot::rememberRate(rate);
  mhz = pgm_read_byte(sdRatesMHz + rate);
  SdSlice::speed = SD_SCK_MHZ(mhz);
  quiet = true;
  log("SD: SPI %u MHz.", unsigned(mhz));
  quiet = false;
}

static uint32_t failed(){
  SdSlice::polling = false;
  if(phase != Stopped) rejectProbe();
  hasSD = false;
  quiet = false;
  since = millis();
  if(target < 2){
    Boot::rememberRate(++target);
    stage = Reset;
    return 100;
  }
  stage = Backoff;
  return 1000;
}

static uint32_t dispatch(serviceBlock*){
  const uint32_t now = millis();
  if(stage == SdMedia::Idle){
    // A retry can alternate failure sites (e.g. data, then cache sync).
    // Count that as one stalled writer even if each per-op streak resets.
    const auto& p = Boot::progress;
    const bool wedged = p.logPending && p.logExpected && !failing &&
      monotonicMillis() - p.logWatch >= 30000 && now - since >= 30000;
    if((ioFault || wedged) && ready()){
      quiesce();
      return 1; // let storageEvents drain the reason and arm DataStall
    }
    if(phase != Stopped){
      if(ready() && rateHint && durable && !failing && !ioFault &&
         now - lastDurable <= 90000 && now - cleanSince >= cleanInterval){
        // SHARED_SPI applies this on the next transaction. No need to
        // discard a dirty half-sector or disturb a healthy logger.
        cleanSince = now;
        changeRate(rateHint - 1);
      }
      return 1000;
    }
    target = rateHint < 2 ? rateHint + 1 : 2;
    Boot::rememberRate(target);
    since = now;
    stage = Reset;
    return 1;
  }
  if(stage == Backoff){
    if(now - since < 30000) return 1000;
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
      webUpdateBegin();
      if(!ready() || failing || SdSlice::over()) return failed();
      mounted(target, pgm_read_byte(sdRatesMHz + target));
      LogIO::reset();
      resumed = generation;
      since = now;
      hasSD = true;
      stage = SdMedia::Idle;
      resumeSDUsers(replacement);
      changeRate(target);
      return 1000;
    default: return failed();
  }
  if(!ready() || SdSlice::expired || failing) return failed();
  phase = Private;
  quiet = false;
  return 1;
}
}
