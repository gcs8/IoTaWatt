// Host test stand-in for the ESP8266 SD card: an in-memory, sparse filesystem.
//
// Semantics follow the device (libraries/SD + SDFS + SdFat, core 3.1.2):
//   FILE_READ  -> read only, position 0.
//   FILE_WRITE -> "a+" -> O_RDWR | O_CREAT | O_AT_END: created if missing, starts at the end, but seek()
//                 before read/write is honoured (writes overwrite or extend; there is no append-on-write).
// Files are stored in 4 KB pages, so a test can create a multi-GB file cheaply; unwritten bytes read as
// zero, or come from a per-file generator (used to synthesize huge logs).
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <map>
#include <strings.h>
#include <set>
#include <memory>
#include <vector>
#include <functional>
#include <string>
#include <algorithm>
#include "host_string.h"

#define FILE_READ  0
#define FILE_WRITE 1

struct HostFileData {
  bool readOnly = false;
  static const uint64_t PAGE = 4096;
  static inline uint32_t nextSector = 1;
  uint32_t sector = nextSector++;
  uint32_t modified = 0;
  uint64_t size = 0;
  bool shortRead = false, failSeek = false, failSync = false;
  unsigned reads = 0, syncs = 0, backwardSeeks = 0;
  unsigned failRead = 0;                          // one-based read to fail, including across reopens
  std::set<uint64_t> badSectors;                  // 512 B sectors that fail to read
  std::map<uint64_t, std::vector<uint8_t>> pages;
  std::function<void(uint64_t pos, uint8_t* out, size_t len)> generator;   // fills unwritten bytes
  uint8_t byteAt(uint64_t pos) const {
    auto it = pages.find(pos / PAGE);
    if (it != pages.end()) return it->second[pos % PAGE];
    uint8_t b = 0;
    if (generator) generator(pos, &b, 1);
    return b;
  }
  void readAt(uint64_t pos, uint8_t* out, size_t len) const {
    while (len) {
      uint64_t pg = pos / PAGE; size_t off = pos % PAGE; size_t n = std::min<uint64_t>(len, PAGE - off);
      auto it = pages.find(pg);
      if (it != pages.end()) memcpy(out, it->second.data() + off, n);
      else if (generator) generator(pos, out, n);
      else memset(out, 0, n);
      pos += n; out += n; len -= n;
    }
  }
  void writeAt(uint64_t pos, const uint8_t* in, size_t len) {
    while (len) {
      uint64_t pg = pos / PAGE; size_t off = pos % PAGE; size_t n = std::min<uint64_t>(len, PAGE - off);
      auto it = pages.find(pg);
      if (it == pages.end()) {
        std::vector<uint8_t> page(PAGE);
        if (generator) generator(pg * PAGE, page.data(), PAGE);   // keep generated content around the write
        it = pages.emplace(pg, std::move(page)).first;
      }
      memcpy(it->second.data() + off, in, n);
      pos += n; in += n; len -= n;
    }
  }
};

// Stop at a byte boundary. The test
// abandons the caller (no rollback) and boots again on the same card.
struct PowerCut {};
inline int cutBytes = -1, failSyncAt = -1;
inline bool hostReadFail = false;                   // File::read() fails (-1) while set
class File;
inline int64_t hostSDSpace = -1;                  // bytes the card can still take; -1 = unlimited (a full card)
// Negative iterations cover a short write and sync/close errors;
// nonnegative iterations stop after exactly N bytes, including headers.
template<class Save> bool interruptedSave(int cut, Save save){
  if(cut >= 0) cutBytes = cut;
  else if(cut >= -3) failSyncAt = cut + 3;
  else hostSDSpace = 3;
  bool stopped;
  try { stopped = !save() && cut < 0; }
  catch(PowerCut&) { stopped = cut >= 0; }
  cutBytes = failSyncAt = hostSDSpace = -1;
  return stopped;
}
struct HostDirEntry { std::string name; bool isDir; };
std::vector<HostDirEntry> hostListDir(const std::string& path);

