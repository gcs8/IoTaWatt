#pragma once
#include "IotaLog.h"

// FatFile::rename links the new entry before unlinking the old one. A cut
// between directory-sector writes can leave two names on the same chain.
// Check *all* siblings (even two quarantines) and every owned log handle.
// No name/suffix matching, allocation walk, or attempt to repair the FAT.
inline bool sdUnique(const String& path, const IotaLog* except = nullptr){
  FatFile entry;
  if(!entry.open(path.c_str(), O_RDONLY)) return false;
  uint32_t sector = entry.firstSector();
  bool empty = !sector && !entry.fileSize();
  if(!entry.close()) return false;
  if(!sector) return empty;
  if(IotaLog::ownsSector(sector, except)) return false;

  int slash = path.lastIndexOf('/');
  String parent = slash > 0 ? path.substring(0,slash) : String("/");
  FatFile dir;
  if(!parent.length() || !dir.open(parent.c_str(), O_RDONLY)) return false;
  unsigned matches = 0;
  bool ok = dir.isDir();
  while(ok && entry.openNext(&dir)){
    if(entry.firstSector() == sector) ++matches;
    ok = entry.close() && matches <= 1;
  }
  ok = ok && !dir.getError() && matches == 1;
  return dir.close() && ok;
}

inline bool sdCanRemove(const String& path, const IotaLog* except = nullptr){
  if(path.length() && sdUnique(path, except)) return true;
  log("SD: shared or unreadable chain, not deleted: %s", path.c_str());
  return false;
}

// Missing is a no-op for replacement/cleanup. Never call remove after a
// failed existence check: a transient error isn't permission to unlink.
inline bool sdRemove(const String& path){
  return path.length() && (!SD.exists(path.c_str()) || (sdCanRemove(path) && SD.remove(path.c_str())));
}
