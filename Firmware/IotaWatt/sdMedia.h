#pragma once
#include <SD.h>
#include "sdSlice.h"
#include "liveLogs.h"
#include "recentLog.h"

class ConfigFile;

namespace MessageFile {
// One mount, one path, one nonzero first sector. Never authorize an unlink.
inline uint32_t checkedSector = 0;
inline void invalidate(){ checkedSector = 0; }
}

// Cooperative loop only. No filesystem calls from timers or interrupts.
// A stopped generation never thaws. A candidate mount is private to the
// recovery service until its selector and credentials have been checked.
namespace SdMedia {
enum Phase : uint8_t { Offline, Mounting, Ready, Stopped, Private };
inline uint32_t generation = 1;
enum Probe : uint8_t { Create, Clear, Verify, Confirm };
inline Probe probe;
inline bool probeStalled;
inline uint32_t cleanupPos;
inline void advanceGeneration(){
  probe = Create;
  probeStalled = false;
  cleanupPos = 0;
  RecentLog::reset();
  if(!++generation) ++generation; // zero is SPIFFS only
}
#ifdef IOTAWATT_HOST_TEST
// Native fixtures normally start with an already mounted in-memory SD.
using Device = HostCardHooks;
using Identity = uint32_t;
inline Phase phase = Ready;
inline void dropCache(){ if(hostCard) hostCard->discardCache(); }
inline void discard(){ hasSD = false; dropCache(); }
inline bool flushed(){ return hostCard && hostCard->flushed(); }
#else
using Device = DedicatedSpiCard;
using Identity = cid_t;
inline Phase phase = Offline;
void dropCache();
void discard();
// Do not call a wrapped symbol from the wrapper's own translation unit.
// Use the clean, invalidated cache instead of 512 bytes of stack.
inline FsCache* cache;
inline bool probeRead(){
  if(!cache) return false;
  cache->invalidate();
  return cache->prepare(0,FsCache::CACHE_FOR_READ) != nullptr;
}
// True if a dirty line had to be written: the card is now programming.
inline bool flushed(){ return cache && cache->isDirty() && (cache->sync(), true); }
#endif
inline Device* card;
inline Identity identity;
#ifdef IOTAWATT_HOST_TEST
inline bool probeRead(){ return card->probeRead(); }
#endif

// Record the cause here, but do not re-enter the logger or filesystem
// inside a card command. Boot drains the events on the cooperative thread.
enum StopReason : uint8_t { None, Requested, Changed, Unresponsive, IOErrors, Stalled };
inline StopReason recoveryCause; // retained after storageEvents drains stopped
inline StopReason stopped;
inline bool mountCidFailed;
inline bool failing;
inline uint32_t firstFailure, lastFailure, cidFailures, remounts;
inline uint8_t reportCid;
inline bool ioFault, quiet, durable;
// A physical write refusal is not a failed CID check or a full filesystem.
// Fence the entire generation before throwing away its rejected cache line.
// Confirm independent reads in loop context, never inside the driver.
inline bool blocked, readOnly, probing;
inline void rejected(){
  if(!blocked){
    blocked = true;
    advanceGeneration();
    MessageFile::invalidate();
  }
  probing = false;
  dropCache();
}
// Every FsCache::prepare for write. A probe's create and unlink touch one
// directory sector and never a FAT. Growing the directory does, and its
// budget can end after the new cluster is linked but before it is zeroed.
inline bool canDirty(bool fat){ return !blocked || (probing && !fat); }
inline uint8_t mhz, rateHint;
inline Identity published;
inline bool attached, cleanupPending;
// Only a completed recovery can authorize a service to rebind. A raw
// SDFS.begin(), even with the same CID, is insufficient.
inline uint32_t resumed, medium = 1;
inline void mounted(uint8_t rate, uint8_t setting){
  RecentLog::reset();
  published = identity;
  attached = cleanupPending = true;
  rateHint = rate;
  mhz = setting;
  durable = ioFault = blocked = readOnly = false;
}
// Public recovery codes. Only the recovery dispatch owns transitions.
enum Stage : uint8_t { Idle, Reset, Selector, Inspect, Credentials, Configure, Publish, Backoff };
inline Stage stage;
inline bool canWrite(){ return phase == Ready && stage == Idle && !blocked; }
inline bool servingReadOnly(){ return phase == Ready && stage == Idle && readOnly && !failing; }
inline uint8_t status(){
  if(stage != Idle) return stage;
  if(phase == Stopped) return Reset;
  return phase != Ready ? 8 : failing || ioFault || blocked ? 9 : 0;
}
#ifdef IOTAWATT_LAB
inline uint32_t probes, lastProbes, maxProbes, maxVisitUs;
struct Visit {
  uint32_t start = micros();
  Visit(){ probes = 0; }
  ~Visit(){
    lastProbes = probes;
    if(probes > maxProbes) maxProbes = probes;
    const uint32_t elapsed = micros() - start;
    if(elapsed > maxVisitUs) maxVisitUs = elapsed;
  }
};
#endif
inline bool readChecked;
inline bool suppressClose;
inline bool allowClose(){ return !suppressClose; }

inline void quiesce(StopReason reason = Requested){
  if(phase == Stopped) return;
  stopped = recoveryCause = reason;
  phase = Stopped;
  advanceGeneration();
  MessageFile::invalidate();
  discard(); // never flush, even indirectly via a file close
  SDFS.end();
}
// Bind before the first partition read. An unanswered CMD10 is not proof
// of a swap. Refuse this I/O; retain dirty bytes until failed probes span
// 30 s (six normal logger intervals, well below the 5 min DataStall watch).
// No timer alone discards data: another failure must confirm the outage.
inline bool check(Device* device){
  if(phase != Mounting && phase != Ready) return false;
  if(SdSlice::over()) return false;
#ifdef IOTAWATT_LAB
  ++probes;
#endif
  Identity cid;
  if(!device || !device->readCID(&cid)){
    readChecked = false;
    const uint32_t now = millis();
    if(cidFailures != UINT32_MAX) ++cidFailures;
    if(phase == Mounting){
      mountCidFailed = true;
      phase = Offline;
    } else {
      if(!failing || uint32_t(now - lastFailure) >= 30000){
        failing = true;
        if(reportCid != UINT8_MAX) ++reportCid;
        firstFailure = now;
      } else if(uint32_t(now - firstFailure) >= 30000) quiesce(Unresponsive);
      lastFailure = now;
    }
    return false;
  }
  failing = false;
  if(!card && phase == Mounting){
    card = device;
    identity = cid;
  }
  if(card == device && !memcmp(&cid, &identity, sizeof cid)) return true;
  if(phase == Ready) quiesce(Changed);
  else phase = Offline;
  return false;
}

inline bool ready(){ return phase == Ready; }
// CMD10 stops CMD18. Share a positive read check for one cooperative
// visit, including the entire FAT walk. Never grant a write on that basis.
inline void startVisit(){ readChecked = false; }
inline bool readable(Device* device){
  if(SdSlice::over() || (phase != Mounting && !ready())) return false;
  if(readChecked && card == device) return true;
  return readChecked = check(device);
}
inline bool current(uint32_t owner){ return ready() && owner == generation; }
inline bool writable(uint32_t owner){
  if(!canWrite() || !current(owner)) return false;
#ifdef IOTAWATT_HOST_TEST
  if(!hostCard || !hostCard->sectorGuard) return true;
#endif
  // Even a cache-only partial write must not acknowledge a missing card.
  return check(card);
}
// A card can be silent for a moment after a failed read. What comes next would
// fail too, and look like a missing card. Wait for it, but once per outage.
inline void settle(){
  const uint8_t reports = reportCid;
  while(card && ready() && !SdSlice::active && !(failing && uint32_t(millis() - firstFailure) >= 1200) &&
        !check(card) && failing) delay(50);
  if(!failing) reportCid = reports; // it's back: no message
}
// The mounted card answers a read and hasn't refused a write. Reading drops
// the cache: write a dirty line first, and say no this time.
inline bool healthy(){
#ifdef IOTAWATT_HOST_TEST
  if(!hostCard || !hostCard->sectorGuard) return canWrite();
#endif
  return canWrite() && !flushed() && probeRead();
}
inline bool begin(){
  if(phase != Offline) return false;
  advanceGeneration();
  MessageFile::invalidate();
  phase = Mounting;
  failing = false;
  startVisit();
  discard();
  card = nullptr;
  bool mounted = SDFS.begin();
#ifdef IOTAWATT_HOST_TEST
  if(mounted && hostCard){
    mounted = check(hostCard);
    hostCard->sectorGuard = [](bool write){ return write ? (canWrite() || probing) && check(hostCard) : readable(hostCard); };
    hostCard->rejected = rejected;
    hostCard->closeGuard = allowClose;
  }
#else
  // Fail closed if the linked driver did not cross the partition read gate.
  if(mounted && !card){ SDFS.end(); mounted = false; }
#endif
  if(phase != Mounting) return false;
  phase = mounted ? Ready : Offline;
  if(mounted) mountCidFailed = false;
  return mounted;
}
inline void rejectProbe(){
  if(phase == Stopped) return;
  phase = Offline;
  advanceGeneration();
  MessageFile::invalidate();
  discard();
  SDFS.end();
}

#ifdef IOTAWATT_LAB
#define PROBE_DIR LAB_DIR
#else
#define PROBE_DIR "/iotawatt"
#endif

// Both generations reserve only empty, clusterless, writable short names
// in this directory. Check the actual spelling, not a case-insensitive lookup.
#define PROBE_NAME "IWPROBE.TMP"
inline bool probeFile(FatFile& file, bool legacy){
  char name[14];
  // Keep the explicit directory veto even though FAT directories own a cluster.
  if(file.isDir() || file.isReadOnly() || file.isHidden() || file.isSystem() ||
     file.fileSize() || file.firstSector() || file.isLFN()) return false;
  const size_t n = file.getName(name,sizeof name);
  if(n == sizeof(PROBE_NAME)-1 && !strcmp_P(name,PSTR(PROBE_NAME))) return true;
  if(!legacy || n != 12 || name[0] != 'I' || name[1] != 'W' || strcmp_P(name+8,PSTR(".TMP"))) return false;
  for(int i=2; i<8; ++i)
    if(!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'A' && name[i] <= 'F'))) return false;
  return true;
}

