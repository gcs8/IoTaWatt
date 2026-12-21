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

// The common sector gate in sdMedia.cpp checks readOnly() on lab builds.
#endif
