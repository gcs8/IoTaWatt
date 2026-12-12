#pragma once
#include <memory>

// JsonSummary alone doesn't parse the nested sections. Check each section
// with the real parser before touching live settings; retain only its compact
// text, not another document tree. Applying then needs no further SD reads.
class ConfigFile {
  struct Section {
    int offset;
    std::unique_ptr<char[]> text;
  };
  std::unique_ptr<Section[]> sections;
  size_t count = 0;
public:
  JsonDocument top;
  bool parse(File& file){
    if(!file || file.isDirectory() || !file.seek(0)) return false;
    String summary = JsonSummary(file, 1);
    if(deserializeJson(top, summary) || !top.is<JsonObject>()) return false;
    sections.reset(new(std::nothrow) Section[top.size()]);
    if(!sections) return false;
    for(JsonPair item : top.as<JsonObject>()){
      const char* name = item.key().c_str();
      bool array = !strcmp_P(name,PSTR("inputs")) || !strcmp_P(name,PSTR("outputs")) ||
                   !strcmp_P(name,PSTR("integrators")) || !strcmp_P(name,PSTR("VT")) || !strcmp_P(name,PSTR("CT"));
      bool object = !strcmp_P(name,PSTR("device")) || !strcmp_P(name,PSTR("dstrule")) ||
                    !strcmp_P(name,PSTR("simsolar"));
      JsonArray location = item.value().as<JsonArray>();
      if(location.isNull()){
        if((array || object) && !item.value().isNull()) return false;
        continue;
      }
      Section& section = sections[count++];
      section.offset = location[0].as<int>();
      section.text.reset(JsonDetail(file, location));
      JsonDocument check;
      if(!section.text || deserializeJson(check, section.text.get())) return false;
      if((array && !check.is<JsonArray>()) || (object && !check.is<JsonObject>())) return false;
    }
    return true;
  }

  bool tables() const {
    return top[F("version")].is<const char*>() && top[F("CT")].is<JsonArrayConst>() &&
           top[F("VT")].is<JsonArrayConst>();
  }

  char* take(JsonArray location){
    for(size_t i=0; i<count; i++){
      if(sections[i].offset == location[0].as<int>()) return sections[i].text.release();
    }
    return nullptr;
  }
};
