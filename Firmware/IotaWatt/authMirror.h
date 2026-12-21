#pragma once
#include "authMarker.h"

// esp12e eagle.flash.4m1m.ld. A is the sector between SPIFFS and the
// EEPROM marker. B needs a separate erase block: use the last sector of
// the gap between the 1 MiB sketch and the 1 MiB OTA staging area. Never
// erase calibration, SPIFFS or an active slot to publish its replacement.
namespace AuthMirror {
using Settings::Header;
constexpr uint32_t A = 0x3fa000, B = 0x1ff000, Magic = 0x314d5749; // IWM1
static_assert(A % 4096 == 0 && B % 4096 == 0 && A == 0x3fb000 - 4096 &&
              B >= 0x100000 && B + 4096 <= 0x200000, "auth mirror sector layout");
static_assert(sizeof(Header) + Settings::AuthMax <= 4096 && offsetof(Header,generation) == 4,
              "auth record must fit one sector with magic first");
inline bool layout(){
  return FS_PHYS_ADDR == 0x300000 && FS_PHYS_ADDR + FS_PHYS_SIZE == A &&
         EEPROM_start - 0x40200000 == A + 4096 && ESP.getFlashChipRealSize() >= 0x400000;
}
inline uint32_t address(int slot){ return slot ? B : A; }
inline uint32_t crc(const Header& h){ return Settings::crc32(~0u, &h.generation, 8); }
inline Header header(const String& text, uint32_t generation){
  Header h{Magic, generation, text.length(), 0};
  h.crc = ~Settings::crc32(crc(h), text.c_str(), h.length);
  return h;
}

class Pair {
  Header slots[2]{};
  bool error = false, updated = false;
  uint32_t staged = 0;

  // Never rank a generation before verifying both the header and payload.
  Header inspect(int i, String* text = nullptr){
    Header h{};
    uint32_t at = address(i);
    if(!layout() || !ESP.flashRead(at, &h.magic, sizeof h)){ error = true; return {}; }
    // A complete stage has erased magic, or a partially programmed one
    // after a power cut. It is evidence, never a committed credential.
    if((h.magic & Magic) != Magic || !h.generation || !h.length || h.length > Settings::AuthMax) return {};
    uint32_t check = crc(h);
    uint32_t words[16];
    for(size_t n, off = 0; off < h.length; off += n){
      n = MIN(sizeof words, h.length - off);
      if(!ESP.flashRead(at + sizeof h + off, words, (n+3)&~3u) ||
         (text && !text->concat((const char*)words, n))){ error = true; return {}; }
      check = Settings::crc32(check, words, n);
    }
    if(h.crc != ~check) return {};
    if(h.magic == Magic) return h;
    if(h.generation > staged) staged = h.generation;
    return {};
  }
  bool matches(int i, const Header& h) const {
    return slots[i].generation == h.generation && slots[i].crc == h.crc && slots[i].length == h.length;
  }
  // A verified stage may have erased or torn magic. Check the specific
  // sector again against the entire SD record, not just its generation or
  // CRC. A read error must stop repair, not authorize an erase.
  bool reusable(int i, const String& text, const Header& h){
    if(!staged || staged != h.generation || slots[i].generation) return false;
    const uint32_t at = address(i);
    Header found;
    if(!ESP.flashRead(at, &found.magic, sizeof found)){ error = true; return false; }
    if(found.magic == Magic || (found.magic & Magic) != Magic ||
       found.generation != h.generation || found.length != h.length || found.crc != h.crc) return false;
    uint32_t words[16];
    for(size_t n, off = 0; off < h.length; off += n){
      n = MIN(sizeof words, h.length - off);
      if(!ESP.flashRead(at + sizeof h + off, words, (n+3)&~3u)){ error = true; return false; }
      if(memcmp(words, text.c_str()+off, n)) return false;
    }
    return true;
  }
  bool stage(int i, const String& text, const Header& h){
    const uint32_t at = address(i);
    if(error || !h.generation || !h.length || h.length > Settings::AuthMax ||
       !ESP.flashEraseSector(at / 4096)) return false;
    uint32_t words[16]{};
    for(size_t n, off = 0; off < h.length; off += n){
      n = MIN(sizeof words, h.length - off);
      words[(n-1)/4] = 0; // do not persist bytes from a preceding chunk as padding
      memcpy(words, text.c_str()+off, n);
      if(!ESP.flashWrite(at + sizeof h + off, words, (n+3)&~3u)) return false;
    }
    return ESP.flashWrite(at + 4, &h.generation, sizeof h - 4);
  }
  bool commit(int i, const Header& h){
    if(!ESP.flashWrite(address(i), &h.magic, 4)) return false; // magic last
    slots[i] = inspect(i);
    return matches(i,h);
  }
public:
  Pair(){ for(int i : {0,1}) slots[i] = inspect(i); }
  bool readError() const { return error; }
  bool changed() const { return updated; }
  bool pending() const { return staged > generation(); }
  uint32_t stagedGeneration() const { return staged; }
  int newest() const { return slots[1].generation > slots[0].generation ? 1 : 0; }
  uint32_t generation() const { return slots[newest()].generation; }
  bool read(String& text){
    int i = newest();
    return generation() && matches(i,inspect(i,&text));
  }
  bool current(const String& text, uint32_t gen) const { return matches(newest(),header(text,gen)); }

  // Stage the inactive sector before publishing on SD. A failed stage
  // leaves the last committed flash record intact. A verified SD commit is
  // followed by a flash commit. Refresh the other sector too: a later bit
  // flip must not restore a revoked token, old password or open mode.
  bool prepare(const String& text, uint32_t gen){ return stage(1-newest(),text,header(text,gen)); }
  bool sync(const String& text, uint32_t gen, bool prepared = false){
    updated = false;
    if(error) return false;
    Header h = header(text,gen);
    int keep = newest();
    // On boot, the peer may be the only evidence of a newer SD commit.
    // Retire the old policy before erasing that evidence to stage again.
    if(!prepared && slots[keep].generation && slots[keep].generation < gen){
      const uint32_t zero = 0;
      if(!ESP.flashWrite(address(keep), &zero, sizeof zero)) return false;
      slots[keep] = {};
    }
    for(int i : {1-keep,keep}){
      if(!prepared && matches(i,h)) continue;
      if((!prepared && !reusable(i,text,h) && !stage(i,text,h)) || !commit(i,h)){
        // SD is durable. Retire the stale copy even if the new magic
        // failed or refreshing the second sector stopped before erase.
        // Never erase here, or invalidate a successfully updated peer.
        if(slots[keep].generation && slots[keep].generation < gen){
          const uint32_t zero = 0;
          ESP.flashWrite(address(keep), &zero, sizeof zero);
        }
        return false;
      }
      updated = true;
      prepared = false;
    }
    return true;
  }
};

inline bool clear(){
  if(!layout()) return false;
  for(int i : {0,1}){
    Header h;
    if(!ESP.flashRead(address(i), &h.magic, sizeof h)) return false;
    // Physical recovery must remove staged evidence as well as commits.
    if((h.magic != UINT32_MAX || h.generation != UINT32_MAX) &&
       !ESP.flashEraseSector(address(i)/4096)) return false;
  }
  return true;
}
}
