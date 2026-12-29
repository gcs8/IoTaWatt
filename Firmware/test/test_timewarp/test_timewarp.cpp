#include <unity.h>
#define IOTAWATT_HOST_HISTORY
#include "timewarp.h"
#include "historyLog.cpp"
#include "host_sdfat.h"
using namespace Warp;

static float heapMs, cycleSampleRate;
static uint32_t heapMsPeriod, statServiceInterval = 1;
static int16_t cycleSamples;
static IotaLogRecord statRecord;
static void reportSampleFaults(){}
#include "statService.cpp"
#include "health.h"

void setUp(){}
void tearDown(){}

constexpr uint32_t base = 1797033600; // 2026-12-12, aligned to a UTC minute
static void installLogger(){
  static IotaInputChannel power(0);
  static IotaInputChannel* channels[] = {&power};
  static ScriptSet empty;
  power._type = channelTypePower;
  power.active(true);
  maxInputs = 1;
  inputChannel = channels;
  integrations = &empty;
  NewService(dataLog);
}
static void logger(uint32_t epoch = base){
  step(epoch);
  installLogger();
  loop();
  TEST_ASSERT_TRUE(Current_log.isOpen() && sampling);
  TEST_ASSERT_TRUE(serviceQueue && serviceQueue->priority == priorityHigh);
}

// 3600 W produces one Wh per second. Read by serial: readKey can substitute
// an older record and present it with the requested timestamp.
static IotaLogRecord latest(uint32_t key){
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, Current_log.readSerial(&r, Current_log.lastSerial()));
  TEST_ASSERT_EQUAL_UINT32(key, r.UNIXtime);
  return r;
}
static void record(uint32_t key, double seconds){
  auto r = latest(key);
  TEST_ASSERT_DOUBLE_WITHIN(1e-6, seconds, r.accum1[0]);
  TEST_ASSERT_DOUBLE_WITHIN(1e-6, seconds, r.logHours * 3600);
}

static void test_utc_wait_and_priority(){
  isolated([]{
    WiFi.connected = false;
    snapshot(base);
    TEST_ASSERT_TRUE(checkRTC()); // first read alone cannot establish UTC
    installLogger();
    NewService(timeSync);
    auto* alarm = NewService([](serviceBlock*){ return base + 5; });
    at(0); // dataLog waits for UTC
    at(0); // timeSync waits for another RTC sample
    at(0); // wall-clock alarm is parked
    TEST_ASSERT_TRUE(waitingForUTC == alarm && !Current_log.isOpen());
    snapshot(base + 1);
    at(1200); // timeSync confirms RTC
    TEST_ASSERT_TRUE(timeValid && RTCrunning);
    at(1200); // unpark alarm, initialize dataLog
    TEST_ASSERT_NULL(waitingForUTC);
    TEST_ASSERT_TRUE(Current_log.isOpen());
    TEST_ASSERT_EQUAL_UINT64(5200, alarm->scheduleTime);
    at(5200); // high-priority write beats overdue timeSync and equal-time alarm
    record(base + 5, 4);
    TEST_ASSERT_EQUAL_UINT64(5200, Boot::progress.written);
  });
}

static void test_wrap_and_2038(){
  isolated([]{
    // Isolate the log-key and deadline path from network and RTC corrections.
    constexpr uint32_t begin = 2147483045; // INT32_MAX falls inside the final bucket
    logger(begin);
    for(int i = 1; i <= 119; ++i) at(i * 5000);
    record(begin + 595, 595);
    at(599999);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, millis());
    TEST_ASSERT_EQUAL_UINT32(0u - 1000, micros());
    auto visits = sampleAttempts;
    at(600000); // still inside the previous sample's bingo window
    TEST_ASSERT_EQUAL_UINT64(visits, sampleAttempts);
    TEST_ASSERT_EQUAL_UINT32(0, micros());
    TEST_ASSERT_EQUAL_UINT32(0, millis());
    record(begin + 600, 600);
    at(603000);
    TEST_ASSERT_EQUAL_UINT32(0x80000000u, UTCtime());
    at(605000);
    record(begin + 605, 605);
    snapshot(begin + 605);
    TEST_ASSERT_TRUE(checkRTC());
    advance(1000);
    snapshot(begin + 606);
    TEST_ASSERT_TRUE(checkRTC() && RTCrunning);
    TEST_ASSERT_EQUAL_UINT64(605000, Boot::progress.written);
    TEST_ASSERT_EQUAL(Boot::Healthy, Boot::ledger.phase);
    TEST_ASSERT_FALSE(logFailed || ESP.restarts);
  });
}

