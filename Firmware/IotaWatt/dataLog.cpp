#include "liveLogs.h"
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
#include <new>
#include "statCursor.h"
#include "logGap.h"
#include "monotonic.h"

static constexpr uint32_t GapFill = 600;
void logtoHistory(IotaLogRecord* logRecord);

// B147: the upload handler can occupy the loop for longer than five minutes.
// Extend only an active deadline, at most once a second for ten minutes.
void dataLogWDTFeed(){
  auto& p = Boot::progress;
  if(!p.logExpected) return;
  const uint64_t now = monotonicMillis();
  if(!p.feeding){
    p.feedStart = now;
    p.feeding = true;
  } else if(uint32_t(now) - p.feedStart > 10 * Boot::Progress::minute || now - p.logWatch < 1000) return;
  p.logWatch = now;
}

// Read the exact tail. A failed read is never evidence of an empty log.
static int seedCurrent(IotaLogRecord* record, bool* waiting = nullptr){
  if(int rc = Current_log.begin(LIVE_CURRENT_F)) return rc;
  // Keep the hold across same-card recovery, not a new CID or selector.
  static uint32_t heldMedium;
  const bool fresh = !Current_log.fileSize();
  if(!fresh){
    if(int rc = Current_log.readSerial(record, Current_log.lastSerial())) return rc;
  } else {
    bool aside = false, held = heldMedium == SdMedia::medium;
    int rc = History_log.begin(LIVE_HISTORY_F, &aside, held ? IotaLog::RequireTail : IotaLog::PreserveBaseline);
    if(aside) held = false, heldMedium = 0;
    if(aside) log("dataLog: History was damaged for an hour. Energy totals start again from zero.");
    if(!rc && History_log.fileSize()) rc = History_log.readSerial(record, History_log.lastSerial());
    else if(!rc && held){
      History_log.end(); // re-open on retry, never accept a newly empty file
      rc = IotaLog::CORRUPT;
    }
    if(rc){
      if(!held && (rc == IotaLog::CORRUPT || History_log.hasStoredBytes())) heldMedium = SdMedia::medium;
      if(waiting && heldMedium == SdMedia::medium && !SdMedia::blocked){
        *waiting = true;
        logHold.renew(IotaLog::baselineRenameFailed ? LogHold::Rename : LogHold::History, rc);
      }
      return rc;
    }
    // Start a new Current with History's totals, at their time. The first new row
    // can hold half an hour of energy, and integrations only count from row to row.
    if(History_log.fileSize() && !SdMedia::blocked) if(int rc = Current_log.write(record)) return rc;
  }
  heldMedium = fresh && SdMedia::blocked && History_log.fileSize() ? SdMedia::medium : 0;
  if(record->UNIXtime) log("dataLog: Last log entry %s", datef(UTC2Local(record->UNIXtime)).c_str());
  if(fresh && !SdMedia::blocked) log("dataLog: New current log created.");
  Boot::progress.logSeeded = true;
  return 0;
}

namespace RecentLog {
// One HA poll (30 s), plus the leading boundary and one dispatch of slack.
// Index by actual key; never interpolate through a missed dispatch or clock step.
static_assert(MAXINPUTS == 15);
static bool active(){ return window && SdMedia::servingReadOnly() && owner == SdMedia::generation; }
static Window::Row& slot(uint32_t key){ return window->rows[(key / 5) % 8]; }
static void observe(const IotaLogRecord& seed, uint64_t msThen){
  if(owner != SdMedia::generation){
    owner = SdMedia::generation;
    window = new (std::nothrow) Window{};
    if(window) window->seed = &seed;
    if(!window) log("dataLog: not enough RAM for live polling; serving stored data only.");
  }
  if(!window) return;
  const uint32_t key = UTCtime() / 5 * 5;
  if(key <= Current_log.lastKey() || key == window->newest) return;
  if(key < window->newest){
    for(auto& row : window->rows) row.UNIXtime = 0;
  }
  window->newest = key;
  auto& row = slot(key);
  row.UNIXtime = key;
  const uint32_t now = millis();
  row.elapsed = monotonicMillis() - msThen;
  for(int i = 0; i < maxInputs; ++i){
    auto input = inputChannel[i];
    if(input) input->ageBuckets(now);
    // Move the origin to this boundary. Each surviving row undergoes
    // at most seven translations in a normal eight-sample window.
    const double a = input ? input->dataBucket.accum1 : 0;
    const double b = input ? input->dataBucket.accum2 : 0;
    const double da = a - window->first[i], db = b - window->second[i];
    for(auto& older : window->rows){
      if(!older.UNIXtime || &older == &row) continue;
      older.first[i] -= da;
      older.second[i] -= db;
    }
    window->first[i] = a;
    window->second[i] = b;
    row.first[i] = row.second[i] = 0;
  }
}
}

