// Host test stand-in for the ESP8266 SPIFFS filesystem (FS.h), for spiffs.cpp only.
//
// SPIFFS is flat, as on the device (core 3.1.2 SPIFFSImpl): a file name is the whole path, there are no
// directories, and openDir(prefix) iterates every file whose name starts with prefix, fileName() being
// the whole name. Not compatible with host_fs.h (the SD stand-in): a suite includes one or the other.
#pragma once
#include <map>
#include <string>
#include <vector>
#include "Arduino.h"

class File {
 public:
  File() {}
  File(std::string* d, const char* mode) : _d(d) { if(mode[0] == 'w') d->clear(); }
  explicit operator bool() const { return _d != nullptr; }
  size_t write(const uint8_t* b, size_t n) { if(!_d) return 0; _d->append((const char*)b, n); return n; }
  size_t size() const { return _d->size(); }
  void flush() {}
  String readString() { return _d ? String(_d->c_str()) : String(); }
  void close() { _d = nullptr; }
 private:
  std::string* _d = nullptr;
};

class Dir {
 public:
  Dir(std::vector<std::string> names) : _names(names) {}
  bool next() { return ++_i < (int)_names.size(); }
  String fileName() const { return String(_names[_i].c_str()); }
 private:
  std::vector<std::string> _names; int _i = -1;
};

struct SPIFFSConfig { bool autoFormat; };
struct HostSpiffs {
  bool damaged = false, autoFormat = true;
  bool setConfig(SPIFFSConfig cfg) { autoFormat = cfg.autoFormat; return true; }
  std::map<std::string, std::string> files;
  bool begin() { return !damaged || (autoFormat && format()); }
  int cutAfterRename = -1;                         // the power fails after this many more renames
  bool full = false;                               // no room to rename while a staged edit takes it
  bool rename(const char* from, const char* to) {
    if(!files.count(from) || files.count(to)) return false;      // SPIFFS doesn't replace a file
    if(full) for(auto& f : files) if(f.first.rfind("/.edit-", 0) == 0 && f.second.size()) return false;
    if(cutAfterRename == 0) throw 0;
    if(cutAfterRename > 0) --cutAfterRename;
    files[to] = files[from]; files.erase(from); return true;
  }
  unsigned formats = 0;
  bool format() { ++formats; damaged = false; files.clear(); return true; }
  File open(const char* p, const char* mode) {
    auto it = files.find(p);
    if(it == files.end()){ if(mode[0] == 'r') return File(); it = files.emplace(p, "").first; }
    return File(&it->second, mode);
  }
  File open(const String& p, const char* mode) { return open(p.c_str(), mode); }
  bool exists(const char* p) { return files.count(p) > 0; }
  bool exists(const String& p) { return exists(p.c_str()); }
  bool remove(const char* p) { return files.erase(p) > 0; }
  bool remove(const String& p) { return remove(p.c_str()); }
  Dir openDir(const char* prefix) {
    std::vector<std::string> v; std::string pre = String(prefix).c_str();  // the core copies it, too
    for(auto& f : files) if(f.first.rfind(pre, 0) == 0) v.push_back(f.first);
    return Dir(v);
  }
  Dir openDir(const String& prefix) { return openDir(prefix.c_str()); }
};
inline HostSpiffs SPIFFS;