static void test_retry_identity(){
  isolated([]{
    logger();
    at(5000);
    JsonDocument cfg;
    deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2"}])");
    ScriptSet scripts(cfg.as<JsonArray>());
    integrator in;
    scripts.first()->setParm(&in);
    integrations = &scripts;
    statService(nullptr);
    hostSDSpace = 17;
    at(10000);
    TEST_ASSERT_TRUE(Boot::progress.logPending);
    TEST_ASSERT_EQUAL(0, in.entries);
    TEST_ASSERT_EQUAL(1, logHealth().writeErrors);
    TEST_ASSERT_EQUAL_UINT32(base + 5, logHealth().durableKey);
    TEST_ASSERT_EQUAL_UINT64(5000, Boot::progress.written);
    record(base + 5, 5);
    hostSDSpace = -1;
    at(15000);
    record(base + 10, 10);
    TEST_ASSERT_EQUAL(1, in.entries);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 5, in.previousWh);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 10, in.currentWh);
    TEST_ASSERT_FALSE(Boot::progress.logPending);
    TEST_ASSERT_EQUAL_UINT64(15000, Boot::progress.written);
    at(15000);
    record(base + 15, 15);
    TEST_ASSERT_EQUAL(2, in.entries);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 10, in.previousWh);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 15, in.currentWh);
    integrations = nullptr;
    TEST_ASSERT_EQUAL_UINT32(base + 5, logHealth().durableKey); // cached inside the extent
    statService(nullptr); // span two bucket drains and a retry
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 3600, statRecord.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 3600, statRecord.accum2[0]);
  });
}

static void test_backward_steps(){
  isolated([]{
    logger();
    at(5000);
    for(unsigned i = 0; i < 2; ++i){
      step(base - 15);
      at(10000 + i * 5000);
      record(base + 5, 5);
      TEST_ASSERT_EQUAL_UINT64(5000, Boot::progress.written);
      TEST_ASSERT_TRUE(Boot::progress.logExpected);
    }
    for(int ms = 20000; ms <= 35000; ms += 5000) at(ms);
    record(base + 10, 35);
    TEST_ASSERT_EQUAL_UINT64(35000, Boot::progress.dispatched);
    TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  });
}

// Use the production DateTime here and libc only as an independent oracle.
static void test_gregorian_dates(){
  for(uint32_t epoch : {951782400u, 4107456000u, 4107542400u, 4133980800u, 4233686400u, UINT32_MAX}){
    time_t t = epoch;
    struct tm utc{};
    gmtime_r(&t, &utc);
    char iso[24], fmt[] = "YYYY-MM-DDThh:mm:ss";
    strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%S", &utc);
    DateTime dt(epoch);
    TEST_ASSERT_TRUE_MESSAGE(dt.isValid(), iso);
    TEST_ASSERT_EQUAL_STRING(iso, dt.toString(fmt));
    TEST_ASSERT_EQUAL_UINT32(epoch, DateTime(iso).unixtime());
    TEST_ASSERT_EQUAL(utc.tm_wday, dt.dayOfTheWeek());
  }
  TEST_ASSERT_FALSE(DateTime(2100,2,29).isValid());
  TEST_ASSERT_FALSE(DateTime(2106,2,7,6,28,16).isValid());
  TEST_ASSERT_EQUAL_UINT32(4107542400u, DateTime("Mar  1 2100", "00:00:00").unixtime());
}

static void test_century_conversions(){
  TEST_ASSERT_EQUAL_UINT32(0, YYYYMMDD2Unixtime("21000229"));
  TEST_ASSERT_EQUAL_UINT32(4107542400u, YYYYMMDD2Unixtime("21000301"));
  TEST_ASSERT_EQUAL_UINT32(4233686400u, YYYYMMDD2Unixtime("21040229"));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, Unixtime(2106,2,7,6,28,15));
  TEST_ASSERT_EQUAL_UINT32(0, Unixtime(2106,2,7,6,28,16));
  TEST_ASSERT_EQUAL_STRING("21000301", datef(4107542400u,"YYYYMMDD").c_str());
  TEST_ASSERT_EQUAL_STRING("21010101", datef(4133980800u,"YYYYMMDD").c_str());
}

static void test_century_rule(){
  dateTimeRule firstMonday;
  firstMonday.month = 3; firstMonday.weekday = 2;
  TEST_ASSERT_FALSE(testRule(4107542399u, firstMonday)); // Sunday, Feb 28
  TEST_ASSERT_TRUE(testRule(4107542400u, firstMonday));  // Monday, Mar 1
}

static void test_dst_gap_and_fold(){
  isolated([]{
    tzRule eastern;
    eastern.adjMinutes = 60;
    eastern.begPeriod.month = 3;
    eastern.begPeriod.instance = 2;
    eastern.endPeriod.month = 11;
    eastern.begPeriod.time = eastern.endPeriod.time = 120;
    timezoneRule = &eastern;
    localTimeDiff = -300;
    constexpr uint32_t spring = 1805007600, fall = 1825567200; // US 2027
    logger(spring - 5);
    auto before = localTime();
    at(5000);
    TEST_ASSERT_EQUAL_UINT32(before + 3605, localTime());
    record(spring, 5);
    step(fall - 5);
    before = localTime();
    at(10000);
    TEST_ASSERT_EQUAL_UINT32(before - 3595, localTime());
    record(fall, 10);
  });
}

static void test_late_dispatch(){
  isolated([]{
    logger();
    visitMs = 1000;
    for(unsigned s : {5, 10, 15}){
      at(s * 1000);
      TEST_ASSERT_EQUAL_UINT64((s + 1) * 1000, Boot::progress.dispatched);
      record(base + s, s + 1);
    }
    visitMs = 0;
    at(20000);
    record(base + 20, 20);
  });
}

