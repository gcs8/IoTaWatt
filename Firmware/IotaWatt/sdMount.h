#pragma once
#include "messageFile.h"

static const uint8_t sdRatesMHz[] PROGMEM = {25, 8, 4};

static bool mountSDAt(uint8_t rate){
#ifdef IOTAWATT_BENCH
  return false; // never mount real storage for synthetic readings
#else
  if(SdMedia::phase != SdMedia::Offline) return false;
  // SDFS and AdcBus share the cooperative loop. Finish a whole begin()
  // before yielding, with all selects high for the next SPI client.
  digitalWrite(pin_CS_ADC0, HIGH);     // also greenLed; ledBlink only drives red
  digitalWrite(pin_CS_ADC1, HIGH);
  digitalWrite(pin_CS_SDcard, HIGH);
  const uint32_t hz = SD_SCK_MHZ(pgm_read_byte(sdRatesMHz + rate));
  SDFS.setConfig(SDFSConfig(pin_CS_SDcard, hz));
  bool mounted = SdMedia::begin();
#ifdef IOTAWATT_XFER
  if(mounted && !Xfer::boot()){
    SdMedia::rejectProbe();
    mounted = false; // unknown selection: don't open either pair
  }
#endif
  digitalWrite(pin_CS_SDcard, HIGH);
  return mounted && SdMedia::ready();
#endif
}

static bool mountSD(){
#ifndef IOTAWATT_BENCH
  // Boot needs the card decision before loading credentials and starting HTTP.
  for(uint8_t rate = 0; rate < sizeof sdRatesMHz; ++rate){
    if(mountSDAt(rate)) return true;
    delay(100);
  }
#endif
  return false;
}

static uint32_t probeSD(serviceBlock*){
  if(SdMedia::phase == SdMedia::Stopped) return 0;
  static uint32_t last = millis();
  static uint8_t rate = 0;
  if(rate == 0){
    // Start to start, including the time spent at the slower rates. Loop
    // interprets returns above 1000 as UTC seconds and 1 as immediate.
    const uint32_t now = millis();
    const uint32_t elapsed = now - last;
    if(elapsed < 60000) return constrain(60000 - elapsed, 2u, 1000u);
    last = now;
    Led_timer.detach();
  }
  if(!mountSDAt(rate)){
    if(++rate < sizeof sdRatesMHz) return 100;
    rate = 0;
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