// Walk actual directory entries: a path lookup alone can match a long
// name's short alias. FAT deletion doesn't move subsequent entries. Save
// only the offset; reopen and validate each candidate in the same visit.
inline bool sweepProbe(uint32_t& pos, bool legacy){
  FatFile dir, entry;
  char path[sizeof(PROBE_DIR)];
  strcpy_P(path,PSTR(PROBE_DIR));
  if(!dir.open(path,O_RDONLY) || !dir.seekSet(pos)) return false;
  while((canWrite() || probing) && ready() && !SdSlice::over() && entry.openNext(&dir)){
    const bool ours = probeFile(entry,legacy);
    if(!entry.close()) return false;
    const uint32_t next = dir.curPosition();
    if(ours){
      if(SdSlice::over() || !dir.seekSet(next-32) || !entry.openNext(&dir,O_RDWR) ||
         !probeFile(entry,legacy) || !entry.remove()) return false;
      pos = next;
      return true; // at most one unlink per visit
    }
    pos = next;
  }
  return false;
}

// CHECK_FLASH_PROGRAMMING=0: the *next* command pays for a write. Issue
// at most one directory update per visit. Hold no handle or permission
// between visits. Only an exclusive create can lead to a successful probe.
inline bool probeWrite(){
  SdSlice::Budget budget(64000);
  if(!blocked || !ready() || stage != Idle) return false;
  const Probe step = probe;
  probe = Create;
  if(!check(card)){ probeStalled = ready(); return false; }
  dropCache(); // verify from disk even if another reader visited in between
  char path[sizeof(PROBE_DIR "/" PROBE_NAME)];
  strcpy_P(path,PSTR(PROBE_DIR "/" PROBE_NAME));
  FatFile file;
  bool passed = false;
  probing = true;
  if(step == Create){
    if(!file.open(path,O_RDWR | O_CREAT | O_EXCL)) probe = Clear;
    else if(file.close()) probe = Verify;
  } else if(step == Clear){
    // A power-cut orphan earns no credit. Even if the card ignores the
    // unlink, only a subsequent exclusive create can reach Verify.
    uint32_t start = 0;
    sweepProbe(start,false);
  } else if(step == Confirm){
    // An ignored unlink isn't success. Distinguish EOF from a failed walk.
    FatFile dir;
    path[sizeof(PROBE_DIR)-1] = 0;
    passed = dir.open(path,O_RDONLY) && !file.open(&dir,path+sizeof(PROBE_DIR),O_RDONLY) &&
             !dir.getError() && dir.close();
  } else if(file.open(path,O_RDWR) && probeFile(file,false) && file.remove()){
    probe = Confirm;
  }
  const bool ok = probing && ready() && !SdSlice::over();
  // An explicit refusal is the supported read-only mode. Inconclusive
  // probes (including a busy timeout) must not feed DataStall forever.
  if(!ok) probe = Create;
  if(probe == Create) probeStalled = probing && ready() && !passed;
  probing = false;
  dropCache(); // never leave a refused directory sector in the read path
  return ok && passed;
}
#undef PROBE_NAME

