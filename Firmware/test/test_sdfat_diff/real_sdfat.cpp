// MIT, Bill Greiman; see THIRD-PARTY-NOTICES.md. Includes the pinned core 3.1.2 ESP8266SdFat sources
// (scripts/sdfat_test.py checks hashes before the device null guards) over a block device. Only the
// SD card driver is replaced: USE_BLOCK_DEVICE_INTERFACE makes BlockDevice the abstract interface.
#ifdef IOTA_TEST_SDFAT
#include "real_sdfat.h"
#include <unistd.h>
#include "Arduino.h"                             // the host shim: yield(), String, F()
#include <cstring>
#include <string>

// The shim defines its own FatFile, fspos_t and FsDateTime for the firmware under test; give the
// library's out-of-line symbols other names so the two never meet at link time.
#define FatFile SdRealFatFile
#define fspos_t SdRealFsPos
#define FsDateTime SdRealFsDateTime
#define Print SdRealPrint
#define Stream SdRealStream
#define Serial SdRealSerial
// SdFatConfig.h needs an Arduino Print/Stream (ENABLE_ARDUINO_FEATURES is hard-wired to 1). Nothing
// here prints: FatFilePrint.cpp and the debug dumps are not compiled.
class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t) = 0;
  virtual size_t write(const uint8_t* b, size_t n) { size_t k = 0; while (n--) k += write(*b++); return k; }
  size_t write(const char* s, size_t n) { return write(reinterpret_cast<const uint8_t*>(s), n); }
  size_t write(const char* s) { return write(s, strlen(s)); }
};
class Stream : public Print {};
extern Print& Serial;
#ifndef ARDUINO
#define ARDUINO 10813
#endif
#define USE_BLOCK_DEVICE_INTERFACE 1
#include "common/BlockDeviceInterface.h"
typedef BlockDeviceInterface BlockDevice;
#define BlockDevice_h                            // skip SdCard/SdCard.h (the SPI driver)

// The device wraps FsCache::prepare with ld --wrap. A unity build has no
// undefined reference to wrap: declare a second name for the library's body
// and define prepare() below. Also expose the partition for the test.
#define private public
#define prepare(sector, option) prepare(sector, option); uint8_t* realPrepare(sector, option)
#include "common/FsCache.h"
#undef prepare
#include "FatLib/FatPartition.h"
#undef private
#include "FatLib/FatLib.h"
#undef DBG_FILE
#include "FatLib/FatFile.cpp"
#undef DBG_FILE
#include "FatLib/FatFileLFN.cpp"
#undef DBG_FILE
#include "FatLib/FatName.cpp"
#undef DBG_FILE
#include "FatPartition.cpp"  // same two null checks as device, after lock verification
#undef DBG_FILE
#include "FatLib/FatVolume.cpp"
#undef DBG_FILE
#define prepare realPrepare
#include "common/FsCache.cpp"
#undef prepare
#undef DBG_FILE
#include "common/FsDateTime.cpp"
#undef DBG_FILE
#include "common/FsName.cpp"
#undef DBG_FILE
#include "common/FsUtf.cpp"
#undef DBG_FILE
#include "common/FmtNumber.cpp"
#undef DBG_FILE
#include "common/upcase.cpp"
static_assert(USE_FAT_FILE_FLAG_CONTIGUOUS == 1 && USE_SEPARATE_FAT_CACHE == 0 && USE_LONG_FILE_NAMES == 1 &&
              USE_MULTI_SECTOR_IO == 1 && DESTRUCTOR_CLOSES_FILE == 0, "the ESP8266 build's SdFat configuration");
static_assert(O_RDWR == RealSd::RDWR && O_AT_END == RealSd::AT_END && O_CREAT == RealSd::CREAT && O_EXCL == RealSd::EXCL);

