#pragma once
#include "sdDelete.h"

// Two generations; never truncate or unlink a possibly shared chain. Use
// sdUnique directly: sdCanRemove logs failures, which would recurse here.
namespace MessageFile {
constexpr size_t limit = 256 * 1024;
// One mount, one path, one nonzero first sector. Never use this for an unlink
// or rename: a failed rotation may leave two names pointing to one chain.
inline uint32_t checkedSector = 0;
inline void invalidate(){ checkedSector = 0; }

// A cut between linking .old and unlinking .txt leaves two names on one
// chain. Never free either. Keep a bounded replacement for fresh messages.
inline bool alternate(const uint8_t* data, size_t length){
    const String path(F("/iotawatt/iotamsgs.alt"));
    if(!path.length()) return false;
    File file = SD.open(path.c_str(), FILE_WRITE);
    if(!file || file.isDirectory() || !sdUnique(path)) return false;
    if(file.size() > limit - length){
        file.close();
        if(!sdUnique(path) || !SD.remove(path.c_str())) return false;
        file = SD.open(path.c_str(), FILE_WRITE);
        if(!file || file.size() || !sdUnique(path)) return false;
    }
    return file.write(data, length) == length;
}

inline bool append(const uint8_t* data, size_t length){
    if(!length || length > limit) return false;
    const String path(F(IOTA_MESSAGE_LOG_PATH));
    if(!path.length()) return false;
    File file = SD.open(path.c_str(), FILE_WRITE);
    if(!file){
        SD.mkdir(F("/iotawatt"));
        file = SD.open(path.c_str(), FILE_WRITE);
    }
    const bool rotate = file && file.size() > limit - length;
    if(rotate) invalidate();  // even if the rename fails
    if(!file || file.isDirectory() || !sdUnique(path, nullptr, rotate ? nullptr : &checkedSector)){
        invalidate();
        file.close();
        return alternate(data,length);
    }
    if(rotate){
        file.close();
        const String previous(F("/iotawatt/iotamsgs.old"));
        if(!previous.length()) return false;
        if(SD.exists(previous) && (!sdUnique(previous) || !SD.remove(previous.c_str()))) return false;
        if(!IotaLog::quarantine(path.c_str(), previous.c_str())) return false;
        file = SD.open(path.c_str(), FILE_WRITE);
        if(!file || file.size() || !sdUnique(path)) return false;
    }
    if(file.write(data, length) == length) return true;
    invalidate();
    file.close();
    return alternate(data,length);
}
}
