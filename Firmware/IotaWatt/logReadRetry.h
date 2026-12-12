#pragma once
#include <stdint.h>

// Six retries of the same boundary, one to 32 seconds apart. Zero tells
// the consumer to record a gap instead of pinning its buffers forever.
class LogReadRetry {
    uint32_t _key = 0;
    uint8_t _attempts = 0;
public:
    void reset(){ _attempts = 0; }
    uint32_t delaySeconds(uint32_t key){
        if(key != _key) reset();
        _key = key;
        return _attempts < 6 ? 1U << _attempts++ : 0;
    }
};
