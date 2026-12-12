#pragma once
#include <SD.h>

// FAT rename and remove can leave two names for one chain, or a name
// pointing at free clusters. Never unlink, rename or truncate either slot.
// All names are 8.3 inside the protected system directory.
namespace Settings {
enum Kind { Config, Auth };
constexpr uint32_t ConfigMagic = 0x31435749;
constexpr size_t ConfigMax = 16384, AuthMax = 1024;
struct Header { uint32_t magic, generation, length, crc; };
static_assert(sizeof(Header) == 16, "slot format");

inline uint32_t crc32(uint32_t crc, const void* bytes, size_t length){
  auto data = static_cast<const uint8_t*>(bytes);
  while(length--){
    crc ^= *data++;
    for(int i=0; i<8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
  }
  return crc;
}

// SDFS installs a global clock callback. SdFat marks even a same-size
// overwrite directory-dirty if that callback is set (FatFile::write).
// Suppress it only during the synchronous overwrite; restore on every exit.
struct NoTimestamp {
  decltype(FsDateTime::callback) saved = FsDateTime::callback;
  NoTimestamp(){ FsDateTime::callback = nullptr; }
  ~NoTimestamp(){ FsDateTime::callback = saved; }
};

class Slots {
  FatFile out;
  int target = -1;
  uint32_t written = 0, payloadCRC = ~0u;
  bool auth;
  uint32_t magic() const { return auth ? 0x31415749 : ConfigMagic; } // IWA1 / IWC1, little endian
  size_t capacity() const { return auth ? AuthMax : ConfigMax; }
  const char* name(int i) const {
    if(auth) return i ? "auth.b" : "auth.a";
    return i ? "config.b" : "config.a";
  }
  uint32_t generation[2] = {};
  uint32_t damaged = 0;
  // A single-byte staging tag distinguishes an interrupted write from
  // a committed record that later failed its checksum.
  static constexpr uint8_t Staging = 0xa5;
  bool allocated[2] = {};

  // Complete interrupted initial allocation by extending only. Never
  // advertise a record until the full allocation has been synced.
  bool allocate(int i){
    FatFile file;
    if(!open(file, i, O_RDWR | O_CREAT)) return false;
    const size_t end = sizeof(Header) + capacity();
    size_t size = file.fileSize();
    bool ok = size <= end && file.seekSet(size);
    // Even a partial first allocation that reaches header size must be
    // distinguishable from a truncated publication after a reset.
    uint8_t zeros[256] = {};
    if(!size) zeros[0] = Staging;
    while(ok && size < end){
      size_t n = MIN(end - size, sizeof zeros);
      ok = file.write(zeros, n) == n;
      zeros[0] = 0;
      size += n;
    }
    return file.close() && ok;
  }

  bool open(FatFile& file, int i, int flags){
    FatFile root, dir;
    if(!root.open("/", O_RDONLY)){ ioError = true; return false; }
    if(!dir.open(&root, "iotawatt", O_RDONLY)){
      if(root.getError()) ioError = true;
      return false;
    }
    if(!dir.isDir() || !file.open(&dir, name(i), flags)){
      if(!dir.isDir() || dir.getError()) ioError = true;
      return false;
    }
    if(file.isDir()){ ioError = true; return false; }
    return true;
  }

  uint32_t check(int i, String* text){
    FatFile file;
    if(!open(file, i, O_RDONLY)) return 0;
    Header h{};
    size_t size = file.fileSize();
    allocated[i] = size == capacity() + sizeof h;
    size_t n = MIN(size, sizeof h);
    if(n && file.read((uint8_t*)&h,n) != (int)n){ ioError = true; return 0; }
    if((h.magic & 255) == Staging) return 0;
    // Preserve a partial committed prefix as history even without a peer.
    // An empty prefix or an old, fully preallocated blank is not a record.
    if((n < sizeof h || allocated[i]) && !(h.magic | h.generation | h.length | h.crc)) return 0;
    hasRecord = true;
    if(!allocated[i] || h.magic != magic() || !h.generation || !h.length || h.length > capacity()){
      damaged = UINT32_MAX;
      return 0;
    }
    uint32_t crc = crc32(~0u, &h, offsetof(Header, crc));
    uint8_t buf[256];
    for(size_t left=h.length; left; ){
      size_t n = MIN(left, sizeof buf);
      if(file.read(buf,n) != (int)n || (text && !text->concat((const char*)buf,n))){
        ioError = true;
        return 0;
      }
      crc = crc32(crc, buf, n);
      left -= n;
    }
    if(~crc == h.crc) return h.generation;
    if(h.generation > damaged) damaged = h.generation;
    return 0;
  }

public:
  bool ioError = false, hasRecord = false;
  explicit Slots(Kind kind) : auth(kind == Auth){
    for(int i=0; i<2; ++i) generation[i] = check(i, nullptr);
    // Both files are allocated before publishing. A missing or truncated
    // peer might have held a newer credential, not an interrupted setup.
    if(hasRecord && (!allocated[0] || !allocated[1])) damaged = UINT32_MAX;
  }
  bool lostNewest() const {
    return damaged && damaged >= generation[0] && damaged >= generation[1];
  }
  int newest() const {
    if(!generation[0] && !generation[1]) return -1;
    return generation[1] > generation[0] ? 1 : 0;
  }
  bool read(int i, String& text){
    text = String();
    return i >= 0 && i <= 1 && generation[i] && check(i, &text) == generation[i];
  }
  int staging() const { return target; }
  size_t length() const { return written; }
  bool begin(int keep = -1){
    if(ioError || target >= 0) return false;
    if(!allocated[0] || !allocated[1]){
      if(!SD.exists(F("/iotawatt")) && !SD.mkdir("/iotawatt")) return false;
      for(int i=0; i<2; ++i) if(!allocated[i] && !allocate(i)) return false;
    }
    int current = newest();
    uint32_t next = current < 0 ? 1 : generation[current] + 1;
    if(!next) return false; // never wrap into an older generation
    // Config can reject the newest CRC-valid record on JSON validation.
    // In that case keep the older usable record, not the rejected one.
    if(keep >= 0 && (keep > 1 || !generation[keep])) return false;
    target = (keep < 0 ? current : keep) == 0 ? 1 : 0;
    if(!open(out, target, O_RDWR) || out.fileSize() != capacity()+sizeof(Header) ||
       !out.seekSet(out.fileSize()) || !out.seekSet(0)) return false;
    NoTimestamp guard;
    Header empty{Staging,0,0,0};
    return out.write((const uint8_t*)&empty, sizeof empty) == sizeof empty;
  }
  bool append(const uint8_t* data, size_t n){
    NoTimestamp guard;
    if(n > capacity()-written || out.write(data,n) != n) return false;
    written += n;
    payloadCRC = crc32(payloadCRC, data, n);
    return true;
  }
  bool finish(){
    bool ok = out.sync();
    return out.close() && ok && written;
  }
  void abandon(){ if(out) out.close(); }

  bool publish(){
    int current = newest();
    // Reserve generation 1 for the seed copy, so damage to that copy
    // cannot be mistaken for loss of the most recent password.
    if(!commit(current < 0 ? 2u : generation[current]+1)) return false;
    // The first copy is already durable. Failure to seed its twin must
    // not report the whole operation as failed and undo a password in RAM.
    if(current < 0 && !seedTwin()) log("Settings: only one initial copy saved.");
    return true;
  }
  bool save(const String& text, int keep = -1){
    if(!text.length() || text.length() > capacity() || !begin(keep)) return false;
    if(!append((const uint8_t*)text.c_str(), text.length())){ abandon(); return false; }
    return finish() && publish();
  }
private:
  // No commit until the staged file has passed the caller's validation.
  // Recheck the received bytes, not just the checksum of the SD readback.
  bool commit(uint32_t next){
    if(!written || target < 0 || out || !open(out, target, O_RDWR)) return false;
    Header h{magic(), next, written, 0};
    uint32_t crc = crc32(~0u, &h, offsetof(Header, crc)), received = ~0u;
    if(out.fileSize() != capacity()+sizeof h || !out.seekSet(sizeof h)) return false;
    uint8_t buf[256];
    for(size_t left=written; left; ){
      size_t n = MIN(left, sizeof buf);
      if(out.read(buf,n) != (int)n) return false;
      crc = crc32(crc, buf, n);
      received = crc32(received, buf, n);
      left -= n;
    }
    if(received != payloadCRC) return false;
    h.crc = ~crc;
    const uint8_t* bytes = (const uint8_t*)&h;
    NoTimestamp guard;
    bool ok = out.seekSet(1) && out.write(bytes+1, sizeof h-1) == sizeof h-1 &&
              out.seekSet(0) && out.write(bytes,1) == 1 && out.sync();
    if(!out.close() || !ok || check(target, nullptr) != h.generation) return false;
    generation[target] = h.generation;
    return true;
  }
  bool seedTwin(){
    FatFile first;
    if(!open(first,target,O_RDONLY) || !first.seekSet(sizeof(Header))) return false;
    Slots twin(auth ? Auth : Config);
    if(twin.newest() != target || !twin.begin(target)) return false;
    uint8_t buf[256];
    for(size_t left=written; left; ){
      size_t n = MIN(left, sizeof buf);
      if(first.read(buf,n) != (int)n || !twin.append(buf,n)){ twin.abandon(); return false; }
      left -= n;
    }
    if(!twin.finish() || twin.payloadCRC != payloadCRC || !twin.commit(1)) return false;
    generation[twin.target] = 1;
    return true;
  }
};
}
