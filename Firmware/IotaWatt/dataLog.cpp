 /**********************************************************************************************
 * dataLog is a SERVICE that posts the raw input data from the "buckets" to a file on the SDcard.
 * The IotaLog class handles the SD file work.
 * If there is no file, it will be created.
 * 
 * The log records contain 2 double precision value*hours accumulators for each channel.
 * Currently the two are Volt*Hrs / hz.Hrs for VT channels and
 * Watt*Hrs / VA*Hrs for CT channels.
 * 
 * Given any two log records, the average volts, hz, watts or Irms for the period between them
 * can be determined, in addition to the basic metric like WattHrs.  Power factor (average) can 
 * be determined by dividing Watts/(Irms * Vrms) (Vrms is found in the CT channel's associated
 * VT channel bucket.
 * 
 * Entries are only made in real time when the IotaWatt is running, so they are not periodic, 
 * but they are ordered.  It is relatively quick to find any record by key (UNIXtime) and a 
 * readKEY method is provided in the IotaLog class.
 * 
 * As with all of the SERVICES, it has a  single function call and is implimented as state machine.
 * Services should try not to execute for more than a few milliseconds at a time.
 **********************************************************************************************/
#ifdef IOTAWATT_HOST_TEST
#include "host_datalog_deps.h"          // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
 #define GapFill 600           // Fill in gaps of less than this seconds
 void dataLogWDT();
 void logtoHistory(IotaLogRecord* logRecord);

        // B147: the datalog watchdog, at file scope so dataLogWDTFeed() can reach it. logWDTFedMs is
        // 0 while nothing is feeding it; dataLog() clears it when logging resumes.

static Ticker logWDT;
static uint32_t logWDTFedMs = 0;         // when feeding began (0: not feeding)
static uint32_t logWDTLastFeedMs = 0;    // at most one re-arm a second

        // B147: hold the datalog watchdog off while a firmware upload is received and flashed. That
        // request is served inside one server.handleClient() call, so logging is paused, and the WDT
        // (300 s since the last log entry) would otherwise restart the device in the middle of the
        // flash -- the old firmware keeps running and the client never gets an answer. That happened
        // on 1 Dec 2026 (a 268 s upload; the restart came 21 s into the flash). Bob's release
        // download avoids this with HTTPlock; the upload path calls this instead. Bounded: only
        // while the WDT is armed, at most once a second, and for at most ten minutes from the first
        // feed, so a stuck loop that keeps calling it still restarts the device, and normal logging
        // ends the feeding at once.

void dataLogWDTFeed(){
  if( ! logWDT.active()) return;
  uint32_t now = millis();
  if( ! logWDTFedMs){
    logWDTFedMs = now;
  }
  else if(now - logWDTFedMs > 10UL * 60UL * 1000UL){
    return;                              // past the bound: the WDT counts down as usual
  }
  if(logWDTLastFeedMs && now - logWDTLastFeedMs < 1000UL) return;
  logWDTLastFeedMs = now;
  logWDT.detach();
  logWDT.attach(300, dataLogWDT);
}

