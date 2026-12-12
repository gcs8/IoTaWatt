#pragma once
#include <SD.h>

// One writer at a time. SD's File::flush/close lose SdFat errors. Use the
// mounted volume directly and never open a committed generation for write.
namespace Settings {
inline bool begin(FatFile& out, const String& tmp){
  return tmp.length() && (!SD.exists(tmp) || SD.remove(tmp.c_str())) &&
         out.open(tmp.c_str(), O_RDWR | O_CREAT | O_EXCL);
}

inline bool finish(FatFile& out){
  bool synced = out.sync();
  return out.close() && synced;
}

inline bool stage(const String& path, const uint8_t* bytes, size_t size){
  FatFile out;
  String tmp = path + F(".tmp");
  if(!path.length() || tmp.length() != path.length()+4 || !begin(out, tmp)) return false;
  bool written = out.write(bytes, size) == size;
  return finish(out) && written;
}

inline bool stage(const String& path, File& source){
  FatFile out;
  String tmp = path + F(".tmp");
  if(!source || !path.length() || tmp.length() != path.length()+4 || !begin(out, tmp)) return false;
  uint8_t buf[256];
  size_t left = source.size();
  while(left){
    size_t n = left < sizeof buf ? left : sizeof buf;
    if((size_t)source.read(buf, n) != n || out.write(buf, n) != n) break;
    left -= n;
  }
  return finish(out) && !left;
}

// Only after validation of the closed tmp. Retire the oldest backup while
// the current name still exists. A reset between renames leaves .prev.
inline bool publish(const String& path){
  String tmp = path + F(".tmp"), prev = path + F(".prev");
  if(!path.length() || tmp.length() != path.length()+4 || prev.length() != path.length()+5) return false;
  bool rotate = SD.exists(path);
  if(rotate){
    if(SD.exists(prev) && !SD.remove(prev.c_str())) return false;
    if(!SDFS.rename(path, prev)) return false;
  }
  if(SDFS.rename(tmp, path)) return true;
  if(rotate && !SDFS.rename(prev, path)) log("Settings: restore %s failed", path.c_str());
  return false;
}

inline bool replace(const String& path, const char* bytes, size_t size){
  return stage(path, (const uint8_t*)bytes, size) && publish(path);
}

// Explicit deletion: retire the backups first so recovery never undoes it.
inline bool erase(const String& path){
  if(!path.length()) return false;
  for(String suffix : {String(F(".tmp")), String(F(".prev"))}){
    String sidecar = path + suffix;
    if(!suffix.length() || sidecar.length() != path.length()+suffix.length() ||
       (SD.exists(sidecar) && !SD.remove(sidecar.c_str()))) return false;
  }
  return !SD.exists(path) || SD.remove(path.c_str());
}

inline void recover(const String& path){
  if(!path.length() || SD.exists(path)) return;
  String prev = path + F(".prev");
  if(prev.length() == path.length()+5 && SD.exists(prev) && !SDFS.rename(prev, path))
    log("Settings: restore %s failed", path.c_str());
}
}
