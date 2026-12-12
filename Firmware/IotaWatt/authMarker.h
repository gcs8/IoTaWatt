#pragma once
// "Auth configured" marker: a password record has been committed on this
// device's SD card at least once. It lives in the flash sector that holds
// the factory EEPROM block (IotaWatt.h struct EEprom, offset 0), so it
// survives an SD card that is lost, blanked or replaced.
//
// NOR flash only clears bits without an erase, and an erase would put the
// calibration block at risk. Records are therefore appended into erased
// space after the calibration area; the last intact record wins. A torn
// append fails its check and is skipped, so an interrupted Set leaves the
// marker as it was (and a committed credential sets it again on the next
// boot), and an interrupted Clear leaves it set. Only when no erased record
// is left is the sector rewritten, preserving every byte outside the log.
#include <memory>
#include <new>
#ifndef IOTAWATT_HOST_TEST
#include <flash_hal.h>
#endif
#include "settings.h"

namespace AuthMarker {
constexpr uint32_t Offset = 2048, Bytes = 2048;   // calibration keeps 0..2047
constexpr uint32_t SetTag = 0x53415749, ClearTag = 0x43415749;  // "IWAS", "IWAC"
constexpr uint32_t Records = Bytes / 8;

inline uint32_t base(){ return EEPROM_start - 0x40200000 + Offset; }
inline uint32_t check(uint32_t tag, uint32_t index){
  uint32_t word[2] = {tag, index};
  return ~Settings::crc32(~0u, word, sizeof word);
}

// Last intact record, and the first erased record (the append position;
// Records if none). False if flash cannot be read.
inline bool scan(bool& set, uint32_t& next){
  uint32_t buf[16];
  set = false;
  next = Records;
  for(uint32_t at = 0; at < Records; at += 8){
    if(!ESP.flashRead(base() + at*8, buf, sizeof buf)) return false;
    for(uint32_t i = 0; i < 8; ++i){
      uint32_t tag = buf[2*i], crc = buf[2*i+1];
      if(tag == ~0u && crc == ~0u){ next = at + i; return true; }
      if(crc != check(tag, at + i)) continue;          // torn or foreign
      if(tag == SetTag) set = true;
      else if(tag == ClearTag) set = false;
    }
  }
  return true;
}

// Unreadable flash counts as set: never open a device on a read error.
inline bool isSet(){
  bool set; uint32_t next;
  return !scan(set, next) || set;
}

// Rewrite the sector only when the log is full (or held foreign data).
inline bool compact(uint32_t tag){
  const uint32_t sector = (EEPROM_start - 0x40200000) / 4096;
  std::unique_ptr<uint32_t[]> copy(new (std::nothrow) uint32_t[1024]);   // heap, only here
  if(!copy || !ESP.flashRead(sector * 4096, copy.get(), 4096)) return false;
  copy[Offset/4] = tag;
  copy[Offset/4 + 1] = check(tag, 0);
  // The calibration bytes are unprotected from the erase until rewritten.
  return ESP.flashEraseSector(sector) && ESP.flashWrite(sector * 4096, copy.get(), Offset) &&
         ESP.flashWrite(base(), copy.get() + Offset/4, 8);
}

inline bool write(bool wanted){
  bool set; uint32_t next;
  if(!scan(set, next)) return false;
  if(set == wanted) return true;
  uint32_t tag = wanted ? SetTag : ClearTag;
  uint32_t record[2] = {tag, check(tag, next)};
  bool ok = next < Records ? ESP.flashWrite(base() + next*8, record, sizeof record) : compact(tag);
  return ok && scan(set, next) && set == wanted;
}
}