static void test_seed_watch_follows_inputs(){
  isolated([]{
    step(base);
    SD.create(IOTA_HISTORY_LOG_PATH)->readOnly = true;
    installLogger();
    at(0);
    TEST_ASSERT_TRUE(Current_log.isOpen() && sampling && Boot::progress.logExpected);
    inputChannel[0]->active(false);
    at(1000); // before the first seed retry
    TEST_ASSERT_FALSE(sampling || Boot::progress.logExpected);
    at(310000);
    Boot::supervise();
    TEST_ASSERT_EQUAL(0, ESP.restarts);
    TEST_ASSERT_FALSE(Boot::progress.haveRecord);
    inputChannel[0]->active(true);
    at(310100); // the next service visit is not due yet
    TEST_ASSERT_TRUE(sampling && Boot::progress.logExpected);
    TEST_ASSERT_EQUAL_UINT64(310100, Boot::progress.logWatch);
    at(610099);
    Boot::supervise();
    TEST_ASSERT_EQUAL(0, ESP.restarts);
    at(610100);
    Boot::supervise();
    TEST_ASSERT_EQUAL(Boot::DataStall, Boot::ledger.intent);
  });
}

static void test_seed_samples_survive_remount(){
  isolated([]{
    step(base);
    auto disk = SD.create(IOTA_HISTORY_LOG_PATH);
    disk->size = sizeof(IotaLogRecord);
    disk->shortRead = true;
    installLogger();
    at(0);
    TEST_ASSERT_EQUAL_UINT32(0, Current_log.fileSize());
    Current_log.detachMedia(false);
    History_log.detachMedia(false);
    SdMedia::advanceGeneration();
    SdMedia::resumed = SdMedia::generation;
    IotaLogRecord seed;
    seed.UNIXtime = base;
    seed.accum1[0] = 420;
    disk->writeAt(0, reinterpret_cast<const uint8_t*>(&seed), sizeof seed);
    disk->shortRead = false;
    at(5000);
    at(5000);
    TEST_ASSERT_EQUAL_DOUBLE(425, latest(base + 5).accum1[0]);
  });
}

static void test_storage_held_notice(){
  isolated([]{
    hostLog.clear();
    for(int boot = 0; boot < 4; ++boot){
      Boot::storageEvents(); // also runs in setup
      Boot::supervise();
      TEST_ASSERT_TRUE(hostLog.empty());
      loop(); loop(); loop();
      TEST_ASSERT_EQUAL(boot >= 2 ? 1 : 0, hostLog.size());
      if(boot >= 2) TEST_ASSERT_NOT_EQUAL(std::string::npos, hostLog.front().find("StorageHeld"));
      hostLog.clear();
      Boot::restart(boot < 2 ? Boot::DataStall : Boot::Wifi);
      start();
      Boot::begin(Boot::Software,"warp");
    }
  });
}

static void test_history_seed_repaired_in_place(){
  isolated([]{
    step(base);
    auto disk = SD.create(IOTA_HISTORY_LOG_PATH);
    disk->size = 1;
    SD.failRename = true;
    installLogger();
    at(0);
    SD.failRename = false;
    at(5000); // rename permission alone does not restore a baseline
    TEST_ASSERT_EQUAL_UINT32(0, Current_log.fileSize());
    IotaLogRecord seed;
    seed.UNIXtime = base;
    seed.accum1[0] = 420;
    disk->writeAt(0, reinterpret_cast<const uint8_t*>(&seed), sizeof seed);
    disk->size = sizeof seed;
    at(15000); // re-open without manual end() or reboot
    for(int i = 0; i < 3; ++i) at(15000);
    auto r = latest(base + 15);
    TEST_ASSERT_EQUAL_DOUBLE(435, r.accum1[0]);
    unsigned notices = 0;
    for(auto& line : hostLog) if(line.find("Current held") != std::string::npos) ++notices;
    TEST_ASSERT_EQUAL(1, notices);
  });
}

static void test_history_seed_preserves_only_baseline(){
  isolated([]{
    step(base);
    auto disk = SD.create(IOTA_HISTORY_LOG_PATH);
    disk->size = 1;
    installLogger();
    at(0);
    at(5000);
    TEST_ASSERT_TRUE(SD.data(IOTA_HISTORY_LOG_PATH) == disk);
    TEST_ASSERT_EQUAL_UINT32(0, Current_log.fileSize());
    TEST_ASSERT_FALSE(History_log.isOpen());
    TEST_ASSERT_TRUE(SD.remove(IOTA_HISTORY_LOG_PATH));
    Current_log.detachMedia(false);
    History_log.detachMedia(false);
    SdMedia::advanceGeneration();
    SdMedia::resumed = SdMedia::generation;
    at(15000); // a disappeared file isn't evidence of zero either
    TEST_ASSERT_FALSE(SD.exists(IOTA_HISTORY_LOG_PATH));
    SD.create(IOTA_HISTORY_LOG_PATH); // still the same pair, no recovered tail
    at(35000);
    at(40000);
    TEST_ASSERT_EQUAL_UINT32(0, Current_log.fileSize());
  });
}

