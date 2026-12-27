#pragma once
#include "IotaLog.h"

// FatFile::rename links the new entry before unlinking the old one. A cut
// between directory-sector writes can leave two names on the same chain.
// Check *all* siblings (even two quarantines) and every owned log handle.
// No name/suffix matching, allocation walk, or attempt to repair the FAT.
// Only the message writer can reuse a positive sibling scan. Always reopen
// the entry and recheck live owners. The caller invalidates on failure.
inline bool sdUnique(const String& path, const IotaLog* except = nullptr, uint32_t* checked = nullptr){
  SdMedia::Fat entry;
  if(!entry.open(path.c_str(), O_RDONLY)) return false;
  uint32_t sector = entry.firstSector();
  bool empty = !sector && !entry.fileSize();
  if(!entry.close()) return false;
  if(!sector){
    if(checked) *checked = 0;
    return empty;
  }
  if(IotaLog::ownsSector(sector, except)) return false;
  if(checked && *checked == sector) return true;

  int slash = path.lastIndexOf('/');
  String parent = slash > 0 ? path.substring(0,slash) : String("/");
  SdMedia::Fat dir;
  if(!parent.length() || !dir.open(parent.c_str(), O_RDONLY)) return false;
  unsigned matches = 0;
  bool ok = dir.isDir();
  while(ok && entry.openNext(&dir)){
    if(entry.firstSector() == sector) ++matches;
    ok = entry.close() && matches <= 1;
  }
  ok = ok && !dir.getError() && matches == 1;
  if(!dir.close() || !ok) return false;
  if(checked) *checked = sector;
  return true;
}

inline bool sdCanRemove(const String& path, const IotaLog* except = nullptr){
  if(path.length() && sdUnique(path, except)) return true;
  log("SD: shared or unreadable chain, not deleted: %s", path.c_str());
  return false;
}

// Missing is a no-op for replacement/cleanup. Never call remove after a
// failed existence check: a transient error isn't permission to unlink.
inline bool sdRemove(const String& path){
  // An interrupted unlink can free the chain but leave its name behind.
  // Invalidate before even logging a failed safety check. FAT ignores case.
  if(!path.length()) return false;
  if(!strcasecmp_P(path.c_str(), PSTR(IOTA_MESSAGE_LOG_PATH))) MessageFile::invalidate();
  return SdMedia::exists(path.c_str()) ?
      sdCanRemove(path) && SdMedia::remove(path.c_str()) : SdMedia::ready();
}
