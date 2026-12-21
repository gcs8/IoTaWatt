// SdFat-faithful card model for host tests (T3a). Opt in per test:
//
//   HostSdCard card;               // formats an empty FAT32-like card, mounts it, installs the SD hooks
//   ...production code through SD / SDFS / FatFile...
//   card.counts.dir                // directory-sector device writes so far
//   card.powerCut();               // lose RAM (the sector cache and open handles), remount from durable sectors
//
// Without a HostSdCard the plain byte store in host_fs.h is unchanged, so existing suites and their
// short-write and power-cut hooks (cutBytes, failSyncAt, hostSDSpace) keep working; those hooks also
// still apply on top of this model.
//
// Modeled on ESP8266SdFat as built for the ESP8266 (core 3.1.2, framework libraries/ESP8266SdFat), and
// checked against it: test/test_sdfat_diff compiles those sources on the host and runs the same
// operations through both, comparing results and the ordered device operation/sector trace.
//  - Each open FatFile holds its own size, first cluster, position and cluster cursor, loaded from the
//    directory entry as the cache shows it when it opens (FatFile.cpp:510-590). Its size and first
//    cluster reach the entry only through its own sync() (:1197-1236). Another handle, or a reopen after
//    a failed close, sees what the entry says, not what a writer holds in RAM.
//  - One 512 B sector cache shared by data, directory and FAT sectors (USE_SEPARATE_FAT_CACHE is 0 off
//    ARM). Preparing any other sector writes a dirty cached sector first (FsCache::prepare/sync). A FAT
//    sector is written twice (both FAT copies, CACHE_STATUS_MIRROR_FAT).
//  - FatFile::write (FatFile.cpp:1332-1478): partial sectors go through the cache and are written when
//    the sector fills; whole aligned sectors bypass it (multi-sector when >= 2 sectors). A new sector at
//    EOF is reserved without a read, so its tail keeps whatever the cache held before (as on the device).
//    After the copy: growth marks the directory entry dirty; so does ANY write while FsDateTime::callback
//    is set (:1463-1470). FatFile::read (:726-863) and seekSet (:1132-1195) step the same cluster cursor,
//    reading the FAT at each cluster boundary unless the handle is contiguous.
//  - USE_FAT_FILE_FLAG_CONTIGUOUS is 1: addCluster() dirties the entry only once allocation succeeds, and a
//    handle that allocated a file's first cluster, and every later one next to the previous, steps
//    clusters without the FAT. Reopening clears the flag.
//  - Path walks (open, SD.exists, remove, rename, mkdir, rmdir, directory opens) search each directory's
//    entries as the cache and the card show them, up to the name or the first never-used entry
//    (FatFileLFN.cpp:287-345), syncing as each intermediate directory closes. A refused call still walks.
//  - Create: the new entry is dirtied in the cache, not written (FatFileLFN.cpp:395-455). Remove: free
//    the chain, mark the entry deleted, cacheSync. Rename (FatFile.cpp:905-1012): create the new entry,
//    then delete the old one; across two directory sectors that is two device writes, and a cut between
//    them leaves two names for one chain. mkdir (:346-412) writes the entry, syncs it, then '.' and '..'.
//  - Names that do not fit 8.3 (one case per part) take LFN slots before the short entry, filled from
//    the short entry downwards (createLFN, FatFileLFN.cpp:111-146).
// Simplifications (documented, not hidden): one cluster per directory (growing one is a hard failure);
// renaming a directory is a hard failure; no FSInfo sector; entries hold a name id, not 8.3 bytes, so
// directory sector contents differ from a real card (their positions do not); a long name whose short
// alias collides with an existing one skips makeUniqueSfn()'s extra scan; no access-date updates on
// read; directory listing (openNextFile, SDFS.openDir) is served from the byte store without sector
// reads. fs::File only syncs on destruction with implicitClose set (FatFile never does, as
// DESTRUCTOR_CLOSES_FILE is 0): a destructor write would land after a thrown PowerCut. Sector writes are
// atomic, and a multi-sector write is a run of them: tearing belongs to T3b (real SdFat over an image).
// The byte store (SD.data()) mirrors the writes of this mount's handles; each mount rebuilds it.
//
// Faults: readOnly (every device write is rejected, as a card at end of life does), failWriteAfter
// (one device write fails), cutAfterWrites (PowerCut thrown before a device write), cluster exhaustion
// (ENOSPC), crashAt(k) after startJournal() (remount from any durable prefix of the device writes).
// A rejected write leaves its dirty sector in the single cache, so anything that needs another sector,
// SD.exists() and open() included, fails until a write succeeds or the card is remounted (#66).
// Cards: replaceCard() swaps the media under the running firmware. Nothing is remounted, so the cache,
// the allocation cursor and every open handle still describe the old card, as SdFat's RAM does.
// remount() is a runtime FatVolume::begin(): the cache is dropped unwritten, and handles opened before
// it stay live with their old coordinates, writing wherever those now point (begin() does not touch a
// FatFile). powerCut() is a reboot: no handle survives it, and using one is a hard test failure, not an
// I/O error. counts.crossVolume counts device writes of content from another volume: a dirty cached
// sector, or a handle's data or entry, landing on a card other than the one it came from.
// A path resolved from multiple volumes has no safe destination: volume 0 counts on either card.
// counts.reads counts device sector reads; trace records every device operation in order.
#pragma once
#include "SD.h"
#include <array>
#include <map>
#include <set>
#include <strings.h>