static void test_history_seed_retry(){
  isolated([]{
    step(base);
    TEST_ASSERT_EQUAL(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
    IotaLogRecord seed;
    seed.UNIXtime = base;
    seed.accum1[0] = 320;
    seed.logHours = 9;
    TEST_ASSERT_EQUAL(0, History_log.write(&seed));
    auto disk = SD.data(IOTA_HISTORY_LOG_PATH);
    disk->shortRead = true;
    installLogger();
    loop();
    disk->shortRead = false;
    at(5000); // recover the tail
    at(5000); // first due write
    at(10000);
    auto r = latest(base + 10);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 330, r.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 10, (r.logHours - 9) * 3600);
    r = {};
    TEST_ASSERT_EQUAL(0, Current_log.readSerial(&r, 0));
    TEST_ASSERT_TRUE(r.accum1[0] >= 320 && r.logHours >= 9);
  });
}

// T3a: two records leave the next fill at the start of a preformatted sector.
// Reads still work after a restart, but a half-sector can succeed in RAM alone.
static void cachedGapFill(HostSdCard& card, int stalls){
  TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
  IotaLogRecord seed;
  for(uint32_t key : {base - 5, base}){
    seed.UNIXtime = key;
    TEST_ASSERT_EQUAL(0, Current_log.write(&seed));
  }
  TEST_ASSERT_EQUAL(0, Current_log.end());
  card.readOnly = true;
  for(int i = 0; i < stalls; ++i){
    Boot::restart(Boot::DataStall);
    card.powerCut();
    Boot::begin(Boot::Software, "warp");
  }
  logger(base + 300);
  TEST_ASSERT_EQUAL_UINT32(base, Current_log.lastKey());
  at(0);
  TEST_ASSERT_TRUE(Boot::progress.haveRecord && card.dirty());
  TEST_ASSERT_EQUAL_UINT32(base + 5, Current_log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(base, Current_log.durableKey());
  at(0); // second fill completes the sector and fails the physical write
  TEST_ASSERT_TRUE(Boot::progress.logPending && card.counts.rejected > 0);
}

static void test_cached_fill_does_not_rearm(){
  isolated([]{
    HostSdCard card;
    cachedGapFill(card, 1);
    for(unsigned ms = 5000; ms <= 300000; ms += 5000) at(ms);
    auto rejected = card.counts.rejected;
    Boot::supervise();
    TEST_ASSERT_EQUAL_UINT(rejected, card.counts.rejected); // no SYS sync retry
    TEST_ASSERT_EQUAL(2, ESP.restarts);
    Boot::begin(Boot::Software, "warp");
    TEST_ASSERT_EQUAL(Boot::DataStall, Boot::ledger.lastTag);
    Boot::progress.watch(monotonicMillis());
    advance(300000);
    Boot::supervise();
    TEST_ASSERT_EQUAL(2, ESP.restarts);
    TEST_ASSERT_EQUAL(LogHealth::Degraded, logHealth().storage);
  });
}

// Even if the log object is reopened after a fault, the scheduler must
// retire its pending snapshot, not replay it into the new log.
static void test_pending_snapshot_stays_with_seed(){
  isolated([]{
    HostSdCard card;
    cachedGapFill(card, 0);
    SdMedia::quiesce();
    Current_log.end();
    History_log.end();
    card.readOnly = false;
    card.replaceCard();
    card.powerCut();
    SdMedia::phase = SdMedia::Ready; // force a new mount under the old service
    TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    unsigned before = card.counts.total();
    at(5000);
    TEST_ASSERT_TRUE(logFailed);
    TEST_ASSERT_FALSE(Boot::progress.logPending);
    TEST_ASSERT_EQUAL_UINT32(0, Current_log.lastKey());
    TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
  });
}

static void test_synced_fill_rearms(){
  isolated([]{
    HostSdCard card;
    cachedGapFill(card, 2);
    card.readOnly = false;
    for(unsigned key = 10; key < 60; key += 5) at(5000);
    TEST_ASSERT_EQUAL_UINT32(base + 55, Current_log.lastKey());
    TEST_ASSERT_EQUAL_UINT32(base, Current_log.durableKey());
    TEST_ASSERT_EQUAL(LogHealth::Degraded, logHealth().storage);
    at(5000); // normal periodic sync covers the new minute
    TEST_ASSERT_EQUAL_UINT32(base + 60, Current_log.durableKey());
    TEST_ASSERT_EQUAL(LogHealth::Recording, logHealth().storage);
    Boot::restart(Boot::DataStall);
    Boot::begin(Boot::Software, "warp");
    TEST_ASSERT_EQUAL(3, ESP.restarts);
    TEST_ASSERT_TRUE(Boot::ledger.held(Boot::Ledger::StorageTried));
    TEST_ASSERT_FALSE(Boot::ledger.held(Boot::Ledger::StorageHeld));
  });
}

static void test_capped_open_recovers(){
  isolated([]{
    for(int i = 0; i < 2; ++i){
      Boot::restart(Boot::DataStall);
      Boot::begin(Boot::Software, "warp");
    }
    step(base);
    SD.failCreate = true;
    installLogger();
    for(unsigned ms = 0; ms < 1200000; ms += 5000){
      at(ms);
      Boot::supervise();
    }
    TEST_ASSERT_EQUAL(2, ESP.restarts);
    TEST_ASSERT_TRUE(Boot::ledger.held(Boot::Ledger::StorageHeld));
    TEST_ASSERT_FALSE(Current_log.isOpen());
    SD.failCreate = false;
    for(unsigned ms = 1200000; ms <= 1265000; ms += 5000) at(ms);
    record(base + 1265, 1265);
    TEST_ASSERT_FALSE(Boot::ledger.held(Boot::Ledger::StorageHeld));
  });
}

static void test_next_visit_rechecks_card(){
  isolated([]{
    HostSdCard card;
    SdMedia::phase = SdMedia::Offline;
    SDFS.onBegin = [](SDFSConfig){ return true; };
    TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
    SdMedia::Fat f;
    uint8_t block[512]{};
    TEST_ASSERT_TRUE(f.open("/probe", O_CREAT | O_RDWR));
    TEST_ASSERT_EQUAL(512, f.write(block,sizeof block));
    TEST_ASSERT_TRUE(f.seekSet(0));
    loop();
    TEST_ASSERT_EQUAL(512, f.read(block,sizeof block));
    TEST_ASSERT_TRUE(f.seekSet(0));
    card.failCID = true;
    const auto before = card.cidReads;
    loop();
    TEST_ASSERT_EQUAL(-1, f.read(block,sizeof block));
    TEST_ASSERT_EQUAL(before+1, card.cidReads);
    advance(30001);
    TEST_ASSERT_FALSE(SdMedia::check(&card));
    TEST_ASSERT_TRUE(hasSD); // idle time between isolated misses is not an outage
  });
}

static void test_mount_fallback_diagnostic(){
  isolated([]{
    HostSdCard card;
    SdMedia::phase = SdMedia::Offline;
    SDFS.onBegin = [](SDFSConfig){ return true; };
    card.failCID = true;
    TEST_ASSERT_FALSE(SdMedia::begin());
    card.failCID = false;
    TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
    hostLog.clear();
    loop();
    TEST_ASSERT_TRUE(hostLog.empty());
  });
}

static void test_cid_outage(){
  isolated([]{
    HostSdCard card;
    SDFS.onBegin = [](SDFSConfig){ return true; };
    SdMedia::phase = SdMedia::Offline;
    card.failCID = true;
    hostLog.clear();
    for(int i=0; i<3; ++i){
      TEST_ASSERT_FALSE(SdMedia::begin());
      loop();
    }
    TEST_ASSERT_EQUAL(1,hostLog.size());
    TEST_ASSERT_FALSE(Boot::progress.logExpected);
    card.failCID = false;
    TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
    hostMillisOffset = UINT32_MAX - 20000;
    card.failCID = true;
    TEST_ASSERT_FALSE(SdMedia::check(&card));
    advance(15000);
    card.failCID = false;
    TEST_ASSERT_TRUE(SdMedia::check(&card)); // reset the streak
    card.failCID = true;
    TEST_ASSERT_FALSE(SdMedia::check(&card));
    advance(29999);
    TEST_ASSERT_FALSE(SdMedia::check(&card));
    TEST_ASSERT_TRUE(hasSD);
    advance(1);
    TEST_ASSERT_FALSE(SdMedia::check(&card));
    TEST_ASSERT_FALSE(hasSD);
    loop(); loop();
    TEST_ASSERT_EQUAL(4,hostLog.size()); // failed mount, two streaks, quiesce
    TEST_ASSERT_EQUAL(7,SdMedia::cidFailures);
    TEST_ASSERT_NOT_EQUAL(std::string::npos,hostLog.back().find("CMD10"));
  });
}

static void test_boot_quiesce_recovery(){
  isolated([]{
    HostSdCard card;
    SDFS.onBegin = [](SDFSConfig){ return true; };
    for(int attempt = 0; attempt < 3; ++attempt){
      SdMedia::phase = SdMedia::Offline;
      card.powerCut();
      TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
      TEST_ASSERT_FALSE(Boot::progress.logExpected);
      card.replaceCard();
      TEST_ASSERT_FALSE(SdMedia::check(&card));
      TEST_ASSERT_FALSE(hasSD);
      loop(); // no clock, sampling or logger
      TEST_ASSERT_TRUE(Boot::progress.logExpected);
      advance(299999);
      loop();
      Boot::supervise();
      TEST_ASSERT_EQUAL(attempt,ESP.restarts);
      advance(1);
      Boot::supervise();
      if(attempt == 2) break;
      TEST_ASSERT_EQUAL(Boot::DataStall,Boot::ledger.intent);
      start(); // next boot resets uptime, not the RTC restart budget
      Boot::begin(Boot::Software,"warp");
    }
    TEST_ASSERT_TRUE(Boot::ledger.held(Boot::Ledger::StorageHeld));
    TEST_ASSERT_EQUAL(2,ESP.restarts);
  });
}

static void test_read_only_at_start(){
  isolated([]{
    step(base);
    SD.create(IOTA_CURRENT_LOG_PATH)->readOnly = true;
    installLogger();
    for(unsigned ms = 0; ms <= 300000; ms += 5000){
      at(ms);
      Boot::supervise();
      TEST_ASSERT_EQUAL(ms > 30000, logHealth().stalled);
      if(ms < 300000) TEST_ASSERT_EQUAL(0, ESP.restarts);
    }
    TEST_ASSERT_EQUAL(1, ESP.restarts);
    TEST_ASSERT_EQUAL(Boot::DataStall, Boot::ledger.intent);
    TEST_ASSERT_FALSE(Boot::progress.haveRecord);
  });
}

static void stall(float initial){
  watts = initial;
  logger();
  at(5000);
  visitMs = 12000;
  watts = 3600;
  at(10000);
  TEST_ASSERT_EQUAL_UINT64(22000, Boot::progress.dispatched);
  visitMs = 0;
  at(22000);
  at(22000);
  at(25000);
}
static void test_stalled_visit(){
  isolated([]{
    stall(3600);
    record(base + 25, 25);
  });
}
static void test_load_after_stall(){
  isolated([]{
    stall(0);
    auto r = latest(base + 25);
    // The load first appears at +22. Only the last three seconds are at 3600 W.
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 3, r.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 3, r.accum2[0]);
    // The synthetic visits are 5, 17 and 3 seconds apart.
    TEST_ASSERT_EQUAL_DOUBLE(22, inputChannel[0]->sampleGapSeconds());
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 25, r.logHours * 3600);
  });
}

