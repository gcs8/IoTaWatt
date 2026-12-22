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
inline void advanceGeneration(){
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

// The only write allowed on a blocked mount. Exclusive creation of a
// zero-length short name needs no data cluster. Never modify a pre-existing
// file, retry old bytes or write raw sectors. A power cut can leave an empty
// entry; use a different name next time. No other service runs in this call.
inline bool probeWrite(){
  if(!blocked || !ready() || stage != Idle || !check(card)) return false;
  char path[sizeof(PROBE_DIR) + 13];
  snprintf_P(path, sizeof path, PSTR(PROBE_DIR "/IW%06X.TMP"), unsigned(millis() & 0xffffff));
  FatFile file;
  probing = true;
  bool ok = file.open(path, O_RDWR | O_CREAT | O_EXCL) && file.close();
  if(ok && probing && ready()){
    // A dying card can also acknowledge but ignore writes. Verify the
    // exclusive entry from media before removing our own empty file.
    dropCache();
    ok = file.open(path,O_RDONLY) && !file.isDir() && !file.fileSize() &&
         !file.firstSector() && file.close() && SD.remove(path);
  }
  ok = ok && probing && ready();
  probing = false;
  if(!ok) dropCache(); // a failed probe must not wedge the next read either
  return ok;
}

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
inline bool remove(const char* path){ return canWrite() && SD.remove(path); }
// A power cut can strand a probe. Sweep once after publication, never
// during a private mount. Only the exact, clusterless 8.3 names are ours.
// Keep one 16 ms budget, not one per entry. A large directory can leave
// harmless empty files for the next mount. Never restart at the head on
// every visit or retain a directory cursor across unrelated mutations.
inline void cleanupProbes(){
  cleanupPending = false;
  SdSlice::Budget budget(16000);
  Fat dir, entry;
  char path[sizeof(PROBE_DIR) + 14];
  strcpy_P(path,PSTR(PROBE_DIR));
  if(!dir.open(path,O_RDONLY)) return;
  path[sizeof(PROBE_DIR)-1] = '/';
  char* name = path + sizeof(PROBE_DIR);
  while(canWrite() && !SdSlice::over() && entry.openNext(&dir)){
    // Keep the explicit directory veto even though FAT directories own a cluster.
    bool probe = !entry.isDir() && !entry.isReadOnly() && !entry.fileSize() && !entry.firstSector() &&
                 entry.getName(name,14) == 12 && name[0] == 'I' && name[1] == 'W' &&
                 name[8] == '.' && name[9] == 'T' && name[10] == 'M' && name[11] == 'P';
    for(int i=2; probe && i<8; ++i)
      probe = (name[i] >= '0' && name[i] <= '9') || (name[i] >= 'A' && name[i] <= 'F');
    if(!entry.close() || (probe && (SdSlice::over() || !remove(path)))) break;
  }
  dir.close();
}
#undef PROBE_DIR
inline bool rmdir(const char* path){ return canWrite() && SD.rmdir(path); }
inline bool rename(const char* from, const char* to){ return canWrite() && SDFS.rename(from,to); }
}