// Opt-in SdFat-faithful card (host_sdfat.h). While hostCard is null every hook below is skipped and the
// byte store above behaves exactly as before. A handle's state is shared by its copies, as fs::File's is.
// On a card the handle holds what FatFile holds: the size and first cluster it loaded from the directory
// entry when it opened, its own position and cluster cursor, and where its entry lives.
struct HostHandle {
  bool card = false, dir = false, writable = false, dirDirty = false, contiguous = false;
  bool hidden = false, system = false, readOnly = false;
  uint32_t volume = 0, epoch = 0;                      // volume 0: path resolved across different cards
  static constexpr uint8_t ReadError = 2;              // FatFile::READ_ERROR
  uint8_t error = 0;                                   // sticky on the directory that failed
  uint32_t dirCluster = 0, index = 0; uint8_t lfn = 0;  // m_dirCluster (and so m_dirSector), m_dirIndex, m_lfnOrd
  uint32_t first = 0, cur = 0;                          // m_firstCluster, m_curCluster
  uint64_t size = 0, pos = 0;                           // m_fileSize, m_curPosition
};
// SdFat's open flags (FsApiConstants.h with USE_FCNTL_H 0, as on the ESP8266).
enum : int { HOST_O_RDONLY = 0x00, HOST_O_WRONLY = 0x01, HOST_O_RDWR = 0x02, HOST_O_AT_END = 0x04,
             HOST_O_CREAT = 0x10, HOST_O_EXCL = 0x40 };
inline bool hasSD = true;
struct HostCardHooks {
  virtual ~HostCardHooks() = default;
  virtual bool readCID(uint32_t* id) = 0;
  virtual void discardCache() = 0;
  bool implicitClose = false; // opt in outside power-cut tests
  bool (*closeGuard)() = nullptr;
  void (*rejected)() = nullptr;
  virtual bool probeRead() = 0;
  virtual bool isBusy() { return false; }
  virtual bool flushed() { return false; }
  virtual bool realDirectory() const { return false; }
  virtual bool next(HostHandle&, HostHandle&, int, char*, size_t){ return false; }
  virtual bool unlinkFile(HostHandle&){ return false; }
  bool (*sectorGuard)(bool write) = nullptr; // only installed by a firmware mount
  // FatFile::open(vol, path, oflag): the path walk, then open or create the entry (FatFileLFN.cpp:287).
  virtual bool open(HostHandle& h, const std::string& path, int oflag, bool& created, HostHandle* parent) = 0;
  virtual size_t write(HostFileData& d, HostHandle& h, uint64_t pos, const uint8_t* buf, size_t len, bool& ok) = 0;
  virtual int read(HostHandle& h, uint64_t pos, uint8_t* buf, size_t len) = 0;
  virtual bool seek(HostHandle& h, uint64_t from, uint64_t to) = 0;
  virtual bool sync(HostHandle& h) = 0;                 // FatFile::sync; close() of a directory too
  virtual uint32_t firstSector(const HostHandle& h) = 0;
  // FatFile::fgetpos / fsetpos (FatFile.cpp:245-257): the cursor for pos, and both restored, without I/O.
  virtual uint32_t cursor(HostHandle& h, uint64_t pos) = 0;
  virtual void setCursor(HostHandle& h, uint64_t pos, uint32_t cluster) = 0;
  // FatVolume: each walks the path first, so even a refused call reads (and may evict) sectors.
  virtual bool remove(const std::string& path) = 0;
  virtual bool rename(const std::string& from, const std::string& to) = 0;
  virtual bool mkdir(const std::string& path) = 0;      // pFlag true, as SDFS calls it
  virtual bool exists(const std::string& path) = 0;
  virtual bool rmdir(const std::string& path) = 0;
};
inline HostCardHooks* hostCard = nullptr;
File hostOpenChild(const std::string& dir, const HostDirEntry& e);