inline void hostStamp() {}                       // stands in for SDFS::dateTimeCB (SDFS::begin installs it)

class HostSdCard : public HostCardHooks {
 public:
  using Sector = std::array<uint8_t, 512>;
  enum Kind : uint8_t { Data, Dir, Fat };
  struct Media {                                 // the card itself: survives power cuts and remounts
    std::map<uint32_t, Sector> sectors;
    uint32_t id = 0;                             // volume serial number
  };
  struct Write { uint32_t sector; Kind kind; Sector bytes; };
  struct Op { char kind; uint32_t sector; };     // 'R' read, 'W' write, 'X' write refused by the card
  struct Counts {
    unsigned data = 0, dir = 0, fat = 0, rejected = 0, crossVolume = 0;
    unsigned reads = 0;                          // device sector reads (cache fills and direct reads)
    unsigned total() const { return data + dir + fat; }
  };
  Counts counts;
  bool readOnly = false;
  int failWriteAfter = -1;                       // the device write after N more successes fails, once
  int cutAfterWrites = -1;                       // PowerCut before the device write after N more
  std::vector<Write> journal;                    // device writes since startJournal()
  std::vector<Op> trace;                         // every device operation, in order

  explicit HostSdCard(uint32_t clusters = 4096) : _clusters(clusters) {
    _spc = SD.clusterBytes / 512;
    _fatSectors = ((clusters + 2) * 4 + 511) / 512;
    _media = blank();
    if (!mount()) hardFail("initial mount failed");
  }
  ~HostSdCard() override { if (hostCard == this) hostCard = nullptr; FsDateTime::callback = nullptr; }
  HostSdCard(const HostSdCard&) = delete;
  HostSdCard& operator=(const HostSdCard&) = delete;

  uint32_t volumeId() const { return _media->id; }
  uint32_t clusterBytes() const { return _spc * 512; }
  uint32_t reservedSectors() const { return Reserved; }
  uint32_t fatSectors() const { return _fatSectors; }
  // Directory-sector device writes that landed in the directory at path.
  unsigned dirWritesIn(const std::string& dir) const {
    Found f; if (!resolve(dir, &f) || f.type != DirEntry) return 0;
    unsigned n = 0; uint32_t s0 = clusterStart(f.first);
    for (auto& kv : _sectorWrites) if (kv.first >= s0 && kv.first < s0 + _spc) n += kv.second;
    return n;
  }
  // The directory sector holding a file's (short) entry: lets a test check which names share it.
  uint32_t entrySectorOf(const std::string& path) const {
    Found f; return path != "/" && resolve(path, &f) ? entrySector(f.dir, f.index) : 0;
  }
  uint32_t modified(const std::string& path) const {
    Found f; if (!resolve(path, &f) || f.type != FileEntry) return 0;
    return get32(logical(entrySector(f.dir, f.index)).data() + (f.index % 16) * 32 + 16);
  }
  std::shared_ptr<Media> swapOnWrite;
  bool failCID = false, missWriteCID = false;
  unsigned cidReads = 0;
  bool readCID(uint32_t* id) override {
    ++cidReads;
    if (failCID) return false;
    *id = volumeId(); return true;
  }
  bool probeRead() override { Sector sector; return deviceRead(0,sector); }
  void discardCache() override { _cache = {}; }
  bool dirty() const { return _cache.status & DIRTY; }

  void startJournal() { _snapshot = _media->sectors; journal.clear(); _journaling = true; }
  // Power fails: RAM (cache, FAT allocation cursor, handles) is gone; the card keeps what reached it.
  void powerCut() { sectorGuard = nullptr; closeGuard = nullptr; _epoch++; if (!remount()) hardFail("reboot mount failed"); }
  // Remount the card as it was after the first k device writes since startJournal().
  void crashAt(size_t k) {
    _media->sectors = _snapshot;
    for (size_t i = 0; i < k && i < journal.size(); i++) _media->sectors[journal[i].sector] = journal[i].bytes;
    powerCut();
  }
  // Swap the card under the running firmware without remounting (see the header).
  std::shared_ptr<Media> replaceCard(std::shared_ptr<Media> next = nullptr) {
    auto old = _media; _media = next ? next : blank(); _journaling = false; return old;
  }
  // Runtime FatVolume::begin(): handles opened before it stay live (see the header).
  bool remount() { invalidate(); return mount(); }

  // Logical (cache-coherent) content check against the byte store, for every file the directory tree
  // shows, over the bytes its entry publishes: model self-test.
  bool consistent() {
    bool ok = true;
    walkTree(Root, "", [&](const std::string& path, const Found& f) {
      auto d = SD.data(path.c_str()); if (!d) { ok = false; return; }
      std::vector<uint32_t> chain = chainOf(f.first);
      uint64_t n = std::min<uint64_t>(f.size, d->size);
      for (uint64_t p = 0; p < n && ok; p += 512) {
        uint32_t ci = p / clusterBytes(); if (ci >= chain.size()) { ok = false; return; }
        Sector s = logical(clusterStart(chain[ci]) + (p % clusterBytes()) / 512), want{};
        size_t k = std::min<uint64_t>(512, n - p);
        d->readAt(p, want.data(), k);
        if (memcmp(s.data(), want.data(), k)) ok = false;
      }
    });
    return ok;
  }

