// Host test stand-in for the ESP8266 SD library: see host_fs.h.
#pragma once
#include "host_fs.h"
#include <fcntl.h>
namespace FsDateTime { inline void (*callback)() = nullptr; }
#include "Arduino.h"

// SdFat operates on the same volume, but exposes a checked sync and exclusive create.
struct fspos_t { uint64_t position; uint32_t cluster; };
class FatFile : public File {
 public:
  uint32_t firstSector() const { return fileSector(); }
  bool isReadOnly() const { return fileReadOnly(); }
  bool isDir() const { return isDirectory(); }
  bool getError() const { return hostReadFail; }
  bool openNext(FatFile* parent) {
    static_cast<File&>(*this) = parent->openNextFile();
    return bool(*this);
  }
  bool open(FatFile* dir, const char* path, int flags) {
    if(!dir->isDir() || hostReadFail) return false;
    std::string full = std::string(dir->name()) + "/" + path;
    return open(full.c_str(), flags);
  }
  bool open(const char* path, int flags) {
    if (hostCard) {                       // a HostSdCard: one path walk, as SdFat's open does
      bool stored = SD.data(path) || SD.isDir(path);
      if (stored ? (flags & O_EXCL) : !(flags & O_CREAT)) { SD.exists(path); return false; }
    } else {
      if ((flags & O_EXCL) && SD.exists(path)) return false;
      // SD.open(FILE_READ) also resolves root and implicit parent directories.
      if (!(flags & O_CREAT) && !SD.exists(path) && !SD.isDir(path)) return false;
    }
    // No O_AT_END: FatFile::open(O_RDWR) starts at 0 without walking the FAT.
    static_cast<File&>(*this) = SD.open(path, (flags & O_RDWR) ? FILE_WRITE : FILE_READ, false);
    _cluster = 0;
    if (*this && (isDir() || seek(0))) return true;
    File::close();
    return false;
  }
  // ESP8266SdFat 46151c90: a boundary cursor owns the PRECEDING cluster.
  // Keep the FAT cursor independent of the byte position. Use a deterministic
  // chain (step 1 or 129) so multi-GB sparse logs need no per-cluster map.
  static inline uint32_t first = 128, step = 1;
  static inline uint64_t links = 0;
  static inline uint32_t maxSeek = 0, stale = 0, seekMs = 0;
  static inline bool failNextBoundaryRead = false;
  static uint32_t index(uint32_t pos) { return pos ? (pos - 1) / SD.clusterSize() : 0; }
  uint32_t curPosition() const { return position(); }
  static inline bool staleSeek = false; // report success without moving once
  static inline bool staleRestore = false, staleAfterWrite = false;
  bool seekSet(uint32_t pos) {
    if(staleSeek){ staleSeek = false; return true; }
    uint32_t here = position(), from = index(here), to = index(pos);
    if (pos > size() || !seek(pos)) return false;
    if (pos == here) return true;
    if (!pos) { _cluster = 0; return true; }
    if (!here || to < from) { _cluster = first; from = 0; }
    _cluster += (to - from) * step;
    links += to - from;
    if (to != from) hostMillis += seekMs;
    maxSeek = std::max(maxSeek, to - from);
    return true;
  }
  static inline unsigned reads = 0; // include failed transfers, not just bytes delivered
  int read(uint8_t* buf, size_t len) {
    ++reads;
    uint32_t pos = position();
    if (pos >= size()) return 0;
    if (pos % SD.clusterSize() == 0) {
      if (pos) ++links;
      _cluster = pos ? _cluster + step : first;
      // FatFile.cpp:726 advances the cluster before the sector I/O.
      if (failNextBoundaryRead) { failNextBoundaryRead = false; return -1; }
    }
    restorePosition(physical(pos));
    int n = File::read(buf, len);
    restorePosition(pos + (n > 0 ? n : 0));
    return n;
  }
  size_t write(const uint8_t* buf, size_t len) {
    uint32_t pos = position();
    if (pos % SD.clusterSize() == 0) _cluster = _cluster ? _cluster + step : first;
    uint32_t at = physical(pos);
    restorePosition(at);
    size_t n = File::write(buf, len);
    // SdFat advances per completed chunk: a failed write returns 0 but keeps its progress.
    restorePosition(staleAfterWrite ? pos : pos + (position() - at));
    staleAfterWrite = false;
    return n;
  }
  void fgetpos(fspos_t* p) const { p->position = position(); p->cluster = _cluster; }
  void fsetpos(const fspos_t* p) {
    if (staleRestore) { staleRestore = false; return; }
    if (p->position > size() || p->cluster != (p->position ? first + step * index(p->position) : 0)) ++stale;
    _cluster = p->cluster;
    restorePosition(p->position);
  }
  uint32_t fileSize() const { return size(); }
  // FatFile::close() is exactly one sync(): a failure leaves the dirty sector in the volume cache.
  bool close() { bool ok = !*this || isDir() || sync(); release(); return ok; }
 private:
  // IotaLog transfers one aligned record or header at a time. A bad cursor
  // must actually read or overwrite the wrong slot, not just increment stats.
  uint32_t physical(uint32_t pos) const {
    return ((_cluster - first) / step) * SD.clusterSize() + pos % SD.clusterSize();
  }
  uint32_t _cluster = 0;
};
