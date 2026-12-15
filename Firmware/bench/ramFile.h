#pragma once

// Only the file boundary is synthetic. IotaLog owns positioning, record
// validation, serial numbers, cache, search and publication as usual.
class BenchFile {
  uint8_t* data = nullptr;
  uint32_t limit = 0, pos = 0, used = 0;
public:
  void attach(uint8_t* buffer, uint32_t size){ data = buffer; limit = size; }
  explicit operator bool() const { return data != nullptr; }
  bool open(const char*, int){ return false; }
  bool close(){ data = nullptr; return true; }
  bool sync() const { return data != nullptr; }
  uint32_t firstSector() const { return 0; }
  uint32_t curPosition() const { return pos; }
  uint32_t fileSize() const { return used; }
  bool seekSet(uint32_t offset){
    if(offset > used) return false;
    pos = offset;
    return true;
  }
  void fgetpos(fspos_t* p){ p->position = pos; p->cluster = pos ? (pos-1)/4096+2 : 0; }
  void fsetpos(const fspos_t* p){ pos = p->position; }
  size_t read(uint8_t* out, size_t n){
    if(!data || pos > used || n > used-pos) return 0;
    memcpy(out, data+pos, n);
    pos += n;
    return n;
  }
  size_t write(const uint8_t* in, size_t n){
    if(!data || pos > limit || n > limit-pos) return 0;
    memcpy(data+pos, in, n);
    pos += n;
    if(pos > used) used = pos;
    return n;
  }
};
