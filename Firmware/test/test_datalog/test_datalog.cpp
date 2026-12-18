// dataLog() (the 5-second current log) through a simulated scheduler, including the clock stepping
// backwards: after a restart that reads an RTC behind the log, and while running (an NTP correction).
// Tracker B57.
#include <unity.h>
#define IOTAWATT_HOST_HISTORY
#include "host_datalog_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "dataLog.cpp"
#include "historyLog.cpp"

static IotaInputChannel* chans[2];
static uint32_t T0;
static uint64_t simMs = 0;                       // the device's millis(); UTC = utcBase + simMs/1000
static int64_t  utcBase = 0;
static void syncClock(){ hostMillis = (uint32_t)simMs; hostUTC = (uint32_t)(utcBase + (int64_t)(simMs / 1000)); }
static void setUTC(uint32_t t){ utcBase = (int64_t)t - (int64_t)(simMs / 1000); syncClock(); }   // a clock step

struct Run { uint32_t calls = 0; uint32_t maxWdtGap = 0; };
// Run the service as the scheduler would until UTC reaches `until`: 1 = now, <=1000 = that many ms,
// else a UTC time. Tracks the longest stretch (in simulated seconds) with the watchdog not re-armed.
static Run runUntil(serviceBlock* sb, uint32_t until, uint32_t callCap = 200000){
  Run r; uint32_t lastArm = hostUTC;
  while(hostUTC < until && r.calls < callCap){
    size_t arms = hostLogWDT ? hostLogWDT->armedAt.size() : 0;
    uint32_t t = sb->service(sb); r.calls++;
    if(hostLogWDT && hostLogWDT->armedAt.size() != arms) lastArm = hostUTC;
    if(hostLogWDT && hostLogWDT->armed) r.maxWdtGap = std::max(r.maxWdtGap, hostUTC - lastArm);
    if(t == 0) break;
    if(t == 1) simMs += 1;
    else if(t <= 1000) simMs += t;
    else if(t > hostUTC) simMs += (uint64_t)(t - hostUTC) * 1000;
    else simMs += 1;
    syncClock();
    if(hostLogWDT && hostLogWDT->armed) r.maxWdtGap = std::max(r.maxWdtGap, hostUTC - lastArm);
  }
  return r;
}
static bool logged(const char* s){ for(auto& l : hostLog) if(l.find(s) != std::string::npos) return true; return false; }

void setUp(void){}
void tearDown(void){}

static serviceBlock* sb;

// Restart with the RTC 41 minutes behind the last log entry (24Nov2026). Logging can't write keys
// before the last one, so it waits for the clock, but cheaply, with its watchdog kept fed, and says so.
static void test_restart_with_clock_behind_log(void){
  uint32_t last = T0 + 3600;
  { IotaLogRecord r; for(uint32_t t = T0; t <= last; t += 5){ r.UNIXtime = t; r.logHours = (t - T0) / 3600.0; Current_log.write(&r); } }
  Current_log.end();
  setUTC(last - 2460);
  hostLog.clear();
  Run r = runUntil(sb, last + 60);
  TEST_ASSERT_TRUE_MESSAGE(hostUTC >= last + 60, "logging never caught up");
  TEST_ASSERT_LESS_THAN_UINT32(2000, r.calls);                 // ~5 s polls, not a 2 ms spin
  TEST_ASSERT_LESS_THAN_UINT32(300, r.maxWdtGap);              // the 300 s watchdog would not fire
  TEST_ASSERT_TRUE(logged("behind the last log entry"));
  TEST_ASSERT_TRUE(Current_log.lastKey() > last);              // logging resumed after the last entry
  TEST_ASSERT_EQUAL_UINT32(0, Current_log.lastKey() % 5);
}

// While running: the clock steps back 46 minutes (an NTP correction of a fast clock).
static void test_clock_steps_back_while_running(void){
  runUntil(sb, hostUTC + 600);                                  // normal logging for 10 minutes
  uint32_t last = Current_log.lastKey();
  TEST_ASSERT_TRUE(last + 10 >= hostUTC);
  hostLog.clear();
  setUTC(hostUTC - 2760);
  Run r = runUntil(sb, last + 60);
  TEST_ASSERT_TRUE_MESSAGE(hostUTC >= last + 60, "logging never caught up");
  TEST_ASSERT_LESS_THAN_UINT32(2000, r.calls);
  TEST_ASSERT_LESS_THAN_UINT32(300, r.maxWdtGap);
  TEST_ASSERT_TRUE(logged("behind the last log entry"));
  TEST_ASSERT_TRUE(Current_log.lastKey() > last);
}