static void test_decade(){
  isolated([]{
    Current_log.setDays(0); // one-hour minimum ring
    logger();
    constexpr uint32_t end = 2112652800; // 2036-12-12
    // One visit per half hour. Exercise real monotonic deadlines and low-word
    // wraps; no timeSync (six-week restart), interrupt timers or fake polling.
    for(uint64_t ms = 1800000; ms <= uint64_t(end - base) * 1000; ms += 1800000){
      at(ms);
      TEST_ASSERT_EQUAL_UINT32(base + ms / 1000, Current_log.lastKey());
    }
    record(end, end - base);
    TEST_ASSERT_TRUE(Current_log.firstKey() > base + 1800);
    TEST_ASSERT_EQUAL_UINT64(uint64_t(end - base) * 1000, Boot::progress.written);
  });
}

static void test_calendar_restart(){
  isolated([]{
    constexpr uint64_t boundary = 42 * 86400000ULL;
    start(boundary);
    WiFi.connected = false;
    NewService(timeSync);
    loop();
    TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
    at(boundary + 1);
    TEST_ASSERT_EQUAL_INT(1, ESP.restarts);
    TEST_ASSERT_EQUAL(Boot::Calendar, Boot::ledger.intent);
    start();
    Boot::begin(Boot::Software, "warp");
    TEST_ASSERT_EQUAL(Boot::Calendar, Boot::ledger.lastTag);
    TEST_ASSERT_EQUAL_UINT64(boundary + 1, Boot::previous.uptime());
  });
}

