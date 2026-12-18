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
struct HostHandle { bool dirDirty = false, contiguous = false; uint32_t volume = 0; };
struct HostCardHooks {
  virtual ~HostCardHooks() = default;
  // atEnd: SDFS FILE_WRITE (O_AT_END) seeks to the end on open; FatFile::open(O_RDWR) does not.
  virtual bool opened(HostFileData& d, HostHandle& h, bool created, bool atEnd, const std::string& path) = 0;
  virtual size_t write(HostFileData& d, HostHandle& h, uint64_t pos, const uint8_t* buf, size_t len, bool& ok) = 0;
  virtual int read(HostFileData& d, HostHandle& h, uint64_t pos, uint8_t* buf, size_t len) = 0;
  virtual bool seek(HostFileData& d, HostHandle& h, uint64_t from, uint64_t to) = 0;
  virtual bool sync(HostFileData& d, HostHandle& h) = 0;
  virtual bool remove(HostFileData& d) = 0;
  virtual bool rename(HostFileData& d, const std::string& to) = 0;
  virtual bool mkdir(const std::string& path) = 0;
  virtual bool exists(const std::string& path) = 0;     // FatVolume::exists: a path walk (reads, may evict)
  virtual bool rmdir(const std::string& path) = 0;
};
inline HostCardHooks* hostCard = nullptr;
File hostOpenChild(const std::string& dir, const HostDirEntry& e);