class File {
 public:
  File() {}
  template<class Client> size_t sendAll(Client& client){ return client.write(*this); }
  static File directory(const std::string& path, std::shared_ptr<HostHandle> h = nullptr) {
    File f; f._isDir = true; f._name = path; f._entries = hostListDir(path); f._h = h; return f;
  }
  File(std::shared_ptr<HostFileData> d, bool writable, std::string name, std::shared_ptr<HostHandle> h = nullptr)
    : _d(d), _writable(writable), _name(name), _pos(writable ? d->size : 0), _h(h ? h : std::make_shared<HostHandle>()) {
    if (_h->card) _pos = _h->pos;
  }
  HostHandle* handle() const { return _h.get(); }
  const std::string& fullPath() const { return _name; }
  explicit operator bool() const { return (bool)_d || _isDir; }
  int read() { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
  int read(uint8_t* buf, size_t len) {
    if (hostReadFail) return -1;                    // a card read error, as SDFS reports it
    if (!_d || _pos >= fileBytes()) return 0;
    size_t n = std::min<uint64_t>(len, fileBytes() - _pos);
    for (uint64_t s = _pos / 512; s * 512 < _pos + n; s++) if (_d->badSectors.count(s)) return -1;
    ++_d->reads;
    if (_d->failRead && _d->reads == _d->failRead) return -1;
    if (_d->shortRead && n) n--;
    // SdFat advances per completed chunk: a failed read returns -1 but keeps its progress (FatFile.cpp:824-835).
    if (onCard() && n) { int r = hostCard->read(*_h, _pos, buf, n); _pos = _h->pos; return r; }
    _d->readAt(_pos, buf, n); _pos += n; return (int)n;
  }
  size_t write(const uint8_t* buf, size_t len) {
    if (!_d || !_writable) return 0;
    if (cutBytes >= 0 && len >= (unsigned)cutBytes) {
      int n = cutBytes; cutBytes = -1;
      write(buf, n);
      throw PowerCut{};
    }
    if (cutBytes >= 0) cutBytes -= len;
    if (hostSDSpace >= 0) { if ((int64_t)len > hostSDSpace) len = (size_t)hostSDSpace; hostSDSpace -= len; }
    if (len == 0) return 0;
    if (onCard()) {                                 // SdFat: a failed write returns 0 but keeps its progress
      bool ok = false; _pos += hostCard->write(*_d, *_h, _pos, buf, len, ok);
      if (!ok) return 0;
      writes++; return len;
    }
    _d->writeAt(_pos, buf, len); _pos += len; if (_pos > _d->size) _d->size = _pos; writes++; return len;
  }
  size_t write(const char* buf, size_t len) { return write((const uint8_t*)buf, len); }
  size_t write(const char* s) { return s ? write((const uint8_t*)s, strlen(s)) : 0; }      // Print::write(const char*)
  size_t write(uint8_t b) { return write(&b, 1); }
  bool seek(uint32_t pos) {
    if (!_d || _d->failSeek) return false;
    if (pos && pos < _pos) _d->backwardSeeks++;
    if (onCard() && !hostCard->seek(*_h, _pos, pos)) return false;
    _pos = pos;
    return true;
  }
  uint32_t position() const { return (uint32_t)_pos; }
  uint32_t size() const { return _d ? (uint32_t)fileBytes() : 0; }     // 32-bit, as on the device
  int available() const { return _d && _pos < fileBytes() ? (int)std::min<uint64_t>(fileBytes() - _pos, 0x7fffffff) : 0; }
  String readString() { String s; int c; while((c = read()) >= 0) s += (char)c; return s; }   // Stream::readString
  void flush() { if (onCard() && _d) sync(); }     // SDFSFileImpl::flush() is FatFile::sync(), result dropped
  bool sync() {
    if (!_d) return false;
    _d->syncs++;
    if (_d->failSync || (failSyncAt >= 0 && failSyncAt-- == 0)) return false;
    return !onCard() || hostCard->sync(*_h);
  }
  void close() {                                    // SdFat close() is sync(), even on a read handle or a directory
    if (onCard() && (_d || _isDir)) {
      if (!hostCard->closeGuard || hostCard->closeGuard()) hostCard->sync(*_h);
      if (hostCard->implicitClose) _h->card = false;
    }
    _d.reset(); _isDir = false;
  }
  const char* name() const { size_t s = _name.rfind('/'); return s == std::string::npos ? _name.c_str() : _name.c_str() + s + 1; }
  bool isDirectory() const { return _isDir; }
  bool fileStamp(uint32_t& modified, uint32_t& cluster) const {
    if (!_d || hostReadFail) return false;
    modified = _d->modified;
    cluster = onCard() ? _h->first : fileSector();
    return true;
  }
  static inline int failNext = -1;                 // the read after this many more entries fails, once
  File openNextFile() { if (failNext >= 0 && !failNext--) return File(); return _next < _entries.size() ? hostOpenChild(_name, _entries[_next++]) : File(); }
  void rewindDirectory() { _next = 0; _entries = hostListDir(_name); }
  // Arduino Stream search helpers (no timeouts on a file)
  void setTimeout(unsigned long) {}
  bool findUntil(const char* target, size_t tlen, const char* term, size_t termlen) {
    // Exact: compares the end of what was read with the target and the terminator, so overlapping
    // prefixes ("aab" in "aaab") match as Arduino's findMulti() does (B94).
    std::string seen; int c; size_t keep = std::max(tlen, termlen);
    while ((c = read()) >= 0) {
      seen += (char)c; if (seen.size() > keep) seen.erase(0, seen.size() - keep);
      if (tlen && seen.size() >= tlen && seen.compare(seen.size() - tlen, tlen, target, tlen) == 0) return true;
      if (termlen && seen.size() >= termlen && seen.compare(seen.size() - termlen, termlen, term, termlen) == 0) return false;
    }
    return false;
  }
  bool find(const char* target) { return findUntil(target, strlen(target), "", 0); }
  bool find(char c) { char t[2] = {c, 0}; return find(t); }
  size_t readBytesUntil(char terminator, char* buf, size_t len) {
    size_t n = 0; int c;
    while (n < len && (c = read()) >= 0 && c != terminator) buf[n++] = (char)c;
    return n;
  }
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char b[512]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    return n > 0 ? write((const uint8_t*)b, std::min<size_t>(n, sizeof b - 1)) : 0;
  }
  size_t printf_P(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char b[512]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    return n > 0 ? write((const uint8_t*)b, std::min<size_t>(n, sizeof b - 1)) : 0;
  }
  static inline unsigned writes = 0;   // count of write() calls, for SD-wear style assertions
 protected:
  bool fileReadOnly() const { return _d && _d->readOnly; }
  void release() { _d.reset(); _isDir = false; }      // drop the handle without File::close()'s sync
  // FatFile::firstSector() is clusterStart(m_firstCluster): set by the first allocation, whatever the size.
  uint32_t fileSector() const {
    if (onCard()) return _d ? hostCard->firstSector(*_h) : 0;
    return _d && _d->size ? _d->sector : 0;
  }
  void restorePosition(uint32_t pos) { _pos = pos; }
  // A HostSdCard handle sees the size its FatFile holds, not the byte store's (other handles' growth
  // is not visible until it reopens).
  bool onCard() const { return hostCard && _h && _h->card; }
  uint64_t fileBytes() const { return onCard() ? _h->size : _d->size; }
 private:
  std::shared_ptr<HostFileData> _d;
  bool _isDir = false; std::vector<HostDirEntry> _entries; size_t _next = 0;
  bool _writable = false;
  std::string _name;
  uint64_t _pos = 0;
  std::shared_ptr<HostHandle> _h;
};

