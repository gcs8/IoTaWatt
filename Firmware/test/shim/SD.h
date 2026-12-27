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
  bool isReadOnly() const { return fileReadOnly() || (onCard() && handle()->readOnly); }
  bool isDir() const { return isDirectory(); }
  static inline const char* failLookup = nullptr;
  uint8_t getError() const { return onCard() ? handle()->error : hostReadFail || lookupError; }
  size_t getName(char* out, size_t size) { return snprintf(out,size,"%s",name()); }
  bool isHidden() const { return onCard() && handle()->hidden; }
  bool isSystem() const { return onCard() && handle()->system; }
  bool isLFN() const { return onCard() && handle()->lfn; }
  bool remove(){
    bool ok = onCard() && hostCard->realDirectory() ? hostCard->unlinkFile(*handle()) : SD.remove(fullPath().c_str());
    release();
    return ok;
  }
  bool openNext(FatFile* parent, int flags = O_RDONLY) {
    if(hostReadFail || !failNext){
      if(!failNext) failNext = -1;
      if(parent->onCard()) parent->handle()->error |= HostHandle::ReadError;
      else parent->lookupError = true;
      return false;
    }
    if(parent->onCard() && hostCard->realDirectory()){
      auto h = std::make_shared<HostHandle>();
      char name[256];
      if(!hostCard->next(*parent->handle(),*h,flags == O_RDWR ? HOST_O_RDWR : HOST_O_RDONLY,name,sizeof name)) return false;
      parent->restorePosition(parent->handle()->pos);
      std::string path = parent->fullPath()+"/"+name;
      static_cast<File&>(*this) = h->dir ? File::directory(path,h) : File(std::make_shared<HostFileData>(),flags == O_RDWR,path,h);
      return true;
    }
    static_cast<File&>(*this) = parent->openNextFile();
    return bool(*this);
  }
  bool open(FatFile* dir, const char* path, int flags) {
    if (!dir->isDir()) return false;
    if (hostReadFail || (failLookup && !strcmp(failLookup,path))) {
      dir->lookupError = true;
      if (dir->onCard() && *path != '/') dir->handle()->error |= HostHandle::ReadError;
      return false;
    }
    if (dir->onCard()) return openCard(path, flags, *path == '/' ? nullptr : dir);
    std::string full = dir->fullPath() + (dir->fullPath() == "/" ? "" : "/") + path;
    if (SD.lookupFails(full)) {
      dir->lookupError = true; // SdFat reports a relative lookup fault on the parent
      return false;
    }
    return open(full.c_str(), flags);
  }
  bool open(const char* path, int flags) {
    lookupError = false;
    if (hostCard) return openCard(path, flags, nullptr);
    if ((flags & O_EXCL) && SD.exists(path)) return false;
    // SD.open(FILE_READ) also resolves root and implicit parent directories.
    if (!(flags & O_CREAT) && !SD.exists(path) && !SD.isDir(path)) return false;
    static_cast<File&>(*this) = SD.open(path, (flags & O_RDWR) ? FILE_WRITE : FILE_READ);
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
    if(isDir() && onCard() && hostCard->realDirectory()){
      if(!hostCard->seek(*handle(),position(),pos)) return false;
      restorePosition(pos);
      return true;
    }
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
    uint32_t at = physical(pos);
    restorePosition(at);
    int n = File::read(buf, len);
    // SdFat advances per completed chunk: a failed read keeps its progress (on a HostSdCard).
    uint32_t end = pos + (position() - at);
    links += advance(pos, end);
    restorePosition(end);
    return n;
  }
  size_t write(const uint8_t* buf, size_t len) {
    uint32_t pos = position();
    if (pos % SD.clusterSize() == 0) _cluster = _cluster ? _cluster + step : first;
    uint32_t at = physical(pos);
    restorePosition(at);
    size_t n = File::write(buf, len);
    // SdFat advances per completed chunk: a failed write returns 0 but keeps its progress.
    uint32_t end = pos + (position() - at);
    if (staleAfterWrite) end = pos; else advance(pos, end);
    restorePosition(end);
    staleAfterWrite = false;
    return n;
  }
  // On a HostSdCard these save and restore the handle's real cursor (m_curCluster), as FatFile's do.
  void fgetpos(fspos_t* p) const {
    p->position = position();
    p->cluster = onCard() ? hostCard->cursor(*handle(), position()) : _cluster;
  }
  void fsetpos(const fspos_t* p) {
    if (staleRestore) { staleRestore = false; return; }
    if (onCard()) hostCard->setCursor(*handle(), p->position, p->cluster);
    else {
      if (p->position > size() || p->cluster != (p->position ? first + step * index(p->position) : 0)) ++stale;
      _cluster = p->cluster;
    }
    restorePosition(p->position);
  }
  uint32_t fileSize() const { return size(); }
  // FatFile::close() is exactly one sync(): a failure leaves the dirty sector in the volume cache. On a
  // HostSdCard a directory's close() syncs the volume cache too (FatFile.cpp:104-109, :1228).
  bool close() {
    bool ok = !*this || (isDir() ? !hostCard || !handle() || !handle()->card || hostCard->sync(*handle()) : sync());
    release();
    return ok;
  }
 private:
  bool openCard(const char* path, int flags, FatFile* dir) {
    int oflag = (flags & O_ACCMODE) == O_RDWR ? HOST_O_RDWR : (flags & O_ACCMODE) == O_WRONLY ? HOST_O_WRONLY : HOST_O_RDONLY;
    if (flags & O_CREAT) oflag |= HOST_O_CREAT;
    if (flags & O_EXCL) oflag |= HOST_O_EXCL;
    static_cast<File&>(*this) = SD.openCard(path, oflag, false, dir);
    _cluster = 0;
    return bool(*this);
  }
  // Move the cursor across every cluster boundary a transfer from pos to end crossed: the boundary
  // step above covers the first cluster only (a 64 KiB write crosses two). Returns the links stepped.
  uint32_t advance(uint32_t pos, uint32_t end) {
    if (end <= pos) return 0;
    uint32_t n = (end - 1) / SD.clusterSize() - pos / SD.clusterSize();
    _cluster += n * step;
    return n;
  }
  // IotaLog transfers one aligned record or header at a time. A bad cursor
  // must actually read or overwrite the wrong slot, not just increment stats.
  // A HostSdCard handle has its own cluster cursor, as FatFile does: no second translation.
  uint32_t physical(uint32_t pos) const {
    if (onCard()) return pos;
    return ((_cluster - first) / step) * SD.clusterSize() + pos % SD.clusterSize();
  }
  bool lookupError = false;
  uint32_t _cluster = 0;
};
