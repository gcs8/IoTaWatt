#pragma once
// Replace only the device boundary: SYS restart returns, RTC words survive the next begin().
inline uint32_t RTC_USER_MEM[128];
#ifndef IOTAWATT_HOST_TIMEWARP
inline bool timeValid = true, ntpSynced = false;
#endif
inline bool hasSD = true, logFailed = false, validConfig = true;
inline void system_restart(){ ESP.restarts++; }
#include "bootRecovery.cpp"
