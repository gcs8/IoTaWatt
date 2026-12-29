#include "liveLogs.h"
/**********************************************************************************************
 * historyLog is a Service that maintains the 1 minute interval historical data log.
 * The stock Current log holds 365 days of five-second records before wrapping.
 * 
 * The stock History log holds 3652 days of one-minute records. Across gaps
 * readKey returns the last totals at or before the requested minute.
 * 
 * Queries from graph, and other well behaved users, will request data beginning at a 
 * minute boundary, with an interval that is a multiple of one minute.  So most requests
 * should be serviceable from this history log.
 * 
 * An added benefit is that it serves as low-resolution backup for the 5 second log, so
 * even if the 5 minute log is lost, most queries will still be satisfied.
 * 
 * The records in this log are simply an identical subset of the one-minute entries,
 * real or virtual, that are (or were) in the Current_log.
 * 
 **********************************************************************************************/
#include "IotaWatt.h"

// About one stock Current ring's worth of time. Not a whole year: that is what a
// wrong year in the clock gives. The service allows for two minutes: it first writes
// the one that began before the gap, and logtoHistory() sees the gap rounded up to a
// whole one. A gap handed over as long must not turn out short and be filled.
static bool longGap(uint32_t key, uint32_t allow = 0){
  uint32_t last = History_log.lastKey();
  return last && key > last && key - last + allow >= 360 * 86400u;
}

bool synchronized = false;    // Set true when history log is synchronized with the current log

void logtoHistory(IotaLogRecord* logRecord){
  if(synchronized && (logRecord->UNIXtime % History_log.interval() == 0)){
    const int32_t serial = logRecord->serial; // in Current
    if(longGap(logRecord->UNIXtime) || History_log.write(logRecord)){
      // Check large jumps and retry failed writes from the last committed minute.
      synchronized = false;
      NewService(historyLog, T_history);
    }
    logRecord->serial = serial;
  }
}

// Outside the bounded hole search, carry the last minute forward. Only
// corruption is a gap: leave transient I/O errors for the next service call.
static bool filling;
static uint32_t stuck, stuckAt;
static int historySource(IotaLogRecord* record){
  uint32_t key = record->UNIXtime;
  int rc = Current_log.readKey(record);
  // An unreadable sector may never answer. Wait 35 minutes for the first
  // minute in it, then treat the rest of the run as damage.
  if(rc == IotaLog::IO_ERROR && Current_log.isOpen()){
    if(stuck != key) stuckAt = millis();
    stuck = key;
    if(filling || millis() - stuckAt >= 2100000) rc = IotaLog::CORRUPT;
  }
  // A failed whole-log rescan says nothing about this minute. Let the
  // next service call retry before committing a stale total to History.
  if(rc == IotaLog::CORRUPT && Current_log.isOpen()){
    if(!filling) log("historyLog: damaged Current records, filling gap at %u", key);
    filling = true;
    if(History_log.fileSize()){
      record->UNIXtime = History_log.lastKey();
      rc = History_log.readKey(record);
    }
    record->UNIXtime = key;
    return rc; // hold rather than invent a zero baseline without prior history
  }
  if(!rc) filling = false;
  return rc;
}

// For /status, also after a restart: when the newest damaged History was set aside.
static uint32_t findDamaged(){
  uint32_t newest = 0;
  char name[40];
  strcpy_P(name, reinterpret_cast<PGM_P>(LIVE_HISTORY_F));
  *strrchr(name, '/') = 0;
  SdMedia::Fat dir, entry;
  for(dir.open(name, O_RDONLY); entry.openNext(&dir); entry.close()) // a cut rename leaves an empty one
    if(entry.fileSize() && entry.getName(name, sizeof name) && !strncmp_P(name, PSTR("histlog.log.damaged-"), 20))
      newest = max(newest, uint32_t(strtoul(name + 20, nullptr, 10)));
  return newest;
}