static void test_lost_power_and_single_peer(){
  isolated([]{
    snapshot(base, true);
    TEST_ASSERT_FALSE(checkRTC());
    TEST_ASSERT_FALSE(timeValid);
    NewService(timeSync);
    for(unsigned seconds : {1, 58, 115}){
      if(seconds > 60) at(61000); // periodic RTC check
      at(seconds * 1000);
      reply(1, base + seconds);
      TEST_ASSERT_EQUAL(seconds == 115, ntpSynced);
    }
    TEST_ASSERT_EQUAL(TP::Ntp1, timeStatus().source);
    TEST_ASSERT_EQUAL_UINT32(base + 115, UTCtime());
    TEST_ASSERT_TRUE(Wire.reg[3] & 0x80); // no immediate RTC write from one peer
  });
}

constexpr uint32_t era = 2085978496; // 2036-02-07 06:28:16 UTC
static void test_2036_lone_peer_trim(){
  isolated([]{
    snapshot(era - 1);
    TEST_ASSERT_TRUE(checkRTC());
    advance(1000);
    snapshot(era);
    TEST_ASSERT_TRUE(checkRTC() && RTCrunning);
    NewService(timeSync);
    at(1000);
    reply(1, era + 6); // one peer, consistently six seconds ahead of RTC
    at(58000);
    reply(1, era + 63);
    snapshot(era + 60);
    at(61000); // periodic RTC read, still six seconds behind
    TEST_ASSERT_TRUE(RTCrunning && !ntpSynced);
    at(115000);
    reply(1, era + 120);
    TEST_ASSERT_TRUE(ntpSynced);
    // The RTC must contain the peer's 06:30:16, not the last 06:29:16 snapshot.
    TEST_ASSERT_EQUAL_HEX8(0x30, Wire.reg[4]);
    TEST_ASSERT_EQUAL_HEX8(0x16, Wire.reg[3]);
    TEST_ASSERT_EQUAL_HEX8(0x06, Wire.reg[5]);
    TEST_ASSERT_EQUAL_HEX8(0x07, Wire.reg[6]);
    TEST_ASSERT_EQUAL_HEX8(0x02, Wire.reg[8]);
    TEST_ASSERT_EQUAL_HEX8(0x36, Wire.reg[9]);
  });
}