// A forward step beyond the gap-fill limit skips ahead (unchanged behaviour); small ones fill in.
static void test_clock_steps_forward(void){
  runUntil(sb, hostUTC + 60);
  hostLog.clear();
  setUTC(hostUTC + 3 * 3600);
  Run step = runUntil(sb, hostUTC + 30);
  TEST_ASSERT_LESS_THAN_UINT32(10, step.calls);
  TEST_ASSERT_TRUE(Current_log.lastKey() + 10 >= hostUTC);
  TEST_ASSERT_FALSE(logged("behind the last log entry"));
}

// B147: a firmware upload holds the watchdog off (dataLogWDTFeed) while logging is paused, within bounds: it
// never arms a watchdog that isn't armed, re-arms at most once a second, stops after ten minutes so a stuck
// loop still restarts the device, and normal logging takes the watchdog back.
static void test_watchdog_feed(void){
  Ticker* wdt = hostLogWDT;
  TEST_ASSERT_NOT_NULL(wdt);
  bool was = wdt->armed;
  wdt->detach();
  size_t arms = wdt->armedAt.size();
  dataLogWDTFeed();
  TEST_ASSERT_FALSE_MESSAGE(wdt->armed, "the feed armed a watchdog that wasn't armed");
  TEST_ASSERT_EQUAL_UINT32(arms, wdt->armedAt.size());
  wdt->attach(300, dataLogWDT);                                  // logging armed it; now an upload pauses logging
  arms = wdt->armedAt.size();
  dataLogWDTFeed();
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(arms + 1, wdt->armedAt.size(), "the feed didn't re-arm the watchdog");
  dataLogWDTFeed();
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(arms + 1, wdt->armedAt.size(), "re-armed twice within a second");
  for(int s = 1; s <= 601; s++){ simMs += 1000; syncClock(); dataLogWDTFeed(); }   // ten minutes, fed every second
  size_t atBound = wdt->armedAt.size();
  for(int s = 0; s < 120; s++){ simMs += 1000; syncClock(); dataLogWDTFeed(); }    // a stuck caller keeps feeding
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(atBound, wdt->armedAt.size(), "the feed held the watchdog off past ten minutes");
  TEST_ASSERT_TRUE(wdt->armed);
  hostLog.clear();
  runUntil(sb, hostUTC + 30);                                    // logging resumes and takes the watchdog back
  arms = wdt->armedAt.size();
  simMs += 2000; syncClock();
  dataLogWDTFeed();
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(arms + 1, wdt->armedAt.size(), "after logging resumed, a new upload couldn't feed it");
  hostLog.clear();
  ESP.restarts = 0;
  wdt->fn();
  TEST_ASSERT_EQUAL_INT(1, ESP.restarts);
  TEST_ASSERT_TRUE_MESSAGE(hostLog.empty(), "SYS watchdog must not enter the message log");
  Boot::begin(Boot::Software, "test");
  TEST_ASSERT_EQUAL_UINT(Boot::DataStall, Boot::ledger.lastTag);
  TEST_ASSERT_EQUAL_UINT(0, Boot::ledger.streak);
  TEST_ASSERT_EQUAL_UINT(1, Boot::ledger.restarts(Boot::DataStall));
  if( ! was) wdt->detach();
}

