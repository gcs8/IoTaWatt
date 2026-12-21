#include "sdMedia.h"
#ifdef IOTAWATT_LAB
#include "lab.h"
#endif

#ifndef IOTAWATT_HOST_TEST
// Pinned ESP8266SdFat 3.1.2. SDFS.end() only clears _mounted, and
// cacheClear() *syncs* first. Capture the single cache at prepare() and
// use its non-writing invalidate instead. The block gate also covers
// implicit SDFS closes, directory walks, cache evictions and FAT mirrors.
static_assert(!USE_SEPARATE_FAT_CACHE && !DESTRUCTOR_CLOSES_FILE && sizeof(cid_t) == 16);
extern bool hasSD;
namespace SdMedia {
static FsCache* cache;

void discard(){
  hasSD = false;
  if(cache){
    cache->invalidate();
    memset(cache->cacheBuffer(), 0, 512); // no stale slack on a no-read reservation
  }
}
}
#endif

namespace SdMedia {
static bool allowWrite(Device* device){
#ifdef IOTAWATT_LAB
  if(Lab::readOnly()) return false;
#endif
  return stage == Idle && phase == Ready && check(device);
}
}

// GNU ld --wrap: all external calls cross object boundaries. The pinned
// driver uses DedicatedSpiCard even for the shared SPI bus. Do not call
// SDFS or log from inside an SPI transaction.
extern "C" {
#ifndef IOTAWATT_HOST_TEST
bool __real__ZN7FatFile5closeEv(FatFile*);
bool __real__ZN7FatFile4syncEv(FatFile*);
bool __wrap__ZN7FatFile5closeEv(FatFile* file){
  return SdMedia::allowClose() && __real__ZN7FatFile5closeEv(file);
}
bool __wrap__ZN7FatFile4syncEv(FatFile* file){
  return SdMedia::allowClose() && __real__ZN7FatFile4syncEv(file);
}
uint8_t* __real__ZN7FsCache7prepareEjh(FsCache*, uint32_t, uint8_t);
uint8_t* __wrap__ZN7FsCache7prepareEjh(FsCache* cache, uint32_t sector, uint8_t option){
  if(SdMedia::phase != SdMedia::Mounting && !SdMedia::ready()) return nullptr;
  SdMedia::cache = cache;
  return __real__ZN7FsCache7prepareEjh(cache,sector,option);
}
bool __real__ZN16DedicatedSpiCard10readSectorEjPh(DedicatedSpiCard*, uint32_t, uint8_t*);
bool __real__ZN16DedicatedSpiCard11readSectorsEjPhj(DedicatedSpiCard*, uint32_t, uint8_t*, uint32_t);
bool __wrap__ZN16DedicatedSpiCard10readSectorEjPh(DedicatedSpiCard* card, uint32_t sector, uint8_t* dst){
  return SdMedia::readable(card) && __real__ZN16DedicatedSpiCard10readSectorEjPh(card,sector,dst);
}
bool __wrap__ZN16DedicatedSpiCard11readSectorsEjPhj(DedicatedSpiCard* card, uint32_t sector, uint8_t* dst, uint32_t count){
  return SdMedia::readable(card) && __real__ZN16DedicatedSpiCard11readSectorsEjPhj(card,sector,dst,count);
}
#endif
bool __real__ZN16DedicatedSpiCard11writeSectorEjPKh(SdMedia::Device*, uint32_t, const uint8_t*);
bool __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(SdMedia::Device*, uint32_t, const uint8_t*, uint32_t);
bool __wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(SdMedia::Device* card, uint32_t sector, const uint8_t* src){
  return SdMedia::allowWrite(card) && __real__ZN16DedicatedSpiCard11writeSectorEjPKh(card,sector,src);
}
bool __wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(SdMedia::Device* card, uint32_t sector, const uint8_t* src, uint32_t count){
  return SdMedia::allowWrite(card) && __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(card,sector,src,count);
}
}