  // ---- HostCardHooks ----
  bool open(HostHandle& h, const std::string& path, int oflag, bool& created, HostHandle* parent = nullptr) override {
    h = HostHandle{}; h.card = true; h.volume = _media->id; h.epoch = _epoch;
    created = false;
    bool write = (oflag & 3) == HOST_O_WRONLY || (oflag & 3) == HOST_O_RDWR;
    std::vector<std::string> parts;
    if (!split(path, &parts)) return false;      // parsePathName() refuses it: no I/O
    if (parts.empty()) { h.dir = true; h.first = Root; return true; }   // openRoot(): no I/O, any flags
    if (parent) { live(*parent); h.volume = parent->volume; }
    uint32_t dir = parent ? parent->first : Root;
    Search s;
    int rc;
    for (size_t i = 0; ; i++) {
      s = Search{};
      rc = find(dir, parts[i], s, i == 0 ? parent : nullptr);
      if (rc < 0) return false;
      // Keep the source of every component, even when the next cache fill is local.
      if (!parent && !i) h.volume = s.volume;
      else if (h.volume != s.volume) h.volume = 0;
      if (i + 1 == parts.size()) break;
      if (!rc) return false;
      cacheSync();                              // close the intermediate, result unchecked
      if (s.type != DirEntry) return false;
      dir = s.first;
    }
    if (rc == 1) {
      if (oflag & HOST_O_EXCL) return false;
      if (write && s.type == DirEntry) return false;
      h.dir = s.type == DirEntry; h.dirCluster = dir; h.index = s.index; h.lfn = s.lfn;
      h.first = s.first; h.size = h.dir ? 0 : s.size;
    } else {
      if (!(oflag & HOST_O_CREAT) || !write) return false;
      if (!create(dir, parts.back(), s, &h.index, &h.lfn)) return false;
      touch(h);
      h.dirCluster = dir; created = true;
    }
    h.writable = write;
    if ((oflag & HOST_O_AT_END) && !seek(h, 0, h.size)) return false;
    return true;
  }
  size_t write(HostFileData& d, HostHandle& h, uint64_t pos, const uint8_t* src, size_t len, bool& ok) override {
    ok = false;
    live(h); if (!h.writable || h.dir) return 0;
    reposition(h, pos);
    size_t done = 0;
    while (done < len) {
      uint32_t soc = (h.pos % clusterBytes()) / 512, off = h.pos % 512;
      if (!soc && !off) {                        // start of a cluster
        if (h.cur) {
          int fg = 1;
          if (h.contiguous && h.size > h.pos) h.cur++;
          else if ((fg = fatGet(h.cur, &h.cur)) < 0) return done;
          if (!fg && !addCluster(h)) return done;
        } else if (!h.first) {
          if (!addCluster(h)) return done;
          h.first = h.cur;
        } else h.cur = h.first;
      }
      uint32_t sector = clusterStart(h.cur) + soc;
      size_t left = len - done, n;
      if (off || left < 512) {
        n = std::min<size_t>(512 - off, left);
        uint8_t* b = prepare(sector, !off && h.pos >= h.size ? RESERVE : FOR_WRITE); if (!b) return done;
        memcpy(b + off, src + done, n); touch(h);
        d.writeAt(h.pos, src + done, n);         // the bytes are in the cache even if the flush fails
        if (off + n == 512 && !cacheSync()) return done;
      } else {
        uint32_t ns = left >= 1024 ? std::min<uint32_t>(left / 512, _spc - soc) : 1;
        if (_cache.sector >= sector && _cache.sector < sector + ns) invalidate();
        for (uint32_t i = 0; i < ns; i++) {      // a failed multi-sector write may have landed a prefix
          if (!device(sector + i, src + done + 512 * i, h.volume)) return done;
          d.writeAt(h.pos + 512 * i, src + done + 512 * i, 512);
        }
        n = 512 * ns;
      }
      h.pos += n; done += n;
    }
    if (h.pos > h.size) { h.size = h.pos; h.dirDirty = true; d.size = std::max<uint64_t>(d.size, h.size); }
    else if (FsDateTime::callback) h.dirDirty = true;
    ok = true;
    return len;
  }
  int read(HostHandle& h, uint64_t pos, uint8_t* dst, size_t len) override {
    live(h); if (h.dir) return -1;
    reposition(h, pos);
    if (h.pos >= h.size) return 0;
    len = std::min<uint64_t>(len, h.size - h.pos);
    size_t done = 0;
    while (done < len) {
      uint32_t soc = (h.pos % clusterBytes()) / 512, off = h.pos % 512;
      if (!soc && !off) {
        if (!h.pos) h.cur = h.first;
        else if (h.contiguous) h.cur++;
        else if (fatGet(h.cur, &h.cur) <= 0) return -1;
      }
      uint32_t sector = clusterStart(h.cur) + soc;
      size_t left = len - done, n;
      if (off || left < 512 || sector == _cache.sector) {
        n = std::min<size_t>(512 - off, left);
        uint8_t* b = prepare(sector, FOR_READ); if (!b) return -1;
        memcpy(dst + done, b + off, n);
      } else {                                   // cacheSafeRead: the device, after syncing an overlap
        uint32_t ns = left >= 1024 ? std::min<uint32_t>(left / 512, _spc - soc) : 1;
        if (_cache.sector >= sector && _cache.sector < sector + ns && !cacheSync()) return -1;
        for (uint32_t i = 0; i < ns; i++) { Sector s; if (!deviceRead(sector + i, s)) return -1; memcpy(dst + done + 512 * i, s.data(), 512); }
        n = 512 * ns;
      }
      h.pos += n; done += n;
    }
    return (int)done;
  }
  bool seek(HostHandle& h, uint64_t from, uint64_t to) override {
    live(h);
    reposition(h, from);
    if (to == h.pos) return true;
    if (!to) { h.cur = 0; h.pos = 0; return true; }
    if (!h.dir && to > h.size) return false;
    uint32_t saved = h.cur, nNew = (to - 1) / clusterBytes();
    if (h.contiguous) { h.cur = h.first + nNew; h.pos = to; return true; }
    uint32_t nCur = (h.pos - 1) / clusterBytes();
    if (nNew < nCur || !h.pos) h.cur = h.first; else nNew -= nCur;
    while (nNew--) if (fatGet(h.cur, &h.cur) <= 0) { h.cur = saved; return false; }
    h.pos = to;
    return true;
  }
  bool sync(HostHandle& h) override {
    live(h);
    if (h.dirDirty) {
      uint8_t* b = prepare(entrySector(h.dirCluster, h.index), FOR_WRITE); if (!b) return false;
      uint8_t* e = b + (h.index % 16) * 32;
      if (e[0] == Deleted) return false;         // deleted by another handle (an empty slot is rewritten)
      if (!h.dir) put32(e + 12, (uint32_t)h.size);
      put32(e + 8, h.first);
      if (FsDateTime::callback) put32(e + 16, ++_clock);
      touch(h);
      h.dirDirty = false;
    }
    return cacheSync();
  }
  uint32_t firstSector(const HostHandle& h) override { return h.first ? clusterStart(h.first) : 0; }
  uint32_t cursor(HostHandle& h, uint64_t pos) override { live(h); reposition(h, pos); return h.cur; }
  // FatFile::fsetpos sets m_curPosition and m_curCluster as saved: a cursor a failed read stepped is undone.
  void setCursor(HostHandle& h, uint64_t pos, uint32_t cluster) override { live(h); h.pos = pos; h.cur = cluster; }
  // FatVolume::remove (FatVolume.h:159-162): open O_WRONLY (a walk; directories refuse), then remove().
  bool remove(const std::string& path) override {
    HostHandle h; bool created;
    return open(h, path, HOST_O_WRONLY, created) && unlink(h);
  }
  // FatVolume::rename (FatVolume.h:178-181) then FatFile::rename (FatFile.cpp:905-1012).
  bool rename(const std::string& from, const std::string& to) override {
    HostHandle h, n; bool created;
    if (!open(h, from, HOST_O_RDONLY, created)) return false;
    if (h.dir) { if (!h.dirCluster) return false; hardFail("renaming a directory is not modeled"); }
    cacheSync();                                 // sync(): the entry is clean; the result is not checked
    uint8_t* b = prepare(entrySector(h.dirCluster, h.index), FOR_READ); if (!b) return false;
    uint8_t old[32]; memcpy(old, b + (h.index % 16) * 32, 32);
    if (!open(n, to, HOST_O_CREAT | HOST_O_EXCL | HOST_O_WRONLY, created)) return false;
    b = prepare(entrySector(n.dirCluster, n.index), FOR_WRITE); if (!b) return false;
    memcpy(b + (n.index % 16) * 32 + 8, old + 8, 24);    // all but the type and name
    h.first = 0; h.writable = true;              // the old entry goes, without its chain
    if (!unlink(h)) return false;
    return cacheSync();
  }
  // FatVolume::mkdir(path, pFlag = true) -> FatFile::mkdir (FatFile.cpp:304-412).
  bool mkdir(const std::string& path) override {
    std::vector<std::string> parts;
    if (!split(path, &parts) || parts.empty()) return false;
    uint32_t dir = Root;
    for (size_t i = 0; i + 1 < parts.size(); i++) {
      Search s; int rc = find(dir, parts[i], s);
      if (rc < 0) return false;
      if (rc == 0) { if (!makeDir(dir, parts[i], &dir)) return false; }
      else if (s.type != DirEntry) { cacheSync(); return false; }  // opened and closed, but not a directory
      else dir = s.first;
      cacheSync();                               // close() of the intermediate directory
    }
    uint32_t made;
    return makeDir(dir, parts.back(), &made);
  }
  // FatVolume::exists (FatVolume.h:84-87) is FatFile::open(O_RDONLY): the path walk.
  bool exists(const std::string& path) override {
    HostHandle h; bool created;
    return open(h, path, HOST_O_RDONLY, created);
  }
  // FatVolume::rmdir (FatVolume.h:191-194) -> FatFile::rmdir (FatFile.cpp:1015-1055): open, check empty
  // up to the first never-used entry, then remove() as a file (free the chain, delete the entry).
  bool rmdir(const std::string& path) override {
    HostHandle h; bool created;
    if (!open(h, path, HOST_O_RDONLY, created)) return false;
    if (!h.dir || !h.dirCluster) return false;   // a file, or the root
    uint8_t* b = nullptr;
    for (uint32_t i = 0;; i++) {                 // readDirCache(true): reads at each sector start
      if (i == _spc * 16) { if (fatGet(h.first) < 0) return false; break; }
      if (i % 16 == 0 && !(b = prepare(entrySector(h.first, i), FOR_READ))) return false;
      uint8_t st = b[(i % 16) * 32];
      if (!st) break;
      if (st == FileEntry || st == DirEntry) return false;
    }
    h.writable = true;
    if (!unlink(h)) return false;
    _dirClusters.erase(h.first);
    return true;
  }

