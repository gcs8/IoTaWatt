#include "Arduino.h"
#include "FS.h"
#include "spiffs.h"
#include "editStage.h"
#include <ArduinoJson.h>
#ifdef ESP8266
#include <flash_hal.h>
#include "messageLog.h"
#endif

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

// Core 3.1.2 spiffs_nucleus.h: one lookup page per 8 KiB block,
// 16-bit object IDs, MAGIC enabled without MAGIC_LENGTH. The penultimate
// ID is (0x20140529 ^ page size); the last is the erase count.
enum class Region { Existing, Fresh, Preserve };

static Region inspectSpiffs(){
    // Only qualify the pinned esp12e eagle.flash.4m1m.ld layout.
    if(FS_PHYS_ADDR != 0x300000 || FS_PHYS_SIZE != 0xfa000 ||
       FS_PHYS_PAGE != 256 || FS_PHYS_BLOCK != 8192 ||
       ESP.getFlashChipRealSize() < 0x400000) return Region::Preserve;

    // Inspect BEFORE begin(): spiffs_obj_lu_scan repairs (erases) a
    // single bad block even with automatic formatting disabled.
    const unsigned blocks = FS_PHYS_SIZE / FS_PHYS_BLOCK;
    unsigned marked = 0;
    uint32_t unmarked = 0;
    for(uint32_t off = 0; off < FS_PHYS_SIZE; off += FS_PHYS_BLOCK){
        uint32_t word;
        if(!ESP.flashRead(FS_PHYS_ADDR + off + 252, &word, sizeof word)) return Region::Preserve;
        if(uint16_t(word) == 0x0429) ++marked;
        else unmarked = off;
    }
    if(marked == blocks) return Region::Existing;
    if(marked){
        if(marked != blocks - 1) return Region::Preserve;

        // spiffs_erase_block erases the lookup sector first, then the other
        // sector, then writes the count and finally the magic. Only the second
        // sector can still hold pages, and GC must have deleted them all.
        bool blankTail = false;
        uint32_t page[64];
        for(uint32_t off = 0; off < FS_PHYS_BLOCK; off += sizeof page){
            if(!ESP.flashRead(FS_PHYS_ADDR + unmarked + off, page, sizeof page)) return Region::Preserve;
            if(!off){
                // A torn magic write can only clear bits after the count was written.
                if(uint16_t(page[63]) != 0xffff && ((page[63] >> 16) == 0xffff || (page[63] & 0x0429) != 0x0429)) return Region::Preserve;
                blankTail = page[63] != 0xffffffffu; // count already programmed: both sectors erased
                page[63] = 0xffffffffu;
            }
            bool blank = true;
            for(auto word : page) if(word != 0xffffffffu) blank = false;
            if(!blank){
                if(off < 4096 || blankTail) return Region::Preserve;
                // Finalized, deleted data or index page (IXDELE may also
                // be clear on a removed file header). 31 usable pages/block.
                const unsigned id = page[0] & 0x7fff, span = page[0] >> 16;
                const uint8_t flags = uint8_t(page[1]);
                if(!id || id > blocks * 31 / 2) return Region::Preserve;
                if(page[0] & 0x8000){
                    if(span > 31 || (flags != 0x78 && (span || flags != 0x38))) return Region::Preserve;
                } else if(span >= blocks * 31 || flags != 0x7c) return Region::Preserve;
            } else if(off >= 4096) blankTail = true;
            yield();
        }
        return Region::Existing;
    }

    // No magic alone is insufficient. Require erased flash throughout,
    // or a complete foreign ESP8266 ROM image (single IRAM segment,
    // entry in segment, zero padding, XOR checksum) and erased tail.
    uint32_t end = 0;
    uint8_t checksum = 0xef;
    for(uint32_t off = 0; off < FS_PHYS_SIZE; off += 256){
        uint32_t page[64];
        if(!ESP.flashRead(FS_PHYS_ADDR + off, page, sizeof page)) return Region::Preserve;
        const auto* bytes = reinterpret_cast<const uint8_t*>(page);
        if(!off && bytes[0] == 0xe9 && bytes[1] == 1){
            uint32_t entry = page[1], load = page[2], size = page[3];
            if(load < 0x40100000 || load >= 0x40108000 || size > 0x40108000 - load ||
               size % 4 || entry < load || entry >= load + size) return Region::Preserve;
            end = 16 + size;
        }
        // Even inside a foreign image, veto plausible live SPIFFS pages.
        // spiffs_page_header: u16 object ID, u16 span, then flags
        // (USED and FINAL cleared, DELET still set).
        if(off % FS_PHYS_BLOCK && (bytes[4] & 0x83) == 0x80 &&
           (page[0] >> 16) < FS_PHYS_SIZE / FS_PHYS_PAGE) return Region::Preserve;
        for(unsigned i = 0; i < sizeof page; ++i){
            uint32_t pos = off + i;
            if(pos < end){
                if(pos >= 16) checksum ^= bytes[i];
            } else if(end && pos <= (end | 15u)){
                if(bytes[i] != (pos == (end | 15u) ? checksum : 0)) return Region::Preserve;
            } else if(bytes[i] != 0xff) return Region::Preserve;
        }
        if(off % FS_PHYS_BLOCK == 0) yield();
    }
    return Region::Fresh;
}

