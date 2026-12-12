#include "Arduino.h"
#include "FS.h"
#include "spiffs.h"
#include <ArduinoJson.h>

/********************************************************************************************************************
 * 
 *      SPIFFS FS access routines.
 * 
 *      SD and Spiffs are mutually exclusive in the same namespace.
 *      Do all the spiffs work exclusively in this module. It's different enough from
 *      the SD file system that it makes sense to have a layer between anyway.  This way
 *      a directory structure similar to FAT can be emulated somewhat.
 * 
 * ****************************************************************************************************************/

static int8_t mountState = 0;

bool spiffsBegin(){
    // begin() normally formats a damaged filesystem. Latch failure for this
    // boot so later reads and writes cannot retry with the core defaults.
    if(!mountState) mountState = SPIFFS.setConfig(SPIFFSConfig{false}) && SPIFFS.begin() ? 1 : -1;
    return mountState > 0;
}

bool spiffsRename(const char* from, const char* to){
    if(!spiffsBegin()) return false;
    String prev = String(to) + ".prev";
    if(prev.length() != strlen(to)+5) return false;
    if(SPIFFS.exists(to)){
        if(SPIFFS.exists(prev) && !SPIFFS.remove(prev)) return false;
        if(!SPIFFS.rename(to, prev.c_str())) return false;
    }
    return SPIFFS.rename(from, to);
}
//************************************* Write a file to the SPIFFS****************************************************
size_t spiffsWrite(const char* path, const String& contents, bool append){
    return spiffsWrite(path, (uint8_t*)contents.c_str(), contents.length(), append);
}

size_t spiffsWrite(const char* path, uint8_t* buf, size_t len, bool append){
    if( ! spiffsBegin()) return 0;
    File file = SPIFFS.open(path, append ? "a" : "w");
    if(file){
        size_t written = file.write(buf, len);
        file.close();
        return written;     
    }
    return 0;
}
//************************************* read a file from the SPIFFS ****************************************************
File spiffsOpenWrite(const char* path){
    return spiffsBegin() ? SPIFFS.open(path, "w") : File();
}

File spiffsOpenRead(const char* path){
    return spiffsBegin() ? SPIFFS.open(path, "r") : File();
}

String spiffsRead(const char* path){
    if( ! spiffsBegin()) return String("");
    File file = SPIFFS.open(path, "r");
    String contents;
    if(file){
       contents = file.readString();
       if(contents.length() != file.size()) contents = String();
       file.close(); 
    }
    return contents;
}
//************************************* remove a file from the SPIFFS ****************************************************
bool spiffsRemove(const char* path){
    if( ! spiffsBegin()) return false;
        // B140: openDir() matches every file whose name starts with path, so removing /table.txt also
        // removed /table.txt.bak. A file is removed by its own name. SPIFFS has no folders: the Files page
        // shows the names with a '/' in them as folders (spiffsDirectory), and deleting one of those takes
        // the files under it, path + "/...", and nothing else. False when nothing was removed.
    if(SPIFFS.exists(path)) return SPIFFS.remove(path);
    String folder = path;
    folder += "/";
    bool removed = false;
    Dir dir = SPIFFS.openDir(folder);
    while(dir.next()){
        if(SPIFFS.remove(dir.fileName())) removed = true;
    }
    return removed;
}
//************************************* does a SPIFFS path exist? ****************************************************
bool spiffsFileExists(const char* path){
   if( ! spiffsBegin()) return false;
   return SPIFFS.exists(path); 
}
//************************************* return a Json array with pseudo directory elements *******************************
String spiffsDirectory(String path){
    if( ! spiffsBegin()) return String("[]");
    Dir dir = SPIFFS.openDir(path);
    JsonDocument jsonDoc;
    JsonArray array = jsonDoc.to<JsonArray>();
    while(dir.next()){
      String name = dir.fileName().substring(path.length()+1);

            // Skip duplicate "directories"

      if(name.indexOf('/') > 0){                    
        int i = 0;  
        for(; i<array.size(); i++){
            if(name.substring(0,name.indexOf('/')).equals(array[i]["name"].as<const char*>())) break; 
        }
        if(i != array.size()) continue;   
      }

            // Add a new entry

      JsonObject object = array.add<JsonObject>();
      if(name.indexOf('/') > 0){
        object["type"] = "dir";
        object["name"] = name.substring(0,name.indexOf('/'));
      } else {
        object["type"] = "file";
        object["name"] = name;
      }
    }
    String response;
    serializeJson(array, response);
    return response;
}