 private:
  static constexpr uint8_t DIRTY = 1, MIRROR = 2, NO_READ = 4;
  static constexpr uint8_t FOR_READ = 0, FOR_WRITE = DIRTY, RESERVE = DIRTY | NO_READ;
  static constexpr uint8_t FileEntry = 'F', DirEntry = 'D', LfnEntry = 'L', Dot = '.', Deleted = 0xE5;
  static constexpr uint32_t Reserved = 32, EOC = 0x0FFFFFFF, Root = 2;
  // A directory entry as found: in directory `dir` (a cluster) at `index`, after `lfn` LFN slots.
  struct Found { uint32_t dir = Root, index = 0, first = 0, size = 0; uint8_t lfn = 0, type = 0; };
  // FatFileLFN::open's search state: where free slots begin, and where the search stopped.
  struct Search : Found {
    uint32_t curIndex = 0, freeIndex = 0, freeFound = 0;
    bool atFree = false;
    uint32_t volume = 0;
  };
  struct Cache { uint32_t sector = UINT32_MAX; Sector buf{}; uint8_t status = 0; uint32_t volume = 0; } _cache;

  uint32_t _clusters, _spc, _fatSectors, _clock = 0, _allocStart = 1, _epoch = 0;
  static inline uint32_t _nextId = 0x1D0A0000;
  std::shared_ptr<Media> _media;
  std::map<uint32_t, Sector> _snapshot;
  bool _journaling = false;
  std::set<uint32_t> _dirClusters;
  std::map<uint32_t, unsigned> _sectorWrites;      // directory sectors only
  std::vector<std::string> _names;                 // entry name storage: interned, so ids are stable bytes