namespace RealSd {
namespace {
struct Device : BlockDeviceInterface {
  Card* card = nullptr;
  uint32_t count = 0;
  bool isBusy() override { return false; }
  bool readSector(uint32_t s, uint8_t* dst) override {
    if(card->gate && !card->gate(false)) return false;
    if(s - card->badFrom < card->badCount && !card->healed.count(s)){
      if(card->badRead) card->badRead();
      card->trace.push_back({'E', s});
      return false;
    }
    if(card->synth && !card->written.count(s) && card->synth(s,dst)) return true;
    card->trace.push_back({'R', s});
    if(card->image >= 0) return s < count && pread(card->image, dst, 512, off_t(s)*512) == 512;
    auto it = card->media->sectors.find(s);
    if (it == card->media->sectors.end()) memset(dst, 0, 512); else memcpy(dst, it->second.data(), 512);
    return true;
  }
  bool readSectors(uint32_t s, uint8_t* dst, size_t ns) override {
    for (size_t i = 0; i < ns; i++) if (!readSector(s + i, dst + 512 * i)) return false;
    return true;
  }
  uint32_t sectorCount() override { return count; }
  bool syncDevice() override { return true; }
  bool writeSector(uint32_t s, const uint8_t* src) override {
    if(card->gate && !card->gate(true)) return false;
    if (card->readOnly || card->failWriteAfter == 0 || (card->rejectFrom && s >= card->rejectFrom) ||
        (card->refuses && s - card->badFrom < card->badCount)) {
      card->failWriteAfter = -1; card->trace.push_back({'X', s});
      if(card->rejected) card->rejected();
      return false;
    }
    if (card->failWriteAfter > 0) card->failWriteAfter--;
    card->trace.push_back({'W', s});
    if(card->ignoreWrites) return true;
    if(s - card->badFrom < card->badCount){
      if(card->drops) return true;
      if(card->heals) card->healed.insert(s);
    }
    if(card->synth) card->written.insert(s);
    if(card->image >= 0) return s < count && pwrite(card->image, src, 512, off_t(s)*512) == 512;
    memcpy(card->media->sectors[s].data(), src, 512);
    return true;
  }
  bool writeSectors(uint32_t s, const uint8_t* src, size_t ns) override {   // a failed run keeps its prefix
    for (size_t i = 0; i < ns; i++) if (!writeSector(s + i, src + 512 * i)) return false;
    return true;
  }
};
void stamp(uint16_t* date, uint16_t* time, uint8_t* ms10) { *date = FS_DATE(2026, 11, 24); *time = FS_TIME(12, 0, 0); *ms10 = 0; }
}  // namespace
}  // namespace RealSd
uint8_t* FsCache::prepare(uint32_t sector, uint8_t option) {
  auto allowed = static_cast<RealSd::Device*>(m_blockDev)->card->canDirty;
  if (allowed && (option & CACHE_FOR_WRITE) && !allowed(option & CACHE_STATUS_MIRROR_FAT)) return nullptr;
  return realPrepare(sector, option);
}
namespace RealSd {

struct Card::Impl {
  Geometry g;
  Device dev;
  FatVolume vol;
  std::vector<std::unique_ptr<File32>> files;
  File32* at(int h) { return h >= 0 && h < (int)files.size() ? files[h].get() : nullptr; }
  int add(File32&& f) {
    if (!f.isOpen()) return -1;
    files.push_back(std::make_unique<File32>(f));
    return (int)files.size() - 1;
  }
};

Card::Card(Geometry g) : _i(new Impl) {
  _i->g = g;
  _i->dev.card = this;
  _i->dev.count = g.reserved + 2 * g.fatSectors + g.clusters * g.sectorsPerCluster;
  media = blank();
  clock(true);
}
Card::~Card() { FsDateTime::clearCallback(); }

std::shared_ptr<Media> Card::blank() const {
  auto m = std::make_shared<Media>();
  const Geometry& g = _i->g;
  auto& boot = m->sectors[0];
  pbs_t* pbs = reinterpret_cast<pbs_t*>(boot.data());
  BpbFat32_t* bpb = reinterpret_cast<BpbFat32_t*>(pbs->bpb);
  setLe16(bpb->bytesPerSector, 512);
  bpb->sectorsPerCluster = (uint8_t)g.sectorsPerCluster;
  setLe16(bpb->reservedSectorCount, (uint16_t)g.reserved);
  bpb->fatCount = 2;
  bpb->mediaType = 0xF8;
  setLe32(bpb->totalSectors32, _i->dev.count);
  setLe32(bpb->sectorsPerFat32, g.fatSectors);
  setLe32(bpb->fat32RootCluster, 2);
  pbs->signature[0] = 0x55; pbs->signature[1] = 0xAA;
  std::array<uint8_t, 512> fat{};
  setLe32(fat.data(), 0x0FFFFFF8); setLe32(fat.data() + 4, 0x0FFFFFFF); setLe32(fat.data() + 8, 0x0FFFFFFF);
  m->sectors[g.reserved] = fat;
  m->sectors[g.reserved + g.fatSectors] = fat;
  return m;
}
void Card::discardCache() { _i->vol.m_cache.invalidate(); }
bool Card::flushed() { auto& c = _i->vol.m_cache; return c.isDirty() && (c.sync(), true); }
bool Card::probeRead() { uint8_t data[512]; return _i->dev.readSector(0,data); }
bool Card::remount() { return _i->vol.begin(&_i->dev, true, 0); }
void Card::clock(bool on) { if (on) FsDateTime::setCallback(stamp); else FsDateTime::clearCallback(); }

bool Card::isDir(int h) { return _i->at(h)->isDir(); }
bool Card::exists(const char* p) { return _i->vol.exists(p); }
bool Card::mkdir(const char* p) { return _i->vol.mkdir(p); }
bool Card::rmdir(const char* p) { return _i->vol.rmdir(p); }
bool Card::remove(const char* p) { return _i->vol.remove(p); }
bool Card::rename(const char* a, const char* b) { return _i->vol.rename(a, b); }

int Card::open(const char* path, int oflag) { return _i->add(_i->vol.open(path, (oflag_t)oflag)); }
int Card::openAt(int parent, const char* path, int oflag) {
  File32 f;
  if (!f.open(_i->at(parent), path, (oflag_t)oflag)) return -1;
  return _i->add(std::move(f));
}
int Card::next(int parent, int flags, char* name, size_t size) {
  File32 f;
  if(!f.openNext(_i->at(parent),flags) || !f.getName(name,size)) return -1;
  return _i->add(std::move(f));
}
bool Card::unlinkFile(int h) { return _i->at(h)->remove(); }
bool Card::isLFN(int h) { return _i->at(h)->isLFN(); }
bool Card::isHidden(int h) { return _i->at(h)->isHidden(); }
bool Card::isSystem(int h) { return _i->at(h)->isSystem(); }
bool Card::isReadOnly(int h) { return _i->at(h)->isReadOnly(); }
uint8_t Card::getError(int h) { return _i->at(h)->getError(); }
int Card::sdOpen(const char* path, bool write) {
  if (write) {                                   // "a+": OM_CREATE | OM_APPEND, AM_READ | AM_WRITE
    std::string parent = path;                   // SDFS.cpp:53-66 makes the parent directories first
    size_t slash = parent.rfind('/');
    if (slash != std::string::npos && slash != 0) { parent.resize(slash); _i->vol.mkdir(parent.c_str(), true); }
    return _i->add(_i->vol.open(path, O_CREAT | O_AT_END | O_RDWR));
  }
  return _i->add(_i->vol.open(path, O_RDONLY));
}
size_t Card::write(int h, const void* b, size_t n) { auto f = _i->at(h); return f ? f->write(b, n) : 0; }
int Card::read(int h, void* b, size_t n) { auto f = _i->at(h); return f ? f->read(b, n) : -1; }
bool Card::seekSet(int h, uint32_t pos) { auto f = _i->at(h); return f && f->seekSet(pos); }
bool Card::preallocate(int h, uint32_t n) { auto f = _i->at(h); return f && f->preAllocate(n); }
bool Card::sync(int h) { auto f = _i->at(h); return f && f->sync(); }
bool Card::close(int h) { auto f = _i->at(h); return f && f->close(); }
uint32_t Card::fileSize(int h) { auto f = _i->at(h); return f ? f->fileSize() : 0; }
uint32_t Card::curPosition(int h) { auto f = _i->at(h); return f ? f->curPosition() : 0; }
uint32_t Card::firstSector(int h) { auto f = _i->at(h); return f ? f->firstSector() : 0; }
void Card::fgetpos(int h, uint32_t* position, uint32_t* cluster) {
  fspos_t p{}; if (auto f = _i->at(h)) f->fgetpos(&p);
  *position = p.position; *cluster = p.cluster;
}
void Card::fsetpos(int h, uint32_t position, uint32_t cluster) {
  fspos_t p{}; p.position = position; p.cluster = cluster;
  if (auto f = _i->at(h)) f->fsetpos(&p);
}
}  // namespace RealSd
#endif
