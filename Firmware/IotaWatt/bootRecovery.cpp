#ifndef IOTAWATT_HOST_TEST
#include "IotaWatt.h"
#endif
#include "bootLedger.h"
#include "monotonic.h"

namespace Boot {
Ledger ledger;
Ledger previous;
Progress progress;
static int slot;
static volatile bool restarting;

// Word 64 is outside both CRC slots (32..63), eboot (0..31) and trace (96..127).
// A single aligned marker survives warm resets, not removal of ESP power.
static constexpr uint32_t lowMarker = 0x4c4f5701;
bool rtcLow(){ return RTC_USER_MEM[64] == lowMarker; }
void setRtcLow(bool low){ RTC_USER_MEM[64] = low ? lowMarker : 0; }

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
  ledger.begin(reason, known);
  if(known && strncmp(previous.build, build, sizeof previous.build - 1) != 0){
    // A replacement image gets a fresh trial, but keep the reset reason and consumed tag.
    ledger.tier = Normal;
    ledger.failures = ledger.streak = 0;
  }
  strncpy(ledger.build, build, sizeof ledger.build - 1);
  ledger.build[sizeof ledger.build - 1] = 0;
  ledger.priorTrace = traceStart(RTC_USER_MEM + 96);
  ledger.minHeap = ESP.getFreeHeap();
  ledger.minBlock = ESP.getMaxFreeBlockSize();
  progress = {};
  restarting = false;
  save();
}

void recorded(){ progress.record(monotonicMillis()); }

void dispatched(){
  uint64_t now = monotonicMillis();
  bool changed = progress.dispatch(ledger, now);
  if(!restarting && (changed || now - ledger.uptime() >= 1000)){
    ledger.minHeap = min(ledger.minHeap, uint32_t(ESP.getFreeHeap()));
    ledger.minBlock = min(ledger.minBlock, uint32_t(ESP.getMaxFreeBlockSize()));
    save();
  }
}

void retry(){
  if(ledger.tier == Restricted || ledger.tier == QueryTrial){
    progress.advance(ledger);
    save();
  }
}

void restart(Tag tag){
  if(restarting) return;
  restarting = true;                     // a SYS timer can run during ESP.restart()'s suspend
  bool fromSys = tag == DataStall || tag == Supervisor;
  ledger.intent = tag;
  save();
  // ESP.restart() calls esp_suspend() after system_restart(). SYS callbacks must return instead.
  if(fromSys) system_restart();
  else ESP.restart();
}

void supervise(){
  // Cover setup and yielding handlers even before logging starts. Allow the bounded OTA lease.
  if(monotonicMillis() - progress.dispatched >= 15 * Progress::minute) restart(Supervisor);
}
}