  [[noreturn]] static void hardFail(const char* why) {
    fprintf(stderr, "HostSdCard: %s\n", why);
    abort();
  }
  void live(const HostHandle& h) const {
    if (h.epoch != _epoch) hardFail("a handle opened before powerCut() was used: the firmware rebooted");
  }
  static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
  static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
  uint32_t dataStart() const { return Reserved + 2 * _fatSectors; }
  uint32_t clusterStart(uint32_t c) const { return dataStart() + (c - 2) * _spc; }
  uint32_t entrySector(uint32_t dirCluster, uint32_t index) const { return clusterStart(dirCluster) + index / 16; }
  Kind kindOf(uint32_t s) const {
    if (s < dataStart()) return Fat;
    return _dirClusters.count((s - dataStart()) / _spc + 2) ? Dir : Data;
  }
  std::shared_ptr<Media> blank() {
    auto m = std::make_shared<Media>(); m->id = ++_nextId;
    Sector fat{}; put32(fat.data(), 0x0FFFFFF8); put32(fat.data() + 4, EOC); put32(fat.data() + 8, EOC);  // root = 2
    m->sectors[Reserved] = fat; m->sectors[Reserved + _fatSectors] = fat;
    return m;
  }
  Sector logical(uint32_t s) const {
    if (_cache.sector == s) return _cache.buf;
    auto it = _media->sectors.find(s); return it == _media->sectors.end() ? Sector{} : it->second;
  }
  bool deviceRead(uint32_t s, Sector& dest) {
    if (sectorGuard && !sectorGuard(false)) return false;
    counts.reads++; trace.push_back({'R', s});
    auto it = _media->sectors.find(s); dest = it == _media->sectors.end() ? Sector{} : it->second;
    return true;
  }
  // The device boundary. volume: where the content came from; another card's content is counted.
  bool device(uint32_t s, const uint8_t* src, uint32_t volume) {
    if (swapOnWrite) replaceCard(std::move(swapOnWrite));
    if (missWriteCID) { missWriteCID = false; failCID = true; }
    if (sectorGuard && !sectorGuard(true)) return false;
    if (cutAfterWrites == 0) { cutAfterWrites = -1; throw PowerCut{}; }
    if (readOnly || failWriteAfter == 0) {
      failWriteAfter = -1; counts.rejected++; trace.push_back({'X', s});
      if(sectorGuard && rejected) rejected();
      return false;
    }
    if (failWriteAfter > 0) failWriteAfter--;
    if (cutAfterWrites > 0) cutAfterWrites--;
    Sector& d = _media->sectors[s]; memcpy(d.data(), src, 512);
    Kind k = kindOf(s);
    (k == Dir ? counts.dir : k == Fat ? counts.fat : counts.data)++;
    if (volume != _media->id) counts.crossVolume++;
    if (k == Dir) _sectorWrites[s]++;
    trace.push_back({'W', s});
    if (_journaling) journal.push_back({s, k, d});
    return true;
  }
  void invalidate() { _cache.sector = UINT32_MAX; _cache.status = 0; }
  void touch(const HostHandle& h) { if (h.volume != _media->id) _cache.volume = h.volume; }
  bool cacheSync() {
    if (_cache.status & DIRTY) {
      if (!device(_cache.sector, _cache.buf.data(), _cache.volume)) return false;
      if ((_cache.status & MIRROR) && !device(_cache.sector + _fatSectors, _cache.buf.data(), _cache.volume)) return false;
      _cache.status &= ~DIRTY;
    }
    return true;
  }
  uint8_t* prepare(uint32_t s, uint8_t opt) {
    if (_cache.sector != s) {
      if (!cacheSync()) return nullptr;
      if (!(opt & NO_READ) && !deviceRead(s, _cache.buf)) return nullptr;
      _cache.status = 0; _cache.sector = s; _cache.volume = _media->id;
    }
    _cache.status |= opt & (DIRTY | MIRROR);
    return _cache.buf.data();
  }
  // FatPartition::fatGet (FatPartition.cpp:157-222): -1 error, 0 end of chain, 1 next cluster in *v.
  int fatGet(uint32_t c, uint32_t* v = nullptr) {
    if (c < 2 || c > _clusters + 1) return -1;
    uint8_t* b = prepare(Reserved + c / 128, FOR_READ | MIRROR); if (!b) return -1;
    uint32_t x = get32(b + (c % 128) * 4);
    if (x > _clusters + 1) return 0;
    if (v) *v = x;
    return 1;
  }
  bool fatPut(uint32_t c, uint32_t v) {
    if (c < 2 || c > _clusters + 1) return false;
    uint8_t* b = prepare(Reserved + c / 128, FOR_WRITE | MIRROR); if (!b) return false;
    put32(b + (c % 128) * 4, v); return true;
  }
  bool allocate(uint32_t current, uint32_t* next) {
    uint32_t find, last = _clusters + 1; bool setStart;
    if (_allocStart < current) { find = current; setStart = false; } else { find = _allocStart; setStart = true; }
    for (;;) {
      if (++find > last) { if (setStart) return false; find = _allocStart; setStart = true; continue; }
      if (find == current) return false;
      uint32_t f; int fg = fatGet(find, &f); if (fg < 0) return false;
      if (fg && f == 0) break;
    }
    if (setStart) _allocStart = find;
    if (!fatPut(find, EOC) || (current && !fatPut(current, find))) return false;
    *next = find; return true;
  }
  // FatFile::addCluster (FatFile.cpp:30-51) with USE_FAT_FILE_FLAG_CONTIGUOUS 1.
  bool addCluster(HostHandle& h) {
    uint32_t cc = h.cur, next;
    if (!allocate(cc, &next)) return false;
    h.cur = next;
    if (!cc) h.contiguous = true; else if (next != cc + 1) h.contiguous = false;
    h.dirDirty = true;
    return true;
  }
  bool freeChain(uint32_t c) {
    for (;;) {
      uint32_t next = 0; int fg = fatGet(c, &next); if (fg < 0 || !fatPut(c, 0)) return false;
      if (c < _allocStart) _allocStart = c - 1;
      if (!fg) return true;
      c = next;
    }
  }
  // The chain from a first cluster as the cache and card show it (no device I/O, no cost).
  std::vector<uint32_t> chainOf(uint32_t c) const {
    std::vector<uint32_t> chain;
    while (c >= 2 && c <= _clusters + 1 && chain.size() <= _clusters) {
      chain.push_back(c);
      c = get32(logical(Reserved + c / 128).data() + (c % 128) * 4);
    }
    return chain;
  }
  // The shim's position restores (a File copy, or fgetpos, at a position the handle is not at) move a
  // handle without I/O: put its cursor where SdFat's would be (the cluster holding byte pos - 1), from the
  // chain as the cache shows it. fsetpos() restores the saved cursor itself (setCursor).
  void reposition(HostHandle& h, uint64_t pos) {
    if (pos == h.pos) return;
    h.pos = pos;
    if (!pos) { h.cur = 0; return; }
    uint32_t n = (pos - 1) / clusterBytes();
    if (h.contiguous) { h.cur = h.first + n; return; }
    std::vector<uint32_t> chain = chainOf(h.first);
    h.cur = n < chain.size() ? chain[n] : (chain.empty() ? 0 : chain.back());
  }
  static bool sfnPart(const std::string& s, size_t max) {
    if (s.empty() || s.size() > max) return false;
    bool lower = false, upper = false;
    for (char ch : s) {
      if (islower((unsigned char)ch)) lower = true; else if (isupper((unsigned char)ch)) upper = true;
      else if (!isdigit((unsigned char)ch) && !strchr("_-~!#$%&'(){}^@`", ch)) return false;
    }
    return !(lower && upper);
  }
  static unsigned slotsFor(const std::string& name) {
    size_t dot = name.rfind('.');
    bool sfn = dot == std::string::npos ? sfnPart(name, 8)
             : name.find('.') == dot && sfnPart(name.substr(0, dot), 8) && (dot + 1 == name.size() || sfnPart(name.substr(dot + 1), 3));
    return sfn ? 1 : 1 + (name.size() + 12) / 13;
  }
  // parsePathName (FatFileLFN.cpp:471-519): the components; false (no I/O) if one is unusable.
  static bool split(const std::string& path, std::vector<std::string>* parts) {
    size_t i = 0;
    while (i < path.size()) {
      while (i < path.size() && path[i] == '/') i++;
      size_t j = path.find('/', i); if (j == std::string::npos) j = path.size();
      if (j > i) {
        std::string name = path.substr(i, j - i);
        for (char ch : name) if ((unsigned char)ch < 0x20 || strchr("\"*:<>?\\|", ch)) return false;
        parts->push_back(name);
      }
      i = j;
    }
    return true;
  }
  uint32_t nameId(const std::string& n) { _names.push_back(n); return (uint32_t)_names.size() - 1; }
  bool named(const uint8_t* e, const std::string& name) const {
    uint32_t id = get32(e + 4);
    return id < _names.size() && strcasecmp(_names[id].c_str(), name.c_str()) == 0;
  }
  // 8.3 apart from case: a short-name compare can match it (no FNAME_FLAG_LOST_CHARS).
  static bool fits83(const std::string& name) {
    std::string up = name; for (char& ch : up) ch = toupper((unsigned char)ch);
    return slotsFor(up) == 1;
  }
  // FatFile::cmpName (FatFileLFN.cpp:73-109): read the LFN slots before index back through the cache,
  // comparing 13 characters each, case-insensitively, until one differs.
  bool cmpName(uint32_t dir, uint32_t index, const std::string& name, uint8_t lfnOrd, uint32_t owner) {
    const std::string& have = _names[owner];
    for (unsigned order = 1; order <= lfnOrd; order++) {
      if (!prepare(entrySector(dir, index - order), FOR_READ)) return false;
      for (unsigned i = 0; i < 13; i++) {
        size_t k = (order - 1) * 13 + i;
        if (k >= name.size()) return k == have.size();
        if (k >= have.size() || toupper((unsigned char)have[k]) != toupper((unsigned char)name[k])) return false;
      }
    }
    return true;
  }
  // FatFileLFN.cpp:287-345 in one directory: read entries in order until the name (1), or a never-used
  // entry or the end of the directory (0, noting where free slots begin); -1 on an I/O error, or when a
  // long name matched but its short entry does not belong to it.
  int find(uint32_t dir, const std::string& name, Search& s, HostHandle* parent = nullptr) {
    auto readError = [&]() {
      if (parent) parent->error |= HostHandle::ReadError;  // readDirCache() calls read()
      return -1;
    };
    unsigned need = slotsFor(name), nameOrd = (name.size() + 12) / 13;
    uint8_t lfn = 0, lfnOrd = 0, order = 0;
    uint32_t owner = 0;
    for (uint32_t i = 0;; i++) {
      s.curIndex = i;
      if (i == _spc * 16) {                      // the directory's last cluster: read() asks the FAT
        int fg = fatGet(dir); if (fg < 0) return readError();
        if (fg) hardFail("a directory longer than one cluster is not modeled");
        return 0;
      }
      uint8_t* b = prepare(entrySector(dir, i), FOR_READ); if (!b) return readError();
      if (!i) s.volume = _cache.volume;
      else if (s.volume != _cache.volume) s.volume = 0;
      const uint8_t* e = b + (i % 16) * 32;
      uint8_t st = e[0];
      if (st == Deleted || !st) {
        if (!s.freeFound) s.freeIndex = i;
        if (s.freeFound < need) s.freeFound++;
        if (!st) { s.atFree = true; return 0; }
      } else if (s.freeFound < need) s.freeFound = 0;
      if (st == Deleted || st == Dot) { lfnOrd = 0; lfn = 0; continue; }
      if (st == LfnEntry) {                      // e[1] order, e[2] last, e[4..7] the owner's name
        lfn++;
        if (!lfnOrd) {
          order = e[1];
          if (order != nameOrd || !e[2]) continue;
          lfnOrd = nameOrd; owner = get32(e + 4);
        } else if (e[1] != --order || get32(e + 4) != owner) { lfnOrd = 0; continue; }
        if (order == 1 && !cmpName(dir, i + 1, name, lfnOrd, owner)) lfnOrd = 0;
        continue;
      }
      if (st == FileEntry || st == DirEntry) {
        bool hit = false;
        if (lfnOrd) { if (order != 1 || get32(e + 4) != owner) return -1; hit = true; }
        else hit = fits83(name) && fits83(_names[get32(e + 4)]) && named(e, name);
        if (hit) { s.dir = dir; s.index = i; s.lfn = lfn; s.type = st; s.first = get32(e + 8); s.size = get32(e + 12); return 1; }
      } else lfnOrd = 0;
      lfn = 0;
    }
  }
  // FatFileLFN.cpp:395-455: claim the free slots the search found (reading on past a never-used entry
  // if it needs more), write LFN slots downwards, then the short entry, dirty in the cache.
  bool create(uint32_t dir, const std::string& name, Search& s, uint32_t* index, uint8_t* lfn) {
    unsigned need = slotsFor(name);
    if (!s.freeFound) s.freeIndex = s.curIndex;
    for (uint32_t i = s.curIndex + 1; s.atFree && s.freeFound < need; i++, s.freeFound++) {
      if (i == _spc * 16) { if (fatGet(dir) < 0) return false; break; }
      if (!prepare(entrySector(dir, i), FOR_READ)) return false;
    }
    if (s.freeFound < need) hardFail("a directory longer than one cluster is not modeled");
    *lfn = need - 1; *index = s.freeIndex + *lfn;
    uint32_t id = nameId(name);
    for (unsigned order = 1; order <= *lfn; order++) {
      uint8_t* b = prepare(entrySector(dir, *index - order), FOR_WRITE); if (!b) return false;
      uint8_t* e = b + ((*index - order) % 16) * 32;
      memset(e, 0, 32); e[0] = LfnEntry; e[1] = order; e[2] = order == *lfn; put32(e + 4, id);
    }
    uint8_t* b = prepare(entrySector(dir, *index), FOR_WRITE); if (!b) return false;
    uint8_t* e = b + (*index % 16) * 32;
    memset(e, 0, 32); e[0] = FileEntry; put32(e + 4, id);
    if (FsDateTime::callback) put32(e + 20, ++_clock);     // create time
    return true;                                 // vol->cacheDirty(): written by a later sync or eviction
  }
  // FatFile::mkdir(parent, fname) (FatFile.cpp:346-412). A cut part way leaves an empty file that owns
  // the cluster, as on the device.
  bool makeDir(uint32_t parent, const std::string& name, uint32_t* made) {
    Search s; int rc = find(parent, name, s);
    if (rc != 0) return false;                   // an I/O error, or it exists (O_EXCL)
    uint32_t index, cluster; uint8_t lfn;
    if (!create(parent, name, s, &index, &lfn)) return false;
    if (!allocate(0, &cluster)) return false;    // addDirCluster(): add and zero a cluster
    _dirClusters.insert(cluster);
    for (uint32_t i = 0; i < _spc; i++) {
      uint8_t* b = prepare(clusterStart(cluster) + i, RESERVE); if (!b) return false;
      memset(b, 0, 512);
    }
    uint8_t* b = prepare(entrySector(parent, index), FOR_WRITE); if (!b) return false;   // sync()
    put32(b + (index % 16) * 32 + 8, cluster);
    if (FsDateTime::callback) put32(b + (index % 16) * 32 + 16, ++_clock);
    if (!cacheSync()) return false;
    b = prepare(entrySector(parent, index), FOR_WRITE); if (!b) return false;
    b[(index % 16) * 32] = DirEntry;
    b = prepare(clusterStart(cluster), FOR_WRITE); if (!b) return false;
    memset(b, 0, 64); b[0] = b[32] = b[33] = Dot;
    put32(b + 8, cluster); put32(b + 40, parent);
    *made = cluster;
    return cacheSync();
  }
  // FatFile::remove (FatFileLFN.cpp:521-584): free the chain, delete the entry and sync, then its LFN
  // slots (each read back through the cache), syncing after the last.
  bool unlink(const HostHandle& h) {
    if (!h.writable) return false;
    if (h.first && !freeChain(h.first)) return false;
    uint8_t* b = prepare(entrySector(h.dirCluster, h.index), FOR_WRITE); if (!b) return false;
    b[(h.index % 16) * 32] = Deleted;
    if (!cacheSync()) return false;
    for (unsigned k = 1; k <= h.lfn; k++) {
      b = prepare(entrySector(h.dirCluster, h.index - k), FOR_WRITE); if (!b) return false;
      b[((h.index - k) % 16) * 32] = Deleted;
    }
    return h.lfn ? cacheSync() : true;
  }
  // Cost-free lookups, for test helpers and mounting.
  bool resolve(const std::string& path, Found* out) const {
    std::vector<std::string> parts;
    if (!split(path, &parts)) return false;
    Found f; f.type = DirEntry; f.first = Root;
    for (auto& name : parts) {
      if (f.type != DirEntry) return false;
      bool hit = false;
      uint8_t lfn = 0;
      for (uint32_t i = 0; i < _spc * 16 && !hit; i++) {
        Sector s = logical(entrySector(f.first, i)); const uint8_t* e = s.data() + (i % 16) * 32;
        if (!e[0]) break;
        if (e[0] == LfnEntry) { lfn++; continue; }
        if ((e[0] == FileEntry || e[0] == DirEntry) && named(e, name)) {
          f = Found{f.first, i, get32(e + 8), get32(e + 12), lfn, e[0]}; hit = true;
        }
        lfn = 0;
      }
      if (!hit) return false;
    }
    *out = f;
    return true;
  }
  template<class Fn> void walkTree(uint32_t cluster, const std::string& path, Fn fn) const {
    for (uint32_t i = 0; i < _spc * 16; i++) {
      Sector s = logical(entrySector(cluster, i)); const uint8_t* e = s.data() + (i % 16) * 32;
      if (!e[0]) return;
      if (e[0] != FileEntry && e[0] != DirEntry) continue;
      uint32_t id = get32(e + 4);
      std::string child = path + "/" + (id < _names.size() ? _names[id] : "?");
      Found f{cluster, i, get32(e + 8), get32(e + 12), 0, e[0]};
      if (e[0] != DirEntry) fn(child, f);
      else if (f.first >= 2 && f.first <= _clusters + 1 && f.first != cluster) walkTree(f.first, child, fn);
    }
  }
  // Mount: rebuild the byte store from the card alone, then read the boot sector as FatPartition::init
  // does (it stays in the cache).
  bool mount() {
    hostCard = nullptr;
    SD.reset();
    _dirClusters = {Root}; _allocStart = 1;
    std::function<void(uint32_t, const std::string&)> scan = [&](uint32_t cluster, const std::string& path) {
      for (uint32_t i = 0; i < _spc * 16; i++) {
        Sector s = logical(entrySector(cluster, i)); const uint8_t* e = s.data() + (i % 16) * 32;
        if (!e[0]) return;
        if (e[0] != FileEntry && e[0] != DirEntry) continue;
        uint32_t id = get32(e + 4), first = get32(e + 8);
        std::string child = path + "/" + (id < _names.size() ? _names[id] : "?");
        if (e[0] == DirEntry) {
          SD.mkdir(child.c_str());
          if (first >= 2 && first <= _clusters + 1 && !_dirClusters.count(first)) { _dirClusters.insert(first); scan(first, child); }
          continue;
        }
        auto d = SD.create(child.c_str());
        d->size = get32(e + 12);
        d->sector = first ? clusterStart(first) : 0;
        std::vector<uint32_t> chain = chainOf(first);
        for (size_t k = 0; k < chain.size() && (uint64_t)k * clusterBytes() < d->size; k++)
          for (uint32_t j = 0; j < _spc && ((uint64_t)k * _spc + j) * 512 < d->size; j++)
            d->writeAt(((uint64_t)k * _spc + j) * 512, logical(clusterStart(chain[k]) + j).data(), 512);
      }
    };
    scan(Root, "");
    if (!prepare(0, FOR_READ)) return false;
    hostCard = this;
    FsDateTime::callback = hostStamp;
    return true;
  }
};
