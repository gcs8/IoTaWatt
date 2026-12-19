#pragma once
#ifndef IOTAWATT_LAB
#error "labSd.h requires IOTAWATT_LAB"
#else
#include "lab.h"
extern "C" uint32_t __crc_val; // ESP8266 core's linked sketch CRC, not the git ID
namespace Lab {
// 90-91 bind both faults to this sketch and its latest ledger. Release
// builds can reuse the git ID but never refresh this lab checkpoint.
static_assert(64 + sizeof(Boot::UpdateIntent)/4 <= 90, "lab marker overlaps update receipt");
// RTC words 94-95 survive DataStall restarts. Never use SD to clear the fault.
static constexpr uint32_t marker = 0x5344524f;
bool readOnly(){
  return RTC_USER_MEM[94] == marker && RTC_USER_MEM[95] == ~marker;
}
void setReadOnly(bool on){
  RTC_USER_MEM[94] = on ? marker : 0;
  RTC_USER_MEM[95] = on ? ~marker : 0;
}
}

// GNU ld --wrap. Exact 3.1.2 ABI (this, sector, source[, count]). All
// FatFile and FsCache calls cross this object boundary. No SDK edits,
// and no change to readSector(s), syncDevice or the filesystem cache.
extern "C" {
bool __real__ZN16DedicatedSpiCard11writeSectorEjPKh(void*, uint32_t, const uint8_t*);
bool __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(void*, uint32_t, const uint8_t*, uint32_t);
bool __wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(void* card, uint32_t sector, const uint8_t* src){
  return !Lab::readOnly() && __real__ZN16DedicatedSpiCard11writeSectorEjPKh(card,sector,src);
}
bool __wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(void* card, uint32_t sector, const uint8_t* src, uint32_t count){
  return !Lab::readOnly() && __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(card,sector,src,count);
}
}
#endif
