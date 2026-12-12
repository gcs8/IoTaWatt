// Host test stand-in for the ESP8266 SD library: see host_fs.h.
#pragma once
#include "host_fs.h"
#include <fcntl.h>
#include "Arduino.h"

// SdFat operates on the same volume, but exposes a checked sync and exclusive create.
struct fspos_t { uint64_t position; uint32_t cluster; };
class FatFile : public File {
 public:
  bool open(const char* path, int flags) {
    if ((flags & O_EXCL) && SD.exists(path)) return false;
    if (!(flags & O_CREAT) && !SD.exists(path)) return false;
    static_cast<File&>(*this) = SD.open(path, (flags & O_RDWR) ? FILE_WRITE : FILE_READ);
    if (*this && seek(0)) return true;
    File::close();
    return false;
  }
  // ESP8266SdFat 46151c90 FatFile.cpp:1132. Even a consecutive chain is
  // unflagged after open. At a boundary the cursor owns the preceding cluster.
  static inline uint32_t first = 128, step = 1;
  static inline uint64_t links = 0;
  static inline uint32_t maxSeek = 0, stale = 0, seekMs = 0;
  static uint32_t index(uint32_t pos) { return pos ? (pos - 1) / SD.clusterSize() : 0; }
  static uint32_t cluster(uint32_t pos) { return pos ? first + step * index(pos) : 0; }
  uint32_t curPosition() const { return position(); }
  bool seekSet(uint32_t pos) {
    uint32_t from = index(position()), to = index(pos);
    if (pos > size() || !seek(pos)) return false;
    uint32_t n = to < from ? to : to - from;
    links += n;
    if (n) hostMillis += seekMs;
    maxSeek = std::max(maxSeek, n);
    return true;
  }
  int read(uint8_t* buf, size_t len) {
    uint32_t from = index(position());
    int n = File::read(buf, len);
    links += index(position()) - from;
    return n;
  }
  void fgetpos(fspos_t* p) const { *p = {position(), cluster(position())}; }
  void fsetpos(const fspos_t* p) {
    if (p->position > size() || p->cluster != cluster(p->position)) ++stale;
    restorePosition(p->position);
  }
  uint32_t fileSize() const { return size(); }
  bool close() { bool ok = !*this || sync(); File::close(); return ok; }
};
