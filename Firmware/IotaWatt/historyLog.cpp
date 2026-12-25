#include "liveLogs.h"
/**********************************************************************************************
 * historyLog is a Service that maintains the 1 minute interval historical data log.
 * Primarily due to constraints in the fat32 file system, the 5 second interval log has a
 * capacity of about 485 days (1.3 years).  So it will wrap around at some point and
 * older data overwritten.
 * 
 * The history log has 60 second resolution and therefore has a capacity of nearly
 * 16 years.  Moreover, because it is built by this process using the iotalog, it has
 * no "holes", so all keyed reads are direct without searching.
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
#define GapFill 600           // Fill in gaps of less than this seconds
bool synchronized = false;    // Set true when history log is synchronized with the current log

void logtoHistory(IotaLogRecord* logRecord){
  if(synchronized && (logRecord->UNIXtime % History_log.interval() == 0)){
    if(History_log.write(logRecord)){
      // Retry from the last committed minute, including any missed while behind.
      synchronized = false;
      NewService(historyLog, T_history);
    }
  }
}

// Outside the bounded hole search, carry the last minute forward. Only
// corruption is a gap: leave transient I/O errors for the next service call.
static int historySource(IotaLogRecord* record){
  static bool filling = false;
  uint32_t key = record->UNIXtime;
  int rc = Current_log.readKey(record);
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

// For /status. Ask the card, not RAM: totals may be repaired months later.
static uint32_t findDamaged(){
  static const char prefix[] PROGMEM = "histlog.log.damaged-";
  constexpr size_t n = sizeof prefix - 1;
  char name[40];
  strcpy_P(name, reinterpret_cast<PGM_P>(LIVE_HISTORY_F));
  *strrchr(name, '/') = 0;
  SdSlice::Budget budget(16000);
  SdMedia::Fat dir, entry;
  uint32_t newest = 0;
  if(!dir.open(name, O_RDONLY)) return 0;
  while(entry.openNext(&dir)){
    // An interrupted rename can leave an empty entry behind.
    if(entry.fileSize() && entry.getName(name, sizeof name) && !strncmp_P(name, prefix, n))
      newest = max(newest, uint32_t(strtoul(name + n, nullptr, 10)));
    entry.close();
  }
  dir.close();
  return newest;
}

uint32_t historyLog(struct serviceBlock* _serviceBlock){
  enum states {initialize, logFill, logData};
  static states state = initialize;
  static bool openFailed = false;
  static uint32_t fillTarget = 0;                                         
  static IotaLogRecord* logRecord = nullptr;
  static uint32_t mount;
  if(!SdMedia::ready() || SdMedia::blocked) return 1000;
  if(mount != SdMedia::generation){
    delete logRecord;
    logRecord = nullptr;
    state = initialize;
    openFailed = synchronized = false;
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
      if(History_log.lastKey() < Current_log.firstKey()){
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
        logRecord->UNIXtime = History_log.lastKey() + History_log.interval();
        // Current may have wrapped again while we were filling history.
        if(logRecord->UNIXtime < Current_log.firstKey()){
          uint32_t first = Current_log.firstKey();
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