// No implicit conversion to an unguarded handle. SdFat's destructor does
// not sync in the pinned build. Abandon stale handles rather than closing.
// Refuse even cached metadata changes until Publish. A sector-only
// write fence cannot prevent a dirty directory from flushing later.
class Fat {
  FatFile file;
  uint32_t owner = 0;
public:
  bool stale() const { return file && !current(owner); }
  explicit operator bool() const { return file && current(owner); }
  bool open(const char* path, int flags){
    if(!ready() || file || (!canWrite() && flags != O_RDONLY)) return false;
    owner = generation;
    return file.open(path, flags) && current(owner);
  }
  bool open(Fat* dir, const char* path, int flags){
    if(!*dir || file || (!canWrite() && flags != O_RDONLY)) return false;
    owner = dir->owner;
    return file.open(&dir->file, path, flags) && current(owner);
  }
  bool openNext(Fat* dir){
    if(!*dir || file) return false;
    owner = dir->owner;
    return file.openNext(&dir->file) && current(owner);
  }
  size_t getName(char* name, size_t size){ return *this ? file.getName(name,size) : 0; }
  bool isDir() const { return *this && file.isDir(); }
  bool isReadOnly() const { return !*this || file.isReadOnly(); }
  uint8_t getError() const { return *this ? file.getError() : 1; }
  uint32_t firstSector() const { return *this ? file.firstSector() : 0; }
  uint32_t fileSize() const { return *this ? file.fileSize() : 0; }
  uint32_t curPosition() const { return *this ? file.curPosition() : 0; }
  void fgetpos(fspos_t* pos){ if(*this) file.fgetpos(pos); else *pos = {}; }
  void fsetpos(const fspos_t* pos){ if(*this) file.fsetpos(pos); }
  bool seekSet(uint32_t pos){ return *this && file.seekSet(pos) && current(owner); }
  int read(uint8_t* data, size_t n){ return *this ? file.read(data,n) : -1; }
  size_t write(const uint8_t* data, size_t n){
    if(!file || !writable(owner)) return 0;
    const auto written = file.write(data,n);
    return current(owner) ? written : 0;
  }
  bool sync(){ return *this && file.sync() && current(owner); }
  bool close(){
    if(stale()){ file = FatFile(); return false; }
    return !file || (file.close() && current(owner));
  }
};