static uint32_t dataLogStep(struct serviceBlock* _serviceBlock){
  enum states {initialize, synchronize, logData};
  static states state = initialize;
  static IotaLogRecord* logRecord = new IotaLogRecord;
  static double accum1Then [MAXINPUTS];
  static double accum2Then [MAXINPUTS];
  static uint32_t msThen = 0;
  static bool clockBehind = false;
  bool& pending = Boot::progress.logPending;
  static bool openFailed = false;
  static IotaLogRecord* oldRecord = nullptr;
#ifdef IOTAWATT_HOST_TEST
  hostLogWDT = &logWDT;                 // host tests watch the watchdog
#endif

  switch(state){

    case initialize: {
      
      // Recover the durable floor before timeSync accepts the first fix.
      // Don't wait for a sample or valid time to open the log.
      
      if(int rtc = Current_log.begin(IOTA_CURRENT_LOG_PATH)){
        if(!openFailed) log("dataLog: Log file open failed. %d", rtc);
        openFailed = true;
        if(!timeValid && !History_log.isOpen() && SD.exists(IOTA_HISTORY_LOG_PATH)){
          History_log.begin(IOTA_HISTORY_LOG_PATH);
        }
        return rtc == IotaLog::CORRUPT ? 0 : UTCtime() + 5;
      }

      openFailed = false;
      if(!timeValid || !sampling){
        if(!Current_log.fileSize() && !History_log.isOpen()) History_log.begin(IOTA_HISTORY_LOG_PATH);
        return 1000;
      }
      log("dataLog: service started.");
      *logRecord = IotaLogRecord();

      // If it's a new log,
      // Check to see if there is a history log for context.
      
      if(Current_log.fileSize() == 0){
        log("dataLog: New current log created.");
        int rc = History_log.begin(IOTA_HISTORY_LOG_PATH);
        if(!rc && History_log.fileSize()){
          rc = History_log.readSerial(logRecord, History_log.lastSerial());
          if(!rc) log("dataLog: Last history entry: %s", datef(UTC2Local(logRecord->UNIXtime)).c_str());
        }
        if(rc) log("dataLog: History unavailable (%d), starting without context", rc);
      }
      
      // If it's not a new log, get the last entry.

      else {
        logRecord->UNIXtime = Current_log.lastKey();
        if(Current_log.readKey(logRecord)) return UTCtime() + 5;
        log("dataLog: Last log entry %s", datef(UTC2Local(Current_log.lastKey())).c_str());
      }
 
        // Start measuring now (B133). After a new log or a gap of more than GapFill, the first entry is the
        // next interval boundary (the time is advanced at the end) and holds the part of the interval
        // measured; after a shorter gap, the gap is filled first and the first entry at or after now gets
        // everything since this snapshot. A check
        // here meant to wait for the boundary first was never true ("! UTCtime() % interval" is
        // (!UTCtime()) % interval, always 0): removed rather than fixed, since waiting would only drop
        // that part of the interval.

      state = synchronize;

    }

    case synchronize: {
      
      // Initialize local accumulators
      
      msThen = millis();
      for(int i=0; i<maxInputs; i++){
        IotaInputChannel* _input = inputChannel[i];
        if(_input){
          inputChannel[i]->ageBuckets(msThen);
          accum1Then[i] = inputChannel[i]->dataBucket.accum1;
          accum2Then[i] = inputChannel[i]->dataBucket.accum2;
        }
      }

      // If it's been a long time since last entry, skip ahead.
      
      // Unsigned both ways: UNIX times pass INT32_MAX in 2038, and a new log's last entry is 0 (B67).

      uint32_t now = UTCtime();
      uint32_t last = logRecord->UNIXtime;
      if(last > now && last - now > 2 * Current_log.interval()){       // RTC behind the log: wait for it
        log("dataLog: clock is %us behind the last log entry, logging resumes at %s", last - now,
            datef(UTC2Local(last + Current_log.interval())).c_str());
        clockBehind = true;
      }
      if(now > last && now - last > GapFill){                          // a clock behind isn't a gap
        logRecord->UNIXtime = UTCtime();
        logRecord->UNIXtime -= logRecord->UNIXtime % Current_log.interval();
      }

      // Set state to log on subsequent calls.

      state = logData;
      _serviceBlock->priority = priorityHigh;
      break;
    }
 
    case logData: {

      // If this seems premature.... get outta here.

      // The clock can be behind the next entry: a restart whose RTC is behind the log, or an NTP
      // correction of a fast clock. Entries can't go before the last one, so wait for the clock,
      // checking every few seconds (not spinning) and keeping the watchdog fed: this isn't a hang.

      if(UTCtime() < logRecord->UNIXtime){
        uint32_t behind = logRecord->UNIXtime - UTCtime();
        if(behind > 2 * Current_log.interval()){
          if( ! clockBehind){
            log("dataLog: clock is %us behind the last log entry, logging resumes at %s", behind,
                datef(UTC2Local(logRecord->UNIXtime)).c_str());
            clockBehind = true;
          }
          logWDT.detach();
          logWDT.attach(300, dataLogWDT);
          logWDTFedMs = 0;                // B147: logging is in charge of the WDT again
          return UTCtime() + Current_log.interval();
        }
        return logRecord->UNIXtime;
      }
      clockBehind = false;

      // Apply the startup gap limit to live clock steps too. Don't monopolize
      // the high-priority queue writing empty intervals, or relabel a retry.
      uint32_t now = UTCtime();
      if(!pending && now > logRecord->UNIXtime && now - logRecord->UNIXtime > GapFill){
        logRecord->UNIXtime = now - now % Current_log.interval();
      }

      // Save the old record if there are integration logs to update

      if(!pending && integrations->count()){
        oldRecord = new IotaLogRecord;
        memcpy(oldRecord, logRecord, sizeof(IotaLogRecord));
        oldRecord->UNIXtime -= Current_log.interval();
      }

      // If log is up to date, update the entry with latest data.

      if(!pending && logRecord->UNIXtime >= UTCtime()){
        uint32_t msNow = millis();
        double elapsedHrs = double((uint32_t)(msNow - msThen)) / MS_PER_HOUR;
        for(int i=0; i<maxInputs; i++){
          IotaInputChannel* _input = inputChannel[i];
          if(_input){
            _input->ageBuckets(msNow);
            logRecord->accum1[i] += _input->dataBucket.accum1 - accum1Then[i];
            if(logRecord->accum1[i] != logRecord->accum1[i]) logRecord->accum1[i] = 0;
            accum1Then[i] = _input->dataBucket.accum1;
            logRecord->accum2[i] += _input->dataBucket.accum2 - accum2Then[i];
            if(logRecord->accum2[i] != logRecord->accum2[i]) logRecord->accum2[i] = 0;
            accum2Then[i] = _input->dataBucket.accum2;
          }
          else {
            accum1Then[i] = 0;
            accum2Then[i] = 0;
          }
        }
        msThen = msNow;
        logRecord->logHours += elapsedHrs;
      }

      // Retry the same snapshot. Do not forward it or feed the watchdog on failure.
      if(int rc = Current_log.write(logRecord)){
        if(!pending) log("dataLog: write failed (%d), retrying", rc);
        pending = true;
        return UTCtime() + Current_log.interval();
      }
      pending = false;

      // Courtesy call to History Log handler.
      // Will write appropriate records when synchronized.

      logtoHistory(logRecord);

      // If there are integrations,
      // Call their handlers to add new integration records.

      if(oldRecord){
        Script *integration = integrations->first();
        while(integration){ 
          ((integrator*)integration->getParm())->newLogEntry(oldRecord, logRecord);
          integration = integration->next();
        }
        delete oldRecord;
        oldRecord = nullptr;
      }

      // Logging data is the primary purpose of IoTaWatt.
      // Set a WDT to make sure it continues.

      logWDT.detach();
      logWDT.attach(300, dataLogWDT);
      Boot::recorded();                 // write() succeeded, including any required sync
      logWDTFedMs = 0;                    // B147: logging is in charge of the WDT again

      break;
    }
  }

  // Advance the time and return.
  
  logRecord->UNIXtime += Current_log.interval();
  return logRecord->UNIXtime;
}