static void test_failed_write_retries_same_interval(void){
  TEST_ASSERT_EQUAL_UINT32(1, historyLog(nullptr));
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  uint32_t minute = History_log.lastKey() + 60;
  runUntil(sb, minute);
  size_t arms = hostLogWDT->armedAt.size();
  uint32_t lastProgress = Boot::progress.written;
  TEST_ASSERT_NOT_EQUAL(hostMillis, lastProgress);
  hostSDSpace = 17;
  uint32_t retry = sb->service(sb);
  hostSDSpace = -1;
  TEST_ASSERT_TRUE(retry > hostUTC);
  TEST_ASSERT_EQUAL_UINT32(minute - 5, Current_log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(arms, hostLogWDT->armedAt.size());
  TEST_ASSERT_TRUE(Boot::progress.logPending);
  TEST_ASSERT_EQUAL_UINT32(lastProgress, Boot::progress.written);
  TEST_ASSERT_EQUAL_UINT32(minute - 60, History_log.lastKey());
  simMs += uint64_t(retry - hostUTC) * 1000;
  syncClock();
  sb->service(sb);
  TEST_ASSERT_EQUAL_UINT32(arms + 1, hostLogWDT->armedAt.size());
  TEST_ASSERT_FALSE(Boot::progress.logPending);
  TEST_ASSERT_EQUAL_UINT32(hostMillis, Boot::progress.written);
  TEST_ASSERT_EQUAL_UINT32(minute, Current_log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(minute, History_log.lastKey());
}

static void test_history_retry_catches_up_from_last_commit(void){
  uint32_t last = History_log.lastKey();
  auto d = SD.data(IOTA_HISTORY_LOG_PATH);
  d->failSync = true;
  runUntil(sb, last + 65);
  TEST_ASSERT_EQUAL_UINT32(last, History_log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(1, hostServices.size());
  auto* retry = hostServices.back();
  TEST_ASSERT_TRUE(retry->service(retry) > hostUTC);
  TEST_ASSERT_EQUAL_UINT32(last, History_log.lastKey());
  d->failSync = false;
  TEST_ASSERT_EQUAL_UINT32(0, retry->service(retry));
  TEST_ASSERT_EQUAL_UINT32(last + 60, History_log.lastKey());
  delete retry;
  hostServices.clear();
}

static void test_history_overtaken_by_current(void){
  uint32_t last = History_log.lastKey();
  Current_log.end();
  Current_log.begin("/iotawatt/short.log");
  Current_log.setDays(0);
  synchronized = false;
  IotaLogRecord r;
  for(int i = 1; i <= 745; i++){
    r.UNIXtime = last + 5 * i;
    Current_log.write(&r);
  }
  TEST_ASSERT_TRUE(Current_log.firstKey() > last + 60);
  int32_t next = History_log.lastSerial() + 1;
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey() / 60 * 60, History_log.lastKey());
  TEST_ASSERT_EQUAL_INT(0, History_log.readSerial(&r, next));
  TEST_ASSERT_EQUAL_UINT32(last + 180, r.UNIXtime); // Current starts at last + 130
}

static void test_history_waits_for_current_resync(void){
  uint32_t last = History_log.lastKey();
  int32_t next = History_log.lastSerial() + 1;
  Current_log.end();
  Current_log.begin("/iotawatt/resync.log");
  synchronized = false; // catch-up still owes the first minute
  IotaLogRecord r;
  for(r.UNIXtime = last; r.UNIXtime < last + 120; r.UNIXtime += 5){
    r.accum1[0] = r.UNIXtime - last;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  }
  auto d = SD.data("/iotawatt/resync.log");
  d->failSync = true;
  TEST_ASSERT_EQUAL_INT(3, Current_log.write(&r));
  TEST_ASSERT_TRUE(historyLog(nullptr) > hostUTC);
  TEST_ASSERT_FALSE(synchronized);
  d->failSync = false;
  // Sync now succeeds, but no header is readable as a valid record. This
  // is a failed rescan, not evidence that the owed minute is a local hole.
  auto pages = d->pages;
  d->pages.clear();
  uint32_t retry = historyLog(nullptr);
  d->pages = pages;
  TEST_ASSERT_EQUAL_UINT32(last, History_log.lastKey());
  TEST_ASSERT_TRUE(retry > hostUTC);
  TEST_ASSERT_FALSE(synchronized);
  TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  logtoHistory(&r);
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  TEST_ASSERT_EQUAL_UINT32(last + 120, History_log.lastKey());
  TEST_ASSERT_EQUAL_INT(0, History_log.readSerial(&r, next));
  TEST_ASSERT_EQUAL_UINT32(last + 60, r.UNIXtime);
  TEST_ASSERT_EQUAL_DOUBLE(60, r.accum1[0]);
}

static void test_history_passes_torn_minute(void){
  uint32_t start = History_log.lastKey();
  Current_log.end();
  Current_log.begin("/iotawatt/torn.log");
  Current_log.setDays(1);
  synchronized = false;
  IotaLogRecord r;
  for(int i = 0; i < 2000; i++){
    r.UNIXtime = start + 5 * i;
    r.logHours = i;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  }
  Current_log.end();
  auto d = SD.data("/iotawatt/torn.log");
  uint8_t zero[512] = {};
  d->writeAt(1980 * 256, zero, sizeof zero);
  // A long gap must not stall the service.
  for(int i = 600; i < 780; i += 2) d->writeAt(i * 256, zero, sizeof zero);
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin("/iotawatt/torn.log"));
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  TEST_ASSERT_EQUAL_UINT32(start + 5 * 1992, History_log.lastKey());
  r.UNIXtime = start + 5 * 1980;
  TEST_ASSERT_EQUAL_INT(0, History_log.readKey(&r));
  TEST_ASSERT_EQUAL_DOUBLE(1979, r.logHours);
  r.UNIXtime = start + 5 * 696;
  TEST_ASSERT_EQUAL_INT(0, History_log.readKey(&r));
  TEST_ASSERT_EQUAL_DOUBLE(599, r.logHours);
}

static void test_no_history_without_context(void){
  History_log.end();
  History_log.begin("/iotawatt/empty.log");
  IotaLogRecord r; r.UNIXtime = Current_log.firstKey();
  auto d = SD.data("/iotawatt/torn.log");
  uint8_t zero[256] = {};
  for(int i = 0; i < 100; i++) d->writeAt(i * 256, zero, sizeof zero);
  TEST_ASSERT_NOT_EQUAL(0, historySource(&r));
  TEST_ASSERT_EQUAL_UINT32(0, History_log.fileSize());
}

static void test_history_recovers_during_carry_forward(void){
  Current_log.end(); History_log.end();
  Current_log.begin("/iotawatt/gap.log");
  History_log.begin("/iotawatt/carry.log");
  History_log.setDays(0);
  synchronized = false;
  IotaLogRecord r;
  r.logHours = 12;
  for(int i = 0; i < 60; i++){
    r.UNIXtime = T0 + i * 60;
    TEST_ASSERT_EQUAL_INT(0, History_log.write(&r));
  }
  r.UNIXtime = T0 + 3600;
  TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  SD.data("/iotawatt/gap.log")->pages.clear(); // damage the minute after opening
  auto d = SD.data("/iotawatt/carry.log");
  d->failSync = true;
  TEST_ASSERT_TRUE(historyLog(nullptr) > hostUTC);
  TEST_ASSERT_EQUAL_INT(59, History_log.lastSerial());
  d->failSync = false;
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  TEST_ASSERT_TRUE(synchronized);
  TEST_ASSERT_EQUAL_INT(60, History_log.lastSerial());
  TEST_ASSERT_EQUAL_INT(0, History_log.readSerial(&r, 60));
  TEST_ASSERT_EQUAL_DOUBLE(12, r.logHours);
}

static void test_history_bingo_wrap(void){
  struct Guard { ~Guard(){ hostMicros = 0; bingoTime = 0x7FFFFFFF; } } guard;
  Current_log.end(); History_log.end();
  Current_log.begin("/iotawatt/wrap_cur.log");
  History_log.begin("/iotawatt/wrap_hist.log");
  History_log.setDays(0);
  synchronized = false;
  IotaLogRecord r;
  r.logHours = 1;
  r.UNIXtime = T0;
  TEST_ASSERT_EQUAL_INT(0, History_log.write(&r));
  for(int i = 0; i <= 36; i++){ // 3 minutes of 5-second current records
    r.UNIXtime = T0 + i * 5;
    r.logHours = 1 + i * (5.0 / 3600);
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  }
  // Past wrap: micros wrapped past bingoTime -> must yield (15) after first write.
  hostMicros = 0x00000100u; bingoTime = 0xFFFFFF00u;
  TEST_ASSERT_EQUAL_UINT32(15, historyLog(nullptr));
  TEST_ASSERT_FALSE(synchronized);
  TEST_ASSERT_EQUAL_UINT32(T0 + 60, History_log.lastKey());
  // Before wrap: bingoTime wrapped 4352 us ahead -> must finish remaining minutes without yielding.
  hostMicros = 0xFFFFFF00u; bingoTime = 0x00001000u;
  TEST_ASSERT_EQUAL_UINT32(0, historyLog(nullptr));
  TEST_ASSERT_TRUE(synchronized);
  TEST_ASSERT_EQUAL_UINT32(T0 + 180, History_log.lastKey());
}

static void test_planned_restart_preserves_dirty_record(){
  Current_log.end(); History_log.end();
  for(auto tag : {Boot::Fragmentation, Boot::Heap, Boot::Wifi, Boot::Http,
                  Boot::Calendar, Boot::Admin, Boot::Update}){
    SD.reset();
    Boot::begin(Boot::PowerOn, "test");
    TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    auto disk = SD.data(IOTA_CURRENT_LOG_PATH);
    IotaLogRecord r;
    r.UNIXtime = T0;
    TEST_ASSERT_EQUAL(0, Current_log.write(&r)); // growth preformats and syncs
    r.UNIXtime += 5;
    TEST_ASSERT_EQUAL(0, Current_log.write(&r));
    const auto committed = disk->pages;
    const auto syncs = disk->syncs;
    r.UNIXtime += 5;                           // first half of the next sector
    TEST_ASSERT_EQUAL(0, Current_log.write(&r));
    TEST_ASSERT_EQUAL_UINT(syncs, disk->syncs);
    if(tag == Boot::Heap || tag == Boot::Fragmentation){
      disk->failSync = true;
      Boot::restart(tag);
      TEST_ASSERT_EQUAL_UINT(Boot::None, Boot::ledger.intent);
      disk->failSync = false;
    }
    const auto beforeRestart = disk->syncs;
    Boot::restart(tag);
    TEST_ASSERT_EQUAL_UINT(tag, Boot::ledger.intent);
    // Simulate losing the dirty cache *before* teardown can sync on close.
    if(disk->syncs == beforeRestart) disk->pages = committed;
    Current_log.end();
    TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    TEST_ASSERT_EQUAL_UINT32(T0 + 10, Current_log.lastKey());

    // Hold a sticky SD error through 5,000 requests, including a committed OTA.
    disk->failSync = true;
    hostMillis = UINT32_MAX - 30000;
    Boot::begin(Boot::PowerOn, "test");
    if(tag == Boot::Update) Boot::planUpdate({}); // already committed, intent alone proves nothing
    ESP.restarts = 0;
    hostLog.clear();
    const auto before = disk->syncs;
    const bool optional = tag == Boot::Heap || tag == Boot::Fragmentation;
    for(int i = 0; i < 5000; ++i){
      Boot::restart(tag);
      if(!i || i == 2999) TEST_ASSERT_EQUAL_INT(optional ? 0 : 1, ESP.restarts);
      if(i == 3000) TEST_ASSERT_EQUAL_INT(1, ESP.restarts); // 60 s across millis wrap
      hostMillis += 20;
    }
    TEST_ASSERT_EQUAL_INT(1, ESP.restarts);
    TEST_ASSERT_EQUAL_UINT(tag, Boot::ledger.intent);
    if(optional) TEST_ASSERT_EQUAL_UINT(1, hostLog.size());
    else TEST_ASSERT_EQUAL_UINT(before + 1, disk->syncs);
    disk->failSync = false;
    Current_log.end();
  }
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 24; T0 = (uint32_t)timegm(&t);
  for(int i = 0; i < 2; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[1]->_type = channelTypePower;
  inputChannel = chans; maxInputs = 2;
  integrations = new ScriptSet();
  SD.reset(); Current_log.begin(IOTA_CURRENT_LOG_PATH);
  simMs = 10000; setUTC(T0);
  Boot::begin(Boot::PowerOn, "test");
  sb = new serviceBlock(); sb->service = dataLog;
  UNITY_BEGIN();
  RUN_TEST(test_restart_with_clock_behind_log);
  RUN_TEST(test_clock_steps_back_while_running);
  RUN_TEST(test_clock_steps_forward);
  RUN_TEST(test_watchdog_feed);
  RUN_TEST(test_failed_write_retries_same_interval);
  RUN_TEST(test_history_retry_catches_up_from_last_commit);
  RUN_TEST(test_history_overtaken_by_current);
  RUN_TEST(test_history_waits_for_current_resync);
  RUN_TEST(test_history_passes_torn_minute);
  RUN_TEST(test_no_history_without_context);
  RUN_TEST(test_history_recovers_during_carry_forward);
  RUN_TEST(test_history_bingo_wrap);
  RUN_TEST(test_planned_restart_preserves_dirty_record);
  return UNITY_END();
}
