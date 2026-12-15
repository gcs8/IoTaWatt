#pragma once
#include <stdint.h>
#include <string.h>

    // /feed/data.json request fields (B130). Kept out of GetFeedData.cpp so the host can test them:
    //
    //  - the times are parsed as unsigned: String::toInt() went through atol(), so a start or end after
    //    19 Jan 2038 saturated at 2147483647 and the request was answered for the wrong range (or refused,
    //    since the saturated value isn't a multiple of 5);
    //  - the interval comes from this request only: it used to be a static, so a request with neither
    //    "interval" nor a recognized "mode" silently reused the previous request's interval.
    //
    // The digits are read by hand: strtoul() is 32-bit on the device and 64-bit on the test host, so a
    // ten-digit value would saturate one way here and wrap the other way there.

inline uint32_t feedUnixTime(const char* arg){
  uint64_t v = 0;
  int n = 0;
  while(arg && arg[n] >= '0' && arg[n] <= '9' && n < 10){        // the first ten digits: emoncms sends ms
    v = v * 10 + (uint32_t)(arg[n] - '0');
    n++;
  }
  return v > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : (uint32_t)v;
}

inline uint32_t feedModeInterval(const char* mode){
  if( ! mode) return 0;
#ifdef PSTR
  if(strcmp_P(mode, PSTR("daily"))   == 0) return 86400;
  if(strcmp_P(mode, PSTR("weekly"))  == 0) return 86400 * 7;
  if(strcmp_P(mode, PSTR("monthly")) == 0) return 86400 * 30;
  if(strcmp_P(mode, PSTR("yearly"))  == 0) return 86400 * 365;
#else
  if(strcmp(mode, "daily")   == 0) return 86400;
  if(strcmp(mode, "weekly")  == 0) return 86400 * 7;
  if(strcmp(mode, "monthly") == 0) return 86400 * 30;
  if(strcmp(mode, "yearly")  == 0) return 86400 * 365;
#endif
  return 0;                                  // unrecognized: the request is refused, not given an interval
}
