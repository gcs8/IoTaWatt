#pragma once
#include "settings.h"
#include <SHA256.h>

String configSummary(const String& text);

// A source is pinned only after successful validation. Negative values
// denote a read-only fallback, including when migration could not allocate.
enum ConfigSource { Legacy = -1, Older = -2, Flash = -3, FlashPrev = -4 };
inline int& configSource(){ static int source = Legacy; return source; }

inline bool readConfig(int source, String& data){
  if(source >= 0) return Settings::Slots(Settings::Config).read(source, data);
  if(source == Flash || source == FlashPrev){
    data = spiffsRead(source == Flash ? IOTA_CONFIG_PATH : IOTA_CONFIG_PATH ".prev");
    return data.length() != 0;
  }
  File file = SD.open(source == Legacy ? IOTA_CONFIG_PATH : IOTA_CONFIG_OLD_PATH);
  if(!file || file.isDirectory() || !file.size() || file.size() > Settings::ConfigMax) return false;
  data = file.readString();
  return data.length() == file.size();
}

// Keep the raw JSON for the header hash, slot write and browser. Once
// validated, split this same buffer into NUL-terminated sections in place.
class ConfigFile {
  String& data;
public:
  JsonDocument top;
  explicit ConfigFile(String& text) : data(text) {}
  bool parse(){
    if(!data.length() || data.length() > Settings::ConfigMax ||
       deserializeJson(top, configSummary(data)) || !top.is<JsonObject>()) return false;
    for(JsonPair item : top.as<JsonObject>()){
      const char* name = item.key().c_str();
      bool array = !strcmp_P(name,PSTR("inputs")) || !strcmp_P(name,PSTR("outputs")) ||
                   !strcmp_P(name,PSTR("integrators"));
      bool object = !strcmp_P(name,PSTR("device")) || !strcmp_P(name,PSTR("dstrule")) ||
                    !strcmp_P(name,PSTR("simsolar"));
      JsonArray location = item.value().as<JsonArray>();
      if(location.isNull()){
        if((array || object) && !item.value().isNull()) return false;
        continue;
      }
      unsigned start = location[0], length = location[1];
      JsonDocument check;
      if(start >= data.length() || length < 2 || length >= data.length() - start ||
         deserializeJson(check, data.c_str()+start, length)) return false;
      if((array && !check.is<JsonArray>()) || (object && !check.is<JsonObject>())) return false;
    }
    return true;
  }
  const char* take(JsonArray location){
    unsigned start = location[0], length = location[1];
    data.setCharAt(start + length, 0);
    return data.c_str() + start;
  }
};

inline void configHash(const String& data, uint8_t* hash){
  SHA256 sha;
  sha.reset();
  sha.update(data.c_str(), data.length());
  sha.finalize(hash, 32);
}
