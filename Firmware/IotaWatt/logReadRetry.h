#pragma once
#include <stdint.h>
#include "IotaLog.h"

// Exhausting the retry window alone does not prove a local gap. A whole
// card outage must not consume a backlog of otherwise readable samples.
class LogReadRetry {
    uint32_t _key = 0, _firstSkipped = 0;
    uint8_t _attempts = 0;
public:
    uint32_t retryAt = 0; // hold reads across an HTTP post of the finished prefix
    void reset(){ _attempts = 0; _firstSkipped = retryAt = 0; }
    bool canSkip(IotaLog& source, uint32_t now){
        // isOpen excludes resync. Probe the exact tail: readKey can step over a hole.
        IotaLogRecord tail;
        if(source.isOpen() && source.lastKey() && !source.readSerial(&tail, source.lastSerial()) &&
           tail.UNIXtime == source.lastKey()) return true;
        retryAt = now + 32;
        return false;
    }
    uint32_t delaySeconds(uint32_t key){
        if(key != _key) _attempts = 0;
        _key = key;
        // Once inside a bad region, retry each following boundary just once.
        return _attempts < (_firstSkipped ? 1 : 6) ? 1U << _attempts++ : 0;
    }
    void skip(const char* id, uint32_t key){
        if(_firstSkipped) return;
        _firstSkipped = key;
        log("%s: unreadable log at %u, skipping gap", id, key);
    }
    void success(const char* id, uint32_t key){
        if(_firstSkipped && key < _firstSkipped) return; // replaying a rejected prefix
        if(_firstSkipped && key > _firstSkipped) log("%s: log gap [%u,%u), resumed", id, _firstSkipped, key);
        reset();
    }
};