// Last release of a shared SDFS File calls both flush and close. Disarm
// both FatFile entry points while dropping a stale reference, even if a
// different generation is already Ready. Only flash may use owner zero.
class Stream;
template<class P> Stream open(const P& path, uint8_t mode = FILE_READ);
class Stream {
  File file;
  uint32_t owner = 0;
  bool valid() const { return !owner || current(owner); }
  void abandon(){
    suppressClose = true;
    file = File();
    suppressClose = false;
  }
  // No caller can retain a raw SD alias. ConfigFile alone wraps SPIFFS.
  friend class ::ConfigFile;
  template<class P> friend Stream open(const P&, uint8_t);
  explicit Stream(File f, uint32_t id): file(f), owner(id) {}
public:
  Stream() = default;
  Stream(const Stream&) = default;
  Stream& operator=(const Stream& next){
    if(this != &next){
      if(!valid()) abandon();
      file = next.file;
      owner = next.owner;
    }
    return *this;
  }
  ~Stream(){ if(!valid()) abandon(); }
  explicit operator bool() const { return valid() && file; }
  bool isDirectory(){ return valid() && file.isDirectory(); }
  const char* name(){ return valid() ? file.name() : nullptr; }
  void rewindDirectory(){ if(valid()) file.rewindDirectory(); }
  Stream openNextFile(){ return valid() ? Stream(file.openNextFile(),owner) : Stream(); }
  // Read the directory entry of this exact stream, not a second path walk.
  // Owner zero denotes SPIFFS, never an SDFSFileImpl. Like close(),
  // dirEntry() calls sync() and may flush dirty volume cache to the card.
  // A failed sync or changed generation must not produce a validator.
  bool fileStamp(uint32_t& modified, uint32_t& cluster){
    if(!owner || !*this || file.isDirectory()) return false;
#ifdef IOTAWATT_HOST_TEST
    return file.fileStamp(modified, cluster) && valid();
#else
    // Pinned core 3.1.2: like WebConnection, use typed pointers to the
    // protected base members. SD.open always constructs SDFSFileImpl.
    struct Handle : File { static auto impl(){ return &Handle::_p; } };
    struct Entry : sdfs::SDFSFileImpl { static auto fd(){ return &Entry::_fd; } };
    auto impl = static_cast<sdfs::SDFSFileImpl*>((file.*Handle::impl()).get());
    DirFat_t dir;
    if(!(impl->*Entry::fd())->dirEntry(&dir) || !valid()) return false;
    modified = (uint32_t(getLe16(dir.modifyDate)) << 16) | getLe16(dir.modifyTime);
    cluster = (uint32_t(getLe16(dir.firstClusterHigh)) << 16) | getLe16(dir.firstClusterLow);
    return true;
#endif
  }
  uint32_t size(){ return valid() ? file.size() : 0; }
  uint32_t position(){ return valid() ? file.position() : 0; }
  int available(){ return valid() ? file.available() : 0; }
  bool seek(uint32_t pos){ return valid() && file.seek(pos); }
  int read(){ return valid() ? file.read() : -1; }
  int read(uint8_t* data, size_t n){ return valid() ? file.read(data,n) : -1; }
  String readString(){ return valid() ? file.readString() : String(); }
  void setTimeout(uint32_t ms){ file.setTimeout(ms); }
  template<class T> bool find(T target){ return valid() && file.find(target); }
  template<class... A> bool findUntil(A... args){ return valid() && file.findUntil(args...); }
  size_t readBytesUntil(char c, char* buf, size_t n){ return valid() ? file.readBytesUntil(c,buf,n) : 0; }
  size_t write(const uint8_t* data, size_t n){
    if(!writable(owner)) return 0;
    const auto written = file.write(data,n);
    return valid() ? written : 0;
  }
  bool close(){
    if(!valid()){ abandon(); return false; }
    file.close();
    return valid();
  }
};

