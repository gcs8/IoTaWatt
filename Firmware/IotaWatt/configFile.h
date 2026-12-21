#pragma once
#include "settings.h"
#include "remoteLog.h"
#include <SHA256.h>

String configSummary(SdMedia::Stream file, size_t end);
bool validSection(SdMedia::Stream file, size_t start, size_t n, bool array, bool object);

// A source is pinned only after successful validation. Negative values
// denote a read-only fallback, including when migration could not allocate.
enum ConfigSource { Legacy = -1, Older = -2, Flash = -3, FlashPrev = -4 };
void publishConfigFallback(bool upstream);
inline int& configSource(){ static int source = Legacy; return source; }

enum class MetricsAccess : uint8_t { Off, User, Open, Invalid };
inline MetricsAccess& metricsAccess(){ static MetricsAccess mode = MetricsAccess::Off; return mode; }

// Logical view of a legacy file, a flash backup or one bounded slot.
// Zero stagedLength means the header must already be committed.
class ConfigFile {
  SdMedia::Stream file;
  size_t offset = 0, length = 0;
  std::unique_ptr<char[]> section;
public:
  JsonDocument top;
  uint8_t hash[32];
  size_t size() const { return length; }
  void close(){ file.close(); }
  bool rewind(){ return file.seek(offset); }
  bool read(uint8_t* buf, size_t n){ return (size_t)file.read(buf,n) == n; }
  bool open(int source, size_t stagedLength = 0){
    Settings::Header h{};
    if(source >= 0){
      file = SdMedia::open(source ? F("/iotawatt/config.b") : F("/iotawatt/config.a"));
      offset = sizeof h;
      if(!file || file.size() != offset + Settings::ConfigMax || !read((uint8_t*)&h, sizeof h)) return false;
      if(!stagedLength && (h.magic != Settings::ConfigMagic || !h.generation)) return false;
      length = stagedLength ? stagedLength : h.length;
      if(!length || length > Settings::ConfigMax) return false;
    } else {
      if(source == Flash || source == FlashPrev){
        char p[20];
        strcpy_P(p, source == Flash ? PSTR(IOTA_CONFIG_PATH) : PSTR(IOTA_CONFIG_PATH ".prev"));
        file = SdMedia::Stream(spiffsOpenRead(p), 0); // flash has no SD generation
      }
      else file = SdMedia::open(source == Legacy ? F(IOTA_CONFIG_PATH) : F(IOTA_CONFIG_OLD_PATH));
      if(!file || file.isDirectory()) return false;
      length = file.size();
    }
    SHA256 sha;
    sha.reset();
    uint32_t crc = Settings::crc32(~0u, &h, offsetof(Settings::Header, crc));
    uint8_t buf[256];
    for(size_t left=length; left; ){
      size_t n = MIN(left, sizeof buf);
      if(!read(buf,n)) return false;
      sha.update(buf,n);
      if(source >= 0 && !stagedLength) crc = Settings::crc32(crc,buf,n);
      left -= n;
    }
    sha.finalize(hash, sizeof hash);
    return (source < 0 || stagedLength || ~crc == h.crc) && rewind();
  }
  bool parse(){
    if(!length || deserializeJson(top, configSummary(file, offset+length)) || !top.is<JsonObject>()) return false;
    for(JsonPair item : top.as<JsonObject>()){
      const char* name = item.key().c_str();
      bool array = !strcmp_P(name,PSTR("inputs")) || !strcmp_P(name,PSTR("outputs")) ||
                   !strcmp_P(name,PSTR("integrators"));
      bool remote = item.key().size() == 6 && !strcmp_P(name,PSTR("syslog"));
      bool object = remote || !strcmp_P(name,PSTR("device")) || !strcmp_P(name,PSTR("dstrule")) ||
                    !strcmp_P(name,PSTR("simsolar"));
      JsonArray location = item.value().as<JsonArray>();
      if(location.isNull()){
        if((array || object) && !item.value().isNull()) return false;
        continue;
      }
      unsigned start = location[0], n = location[1];
      if(start < offset || start >= offset+length || n < 2 || n >= offset+length-start ||
         !validSection(file,start,n,array,object)) return false;
    }
    return true;
  }
  MetricsAccess readMetrics() const {
    JsonVariantConst value = top[F("metrics")];
    if(value.isNull()) return MetricsAccess::Off;
    if(value.is<bool>()) return value.as<bool>() ? MetricsAccess::User : MetricsAccess::Off;
    JsonString mode = value.as<JsonString>();
    if(mode.size() == 4 && !strcmp_P(mode.c_str(),PSTR("open"))) return MetricsAccess::Open;
    return MetricsAccess::Invalid;
  }
  // Field errors are fatal to a web restore, never to boot-time metering.
  bool readSyslog(RemoteLog::Target& target){
    JsonArray location = top[F("syslog")];
    target = {};
    if(location.isNull()) return true;
    bool ok = target.parse(take(location));
    section.reset();
    return ok;
  }
  // The existing consumers accept a NUL-terminated section. Release the
  // previous one before allocating the next, never a whole config String.
  const char* take(JsonArray location){
    section.reset();
    unsigned start = location[0], n = location[1];
    if(!file.seek(start)) return nullptr;
    section.reset(new(std::nothrow) char[n+1]);
    if(!section || !read((uint8_t*)section.get(),n)) return nullptr;
    section[n] = 0;
    return section.get();
  }
};
