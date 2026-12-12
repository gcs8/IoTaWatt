#pragma once
// "Auth configured" marker: a password record has been committed on this
// device's SD card at least once. It lives in the flash sector that holds
// the factory EEPROM block (IotaWatt.h struct EEprom, offset 0), so it
// survives an SD card that is lost, blanked or replaced.
//
// NOR flash only clears bits without an erase, and an erase would put the
// calibration block at risk. Records are therefore appended into erased
// space after the calibration area, and the last written record decides.
// A last record that is not intact (torn append, bit flip, foreign bytes)
// counts as set, as a read error does: damage never opens a unit. A torn
// Set therefore reads as set, and a torn Clear leaves the marker set until
// the command is repeated. Only when no erased record is left is the sector
// rewritten, preserving every byte outside the log.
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

// The last written record and the first erased one (the append position;
// Records if none). intact: that record passed its check, so its state is
// what was written. False if flash cannot be read.
inline bool scan(bool& set, bool& intact, uint32_t& next){
  uint32_t buf[16];
  set = false;
  intact = true;
  next = Records;
  for(uint32_t at = 0; at < Records; at += 8){
    if(!ESP.flashRead(base() + at*8, buf, sizeof buf)) return false;
    for(uint32_t i = 0; i < 8; ++i){
      uint32_t tag = buf[2*i], crc = buf[2*i+1];
      if(tag == ~0u && crc == ~0u){ next = at + i; return true; }
      intact = crc == check(tag, at + i) && (tag == SetTag || tag == ClearTag);
      set = !intact || tag == SetTag;                  // fail closed
    }
  }
  return true;
}

// Unreadable flash counts as set: never open a device on a read error.
inline bool isSet(){
  bool set, intact; uint32_t next;
  return !scan(set, intact, next) || set;
}

// Rewrite the sector only when the log is full (or held foreign data).
inline bool compact(uint32_t tag){
  const uint32_t sector = (EEPROM_start - 0x40200000) / 4096;
  std::unique_ptr<uint32_t[]> copy(new (std::nothrow) uint32_t[1024]);   // heap, only here
  if(!copy || !ESP.flashRead(sector * 4096, copy.get(), 4096)) return false;
  copy[Offset/4] = tag;
  copy[Offset/4 + 1] = check(tag, 0);
  // The record first: only the erase itself can leave the log blank. The
  // calibration bytes are unprotected from the erase until rewritten, so
  // rewrite them from the copy in RAM even if the record write failed.
  if(!ESP.flashEraseSector(sector)) return false;
  bool record = ESP.flashWrite(base(), copy.get() + Offset/4, 8);
  bool calibration = ESP.flashWrite(sector * 4096, copy.get(), Offset);
  return record && calibration;
}

// A damaged last record reads as set but is rewritten: self-heal appends a
// clean Set, and "auth clear" appends a Clear after it.
inline bool write(bool wanted){
  bool set, intact; uint32_t next;
  if(!scan(set, intact, next)) return false;
  if(set == wanted && intact) return true;
  uint32_t tag = wanted ? SetTag : ClearTag;
  uint32_t record[2] = {tag, check(tag, next)};
  bool ok = next < Records ? ESP.flashWrite(base() + next*8, record, sizeof record) : compact(tag);
  return ok && scan(set, intact, next) && set == wanted && intact;
}
}