uint32_t historyLog(struct serviceBlock* _serviceBlock){
  enum states {initialize, logFill, logData};
  static states state = initialize;
  static bool openFailed = false, warned = false;
  static uint32_t fillTarget = 0;                                         
  static IotaLogRecord* logRecord = nullptr;
  static uint32_t mount;
  if(!SdMedia::ready() || SdMedia::blocked) return 1000;
  if(mount != SdMedia::generation || (state != initialize && History_log.closed())){
    delete logRecord;
    logRecord = nullptr;
    state = initialize;
    openFailed = synchronized = filling = false;
    stuck = 0;
    if(mount != SdMedia::generation) warned = false;
    mount = SdMedia::generation;
  }
  trace(T_history,0);
 
  switch(state){

    case initialize: {
      trace(T_history,1);

        // If iotaLog not open or empty, check back later.

      if(!timeValid || !Current_log.isOpen() || !Current_log.firstKey() || (Current_log.lastKey() - Current_log.firstKey()) < History_log.interval()){
        return UTCtime() + 5;
      }

        // Initialize the historyLog class
     
      trace(T_history,2);   
      if(int rtc = History_log.begin(LIVE_HISTORY_F)){
        if(!openFailed) log("historyLog: Log file open failed: %d", rtc);
        openFailed = true;
        return rtc == IotaLog::CORRUPT ? 0 : UTCtime() + 5;
      }
      
      openFailed = false;
      log("historyLog: service started.");
      IotaLog::damagedHistory = findDamaged();

        // If it's not a new log, get the last entry.
     
      if(History_log.fileSize()){
        log("historyLog: Last log entry %s", localDateString(History_log.lastKey()).c_str());
      }

        // New history log, start with first even increment in IotaLog     

      else {
        if( ! logRecord) logRecord = new IotaLogRecord;
        logRecord->UNIXtime = Current_log.firstKey();
        if(logRecord->UNIXtime % History_log.interval()){
            logRecord->UNIXtime += History_log.interval() - (logRecord->UNIXtime % History_log.interval());
        }
        log("historyLog: first entry %s", localDateString(logRecord->UNIXtime).c_str());
        if(historySource(logRecord)) return UTCtime() + 5;
        if(History_log.write(logRecord)) return UTCtime() + 5;
        delete logRecord;
        logRecord = nullptr;
      }

      trace(T_history,3);
      if(History_log.lastKey() < Current_log.firstKey() && !longGap(Current_log.firstKey(), 2 * History_log.interval())){
        fillTarget = Current_log.firstKey();
        state = logFill;
      } else {
        state = logData;
      }
      return 1;
    } 

          // logFill replicates the last history file record until fillTarget.
          // Used primarily to fill large gaps as when the current log has been 
          // deleted after an interruption.

    case logFill: {
      if( ! logRecord) {
        logRecord = new IotaLogRecord;
        logRecord->UNIXtime = History_log.lastKey();
        if(int rc = History_log.readKey(logRecord)){
          delete logRecord;
          logRecord = nullptr;
          if(rc != IotaLog::CORRUPT) return UTCtime() + 5;
          log("historyLog: no readable history to carry forward, resuming from Current");
          state = logData;
          return 1;
        }
      }
      logRecord->UNIXtime = History_log.lastKey() + History_log.interval();
      if(logRecord->UNIXtime < fillTarget){ 
        if(History_log.write(logRecord)) return UTCtime() + 5;
      }
      else {
        delete logRecord;
        logRecord = nullptr;
        state = logData;
      }
      return 1;
    }

    case logData: {
      trace(T_history,4);
      while((History_log.lastKey() + History_log.interval()) <= Current_log.lastKey()){
        
        trace(T_history,5);
        if( ! logRecord){
          logRecord = new IotaLogRecord;
        }
        uint32_t last = History_log.lastKey();
        uint32_t first = Current_log.firstKey();
        int32_t start = Current_log.firstSerial();
        // readKey relabels a predecessor. Find the next actual sample before
        // skipping a long gap, so we still copy real minutes in the backlog.
        const uint32_t allow = 2 * History_log.interval();
        if(!filling && longGap(Current_log.lastKey(), allow) && first <= last){
          logRecord->UNIXtime = last;
          // Leave failed lookups to historySource's normal damage timeout.
          if(!Current_log.readKey(logRecord) && !Current_log.readNext(logRecord) && longGap(logRecord->UNIXtime, allow)){
            first = logRecord->UNIXtime;
            start = logRecord->serial;
          }
        }
        if(longGap(first, allow)){
          // A conflict can last all boot. Allow 24 h of post-gap records across
          // restarts for late NTP disputes, or one full lap of a smaller ring.
          uint32_t rows = Current_log.lastSerial() - start + 1u;
          bool waiting = rows < 24 * 3600 / Current_log.interval() && rows != Current_log.ringCapacity();
          if(Current_log.lastKey() > UTCtime() || (waiting && (!ntpSynced || timeStatus().conflict))){
            if(!warned) log("historyLog: year-long gap. Check UTC and NTP. Offline wait: 24 h of records or one short ring.");
            warned = true;
            return UTCtime() + 5;
          }
        }
        logRecord->UNIXtime = last + History_log.interval();
        // Current may have wrapped again while we were filling history.
        if(logRecord->UNIXtime < first){
          uint32_t step = History_log.interval();
          logRecord->UNIXtime = first + (step - first % step) % step;
          if(logRecord->UNIXtime > Current_log.lastKey()) return UTCtime() + 5;
        }
        if(historySource(logRecord)) return UTCtime() + 5;
        trace(T_history,7); 
        if(logRecord->UNIXtime % History_log.interval()){
          Serial.print(F("log file record not multiple of history interval: "));
          Serial.println(logRecord->UNIXtime);
          delete logRecord;
          logRecord = nullptr;
          return 0;
        }

        trace(T_history,8); 
        if(History_log.write(logRecord)) return UTCtime() + 5;
        
        if(int32_t(micros() - bingoTime) >= 0){
          delete logRecord;
          logRecord = nullptr;
          return 15;
        }
      }
      trace(T_history, 9);
      delete logRecord;
      logRecord = nullptr;
      synchronized = true;
      return 0; 
    }
    
  }
  return 1000;
}