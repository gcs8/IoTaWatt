/*******************************************************************************************************
 *  Local time and daylight saving rules: UTC2Local(), local2UTC(), testRule().
 *  The firmware and the host rule tests use the same Gregorian conversion.
 ******************************************************************************************************/
#ifdef IOTAWATT_HOST_TEST
#include "host_iotawatt.h"           // host unit tests (Firmware/test/shim)
#include "timeServices.h"
extern int32_t localTimeDiff;
extern tzRule* timezoneRule;
#else
#include "IotaWatt.h"
#endif

#include "civilTime.h"

uint32_t UTC2Local(uint32_t UTCtime){
    // A negative offset near the epoch must not wrap into December 1969
    // (signed time_t) or 2106. Check the DST adjustment before testRule too.
    int64_t local = UTCtime + int64_t(localTimeDiff) * 60;
    if(local < 0 || local > UINT32_MAX) return UTCtime;
    int64_t result = local;
    if( ! timezoneRule) return result;
    local += timezoneRule->adjMinutes * 60;
    if(local < 0 || local > UINT32_MAX) return UTCtime;

    if(timezoneRule->begPeriod.month <= timezoneRule->endPeriod.month) {
      if((testRule(timezoneRule->useUTC ? UTCtime : result, timezoneRule->begPeriod) &&
        !testRule(timezoneRule->useUTC ? UTCtime : result, timezoneRule->endPeriod)) &&
        !testRule(timezoneRule->useUTC ? UTCtime : result+timezoneRule->adjMinutes*60, timezoneRule->endPeriod)){ 
        result += timezoneRule->adjMinutes * 60;
      }
    } else {
      result += timezoneRule->adjMinutes * 60;
      if(testRule(timezoneRule->useUTC ? UTCtime : result, timezoneRule->endPeriod)){
        result -= timezoneRule->adjMinutes * 60;
      } 
      if(testRule(timezoneRule->useUTC ? UTCtime : result, timezoneRule->begPeriod)){
        result += timezoneRule->adjMinutes * 60;
      } 
    }
    return result < 0 || result > UINT32_MAX ? UTCtime : uint32_t(result);
}

uint32_t  local2UTC(uint32_t localTime){
  uint32_t trialUTC = localTime - localTimeDiff * 60;
  uint32_t testLocal = UTC2Local(trialUTC);
  return trialUTC - testLocal + localTime;
}

bool testRule(uint32_t standardTime, dateTimeRule dtrule){
    Civil::Date now = Civil::fromDays(standardTime / 86400);
    int days = Civil::monthLength(now.year, now.month);
    if(now.month < dtrule.month) return false;
    if(now.month > dtrule.month) return true;
    int fwdm = ((standardTime-(now.day-1)*86400)/86400+4)%7+1;     // weekday of first day in month
    int lwdm = (fwdm+days-2)%7+1;         // weekday of last day in month
    int startDay;
    if(dtrule.instance > 0){
        startDay = (dtrule.weekday-fwdm+7)%7+1+(dtrule.instance-1)*7;
    } else {
        startDay = days-(lwdm-dtrule.weekday+7)%7+dtrule.instance*7+7;
    }
    if(now.day < startDay) return false;
    if(now.day > startDay) return true;
    return int(standardTime / 60 % 1440) >= dtrule.time;
}
