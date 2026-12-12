// Host test stand-in for the ESP8266 SD library: see host_fs.h.
#pragma once
#include "host_fs.h"
#include <fcntl.h>

// SdFat operates on the same volume, but exposes a checked sync and exclusive create.
struct fspos_t { uint32_t position; };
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
  bool seekSet(uint32_t pos) { return seek(pos); }
  void fgetpos(fspos_t* p) const { p->position = position(); }
  void fsetpos(const fspos_t* p) { restorePosition(p->position); }
  uint32_t fileSize() const { return size(); }
  bool close() { bool ok = !*this || sync(); File::close(); return ok; }
};
