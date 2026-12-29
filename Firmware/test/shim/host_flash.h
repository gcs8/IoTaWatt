#pragma once
inline bool hostFlashUnavailable;
inline bool spiffsUnavailable(){ return hostFlashUnavailable; }
// Stream a flash file without copying it into an SD fixture or a String.
inline File spiffsOpenRead(const char* path){
  auto it = hostSpiffs.find(path);
  if(it == hostSpiffs.end()) return File();
  auto d = std::make_shared<HostFileData>();
  d->size = it->second.size();
  d->generator = [it](uint64_t pos, uint8_t* p, size_t n){ memcpy(p,it->second.data()+pos,n); };
  return File(d,false,path);
}