class SDClass {
 public:
  unsigned opens = 0, directoryScans = 0;
  // In-memory volume: fail a single directory entry, not sibling lookups.
  std::string failLookup;
  bool lookupFails(const std::string& path) const {
    return !failLookup.empty() && !strcasecmp(path.c_str(), failLookup.c_str());
  }
  const char* missOnce = nullptr;
  void (*onOpen)() = nullptr;
  File open(const char* path, int mode = FILE_READ) {
    if(onOpen){ auto callback = onOpen; onOpen = nullptr; callback(); }
    ++opens;
    // SDFS "r" / "a+" (SDFS.h:234-253): O_RDONLY, or O_RDWR | O_CREAT | O_AT_END.
    if (hostCard) return openCard(path, mode == FILE_WRITE ? HOST_O_RDWR | HOST_O_CREAT | HOST_O_AT_END : HOST_O_RDONLY, true);
    std::string p = norm(path);
    if (lookupFails(p)) return File();
    if (isDir(p)) return mode == FILE_WRITE ? File() : File::directory(p);
    auto it = _files.find(p);
    if (mode == FILE_WRITE && it != _files.end() && it->second->readOnly) return File();
    if (it == _files.end()) {
      if (mode != FILE_WRITE || failCreate) return File();
      it = _files.emplace(p, std::make_shared<HostFileData>()).first;
    }
    return File(it->second, mode == FILE_WRITE, p);
  }
  File open(const String& path, int mode = FILE_READ) { return open(path.c_str(), mode); }
  // Open through the HostSdCard: oflag is SdFat's (HOST_O_*). sdfs adds what SDFSImpl::open does first
  // when creating (SDFS.cpp:53-66): mkdir of the parent directories, its result ignored.
  File openCard(const char* path, int oflag, bool sdfs, const File* parent = nullptr) {
    // The byte store needs an absolute name. SdFat starts a relative walk at the open directory.
    std::string p = parent ? norm((parent->fullPath() + "/" + path).c_str()) : norm(path);
    if (sdfs && (oflag & HOST_O_CREAT)) {
      size_t slash = p.rfind('/');
      if (slash != std::string::npos && slash != 0) mkdir(p.substr(0, slash).c_str());
    }
    auto it = _files.find(p);
    bool writable = (oflag & 3) != HOST_O_RDONLY;
    if (writable && it != _files.end() && it->second->readOnly) return File();
    if (it == _files.end() && (oflag & HOST_O_CREAT) && failCreate) return File();
    auto h = std::shared_ptr<HostHandle>(new HostHandle, [card = hostCard, sdfs](HostHandle* handle){
      // SDFSFileImpl closes its FatFile on last release, including assignment.
      if (sdfs && card == hostCard && card->implicitClose && handle->card &&
          (!card->closeGuard || card->closeGuard())) card->sync(*handle);
      delete handle;
    });
    bool created = false;
    if (!hostCard->open(*h, parent ? sdfatPath(path) : p, oflag, created, parent ? parent->handle() : nullptr)) return File();
    if (h->dir) return File::directory(p, h);
    if (it == _files.end()) it = _files.emplace(p, std::make_shared<HostFileData>()).first;
    return File(it->second, writable, p, h);
  }
  bool exists(const char* path) {
    if(missOnce && !strcmp(missOnce,path)){ missOnce = nullptr; return false; }
    std::string p = norm(path);
    if (hostCard) return hostCard->exists(p);
    return _files.count(p) || _dirs.count(p);
  }
  bool exists(const String& path) { return exists(path.c_str()); }
  bool mkdir(const char* path) {
    std::string p = norm(path);
    if (hostCard) {                               // SDFS mkdir is pFlag: missing parents are made too
      if (!hostCard->mkdir(p)) return false;
      for (std::string d = p; d.size() > 1; d = d.substr(0, d.rfind('/'))) _dirs.insert(d);
      return true;
    }
    _dirs.insert(p); return true;
  }
  bool rmdir(const char* path) {
    std::string p = norm(path);
    if (hostCard && !hostCard->rmdir(p)) return false;
    return _dirs.erase(p) > 0 || hostCard;
  }
  bool rmdir(const String& path) { return rmdir(path.c_str()); }
  bool isDir(const std::string& p) {
    if (p == "/" || _dirs.count(p)) return true;
    std::string pre = p + "/"; for (auto& f : _files) if (f.first.rfind(pre, 0) == 0) return true; return false;
  }
  std::vector<HostDirEntry> list(const std::string& dir) {
    ++directoryScans;
    std::string pre = dir == "/" ? "/" : dir + "/"; std::map<std::string, bool> seen;
    for (auto& f : _files) if (f.first.rfind(pre, 0) == 0) { std::string rest = f.first.substr(pre.size()); size_t s = rest.find('/');
      if (s == std::string::npos) seen[rest] = seen.count(rest) ? seen[rest] : false; else seen[rest.substr(0, s)] = true; }
    for (auto& d : _dirs) if (d.rfind(pre, 0) == 0 && d.size() > pre.size()) { std::string rest = d.substr(pre.size());
      if (rest.find('/') == std::string::npos) seen[rest] = true; }
    std::vector<HostDirEntry> v; for (auto& kv : seen) v.push_back({kv.first, kv.second}); return v;
  }
  bool mkdir(const String& path) { return mkdir(path.c_str()); }
  bool remove(const char* path) {
    std::string p = norm(path);
    if (hostCard) { if (!hostCard->remove(p)) return false; _files.erase(p); return true; }
    return _files.erase(p) > 0;
  }
  bool remove(const String& path) { return remove(path.c_str()); }
  bool rename(const char* from, const char* to) {
    if (failRename) return false;
    if (hostCard) {
      std::string a = norm(from), b = norm(to);
      if (!hostCard->rename(a, b)) return false;
      auto it = _files.find(a);
      if (it != _files.end()) { auto d = it->second; _files.erase(it); _files[b] = d; }
      return true;
    }
    auto it = _files.find(norm(from)); if (it == _files.end()) return false;
    auto d = it->second; _files.erase(it); _files[norm(to)] = d; return true;
  }
  void removePrefix(const char* prefix) {
    for (auto it = _files.begin(); it != _files.end();) it = it->first.rfind(prefix, 0) == 0 ? _files.erase(it) : std::next(it);
  }
  uint32_t clusterBytes = 32768;
  uint32_t clusterSize() const { return clusterBytes; }
  // test helpers
  std::shared_ptr<HostFileData> data(const char* path) { auto it = _files.find(norm(path)); return it == _files.end() ? nullptr : it->second; }
  std::shared_ptr<HostFileData> create(const char* path) { return _files[norm(path)] = std::make_shared<HostFileData>(); }
  void reset() { failLookup.clear(); missOnce = nullptr; cutBytes = failSyncAt = -1; _files.clear(); _dirs.clear(); failCreate = failRename = false; hostSDSpace = -1; }
  // Directory-only slice of the ESP8266SdFat sector model: the last SFN
  // in one 512-byte sector moves to the next sector. The shared cache
  // flushes link-new before unlink-old. A cut discards the dirty cache.
  void renameAcrossSectors(const char* from, const char* to, unsigned cutAt) {
    struct DirSec { uint32_t first[16] = {}; } media[2];
    auto chain = _files.at(norm(from));
    media[0].first[15] = chain->sector;
    auto cached = media[1];
    cached.first[0] = media[0].first[15];
    if(cutAt >= 1) media[1] = cached;
    cached = media[0]; cached.first[15] = 0;
    if(cutAt >= 2) media[0] = cached;
    if(media[1].first[0]) _files[norm(to)] = chain;
    if(!media[0].first[15]) _files.erase(norm(from));
  }
  bool failCreate = false, failRename = false;
 private:
  // FAT matches names case-insensitively (the device's SD card holds e.g. INDEX.HTM): resolve to an
  // existing entry's stored name when one matches ignoring case, else keep the name as given.
  // SdFat also collapses repeated '/' and drops trailing dots and spaces from each name ("/a.txt." opens
  // /a.txt); a name of only dots or spaces doesn't open at all.
  static std::string sdfatPath(const std::string& in) {
    std::string out; size_t i = 0;
    while (i < in.size()) {
      while (i < in.size() && in[i] == '/') i++;
      size_t j = in.find('/', i); if (j == std::string::npos) j = in.size();
      if (j > i) {
        std::string name = in.substr(i, j - i);
        while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
        if (name.empty()) return std::string("\001unopenable");
        out += "/" + name;
      }
      i = j;
    }
    if (out.empty()) out = "/";
    if (in.size() > 1 && in.back() == '/' && out != "/") out += "/";
    return out;
  }
  std::string norm(const char* p) const {
    std::string s = p ? p : ""; if (s.empty() || s[0] != '/') s = "/" + s;
    s = sdfatPath(s);
    auto same = [&](const std::string& k) { return k.size() == s.size() && strcasecmp(k.c_str(), s.c_str()) == 0; };
    if (_files.count(s) || _dirs.count(s)) return s;
    for (auto& f : _files) if (same(f.first)) return f.first;
    for (auto& d : _dirs) if (same(d)) return d;
    return s;
  }
  std::map<std::string, std::shared_ptr<HostFileData>> _files;
  std::set<std::string> _dirs;
};
inline SDClass SD;