template<class P> Stream open(const P& path, uint8_t mode){
  if(!ready() || (!canWrite() && mode != FILE_READ)) return {};
  const auto owner = generation;
  return Stream(SD.open(path,mode),owner);
}
template<class P> bool exists(const P& path){ return ready() && SD.exists(path); }
template<class P> bool mkdir(const P& path){ return canWrite() && SD.mkdir(path); }
// A cut in SdFat mkdir can leave the initial empty file. Only reclaim
// these two system names, never an allocated (possibly shared) chain.
inline bool ensureLogDir(const String& path){
  if(!canWrite() || !path.length()) return false;
  Fat entry;
  if(!entry.open(path.c_str(), O_RDONLY)) return mkdir(path);
  if(entry.isDir()) return entry.close();
  const bool empty = !entry.fileSize() && !entry.firstSector();
  if(!entry.close() || !empty || (path != F("/iotawatt") && path != F("/iotawatt/integrations"))) return false;
  if(!healthy()) return false;
  const auto owner = generation;
  FatFile file;
  if(!file.open(path.c_str(), O_RDWR)) return false;
  if(file.isDir() || file.isReadOnly() || file.isHidden() || file.isSystem() ||
     file.fileSize() || file.firstSector() || !writable(owner)){
    if(current(owner)) file.close();
    return false;
  }
  return file.remove() && current(owner) && mkdir(path);
}
inline bool remove(const char* path){ return canWrite() && SD.remove(path); }
// A healthy mount may have hundreds of entries from older firmware.
inline void cleanupProbes(){
  // The logger's last sector would cost the whole budget. Stay pending
  // while it programs, looking every 3 s. Write a half-filled one now, as
  // the first directory read would, and sweep on the next visit instead.
  static uint32_t busyAt;
  if(uint32_t(millis() - busyAt) < 3000) return;
  if(card && card->isBusy()){ busyAt = millis(); return; }
  if(flushed()) return;
  SdSlice::Budget budget(16000);
  const uint32_t start = cleanupPos;
  cleanupPending = sweepProbe(cleanupPos,true) || (SdSlice::over() && cleanupPos != start);
}
#undef PROBE_DIR
inline bool rmdir(const char* path){ return canWrite() && SD.rmdir(path); }
inline bool rename(const char* from, const char* to){ return canWrite() && SDFS.rename(from,to); }
}
