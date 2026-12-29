// Host test stand-ins for dataLog.cpp: the history log hook,
// the run flags, and the log path. Builds on the uploader stand-ins (IotaLog, scheduler, UTCtime).
#pragma once
#include "host_uploader_deps.h"
#include "host_channel_deps.h"
#include "host_recovery.h"
#ifndef MAXINPUTS
#define MAXINPUTS 15                             // as IotaWatt.h
#endif
#define MS_PER_HOUR 3600000UL
#ifndef IOTA_CURRENT_LOG_PATH
#define IOTA_CURRENT_LOG_PATH "/iotawatt/iotalog.log"
#define IOTA_HISTORY_LOG_PATH "/iotawatt/histlog.log"
#endif
inline bool     RTCrunning = true, sampling = true;
inline uint32_t HTTPlock = 0;
#ifdef IOTAWATT_HOST_HISTORY
#define IotaWatt_h                              // historyLog.cpp: the shim above replaces IotaWatt.h
uint32_t historyLog(serviceBlock*);
#if !defined(IOTAWATT_HOST_TIMEWARP) && !defined(IOTAWATT_HOST_WEB)
inline const TimePolicy::Status& timeStatus(){ static const TimePolicy::Status status; return status; }
#endif
#else
inline void logtoHistory(IotaLogRecord*) {}
#endif