static void test_2036_era_and_march_restart(){
  isolated([]{
    NewService(timeSync);
    at(1000);
    reply(1, era - 10);
    at(6100);
    reply(2, era - 5);
    TEST_ASSERT_EQUAL(TP::Ntp2, timeStatus().source);
    snapshot(era + 1);
    at(12000); // first RTC check after the pair set it just before rollover
    TEST_ASSERT_TRUE(UTCtime() >= era);
    at(13000);
    timeSynchInterval = 10;
    at(17000);
    reply(1, era + 6);
    TEST_ASSERT_EQUAL_UINT32(17, clocks.lastSync);
    TEST_ASSERT_EQUAL(TP::Ntp2, timeStatus().source);
    // Warm reset with retained ledger, then boot offline in March.
    TEST_ASSERT_TRUE(RTCrunning);
    Boot::restart(Boot::Admin);
    TEST_ASSERT_TRUE(serviceQueue && !serviceQueue->next);
    delete serviceQueue;
    serviceQueue = nullptr;
    WiFi.connected = false;
    start();
    Boot::begin(Boot::Software, "warp");
    clocks = {};
    ntp = {};
    timeValid = RTCrunning = ntpSynced = false;
    rtc = RTC{};
    rtcSample = rtcSampleMs = 0;
    rtcAlarm = false;
    constexpr uint32_t march = 2087942400;
    snapshot(march);
    TEST_ASSERT_TRUE(checkRTC());
    advance(1200);
    snapshot(march + 1);
    TEST_ASSERT_TRUE(checkRTC());
    TEST_ASSERT_TRUE(timeValid && RTCrunning);
    TEST_ASSERT_EQUAL(TP::Rtc, timeStatus().source);
    TEST_ASSERT_EQUAL_UINT32(march + 1, UTCtime());
    TEST_ASSERT_EQUAL(Boot::Admin, Boot::ledger.lastTag);
    installLogger();
    loop();
    at(5200);
    record(march + 5, 4);
  });
}

