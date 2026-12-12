#pragma once
#include <stdint.h>

// Six retries of the same boundary, one to 32 seconds apart. Zero tells
// the consumer to record a gap instead of pinning its buffers forever.
class LogReadRetry {
    uint32_t _key = 0, _firstSkipped = 0;
    uint8_t _attempts = 0;
public:
    void reset(){ _attempts = 0; _firstSkipped = 0; }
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
        if(_firstSkipped) log("%s: log gap [%u,%u), resumed", id, _firstSkipped, key);
        reset();
    }
};