static uint64_t startBuckets(){
  const auto start = monotonicMillis();
  const uint32_t now = millis();
  for(int i = 0; i < maxInputs; ++i){
    if(auto input = inputChannel[i]){
      input->ageBuckets(now);
      StatCursor::at(i).drain(input->dataBucket);
    }
  }
  return start;
}

static uint32_t dataLogStep(struct serviceBlock* _serviceBlock){
  enum states {initialize, seed, preview, logData};
  static states state = initialize;
  static IotaLogRecord* logRecord = new IotaLogRecord;
  static IotaLogRecord oldRecord;
  static uint64_t msThen;
  static bool clockBehind;
  static uint8_t retry;
  bool& pending = Boot::progress.logPending;
  // A snapshot belongs to its seed, not whatever log might be open on retry.
  static uint32_t owner, seedMedium;
  static bool carry; // oldRecord holds what was metered for a record that wasn't written
  static bool catchUp;
  auto addCarry = []{
    for(int i = 0; i < maxInputs; ++i){
      logRecord->accum1[i] += oldRecord.accum1[i];
      logRecord->accum2[i] += oldRecord.accum2[i];
    }
    logRecord->logHours += oldRecord.logHours;
  };
  if(!SdMedia::ready()) return 1000;
  // The log that has the totals can't be read, but the card works: begin() is
  // counting its scans. Metering continues in RAM. A restart would only lose it.
  if((Current_log.waiting() || (state == seed && Current_log.isOpen() && History_log.waiting())) && SdMedia::healthy()) Boot::progress.watch(monotonicMillis());
  if(!SdMedia::ready()) return 1000; // healthy() can stop the mount. Keep the pending write.
  if(SdMedia::blocked){
    if(!SdMedia::servingReadOnly() || !timeValid || !sampling) return 1000;
    catchUp = true;
    if(state == initialize || seedMedium != SdMedia::medium){
      msThen = startBuckets();
      seedMedium = SdMedia::medium;
      state = seed;
      carry = false;
    }
    if(!Current_log.isOpen()) return 1000;
    if(state != preview){
      if(state == seed){
        *logRecord = IotaLogRecord();
        if(seedCurrent(logRecord)) return 1000;
        logRecord->UNIXtime += Current_log.interval();
        // Recheck a short scan, but keep a complete, newer Current row:
        // its sector might fail before the card becomes writable.
        state = Current_log.fileSize() && !Current_log.hadReadError() &&
                Current_log.lastKey() >= History_log.lastKey() ? logData : preview;
      }
      if(carry){
        addCarry(); // show it once, but keep the delta for the writable seed
        state = preview;
      }
    }
    RecentLog::observe(*logRecord,msThen);
    return 1000;
  }
  if(owner != SdMedia::generation){
    if(owner && SdMedia::resumed != SdMedia::generation){
      pending = false; // raw reopen without recovery authorization
      return 0;
    }
    if(state == logData && !carry && seedMedium == SdMedia::medium){
      // A rejected sync can still have reached disk. Re-open before
      // replaying and never append a duplicate or roll the tail back.
      if(Current_log.begin(LIVE_CURRENT_F)) return UTCtime() + 5;
      // As in seedCurrent(): the first row of a new log can hold all of a wait.
      if(!pending){
        oldRecord = *logRecord;
        oldRecord.UNIXtime -= Current_log.interval();
      }
      if(oldRecord.logHours && Current_log.lastSerial() < 0 && Current_log.write(&oldRecord)) return UTCtime() + 5;
      // Two Current rows share a sector. If eviction rejected both, put
      // the already acknowledged half back before retrying the pending
      // one. A rejection in another writer can also evict our last row.
      const auto interval = Current_log.interval();
      if(catchUp && Current_log.lastKey() && logRecord->UNIXtime - Current_log.lastKey() == 2 * interval){
        auto& cached = pending ? oldRecord : *logRecord;
        if(cached.serial > 0 && cached.serial - 1 == Current_log.lastSerial()){
          if(pending){
            if(Current_log.write(&cached)) return UTCtime() + interval;
          } else {
            logRecord->UNIXtime -= interval;
            oldRecord = *logRecord; // nothing new in it
            oldRecord.UNIXtime -= interval;
            pending = true;
          }
        }
      }
      // A rejected first write has no disk tail. Its snapshot still owns
      // the captured buckets, and the next interval owns all newer samples.
      // Records we never read, on the other hand, mean newer totals: seed again.
      if(Current_log.lastKey() < logRecord->UNIXtime && Current_log.lastSerial() <= (pending ? oldRecord : *logRecord).serial){
        owner = SdMedia::generation;
      } else if(pending && Current_log.lastKey() == logRecord->UNIXtime){
        // Sync landed but its acknowledgement was lost. Reseed from the
        // disk payload without draining post-snapshot samples or changing
        // msThen. History and integrations catch up from this same tail.
        IotaLogRecord landed;
        if(Current_log.readSerial(&landed, Current_log.lastSerial())) return UTCtime() + 5;
        // A record hidden by a bad sector can have the same time. Check
        // the totals too, excluding the serial assigned by write().
        constexpr size_t payload = offsetof(IotaLogRecord, logHours);
        if(!memcmp((const uint8_t*)&landed + payload, (const uint8_t*)logRecord + payload, sizeof landed - payload)){
          *logRecord = landed;
          logRecord->UNIXtime += Current_log.interval();
          pending = false;
          owner = SdMedia::generation;
        }
      }
    }
    if(owner != SdMedia::generation){
      // Keep what was metered since the last totals this card gave us: the
      // buckets, and the record that newer ones kept out.
      const bool same = seedMedium == SdMedia::medium && state != initialize;
      if(state == logData && !carry){
        carry = same && pending;
        for(int i = 0; i < maxInputs; ++i){
          oldRecord.accum1[i] = logRecord->accum1[i] - oldRecord.accum1[i];
          oldRecord.accum2[i] = logRecord->accum2[i] - oldRecord.accum2[i];
        }
        oldRecord.logHours = logRecord->logHours - oldRecord.logHours;
      }
      *logRecord = IotaLogRecord();
      pending = clockBehind = catchUp = false;
      retry = 0;
      Boot::progress.logSeeded = false;
      state = same ? seed : initialize;
      if(!same) carry = false;
      seedMedium = SdMedia::medium;
      owner = SdMedia::generation;
    }
  }

  if(state != logData){
    if(!timeValid || !sampling) return 1000;
    if(state == initialize){
      if(!Boot::progress.logExpected) Boot::progress.watch(monotonicMillis());
      // Meter through open/read retries. Never drain again until the first
      // non-fill snapshot, even if neither log could be opened at boot.
      msThen = startBuckets();
      state = seed;
    }
    static bool reported; // A failed write after a History wait is a new error.
    if(!retry) reported = false;
    bool waiting = false;
    if(int rc = seedCurrent(logRecord, &waiting)){
      if(!waiting && !reported){
        log("dataLog: cannot load log baseline (%d)", rc);
        reported = true;
      }
      if(rc == IotaLog::CORRUPT && !Current_log.isOpen()) return 0;
      retry = retry ? min(60, 2 * retry) : 5;
      return UTCtime() + retry;
    }
    // From zero after a hold: as with History's totals, integrations need a row before it.
    const uint32_t held = (monotonicMillis() - msThen) / 1000;
    if(!logRecord->UNIXtime && held > GapFill){
      logRecord->UNIXtime = (UTCtime() - held) / Current_log.interval() * Current_log.interval();
      if(Current_log.write(logRecord)){ logRecord->UNIXtime = 0; return UTCtime() + 5; }
    }
    log("dataLog: service started.");
    // Unsigned both ways: UNIX times pass INT32_MAX in 2038, and a new log's last entry is 0 (B67).

    uint32_t now = UTCtime();
    uint32_t last = logRecord->UNIXtime;
    if(last > now && last - now > 2 * Current_log.interval()) clockBehind = true;
    if(clockBehind) logHold.renew(LogHold::Clock, last);
    if(now > last && now - last > GapFill){                          // a clock behind isn't a gap
      logRecord->UNIXtime = now - now % Current_log.interval();
    }

    state = logData;
    _serviceBlock->priority = priorityHigh;
  } else {

    // The clock can be behind the next entry: a restart whose RTC is behind the log, or an NTP
    // correction of a fast clock. Entries can't go before the last one, so wait for the clock,
    // checking every few seconds (not spinning) and keeping the watchdog fed: this isn't a hang.

    const uint32_t now = UTCtime();
    if(now < logRecord->UNIXtime){
      uint32_t behind = logRecord->UNIXtime - now;
      if(behind > 2 * Current_log.interval()){
        logHold.renew(LogHold::Clock, logRecord->UNIXtime - Current_log.interval());
        clockBehind = true;
        Boot::progress.watch(monotonicMillis());
        return UTCtime() + Current_log.interval();
      }
      return logRecord->UNIXtime;
    }
    clockBehind = false;

    // Apply the startup gap limit to live clock steps too. Don't monopolize
    // the high-priority queue writing empty intervals, or relabel a retry.
    // Permit one hour of read-only service plus recovery time. Still
    // bound a bad clock jump, and pace catch-up below to let other jobs run.
    if(!pending && now - logRecord->UNIXtime > (catchUp ? 3600 + GapFill : GapFill)){
      logRecord->UNIXtime = now - now % Current_log.interval();
    }

    // Preserve both records across retries, including integration deltas.
    if(!pending){
      // Keep the delta separate through further remounts, until this
      // snapshot takes ownership. Its prior must not include the delta.
      const auto prior = *logRecord;
      if(carry) addCarry();
      carry = false;
      oldRecord = prior;
      oldRecord.UNIXtime -= Current_log.interval();
    }

    // Only older missed boundaries are fills. Consume elapsed time exactly
    // once at the newest due key, even if dispatch is a few seconds late.
    if(!pending && now - logRecord->UNIXtime < Current_log.interval()){
      const auto elapsedTo = monotonicMillis();
      uint32_t msNow = millis();
      for(int i = 0; i < maxInputs; ++i){
        if(auto input = inputChannel[i]){
          input->ageBuckets(msNow);
          auto& bucket = input->dataBucket;
          logRecord->accum1[i] += bucket.accum1;
          logRecord->accum2[i] += bucket.accum2;
          if(std::isnan(logRecord->accum1[i])) logRecord->accum1[i] = 0;
          if(std::isnan(logRecord->accum2[i])) logRecord->accum2[i] = 0;
          StatCursor::at(i).drain(bucket);
        }
      }
      logRecord->logHours += double(elapsedTo - msThen) / MS_PER_HOUR;
      msThen = elapsedTo;
    }

    // Retry the same snapshot. Do not forward it or feed the watchdog on failure.
    if(int rc = Current_log.write(logRecord, &oldRecord)){
      if(rc == IotaLog::CLOSED) owner = 0; // open it again above
      if(!pending) log("dataLog: write failed (%d), retrying", rc);
      ++Boot::progress.logWriteErrors;
      pending = true;
      return UTCtime() + Current_log.interval();
    }
    pending = false;
    // Only a sync covering this write counts, not the tail read at startup.
    const bool durable = Current_log.durableKey() == logRecord->UNIXtime;

    logtoHistory(logRecord);
    for(Script* s = integrations->first(); s; s = s->next()){
      ((integrator*)s->getParm())->newLogEntry(&oldRecord, logRecord);
    }
    Boot::recorded(durable);
    if(now - logRecord->UNIXtime < Current_log.interval()) catchUp = false;
  }

  logRecord->UNIXtime += Current_log.interval();
  if(catchUp && logRecord->UNIXtime <= UTCtime()) return 10;
  return clockBehind ? UTCtime() + Current_log.interval() : logRecord->UNIXtime;
}

