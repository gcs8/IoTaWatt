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
// Modeled on ESP8266SdFat as built for the ESP8266 (core 3.1.2, framework libraries/ESP8266SdFat):
//  - One 512 B sector cache shared by data, directory and FAT sectors (USE_SEPARATE_FAT_CACHE is 0 off
//    ARM). Preparing any other sector writes a dirty cached sector first (FsCache::prepare/sync). A FAT
//    sector is written twice (both FAT copies, CACHE_STATUS_MIRROR_FAT).
//  - FatFile::write (FatFile.cpp:1332-1478): partial sectors go through the cache and are written when
//    the sector fills; whole aligned sectors bypass it (multi-sector when >= 2 sectors). A new sector at
//    EOF is reserved without a read, so its tail keeps whatever the cache held before (as on the device).
//    After the copy: growth marks the directory entry dirty; so does ANY write while FsDateTime::callback
//    is set (:1463-1470).
//  - FatFile::sync (:1197-1236): a dirty entry is rewritten in its directory sector (size, first cluster,
//    and the modify time if the callback is set), then the cache is written. sync() with a clean entry
//    still writes a dirty cached data sector.
//  - Cluster allocation (FatPartition::allocateCluster): EOC on the new cluster, then link the old one.
//    Reads and writes crossing into a cluster read the FAT (fatGet), which can evict a dirty data sector.
//  - Create: the new entry is dirtied in the cache, not written (FatFileLFN.cpp:431-455). Remove: free the
//    chain, mark the entry deleted, cacheSync. Rename (FatFile.cpp:905-1012): create the new entry, then
//    delete the old one; across two directory sectors that is two device writes, and a cut between them
//    leaves two names for one chain.
//  - Names that do not fit 8.3 (one case per part) take LFN slots before the short entry, filled from
//    the short entry downwards (createLFN, FatFileLFN.cpp:111-146).
//  - USE_FAT_FILE_FLAG_CONTIGUOUS is 1: addCluster() dirties the entry only once allocation succeeds, and a
//    handle that allocated a file's first cluster, and every later one next to the previous, steps
//    clusters without the FAT in seekSet, read, and writes inside the file. Reopening clears the flag.
//  - Path walks (open, SD.exists, rmdir, directory opens) read each directory up to the entry; a missing
//    name reads its directory up to the first never-used entry. mkdir writes the entry, syncs it, then
//    writes '.' and '..' (FatFile.cpp:346-412). FatFile::close() is one sync(); open(O_RDWR) is at 0.
// Simplifications (documented, not hidden): one cluster per directory; no FSInfo sector; no access-date
// updates on read; seek never fails on a short chain; directory listing (openNextFile, SDFS.openDir) is
// served from the byte store without sector reads; the cacheSync() of each intermediate directory's
// close() in a path walk is omitted (the next component's directory sector evicts the same sector at the
// same point). fs::File does not sync on destruction (SDFSFileImpl::~ does; FatFile does not, as
// DESTRUCTOR_CLOSES_FILE is 0): a destructor write would land after a thrown PowerCut. Sector writes are
// atomic, and a multi-sector write is a run of them: tearing belongs to T3b (real SdFat over an image).
//
// Faults: readOnly (every device write is rejected, as a card at end of life does), failWriteAfter
// (one device write fails), cutAfterWrites (PowerCut thrown before a device write), cluster exhaustion
// (ENOSPC), crashAt(k) after startJournal() (remount from any durable prefix of the device writes),
// replaceCard() (a new volume under live handles; counts.crossVolume records writes by old handles).
// A rejected write leaves its dirty sector in the single cache, so anything that needs another sector,
// SD.exists() and open() included, fails until a write succeeds or the card is remounted (#66).
// counts.reads counts device sector reads.
#pragma once
#include "SD.h"
#include <array>
#include <map>
#include <set>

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
  struct Counts {
    unsigned data = 0, dir = 0, fat = 0, rejected = 0, crossVolume = 0, stale = 0;
    unsigned reads = 0;                          // device sector reads (cache fills and direct reads)
    unsigned total() const { return data + dir + fat; }
  };
  Counts counts;
  bool readOnly = false;
  int failWriteAfter = -1;                       // the device write after N more successes fails, once
  int cutAfterWrites = -1;                       // PowerCut before the device write after N more
  std::vector<Write> journal;                    // device writes since startJournal()

  explicit HostSdCard(uint32_t clusters = 4096) : _clusters(clusters) {
    _spc = SD.clusterBytes / 512;
    _fatSectors = ((clusters + 2) * 4 + 511) / 512;
    _media = blank();
    mount();
  }
  ~HostSdCard() override { if (hostCard == this) hostCard = nullptr; FsDateTime::callback = nullptr; }
  HostSdCard(const HostSdCard&) = delete;
  HostSdCard& operator=(const HostSdCard&) = delete;

  uint32_t volumeId() const { return _media->id; }
  uint32_t clusterBytes() const { return _spc * 512; }
  // Directory-sector device writes that landed in the directory holding path (a file or directory).
  unsigned dirWritesIn(const std::string& dir) const {
    auto d = _dirs.find(dir); if (d == _dirs.end()) return 0;
    unsigned n = 0; uint32_t s0 = clusterStart(d->second.cluster);
    for (auto& kv : _sectorWrites) if (kv.first >= s0 && kv.first < s0 + _spc) n += kv.second;
    return n;
  }
  // The directory sector holding a file's (short) entry: lets a test check which names share it.
  uint32_t entrySectorOf(const std::string& path) const {
    for (auto& kv : _nodes) if (kv.second.path == path) return entrySector(kv.second.dirCluster, kv.second.index);
    for (auto& kv : _dirs) if (kv.first == path && path != "/") return entrySector(kv.second.parent, kv.second.index);
    return 0;
  }
  bool dirty() const { return _cache.status & DIRTY; }

  void startJournal() { _snapshot = _media->sectors; journal.clear(); _journaling = true; }
  // Power fails: RAM (cache, FAT allocation cursor, handles) is gone; the card keeps what reached it.
  void powerCut() { invalidate(); mount(); }
  // Remount the card as it was after the first k device writes since startJournal().
  void crashAt(size_t k) {
    _media->sectors = _snapshot;
    for (size_t i = 0; i < k && i < journal.size(); i++) _media->sectors[journal[i].sector] = journal[i].bytes;
    powerCut();
  }
  // Swap the card under the running firmware. Nothing is remounted unless the caller does it: the cache,
  // the allocation cursor and every open handle still describe the old card, exactly as SdFat's RAM does.
  std::shared_ptr<Media> replaceCard(std::shared_ptr<Media> next = nullptr) {
    auto old = _media; _media = next ? next : blank(); _journaling = false; return old;
  }
  void remount() { invalidate(); mount(); }

  // Logical (cache-coherent) content check of every open file against the byte store: model self-test.
  bool consistent() {
    for (auto& kv : _nodes) {
      const HostFileData& d = *kv.first; const Node& n = kv.second;
      for (uint64_t p = 0; p < d.size; p += 512) {
        uint32_t ci = p / clusterBytes(); if (ci >= n.chain.size()) return false;
        Sector s = logical(clusterStart(n.chain[ci]) + (p % clusterBytes()) / 512), want{};
        size_t k = std::min<uint64_t>(512, d.size - p);
        d.readAt(p, want.data(), k);
        if (memcmp(s.data(), want.data(), k)) return false;
      }
    }
    return true;
  }

  // ---- HostCardHooks ----
  bool opened(HostFileData& d, HostHandle& h, bool created, bool atEnd, const std::string& path) override {
    h.volume = _media->id;
    if (created) return create(d, path);
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return false; }
    if (!lookup(it->second.path)) return false;
    if (atEnd && d.size && !seek(d, h, 0, d.size)) return false;      // SDFS FILE_WRITE: O_AT_END
    return true;
  }
  size_t write(HostFileData& d, HostHandle& h, uint64_t pos, const uint8_t* src, size_t len, bool& ok) override {
    ok = false;
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return 0; }
    Node& n = it->second;
    if (h.volume != _media->id) counts.crossVolume++;
    size_t done = 0;
    while (done < len) {
      uint64_t p = pos + done; uint32_t ci = p / clusterBytes(), co = p % clusterBytes(), so = p % 512;
      if (co == 0) {                             // start of a cluster: follow or extend the chain
        // A contiguous handle steps to the next cluster inside the file without the FAT (:1363-1368).
        if (ci && !(h.contiguous && d.size > p) && fatGet(n.chain[ci - 1]) < 0) return done;
        if (ci == n.chain.size()) {
          uint32_t next;
          if (!allocate(ci ? n.chain[ci - 1] : 0, &next)) return done;
          // addCluster() with USE_FAT_FILE_FLAG_CONTIGUOUS 1 (FatFile.cpp:30-51): flags only on success.
          if (!ci) h.contiguous = true; else if (next != n.chain[ci - 1] + 1) h.contiguous = false;
          h.dirDirty = true;
          n.chain.push_back(next);
          if (!ci) { n.first = next; d.sector = clusterStart(next); }   // firstSector() from now on
        }
      }
      uint32_t sector = clusterStart(n.chain[ci]) + co / 512;
      size_t left = len - done, k;
      if (so || left < 512) {
        k = std::min<size_t>(512 - so, left);
        uint8_t opt = !so && p >= d.size ? RESERVE : FOR_WRITE;
        uint8_t* b = prepare(sector, opt); if (!b) return done;
        memcpy(b + so, src + done, k);
        d.writeAt(p, src + done, k);             // the bytes are in the cache even if the flush fails
        if (so + k == 512 && !cacheSync()) return done;
      } else {
        uint32_t ns = left >= 1024 ? std::min<uint32_t>(left / 512, _spc - co / 512) : 1;
        if (_cache.sector >= sector && _cache.sector < sector + ns) invalidate();
        for (uint32_t i = 0; i < ns; i++) {      // a failed multi-sector write may have landed a prefix
          if (!device(sector + i, src + done + 512 * i)) return done;
          d.writeAt(p + 512 * i, src + done + 512 * i, 512);
        }
        k = 512 * ns;
      }
      done += k;
    }
    if (pos + len > d.size) { d.size = pos + len; h.dirDirty = true; }
    else if (FsDateTime::callback) h.dirDirty = true;
    ok = true;
    return len;
  }
  int read(HostFileData& d, HostHandle& h, uint64_t pos, uint8_t* dst, size_t len) override {
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return -1; }
    Node& n = it->second;
    size_t done = 0;
    while (done < len) {
      uint64_t p = pos + done; uint32_t ci = p / clusterBytes(), co = p % clusterBytes(), so = p % 512;
      if (co == 0 && ci && !h.contiguous && fatGet(n.chain[ci - 1]) < 0) return -1;   // :766-769
      if (ci >= n.chain.size()) return -1;       // the size claims more than the chain holds
      uint32_t sector = clusterStart(n.chain[ci]) + co / 512;
      size_t left = len - done, k;
      if (so || left < 512 || sector == _cache.sector) {
        k = std::min<size_t>(512 - so, left);
        uint8_t* b = prepare(sector, FOR_READ); if (!b) return -1;
        memcpy(dst + done, b + so, k);
      } else {
        uint32_t ns = left >= 1024 ? std::min<uint32_t>(left / 512, _spc - co / 512) : 1;
        if (ns > 1 && _cache.sector >= sector && _cache.sector < sector + ns && !cacheSync()) return -1;
        for (uint32_t i = 0; i < ns; i++) memcpy(dst + done + 512 * i, logical(sector + i).data(), 512);
        counts.reads += ns;
        k = 512 * ns;
      }
      done += k;
    }
    return (int)done;
  }
  bool seek(HostFileData& d, HostHandle& h, uint64_t from, uint64_t to) override {
    if (to == from || !to || h.contiguous) return true;           // contiguous: no FAT (:1164-1169)
    auto it = _nodes.find(&d); if (it == _nodes.end()) return true;
    Node& n = it->second;
    uint32_t nNew = (to - 1) / clusterBytes(), nCur = from ? (from - 1) / clusterBytes() : 0, at = 0;
    if (from && nNew >= nCur) { at = nCur; nNew -= nCur; }
    for (uint32_t i = 0; i < nNew && at + i < n.chain.size(); i++) if (fatGet(n.chain[at + i]) < 0) return false;
    return true;
  }
  bool sync(HostFileData& d, HostHandle& h) override {
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return false; }
    if (h.volume != _media->id && (h.dirDirty || dirty())) counts.crossVolume++;   // only if it writes
    if (h.dirDirty) {
      Node& n = it->second;
      uint8_t* b = prepare(entrySector(n.dirCluster, n.index), FOR_WRITE); if (!b) return false;
      uint8_t* e = b + (n.index % 16) * 32;
      if (e[0] != FileEntry) return false;       // deleted by another handle
      put32(e + 8, n.first); put32(e + 12, (uint32_t)d.size);
      if (FsDateTime::callback) put32(e + 16, ++_clock);
      h.dirDirty = false;
    }
    return cacheSync();
  }
  bool remove(HostFileData& d) override {
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return false; }
    Node n = it->second;
    if (!lookup(n.path)) return false;
    if (n.first && !freeChain(n.first)) return false;
    if (!unlink(n.dirCluster, n.index, n.lfn)) return false;
    _nodes.erase(it);
    return true;
  }
  bool rename(HostFileData& d, const std::string& to) override {
    auto it = _nodes.find(&d); if (it == _nodes.end()) { counts.stale++; return false; }
    Node& n = it->second;
    if (!lookup(n.path)) return false;
    uint8_t* b = prepare(entrySector(n.dirCluster, n.index), FOR_READ); if (!b) return false;
    uint8_t old[32]; memcpy(old, b + (n.index % 16) * 32, 32);
    uint32_t dir, index; uint8_t lfn;
    if (!makeEntry(to, FileEntry, &dir, &index, &lfn)) return false;
    b = prepare(entrySector(dir, index), FOR_WRITE); if (!b) return false;
    memcpy(b + (index % 16) * 32 + 8, old + 8, 24);      // all but the name
    if (!unlink(n.dirCluster, n.index, n.lfn)) return false;
    n.path = to; n.dirCluster = dir; n.index = index; n.lfn = lfn;
    return true;
  }
  // FatFile::mkdir (FatFile.cpp:346-412): create a plain file entry, add and zero a cluster, sync the
  // entry, then mark it a directory and write '.' and '..' into the first sector. A cut in between
  // leaves an empty file that owns the cluster, as on the device.
  bool mkdir(const std::string& path) override {
    uint32_t dir, index, cluster; uint8_t lfn;
    if (!makeEntry(path, FileEntry, &dir, &index, &lfn) || !allocate(0, &cluster)) return false;
    _dirClusters.insert(cluster);
    for (uint32_t i = 0; i < _spc; i++) {                // addDirCluster(): zero through the cache
      uint8_t* b = prepare(clusterStart(cluster) + i, RESERVE); if (!b) return false;
      memset(b, 0, 512);
    }
    uint8_t* b = prepare(entrySector(dir, index), FOR_WRITE); if (!b) return false;   // sync()
    put32(b + (index % 16) * 32 + 8, cluster);
    if (FsDateTime::callback) put32(b + (index % 16) * 32 + 16, ++_clock);
    if (!cacheSync()) return false;
    b = prepare(entrySector(dir, index), FOR_WRITE); if (!b) return false;
    b[(index % 16) * 32] = DirEntry;
    _dirs[path] = {cluster, dir, index, lfn};
    b = prepare(clusterStart(cluster), FOR_WRITE); if (!b) return false;
    memset(b, 0, 64); b[0] = b[32] = '.'; b[33] = '.';
    put32(b + 8, cluster); put32(b + 40, dir == Root ? 0 : dir);
    return cacheSync();
  }
  // FatVolume::exists (FatVolume.h:84-87) is FatFile::open(O_RDONLY): walk the path. A missing name is
  // searched for in its directory up to the first never-used entry (FatFileLFN.cpp:287-345).
  bool exists(const std::string& path) override {
    if (path == "/") return true;                        // openRoot(): no I/O
    if (_dirs.count(path) || node(path)) return lookup(path);
    std::vector<std::string> parts;
    for (std::string p = path; p != "/"; p = parentOf(p)) parts.push_back(p);
    std::string dir = "/";
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
      if (_dirs.count(*it)) { dir = *it; continue; }
      if (node(*it)) { lookup(*it); return false; }      // a file used as a directory
      if (dir != "/" && !lookup(dir)) return false;
      scanEntries(_dirs[dir].cluster, false);
      return false;
    }
    return false;
  }
  // FatVolume::rmdir (FatVolume.h:191-194) -> FatFile::rmdir (FatFile.cpp:1015-1055): open, check
  // empty up to the first never-used entry, then remove() as a file (free the chain, delete the entry).
  bool rmdir(const std::string& path) override {
    auto it = _dirs.find(path); if (it == _dirs.end() || path == "/") return false;
    DirInfo di = it->second;
    if (!lookup(path) || scanEntries(di.cluster, true) != 0) return false;
    if (!freeChain(di.cluster) || !unlink(di.parent, di.index, di.lfn)) return false;
    _dirs.erase(it); _dirClusters.erase(di.cluster);
    return true;
  }

 private:
  static constexpr uint8_t DIRTY = 1, MIRROR = 2, NO_READ = 4;
  static constexpr uint8_t FOR_READ = 0, FOR_WRITE = DIRTY, RESERVE = DIRTY | NO_READ;
  static constexpr uint8_t FileEntry = 'F', DirEntry = 'D', LfnEntry = 'L', Deleted = 0xE5;
  static constexpr uint32_t Reserved = 32, EOC = 0x0FFFFFFF, Root = 2;
  struct Node { std::string path; uint32_t dirCluster = Root, index = 0; uint8_t lfn = 0; uint32_t first = 0; std::vector<uint32_t> chain; };
  struct DirInfo { uint32_t cluster, parent, index; uint8_t lfn = 0; };
  struct Cache { uint32_t sector = UINT32_MAX; Sector buf{}; uint8_t status = 0; } _cache;

  uint32_t _clusters, _spc, _fatSectors, _clock = 0, _allocStart = 1;
  static inline uint32_t _nextId = 0x1D0A0000;
  std::shared_ptr<Media> _media;
  std::map<uint32_t, Sector> _snapshot;
  bool _journaling = false;
  std::map<const HostFileData*, Node> _nodes;
  std::map<std::string, DirInfo> _dirs;
  std::set<uint32_t> _dirClusters;
  std::map<uint32_t, unsigned> _sectorWrites;      // directory sectors only
  std::vector<std::string> _names;                 // entry name storage: interned, so ids are stable bytes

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
  bool device(uint32_t s, const uint8_t* src) {
    if (cutAfterWrites == 0) { cutAfterWrites = -1; throw PowerCut{}; }
    if (readOnly || failWriteAfter == 0) { failWriteAfter = -1; counts.rejected++; return false; }
    if (failWriteAfter > 0) failWriteAfter--;
    if (cutAfterWrites > 0) cutAfterWrites--;
    Sector& d = _media->sectors[s]; memcpy(d.data(), src, 512);
    Kind k = kindOf(s);
    (k == Dir ? counts.dir : k == Fat ? counts.fat : counts.data)++;
    if (k == Dir) _sectorWrites[s]++;
    if (_journaling) journal.push_back({s, k, d});
    return true;
  }
  void invalidate() { _cache.sector = UINT32_MAX; _cache.status = 0; }
  bool cacheSync() {
    if (_cache.status & DIRTY) {
      if (!device(_cache.sector, _cache.buf.data())) return false;
      if ((_cache.status & MIRROR) && !device(_cache.sector + _fatSectors, _cache.buf.data())) return false;
      _cache.status &= ~DIRTY;
    }
    return true;
  }
  uint8_t* prepare(uint32_t s, uint8_t opt) {
    if (_cache.sector != s) {
      if (!cacheSync()) return nullptr;
      if (!(opt & NO_READ)) { _cache.buf = logical(s); counts.reads++; }   // not cached: the device
      _cache.status = 0; _cache.sector = s;
    }
    _cache.status |= opt & (DIRTY | MIRROR);
    return _cache.buf.data();
  }
  int fatGet(uint32_t c, uint32_t* v = nullptr) {
    uint8_t* b = prepare(Reserved + c / 128, FOR_READ); if (!b) return -1;
    uint32_t x = get32(b + (c % 128) * 4) & 0x0FFFFFFF; if (v) *v = x;
    return x >= 0x0FFFFFF8 ? 0 : 1;
  }
  bool fatPut(uint32_t c, uint32_t v) {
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
  bool freeChain(uint32_t c) {
    for (int guard = 0; guard <= (int)_clusters; guard++) {
      uint32_t next; int fg = fatGet(c, &next); if (fg < 0 || !fatPut(c, 0)) return false;
      if (c < _allocStart) _allocStart = c - 1;
      if (!fg) return true;
      c = next;
    }
    return false;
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
  static std::string parentOf(const std::string& p) { size_t s = p.rfind('/'); return s ? p.substr(0, s) : "/"; }
  const Node* node(const std::string& path) const {
    for (auto& kv : _nodes) if (kv.second.path == path) return &kv.second;
    return nullptr;
  }
  // Read a directory's entries in order until the first never-used one, as readDirCache() does; at the
  // end of the (single) cluster SdFat reads the FAT and finds EOC. stopAtUsed: rmdir's emptiness check.
  // Returns -1 on an I/O error, 1 if stopped at a used entry, else 0.
  int scanEntries(uint32_t cluster, bool stopAtUsed) {
    uint8_t* b = nullptr;
    for (uint32_t i = 0; i < _spc * 16; i++) {
      if (i % 16 == 0 && !(b = prepare(entrySector(cluster, i), FOR_READ))) return -1;
      uint8_t st = b[(i % 16) * 32];
      if (!st) return 0;
      if (stopAtUsed && (st == FileEntry || st == DirEntry)) return 1;
    }
    return fatGet(cluster) < 0 ? -1 : 0;
  }
  uint32_t nameId(const std::string& n) { _names.push_back(n); return (uint32_t)_names.size() - 1; }
  // Path walk as SdFat's open does: read each directory's sectors up to the component's entry.
  bool lookup(const std::string& path) {
    std::vector<std::pair<uint32_t, uint32_t>> steps;      // (dir cluster, entry index)
    std::string p = path;
    while (p != "/") {
      auto d = _dirs.find(p);
      if (d != _dirs.end()) steps.push_back({d->second.parent, d->second.index});
      else for (auto& kv : _nodes) if (kv.second.path == p) steps.push_back({kv.second.dirCluster, kv.second.index});
      p = parentOf(p);
    }
    for (auto s = steps.rbegin(); s != steps.rend(); ++s)
      for (uint32_t i = 0; i <= s->second / 16; i++) if (!prepare(clusterStart(s->first) + i, FOR_READ)) return false;
    return true;
  }
  bool makeEntry(const std::string& path, uint8_t type, uint32_t* dir, uint32_t* index, uint8_t* lfn) {
    auto parent = _dirs.find(parentOf(path)); if (parent == _dirs.end() && parentOf(path) != "/") return false;
    *dir = parentOf(path) == "/" ? Root : parent->second.cluster;
    if (parentOf(path) != "/" && !lookup(parentOf(path))) return false;
    std::string name = path.substr(path.rfind('/') + 1);
    unsigned need = slotsFor(name), run = 0, start = 0;
    for (uint32_t i = 0; i < _spc * 16 && run < need; i++) {
      uint8_t* b = prepare(entrySector(*dir, i), FOR_READ); if (!b) return false;
      uint8_t st = b[(i % 16) * 32];
      if (st == 0 || st == Deleted) { if (!run++) start = i; } else run = 0;
    }
    if (run < need) return false;                // directory full (one cluster per directory here)
    for (unsigned k = need - 1; k-- > 0;) {      // createLFN(): order 1 sits next to the short entry
      uint8_t* b = prepare(entrySector(*dir, start + k), FOR_WRITE); if (!b) return false;
      memset(b + ((start + k) % 16) * 32, 0, 32); b[((start + k) % 16) * 32] = LfnEntry;
    }
    *index = start + need - 1; *lfn = need - 1;
    uint8_t* b = prepare(entrySector(*dir, *index), FOR_WRITE); if (!b) return false;
    uint8_t* e = b + (*index % 16) * 32;
    memset(e, 0, 32); e[0] = type; put32(e + 4, nameId(name));
    if (FsDateTime::callback) put32(e + 20, ++_clock);     // create time
    return true;                                 // vol->cacheDirty(): written by a later sync or eviction
  }
  bool create(HostFileData& d, const std::string& path) {
    Node n; n.path = path;
    if (!makeEntry(path, FileEntry, &n.dirCluster, &n.index, &n.lfn)) return false;
    _nodes[&d] = n;
    return true;
  }
  bool unlink(uint32_t dir, uint32_t index, uint8_t lfn) {
    uint8_t* b = prepare(entrySector(dir, index), FOR_WRITE); if (!b) return false;
    b[(index % 16) * 32] = Deleted;
    if (!cacheSync()) return false;
    for (unsigned k = 1; k <= lfn; k++) {
      b = prepare(entrySector(dir, index - k), FOR_WRITE); if (!b) return false;
      b[((index - k) % 16) * 32] = Deleted;
    }
    return cacheSync();
  }
  // Mount: rebuild the byte store and the model from the durable sectors alone.
  void scan(const std::string& path, uint32_t cluster) {
    for (uint32_t i = 0; i < _spc * 16; i++) {
      Sector s = logical(entrySector(cluster, i));
      const uint8_t* e = s.data() + (i % 16) * 32;
      if (!e[0]) return;
      if (e[0] != FileEntry && e[0] != DirEntry) continue;
      uint32_t lfn = 0; while (lfn < i && logical(entrySector(cluster, i - lfn - 1))[((i - lfn - 1) % 16) * 32] == LfnEntry) lfn++;
      uint32_t id = get32(e + 4);
      std::string child = (path == "/" ? "" : path) + "/" + (id < _names.size() ? _names[id] : "?");
      if (e[0] == DirEntry) {
        uint32_t c = get32(e + 8);
        _dirs[child] = {c, cluster, i, (uint8_t)lfn}; _dirClusters.insert(c); SD.mkdir(child.c_str());
        if (c >= 2 && c <= _clusters + 1) scan(child, c);
        continue;
      }
      Node n; n.path = child; n.dirCluster = cluster; n.index = i; n.lfn = (uint8_t)lfn; n.first = get32(e + 8);
      for (uint32_t c = n.first; c >= 2 && c <= _clusters + 1 && n.chain.size() <= _clusters;) {
        n.chain.push_back(c);
        uint32_t next = get32(logical(Reserved + c / 128).data() + (c % 128) * 4) & 0x0FFFFFFF;
        if (next >= 0x0FFFFFF8 || !next) break;
        c = next;
      }
      auto d = SD.create(child.c_str());
      d->size = get32(e + 12);
      d->sector = n.first ? clusterStart(n.first) : 0;
      for (size_t k = 0; k < n.chain.size() && (uint64_t)k * clusterBytes() < d->size; k++)
        for (uint32_t j = 0; j < _spc && ((uint64_t)k * _spc + j) * 512 < d->size; j++)
          d->writeAt(((uint64_t)k * _spc + j) * 512, logical(clusterStart(n.chain[k]) + j).data(), 512);
      _nodes[d.get()] = n;
    }
  }
  void mount() {
    hostCard = nullptr;
    SD.reset();
    _nodes.clear(); _dirs.clear(); _dirClusters = {Root}; _allocStart = 1;
    _dirs["/"] = {Root, 0, 0};
    scan("/", Root);
    hostCard = this;
    FsDateTime::callback = hostStamp;
  }
};
