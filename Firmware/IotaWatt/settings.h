#pragma once
#include <SD.h>

// FAT rename and remove can leave two names for one chain, or a name
// pointing at free clusters. Never unlink, rename or truncate either slot.
// All names are 8.3 inside the protected system directory.
namespace Settings {
enum Kind { Config, Auth };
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
  bool auth;
  uint32_t magic() const { return auth ? 0x31415749 : 0x31435749; } // IWA1 / IWC1, little endian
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
    uint8_t zeros[256] = {};
    while(ok && size < end){
      size_t n = MIN(end - size, sizeof zeros);
      ok = file.write(zeros, n) == n;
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
    Header h;
    if(file.fileSize() != capacity() + sizeof h) return 0;
    allocated[i] = true;
    if(file.read((uint8_t*)&h, sizeof h) != sizeof h){ ioError = true; return 0; }
    if((h.magic & 255) == Staging || !(h.magic | h.generation | h.length | h.crc)) return 0;
    hasRecord = true;
    if(h.magic != magic() || !h.generation || !h.length || h.length > capacity()){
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
  bool save(const String& text, int keep = -1){
    if(ioError || !text.length() || text.length() > capacity()) return false;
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
    int target = (keep < 0 ? current : keep) == 0 ? 1 : 0;
    Header h{magic(), next, (uint32_t)text.length(), 0};
    h.crc = ~crc32(crc32(~0u, &h, offsetof(Header, crc)), text.c_str(), h.length);
    FatFile file;
    if(!open(file, target, O_RDWR) || file.fileSize() != capacity()+sizeof h ||
       !file.seekSet(file.fileSize()) || !file.seekSet(0)) return false;
    NoTimestamp guard;
    // Publish the header last. A cut before this sync can only damage the
    // inactive generation, including when the old and new lengths differ.
    Header empty{Staging,0,0,0};
    const uint8_t* bytes = (const uint8_t*)&h;
    bool ok = file.write((const uint8_t*)&empty, sizeof empty) == sizeof empty &&
              file.write((const uint8_t*)text.c_str(), h.length) == h.length && file.sync() &&
              file.seekSet(1) && file.write(bytes+1, sizeof h-1) == sizeof h-1 &&
              file.seekSet(0) && file.write(bytes,1) == 1 && file.sync();
    if(!file.close() || !ok || check(target, nullptr) != next) return false;
    generation[target] = next;
    return true;
  }
};
}