// Pass through retry deadlines. Only a failed quarantine retires the service.
uint32_t dataLog(serviceBlock* service){
  IotaLog::maintenance();
  uint32_t next = dataLogStep(service);
  if(!next) logFailed = true;
  return next;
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
 * longer retention at 60-second intervals. Across gaps, readKey returns
 * the last totals at or before the requested minute.
 * 
 * This function will decide the most appropriate log to retrieve the requested 
 * record.
 *  
 * ***************************************************************************/

        // The first key logReadKey() has data for: the history log's when it's open and older (S34).

uint32_t logFirstKey(){
  uint32_t first = Current_log.firstKey();
  if(History_log.isOpen() && History_log.firstKey() && (!first || History_log.firstKey() < first)) first = History_log.firstKey();
  return first;
}

// Web clients alone can see RAM samples. Never advance a durable cursor,
// seed a log or tell an uploader about an uncommitted key.
uint32_t logLastKey(){
  uint32_t last = Current_log.lastKey();
  if(SdMedia::servingReadOnly() && !last && History_log.isOpen()) last = History_log.lastKey();
  return RecentLog::active() && RecentLog::window->newest > last ? RecentLog::window->newest : last;
}

uint32_t logReadKey(IotaLogRecord* callerRecord) {
  uint32_t key = callerRecord->UNIXtime;
  if(RecentLog::active() && key > Current_log.lastKey() && key <= RecentLog::window->newest){
    auto& row = RecentLog::slot(key);
    if(row.UNIXtime == key){
      *callerRecord = *RecentLog::window->seed;
      callerRecord->UNIXtime = key;
      callerRecord->logHours += double(row.elapsed) / MS_PER_HOUR;
      for(int i = 0; i < maxInputs; ++i){
        callerRecord->accum1[i] += RecentLog::window->first[i] + row.first[i];
        callerRecord->accum2[i] += RecentLog::window->second[i] + row.second[i];
      }
      return IotaLog::OK;
    }
  }

      // If history not open, 
      // use current

  if( ! History_log.isOpen()){
    return Current_log.readKey(callerRecord);
  }

      // If before current log, 
      // use history

  if(key < Current_log.firstKey() || (SdMedia::servingReadOnly() && !Current_log.firstKey())){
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