class Dir {                                      // SDFS.openDir(): iterate a directory's entries
 public:
  Dir(const std::string& p = "/") : _path(p) { _e = SD.list(p); }
  bool next() { return ++_i < (int)_e.size(); }
  bool isDirectory() const { return _e[_i].isDir; }
  bool isFile() const { return !_e[_i].isDir; }
  String fileName() const { return String(_e[_i].name); }
  void rewind() { _i = -1; }
 private:
  std::string _path; std::vector<HostDirEntry> _e; int _i = -1;
};
namespace fs { struct FSInfo64 { uint64_t totalBytes = 0, usedBytes = 0; size_t blockSize = 512, pageSize = 0, maxOpenFiles = 0, maxPathLength = 0; }; }
using fs::FSInfo64;
constexpr uint32_t SD_SCK_MHZ(unsigned mhz) { return mhz * 1000000u; }
struct SDFSConfig {
  uint8_t cs;
  uint32_t hz;
  SDFSConfig(uint8_t pin, uint32_t speed) : cs(pin), hz(speed) {}
};
struct HostSDFS {
  SDFSConfig config{0, 0};
  bool (*onBegin)(SDFSConfig) = nullptr;
  void setConfig(SDFSConfig cfg) { config = cfg; }
  bool begin() { return onBegin && onBegin(config); }
  unsigned ends = 0;
  void end() { ++ends; }
  bool info64(FSInfo64& i) {                     // free space = hostSDSpace (unlimited: plenty)
    i.totalBytes = 16000000000ULL; i.usedBytes = hostSDSpace < 0 ? 1000000000ULL : i.totalBytes - (uint64_t)hostSDSpace; return true;
  }
  Dir openDir(const String& p) { std::string s = p.str(); if (s.empty() || s[0] != '/') s = "/" + s; return Dir(s); }
  bool rename(const char* a, const char* b) { return SD.rename(a, b); }
  bool rename(const String& a, const String& b) { return SD.rename(a.c_str(), b.c_str()); }
};
inline HostSDFS SDFS;                            // the firmware uses both names for the same card
inline std::vector<HostDirEntry> hostListDir(const std::string& path) { return SD.list(path); }
inline File hostOpenChild(const std::string& dir, const HostDirEntry& e) {
  std::string p = (dir == "/" ? "" : dir) + "/" + e.name; return e.isDir ? File::directory(p) : SD.open(p.c_str());
}