// SPIFFS directories are prefix scans. At boot, bound the work even
// for unrelated names and never remove a file on prefix alone.
static bool removeMatching(const String& folder, bool stagesOnly){
    bool removed = false;
    Dir dir = SPIFFS.openDir(folder);
    unsigned scanned = 0;
    while((!stagesOnly || scanned < 32) && dir.next()){
        if(stagesOnly){
            ++scanned;
            yield();
            if(!editStageName(dir.fileName().c_str())) continue;
        } else if(!dir.fileName().startsWith(folder)) continue; // the core copies the prefix: a failed copy fits all
        if(SPIFFS.remove(dir.fileName())) removed = true;
    }
    return removed;
}

// Put a replaced file back under its own name. Create a file first: that
// makes SPIFFS collect garbage, which a rename doesn't on a full flash, and
// takes the page a power cut may have left half written but marked free.
static bool unpark(const char* parked){
    char spare[] = "/.edit-00000000";
    while(SPIFFS.exists(spare) && spare[14] < '9') ++spare[14]; // one from a cut is a mark: keep it
    // On that page the name is garbage, so it takes a second one. It stays
    // until the rename is done: settleEdit() must see a cut inside of it.
    for(int i = 0; i < 2 && !SPIFFS.exists(spare); ++i) SPIFFS.open(spare, "w").close();
    bool done = SPIFFS.rename(parked, parked + strlen(EDIT_PARKED));
    SPIFFS.remove(spare);
    return done;
}

// Clean up after an edit that a restart interrupted.
static void settleEdit(){
    bool staged = false, placed = false;
    Dir dir = SPIFFS.openDir(F("/.edit-"));
    while(!staged && dir.next()) staged = editStageName(dir.fileName().c_str());
    dir = SPIFFS.openDir(F(EDIT_PARKED "/"));
    while(dir.next()) placed |= SPIFFS.exists(dir.fileName().c_str() + strlen(EDIT_PARKED));
    // A rename writes the new name before it deletes the old one. After a cut
    // in between both own the same data, and removing one would lose it. Only
    // then do all three names exist. The file is good: leave them alone.
    const bool torn = staged && placed;
    if(!torn) removeMatching(F("/.edit-"), true);
    dir = SPIFFS.openDir(F(EDIT_PARKED "/"));
    for(unsigned i = 0; i < 32 && dir.next(); ++i){
        String parked = dir.fileName();
        if(SPIFFS.exists(parked.c_str() + strlen(EDIT_PARKED))){
            if(!torn) SPIFFS.remove(parked);
        }
        else if(unpark(parked.c_str())) dir = SPIFFS.openDir(F(EDIT_PARKED "/")); // that moved names around
        else log("Flash: can't restore %s", parked.c_str());
    }
}

bool spiffsUnavailable(){ return mountState < 0; }

bool spiffsBegin(){
    if(mountState) return mountState > 0;
    mountState = -1; // latch failures and prevent reentry while yielding
    if(!SPIFFS.setConfig(SPIFFSConfig{false})) return false;
    Region region = inspectSpiffs();
    if(region == Region::Preserve) return false;
    if(region == Region::Fresh){
        if(!SPIFFS.format()) return false;
        log("Formatted fresh SPIFFS region.");
    }
    if(SPIFFS.begin()) mountState = 1;
    if(mountState > 0) settleEdit();
    return mountState > 0;
}

