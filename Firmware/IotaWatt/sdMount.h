#pragma once
#include "messageFile.h"

static const uint8_t sdRatesMHz[] PROGMEM = {25, 8, 4};

static bool mountSDAt(uint8_t rate, bool runtime = false){
#ifdef IOTAWATT_BENCH
  return false; // never mount real storage for synthetic readings
#else
  if(SdMedia::phase != SdMedia::Offline) return false;
  // SDFS and AdcBus share the cooperative loop. Even an intermediate
  // ACMD41 poll must finish with all selects high for the next SPI client.
  digitalWrite(pin_CS_ADC0, HIGH);     // also greenLed; ledBlink only drives red
  digitalWrite(pin_CS_ADC1, HIGH);
  digitalWrite(pin_CS_SDcard, HIGH);
  const uint32_t hz = SD_SCK_MHZ(pgm_read_byte(sdRatesMHz + rate));
  SdSlice::speed = 0; // CMD0 and all ACMD41 polls use the library initialization clock
  SDFS.setConfig(SDFSConfig(pin_CS_SDcard, hz));
  if(!SdSlice::polling) SdSlice::answered = false;
  bool mounted = SdMedia::begin();
  // No CMD0 response means no evidence against the data clock. Likewise
  // a selector error after mounting is not a transport failure.
  if(!runtime && !mounted && SdSlice::answered && rate < 2) Boot::rememberRate(rate + 1);
#ifdef IOTAWATT_XFER
  if(mounted && !runtime && !Xfer::boot()){
    SdMedia::rejectProbe();
    mounted = false; // unknown selection: don't open either pair
  }
#endif
  digitalWrite(pin_CS_SDcard, HIGH);
  if(!mounted || !SdMedia::ready()) return false;
  if(!runtime) SdMedia::mounted(rate, pgm_read_byte(sdRatesMHz + rate));
  return true;
#endif
}

static bool mountSD(){
#ifndef IOTAWATT_BENCH
  // Boot needs the card decision before loading credentials and starting HTTP.
  uint8_t rate;
  do {
    rate = SdMedia::rateHint;
    if(mountSDAt(rate)) return true;
    delay(100);
  } while(rate != SdMedia::rateHint);
#endif
  return false;
}

static uint32_t probeSD(serviceBlock*){
  if(SdMedia::phase == SdMedia::Stopped || SdMedia::stage != SdMedia::Idle || hasSD) return 0;
  static uint32_t last = millis();
  static bool retry;
  const uint8_t rate = SdMedia::rateHint;
  if(!retry){
    // Start to start, including the time spent at the slower rates. Loop
    // interprets returns above 1000 as UTC seconds and 1 as immediate.
    const uint32_t now = millis();
    const uint32_t elapsed = now - last;
    if(elapsed < 60000) return constrain(60000 - elapsed, 2u, 1000u);
    last = now;
    Led_timer.detach();
  }
  if(!mountSDAt(rate)){
    retry = rate != SdMedia::rateHint;
    if(retry) return 100;
    setLedCycle(LED_SD_INIT_FAILURE);
    return 1000;
  }
  hasSD = true;
  startSDServices(IotaLog::upstreamCard());
  wifiRefreshName();
  endLedCycle();
  if(!validConfig) setLedCycle(LED_BAD_CONFIG);
  return 0;
}
