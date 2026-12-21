#pragma once
#include <SD.h>

namespace MessageFile {
// One mount, one path, one nonzero first sector. Never authorize an unlink.
inline uint32_t checkedSector = 0;
inline void invalidate(){ checkedSector = 0; }
}

// Cooperative loop only. No filesystem calls from timers or interrupts.
// A failed boot probe may try another rate. Once published, losing the
// volume is terminal for this boot: even reinserting it cannot thaw a writer.
namespace SdMedia {
enum Phase : uint8_t { Offline, Mounting, Ready, Stopped };
inline uint32_t generation = 1;
#ifdef IOTAWATT_HOST_TEST
// Native fixtures normally start with an already mounted in-memory SD.
using Device = HostCardHooks;
using Identity = uint32_t;
inline Phase phase = Ready;
inline void discard(){ hasSD = false; if(hostCard) hostCard->discardCache(); }
#else
using Device = DedicatedSpiCard;
using Identity = cid_t;
inline Phase phase = Offline;
void discard();
#endif
inline Device* card;
inline Identity identity;

// Record the cause here, but do not re-enter the logger or filesystem
// inside a card command. Boot drains the events on the cooperative thread.
enum StopReason : uint8_t { None, Requested, Changed, Unresponsive };
inline StopReason stopped;
inline bool mountCidFailed;
inline bool failing;
inline uint32_t firstFailure;
inline bool readChecked;
inline bool suppressClose;
inline bool allowClose(){ return !suppressClose; }

inline void quiesce(StopReason reason = Requested){
  if(phase == Stopped) return;
  stopped = reason;
  phase = Stopped;
  ++generation;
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
  Identity cid;
  if(!device || !device->readCID(&cid)){
    readChecked = false;
    if(phase == Mounting){
      mountCidFailed = true;
      phase = Offline;
    } else if(!failing){
      failing = true;
      firstFailure = millis();
    } else if(uint32_t(millis() - firstFailure) >= 30000) quiesce(Unresponsive);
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
  if(phase != Mounting && !ready()) return false;
  if(readChecked && card == device) return true;
  return readChecked = check(device);
}
inline bool current(uint32_t owner){ return ready() && owner == generation; }
inline bool writable(uint32_t owner){
  if(!current(owner)) return false;
#ifdef IOTAWATT_HOST_TEST
  if(!hostCard || !hostCard->sectorGuard) return true;
#endif
  // Even a cache-only partial write must not acknowledge a missing card.
  return check(card);
}
inline bool begin(){
  if(phase != Offline) return false;
  ++generation;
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
    hostCard->sectorGuard = [](bool write){ return write ? ready() && check(hostCard) : readable(hostCard); };
    hostCard->closeGuard = allowClose;
  }
#else
  // Fail closed if the linked driver did not cross the partition read gate.
  if(mounted && !card){ SDFS.end(); mounted = false; }
#endif
  if(phase != Mounting) return false;
  phase = mounted ? Ready : Offline;
  return mounted;
}
inline void rejectProbe(){
  if(phase == Stopped) return;
  phase = Offline;
  ++generation;
  MessageFile::invalidate();
  discard();
  SDFS.end();
}

// No implicit conversion to an unguarded handle. SdFat's destructor does
// not sync in the pinned build. Abandon stale handles rather than closing.
class Fat {
  FatFile file;
  uint32_t owner = 0;
public:
  bool stale() const { return file && !current(owner); }
  explicit operator bool() const { return file && current(owner); }
  bool open(const char* path, int flags){
    if(!ready() || file) return false;
    owner = generation;
    return file.open(path, flags) && current(owner);
  }
  bool open(Fat* dir, const char* path, int flags){
    if(!*dir || file) return false;
    owner = dir->owner;
    return file.open(&dir->file, path, flags) && current(owner);
  }
  bool openNext(Fat* dir){
    if(!*dir || file) return false;
    owner = dir->owner;
    return file.openNext(&dir->file) && current(owner);
  }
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
    return file && writable(owner) ? file.write(data,n) : 0;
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
class Stream {
  File file;
  uint32_t owner = 0;
  bool valid() const { return !owner || current(owner); }
  void abandon(){
    suppressClose = true;
    file = File();
    suppressClose = false;
  }
public:
  Stream() = default;
  explicit Stream(File f, uint32_t id): file(f), owner(id) {}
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
  size_t write(const uint8_t* data, size_t n){ return writable(owner) ? file.write(data,n) : 0; }
  bool close(){
    if(!valid()){ abandon(); return false; }
    file.close();
    return valid();
  }
};

template<class P> Stream open(const P& path, uint8_t mode = FILE_READ){
  if(!ready()) return {};
  const auto owner = generation;
  return Stream(SD.open(path,mode),owner);
}
template<class P> bool exists(const P& path){ return ready() && SD.exists(path); }
template<class P> bool mkdir(const P& path){ return ready() && SD.mkdir(path); }
inline bool remove(const char* path){ return ready() && SD.remove(path); }
inline bool rmdir(const char* path){ return ready() && SD.rmdir(path); }
inline bool rename(const char* from, const char* to){ return ready() && SDFS.rename(from,to); }
}