// A reboot can leave the bad date either inside Current or at its start.
static void historyJump(bool inside){
  constexpr uint32_t future = base + 730 * 86400;
  WiFi.connected = false;
  snapshot(future - 1);
  TEST_ASSERT_TRUE(checkRTC());
  advance(1000);
  snapshot(future);
  TEST_ASSERT_TRUE(checkRTC() && timeValid && !ntpSynced);
  TEST_ASSERT_EQUAL(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
  TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
  IotaLogRecord row;
  row.UNIXtime = base;
  row.accum1[0] = 100;
  TEST_ASSERT_EQUAL(0, History_log.write(&row));
  if(inside) TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  row.UNIXtime = future - 60;
  row.accum1[0] = 105;
  TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  row.UNIXtime = future;
  row.accum1[0] = 165;
  TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  bingoTime = micros(); // limit catch-up to one write per dispatch
  for(int i = 0; i < 3; ++i) historyLog(nullptr);
  TEST_ASSERT_EQUAL_UINT32(base, History_log.lastKey());
  WiFi.connected = true;
  NewService(timeSync);
  at(1000);
  reply(1, future);
  at(6100);
  reply(2, future + 5);
  TEST_ASSERT_TRUE(ntpSynced && timeStatus().source == TP::Ntp2);
  step(base + 60); // even a confirmed clock can't license future keys
  historyLog(nullptr);
  TEST_ASSERT_EQUAL_UINT32(base, History_log.lastKey());
  step(future);
  for(int i = 0; !synchronized && i < 6; ++i) historyLog(nullptr);
  TEST_ASSERT_TRUE(synchronized);
  TEST_ASSERT_EQUAL(2, History_log.lastSerial());
  TEST_ASSERT_EQUAL(0, History_log.readSerial(&row, 1));
  TEST_ASSERT_EQUAL_DOUBLE(105, row.accum1[0]);
  TEST_ASSERT_EQUAL(0, History_log.readSerial(&row, 2));
  TEST_ASSERT_EQUAL_DOUBLE(165, row.accum1[0]);
}
static void test_history_clock_jump(){
  isolated([]{ historyJump(false); });
  isolated([]{ historyJump(true); });
}

// The post-gap Current rows survive a restart. Uptime and hours off do not count.
static void offlineJump(bool inside){
  const uint32_t first = base + 395 * 86400;
  TEST_ASSERT_EQUAL(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
  TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
  IotaLogRecord row;
  row.UNIXtime = base;
  TEST_ASSERT_EQUAL(0, History_log.write(&row));
  if(inside) TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  constexpr unsigned hour = 3600 / 5;
  for(unsigned i = 0; i < 24 * hour - 61; ++i){ // one row before the wait ends, five minutes early
    row.UNIXtime = first + 5 * i + (i >= 3 * hour ? 3600 : 0);
    TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  }
  row.UNIXtime += 5;
  step(row.UNIXtime);
  // A single server 27 minutes off a trusted RTC, or two 5 seconds apart.
  const int64_t utc = int64_t(row.UNIXtime) * 1000;
  auto& policy = clocks.policy;
  if(inside){
    policy.reply(0, utc, utc, 1, utc + 27 * 60000);
  } else {
    // A previous sync must not release a disputed clock early.
    for(int ms : {0, 60000, 120000})
      ntpSynced = policy.reply(ms, utc + ms, utc + ms, 1, utc).action != TP::Hold;
    TEST_ASSERT_TRUE(ntpSynced);
    policy.reply(120001, utc + 120001, utc + 120001, 2, utc + 5000);
  }
  TEST_ASSERT_TRUE(timeStatus().conflict);
  for(int j = 0; j < 3; ++j) historyLog(nullptr);
  TEST_ASSERT_EQUAL_UINT32(base, History_log.lastKey());
  TEST_ASSERT_EQUAL(0, Current_log.write(&row));
  bingoTime = micros();
  historyLog(nullptr);
  TEST_ASSERT_EQUAL_UINT32(first, History_log.lastKey());
}
static void test_offline_history(){
  isolated([]{ offlineJump(true); });
  isolated([]{ offlineJump(false); });
}

// A wrong year in the clock is a jump of exactly 365 days. History copies the
// started minute first, which must not shorten the gap below the limit.
static void test_history_wrong_year(){
  // Also right at the limit of 360 days. The live path compares whole minutes,
  // so it hands over gaps that are up to 55 seconds shorter.
  static uint32_t gap;
  for(uint32_t g : {365 * 86400u, 360 * 86400u, 360 * 86400u - 60}) gap = g, isolated([]{
    const uint32_t wrong = base + gap;
    TEST_ASSERT_EQUAL(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
    TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    IotaLogRecord row;
    row.UNIXtime = base;
    TEST_ASSERT_EQUAL(0, History_log.write(&row));
    for(uint32_t key : {base, base + 5, wrong + 5, wrong + 60, wrong + 120}){
      row.UNIXtime = key;
      TEST_ASSERT_EQUAL(0, Current_log.write(&row));
    }
    step(wrong + 120);
    for(int i = 0; i < 6; ++i){ bingoTime = micros(); historyLog(nullptr); }
    TEST_ASSERT_EQUAL_UINT32(base + 60, History_log.lastKey());
  });
}

// Don't let an optional boundary lookup bypass the damaged-minute fallback.
static void test_history_bad_boundary(){
  isolated([]{
    const uint32_t future = base + 395 * 86400;
    step(future);
    ntpSynced = true;
    TEST_ASSERT_EQUAL(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
    TEST_ASSERT_EQUAL(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    IotaLogRecord row;
    row.UNIXtime = base;
    TEST_ASSERT_EQUAL(0, History_log.write(&row));
    for(int i = -2; i <= 24; ++i){
      row.UNIXtime = base + 5 * i;
      TEST_ASSERT_EQUAL(0, Current_log.write(&row));
    }
    row.UNIXtime = future;
    TEST_ASSERT_EQUAL(0, Current_log.write(&row));
    SD.data(IOTA_CURRENT_LOG_PATH)->badSectors.insert(1); // last History key
    for(int i = 0; i < 8 && !synchronized; ++i){
      bingoTime = micros();
      historyLog(nullptr);
      advance(35 * TP::minute);
    }
    TEST_ASSERT_TRUE(synchronized);
    TEST_ASSERT_EQUAL_UINT32(future, History_log.lastKey());
    TEST_ASSERT_EQUAL(3, History_log.lastSerial());
  });
}

// A wait is reported while somebody renews it. Nothing has to clear it.
static void test_log_hold_expires(){
  isolated([]{
    step(base);
    logHold.renew(LogHold::Gap);
    TEST_ASSERT_EQUAL(LogHold::Gap, logHold.active());
    step(base + 3600);
    logHold.renew(LogHold::Clock, base + 7200); // recording stops only now
    logHold.renew(LogHold::Gap);                // and that matters more
    TEST_ASSERT_EQUAL(LogHold::Clock, logHold.active());
    TEST_ASSERT_EQUAL_UINT32(base + 3600, logHold.since);
    advance(LogHold::ttl - 1);
    TEST_ASSERT_EQUAL(LogHold::Clock, logHold.active());
    advance(1);
    TEST_ASSERT_EQUAL(LogHold::None, logHold.active());
  });
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_history_clock_jump);
  RUN_TEST(test_offline_history);
  RUN_TEST(test_history_wrong_year);
  RUN_TEST(test_history_bad_boundary);
  RUN_TEST(test_log_hold_expires);
  RUN_TEST(test_utc_wait_and_priority);
  RUN_TEST(test_wrap_and_2038);
  RUN_TEST(test_retry_identity);
  RUN_TEST(test_backward_steps);
  RUN_TEST(test_gregorian_dates);
  RUN_TEST(test_century_conversions);
  RUN_TEST(test_century_rule);
  RUN_TEST(test_dst_gap_and_fold);
  RUN_TEST(test_stalled_visit);
  RUN_TEST(test_late_dispatch);
  RUN_TEST(test_seed_watch_follows_inputs);
  RUN_TEST(test_seed_samples_survive_remount);
  RUN_TEST(test_storage_held_notice);
  RUN_TEST(test_history_seed_repaired_in_place);
  RUN_TEST(test_history_seed_preserves_only_baseline);
  RUN_TEST(test_history_seed_retry);
  RUN_TEST(test_next_visit_rechecks_card);
  RUN_TEST(test_mount_fallback_diagnostic);
  RUN_TEST(test_cid_outage);
  RUN_TEST(test_boot_quiesce_recovery);
  RUN_TEST(test_read_only_at_start);
  RUN_TEST(test_cached_fill_does_not_rearm);
  RUN_TEST(test_pending_snapshot_stays_with_seed);
  RUN_TEST(test_synced_fill_rearms);
  RUN_TEST(test_capped_open_recovers);
  RUN_TEST(test_load_after_stall);
  RUN_TEST(test_decade);
  RUN_TEST(test_calendar_restart);
  RUN_TEST(test_lost_power_and_single_peer);
  RUN_TEST(test_2036_lone_peer_trim);
  RUN_TEST(test_2036_era_and_march_restart);
  return UNITY_END();
}