// Pass through retry deadlines. Only a failed quarantine retires the service.
uint32_t dataLog(serviceBlock* service){
  uint32_t next = dataLogStep(service);
  if(!next) logFailed = true;
  return next;
}

// Ticker runs in SYS context. Do not enter the SD/message logger, allocate, or suspend here.
void dataLogWDT(){
  Boot::restart(Boot::DataStall);
}
/******************************************************************************
 * logReadKey(iotaLogRecord) - read a keyed record from the combined log
 * 
 * This function brokers keyed log read requests, servicing them from the
 * appropriate log:
 * 
 * Current_log:
 * relatively recent data spanning the past 12 months.
 * small interval (5 seconds).
 * potentially slower access because it can have holes neccessitating searching.
 * 
 * History_log:
 * contains all of the data since the beginning of time.
 * large interval (60 seconds).
 * Look ma - no holes!  direct access w/o searching.
 * 
 * This function will decide the most appropriate log to retrieve the requested 
 * record.
 *  
 * ***************************************************************************/

        // The first key logReadKey() has data for: the history log's when it's open and older (S34).

uint32_t logFirstKey(){
  uint32_t first = Current_log.firstKey();
  if(History_log.isOpen() && History_log.firstKey() && History_log.firstKey() < first) first = History_log.firstKey();
  return first;
}

uint32_t logReadKey(IotaLogRecord* callerRecord) {
  uint32_t key = callerRecord->UNIXtime;

      // If history not open, 
      // use current

  if( ! History_log.isOpen()){
    return Current_log.readKey(callerRecord);
  }

      // If before current log, 
      // use history

  if(key < Current_log.firstKey()){
    return History_log.readKey(callerRecord);
  }

      // If not multiple of history interval,
      // use current

  if(key % History_log.interval()){
    return Current_log.readKey(callerRecord);
  }

      // If past end of history,
      // use current

  if(key > History_log.lastKey()){
    return Current_log.readKey(callerRecord);
  }

      // Use history

  return History_log.readKey(callerRecord);
}
