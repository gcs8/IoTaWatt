// The pinned ESP8266SdFat (core 3.1.2) compiled unchanged on the host over an in-memory block device.
// Only plain types cross this boundary: the library's FatFile, fspos_t and FsDateTime would collide
// with the shim's, so real_sdfat.cpp renames them and nothing here names a library type.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <memory>
#include <vector>

namespace RealSd {
// SdFat's own open flags (FsApiConstants.h, USE_FCNTL_H 0 as on the ESP8266).
enum : int { RDONLY = 0x00, WRONLY = 0x01, RDWR = 0x02, AT_END = 0x04, CREAT = 0x10, EXCL = 0x40 };
struct Op {                                      // one device sector operation, in order
  char kind;                                     // 'R' read, 'W' write, 'X' write rejected by the card
  uint32_t sector;
  bool operator==(const Op& o) const { return kind == o.kind && sector == o.sector; }
};
struct Media { std::map<uint32_t, std::array<uint8_t, 512>> sectors; };
struct Geometry { uint32_t reserved, fatSectors, clusters, sectorsPerCluster; };

class Card {
 public:
  explicit Card(Geometry g);                     // formats a blank FAT32 volume; call remount() before use
  ~Card();
  Card(const Card&) = delete;
  Card& operator=(const Card&) = delete;

  // Device
  std::vector<Op> trace;
  bool readOnly = false;
  uint32_t badFrom = 0, badCount = 0;            // sectors that fail every read
  bool heals = false;                            // until written: the card remaps them
  bool drops = false;                            // writes to them are lost, too
  bool refuses = false;                          // or refused
  std::set<uint32_t> bad;                        // more of them, anywhere
  std::set<uint32_t> healed;
  bool unread(uint32_t s) const { return (s - badFrom < badCount || bad.count(s)) && !healed.count(s); }
  void (*badRead)() = nullptr;                   // the time a failed read takes
  bool (*synth)(uint32_t sector, uint8_t* data) = nullptr;   // content of a huge file, until written
  std::set<uint32_t> written;
  uint32_t rejectFrom = 0;
  bool ignoreWrites = false;
  // Optional T3b backing. File descriptors live across simulated reboots.
  int image = -1;
  bool (*gate)(bool write) = nullptr;
  void (*rejected)() = nullptr;
  bool (*canDirty)(bool fat) = nullptr;          // the firmware's FsCache::prepare gate
  bool probeRead();
  void discardCache();
  bool flushed();
  bool isDir(int h);
  int failWriteAfter = -1;                       // the write after N more successes fails, once
  std::shared_ptr<Media> media;
  std::shared_ptr<Media> blank() const;
  bool remount();                                // FatVolume::begin again on the same volume object
  void clock(bool on);                           // FsDateTime::setCallback, as SDFS::begin installs one

  // FatVolume (SDFS forwards exists/mkdir/rmdir/remove/rename to these)
  bool exists(const char* path);
  bool mkdir(const char* path);
  bool rmdir(const char* path);
  bool remove(const char* path);
  bool rename(const char* from, const char* to);

  // FatFile handles: open returns a slot, or -1
  int open(const char* path, int oflag);
  int openAt(int parent, const char* path, int oflag);
  int next(int parent, int flags, char* name, size_t size);
  bool unlinkFile(int h);
  bool isLFN(int h);
  bool isHidden(int h);
  bool isSystem(int h);
  bool isReadOnly(int h);
  uint8_t getError(int h);
  int sdOpen(const char* path, bool write);      // SDFSImpl::open (SDFS.cpp:42-75) for "r" / "a+"
  size_t write(int h, const void* buf, size_t n);
  int read(int h, void* buf, size_t n);
  bool seekSet(int h, uint32_t pos);
  bool sync(int h);
  bool preallocate(int h, uint32_t bytes);
  bool close(int h);
  uint32_t fileSize(int h);
  uint32_t curPosition(int h);
  uint32_t firstSector(int h);
  void fgetpos(int h, uint32_t* position, uint32_t* cluster);   // FatFile::fgetpos / fsetpos
  void fsetpos(int h, uint32_t position, uint32_t cluster);

 private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};
}  // namespace RealSd
