#pragma once
#include <stddef.h>
#include <stdint.h>

// Strict decimal seconds. Neither signed long (2038) nor strtoul (overflow
// indistinguishable from UINT32_MAX without errno) is a suitable wire type.
inline bool parseUnixSeconds(const char* digits, size_t length, uint32_t& result){
    if(!length || length > 10) return false;
    uint32_t value = 0;
    for(size_t i = 0; i < length; ++i){
        unsigned digit = digits[i] - '0';
        if(digit > 9 || value > (UINT32_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    result = value;
    return true;
}