class File {
 public:
  File() {}
  template<class Client> size_t sendAll(Client& client){ return client.write(*this); }
  static File directory(const std::string& path) { File f; f._isDir = true; f._name = path; f._entries = hostListDir(path); return f; }
  File(std::shared_ptr<HostFileData> d, bool writable, std::string name)
    : _d(d), _writable(writable), _name(name), _pos(writable ? d->size : 0), _h(std::make_shared<HostHandle>()) {}
  HostHandle* handle() const { return _h.get(); }
  explicit operator bool() const { return (bool)_d || _isDir; }
  int read() { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
  int read(uint8_t* buf, size_t len) {
    if (hostReadFail) return -1;                    // a card read error, as SDFS reports it
    if (!_d || _pos >= _d->size) return 0;
    size_t n = std::min<uint64_t>(len, _d->size - _pos);
    for (uint64_t s = _pos / 512; s * 512 < _pos + n; s++) if (_d->badSectors.count(s)) return -1;
    ++_d->reads;
    if (_d->failRead && _d->reads == _d->failRead) return -1;
    if (_d->shortRead && n) n--;
    if (hostCard && n) { int r = hostCard->read(*_d, *_h, _pos, buf, n); if (r > 0) _pos += r; return r; }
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
    if (hostCard) {                                 // SdFat: a failed write returns 0 but keeps its progress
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
    if (hostCard && !hostCard->seek(*_d, *_h, _pos, pos)) return false;
    _pos = pos;
    return true;
  }
  uint32_t position() const { return (uint32_t)_pos; }
  uint32_t size() const { return _d ? (uint32_t)_d->size : 0; }     // 32-bit, as on the device
  int available() const { return _d && _pos < _d->size ? (int)std::min<uint64_t>(_d->size - _pos, 0x7fffffff) : 0; }
  String readString() { String s; int c; while((c = read()) >= 0) s += (char)c; return s; }   // Stream::readString
  void flush() {}
  bool sync() {
    if (!_d) return false;
    _d->syncs++;
    if (_d->failSync || (failSyncAt >= 0 && failSyncAt-- == 0)) return false;
    return !hostCard || hostCard->sync(*_d, *_h);
  }
  void close() {                                    // SdFat close() is sync(), even on a read handle
    if (hostCard && _d) hostCard->sync(*_d, *_h);
    _d.reset(); _isDir = false;
  }
  const char* name() const { size_t s = _name.rfind('/'); return s == std::string::npos ? _name.c_str() : _name.c_str() + s + 1; }
  bool isDirectory() const { return _isDir; }
  File openNextFile() { return _next < _entries.size() ? hostOpenChild(_name, _entries[_next++]) : File(); }
  void rewindDirectory() { _next = 0; _entries = hostListDir(_name); }
  // Arduino Stream search helpers (no timeouts on a file)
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
  uint32_t fileSector() const { return _d && _d->size ? _d->sector : 0; }
  void restorePosition(uint32_t pos) { _pos = pos; }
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
  unsigned opens = 0;
  void (*onOpen)() = nullptr;
  // atEnd = false is FatFile::open(O_RDWR): no O_AT_END seek (only the HostSdCard model can tell).
  File open(const char* path, int mode = FILE_READ, bool atEnd = true) {
    if(onOpen){ auto callback = onOpen; onOpen = nullptr; callback(); }
    ++opens;
    std::string p = norm(path);
    if (isDir(p)) {
      if (mode == FILE_WRITE || (hostCard && !hostCard->exists(p))) return File();
      return File::directory(p);
    }
    auto it = _files.find(p);
    if (mode == FILE_WRITE && it != _files.end() && it->second->readOnly) return File();
    bool created = it == _files.end();
    if (created) {
      if (hostCard && mode != FILE_WRITE) hostCard->exists(p);   // the failed lookup still reads the card
      if (mode != FILE_WRITE || failCreate) return File();
      it = _files.emplace(p, std::make_shared<HostFileData>()).first;
    }
    File f(it->second, mode == FILE_WRITE, p);
    if (hostCard && !hostCard->opened(*it->second, *f.handle(), created, mode == FILE_WRITE && atEnd, p)) {
      if (created) _files.erase(it);
      return File();
    }
    return f;
  }
  File open(const String& path, int mode = FILE_READ) { return open(path.c_str(), mode); }
  bool exists(const char* path) {
    std::string p = norm(path); bool known = _files.count(p) || _dirs.count(p);
    if (hostCard) return hostCard->exists(p) && (known || p == "/");
    return known;
  }
  bool exists(const String& path) { return exists(path.c_str()); }
  bool mkdir(const char* path) {
    std::string p = norm(path);
    if (hostCard && (isDir(p) || _files.count(p) || !hostCard->mkdir(p))) return false;
    _dirs.insert(p); return true;
  }
  bool rmdir(const char* path) {
    std::string p = norm(path);
    if (hostCard && (!_dirs.count(p) || !list(p).empty() || !hostCard->rmdir(p))) return false;
    return _dirs.erase(p) > 0;
  }
  bool rmdir(const String& path) { return rmdir(path.c_str()); }
  bool isDir(const std::string& p) {
    if (p == "/" || _dirs.count(p)) return true;
    std::string pre = p + "/"; for (auto& f : _files) if (f.first.rfind(pre, 0) == 0) return true; return false;
  }
  std::vector<HostDirEntry> list(const std::string& dir) {
    std::string pre = dir == "/" ? "/" : dir + "/"; std::map<std::string, bool> seen;
    for (auto& f : _files) if (f.first.rfind(pre, 0) == 0) { std::string rest = f.first.substr(pre.size()); size_t s = rest.find('/');
      if (s == std::string::npos) seen[rest] = seen.count(rest) ? seen[rest] : false; else seen[rest.substr(0, s)] = true; }
    for (auto& d : _dirs) if (d.rfind(pre, 0) == 0 && d.size() > pre.size()) { std::string rest = d.substr(pre.size());
      if (rest.find('/') == std::string::npos) seen[rest] = true; }
    std::vector<HostDirEntry> v; for (auto& kv : seen) v.push_back({kv.first, kv.second}); return v;
  }
  bool mkdir(const String& path) { return mkdir(path.c_str()); }
  bool remove(const char* path) {
    auto it = _files.find(norm(path));
    if (hostCard && it != _files.end() && !hostCard->remove(*it->second)) return false;
    return it != _files.end() && (_files.erase(it), true);
  }
  bool remove(const String& path) { return remove(path.c_str()); }
  bool rename(const char* from, const char* to) {
    if (failRename) return false;
    auto it = _files.find(norm(from)); if (it == _files.end()) return false;
    std::string target = norm(to);
    if (hostCard && (_files.count(target) || isDir(target) || !hostCard->rename(*it->second, target))) return false;
    auto d = it->second; _files.erase(it); _files[target] = d; return true;
  }
  void removePrefix(const char* prefix) {
    for (auto it = _files.begin(); it != _files.end();) it = it->first.rfind(prefix, 0) == 0 ? _files.erase(it) : std::next(it);
  }
  uint32_t clusterBytes = 32768;
  uint32_t clusterSize() const { return clusterBytes; }
  // test helpers
  std::shared_ptr<HostFileData> data(const char* path) { auto it = _files.find(norm(path)); return it == _files.end() ? nullptr : it->second; }
  std::shared_ptr<HostFileData> create(const char* path) { return _files[norm(path)] = std::make_shared<HostFileData>(); }
  void reset() { cutBytes = failSyncAt = -1; _files.clear(); _dirs.clear(); failCreate = failRename = false; hostSDSpace = -1; }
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