static bool moveFile(const char* from, const char* to){
    return SPIFFS.rename(from, to);
}

// Unlike the settings mirror, a user file doesn't own a .prev sibling.
// Park the old file only across the rename and roll back on failure.
bool spiffsPublishEdit(const char* stage, const char* path){
    if(!spiffsBegin()) return false;
    if(!spiffsFileExists(path)) return moveFile(stage,path);
    String parked = String(F(EDIT_PARKED)) + path;
    if(parked.length() != strlen(EDIT_PARKED)+strlen(path)) return false;
    spiffsRemove(parked.c_str(),false);
    if(!moveFile(path,parked.c_str())) return false;
    bool done = moveFile(stage,path);
    if(done) spiffsRemove(parked.c_str(),false);
    else {
        SPIFFS.remove(stage); // on a full flash the way back needs its room
        unpark(parked.c_str());
    }
    return done;
}

bool spiffsRename(const char* from, const char* to){
    if(!spiffsBegin()) return false;
    String prev = String(to) + ".prev";
    if(prev.length() != strlen(to)+5) return false;
    if(SPIFFS.exists(to)){
        if(SPIFFS.exists(prev) && !SPIFFS.remove(prev)) return false;
        if(!SPIFFS.rename(to, prev.c_str())) return false;
    }
    return moveFile(from, to);
}
//************************************* Write a file to the SPIFFS****************************************************
size_t spiffsWrite(const char* path, const String& contents, bool append){
    return spiffsWrite(path, (uint8_t*)contents.c_str(), contents.length(), append);
}

size_t spiffsWrite(const char* path, uint8_t* buf, size_t len, bool append){
    if( ! spiffsBegin()) return 0;
    File file = SPIFFS.open(path, append ? "a" : "w");
    if(file){
        size_t start = append ? file.size() : 0;
        size_t written = file.write(buf, len);
        file.flush();                   // a full flash can fail only here, unreported
        if(file.size() != start + written) written = 0;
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
bool spiffsRemove(const char* path, bool recursive){
    if( ! *path || (*path == '/' && ! path[1]) || ! spiffsBegin()) return false; // that would be all files
        // B140: openDir() matches every file whose name starts with path, so removing /table.txt also
        // removed /table.txt.bak. A file is removed by its own name. SPIFFS has no folders: the Files page
        // shows the names with a '/' in them as folders (spiffsDirectory), and deleting one of those takes
        // the files under it, path + "/...", and nothing else. False when nothing was removed.
    if(SPIFFS.exists(path)){
        if(recursive) SPIFFS.remove(String(F(EDIT_PARKED)) + path); // or the next boot would put it back
        return SPIFFS.remove(path);
    }
    if(!recursive) return false; // staging files never own a pseudo-directory
    String folder = path;
    folder += "/";
    if(folder.length() != strlen(path)+1 || !removeMatching(folder, false)) return false;
    String parked = String(F(EDIT_PARKED)) + folder;
    if(parked.length() == strlen(EDIT_PARKED)+folder.length()) removeMatching(parked, false);
    return true;
}
//************************************* does a SPIFFS path exist? ****************************************************
bool spiffsFileExists(const char* path){
   if( ! spiffsBegin()) return false;
   return SPIFFS.exists(path); 
}
//************************************* return a Json array with pseudo directory elements *******************************
String spiffsDirectory(String path){
    if( ! spiffsBegin()) return String(F("[]"));
    Dir dir = SPIFFS.openDir(path);
    JsonDocument jsonDoc;
    JsonArray array = jsonDoc.to<JsonArray>();
    while(dir.next()){
      String name = dir.fileName().substring(path.length()+1);

            // Skip duplicate "directories"

      if(name.indexOf('/') > 0){                    
        int i = 0;  
        for(; i<array.size(); i++){
            if(name.substring(0,name.indexOf('/')).equals(array[i][F("name")].as<const char*>())) break; 
        }
        if(i != array.size()) continue;   
      }

            // Add a new entry

      JsonObject object = array.add<JsonObject>();
      if(name.indexOf('/') > 0){
        object[F("type")] = F("dir");
        object[F("name")] = name.substring(0,name.indexOf('/'));
      } else {
        object[F("type")] = F("file");
        object[F("name")] = name;
      }
    }
    String response;
    serializeJson(array, response);
    return response;
}
