// dataLog() starting up between two interval boundaries (B133). dataLog keeps its state in statics, so a
// start from scratch needs its own program: test_datalog's cases run after its first start.
#include <unity.h>
#include "host_datalog_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "dataLog.cpp"

static IotaInputChannel* chans[2];
static uint32_t T0;

void setUp(void){}
void tearDown(void){}

// Run the service as the scheduler would until UTC reaches `until` (1 = now, <=1000 = ms, else a UTC time).
static void runUntil(serviceBlock* sb, uint32_t until){
  uint64_t ms = hostMillis;
  for(int calls = 0; hostUTC < until && calls < 100000; calls++){
    uint32_t t = sb->service(sb);
    if(t == 0) break;
    if(t <= 1000) ms += t;
    else if(t > hostUTC) ms += (uint64_t)(t - hostUTC) * 1000;
    else ms += 1;
    hostUTC += (uint32_t)(ms / 1000 - hostMillis / 1000);
    hostMillis = (uint32_t)ms;
  }
}

static void test_failed_quarantine_stops_logging(){
  serviceBlock service;
  uint8_t torn[17] = {};
  SD.open(IOTA_CURRENT_LOG_PATH, FILE_WRITE).write(torn, sizeof torn);
  SD.failRename = true;
  TEST_ASSERT_EQUAL_UINT32(0, dataLog(&service));
  bool stopped = logFailed;
  TEST_ASSERT_FALSE(History_log.isOpen());
  TEST_ASSERT_FALSE(hostLogWDT->armed);
  Current_log.end();
  SD.reset();
  logFailed = false;
  TEST_ASSERT_TRUE(stopped);
}

// B133: started 3 s into an interval, logging starts measuring at once and its first entry is the next
// boundary, covering the 2 s it measured; every later entry covers a full interval. (A check meant to wait
// for the boundary first, "! UTCtime() % interval", was never true; waiting would only drop those 2 s.)
static void test_start_between_interval_boundaries(void){
  serviceBlock* sb = new serviceBlock(); sb->service = dataLog;
  hostUTC = T0 - 12; hostMillis = 10000;
  SD.failCreate = true;
  for(int i = 0; i < 3; i++){
    TEST_ASSERT_EQUAL_UINT32(hostUTC + 5, sb->service(sb));
    TEST_ASSERT_FALSE(logFailed);
    TEST_ASSERT_FALSE(Current_log.isOpen());
    TEST_ASSERT_FALSE(History_log.isOpen());
    TEST_ASSERT_FALSE(hostLogWDT->armed);
    hostUTC += 5; hostMillis += 5000;
  }
  SD.failCreate = false;                // the same service must still initialize and log
  History_log.begin(IOTA_HISTORY_LOG_PATH);
  IotaLogRecord prior; prior.UNIXtime = T0; prior.logHours = 123;
  History_log.write(&prior);
  timeValid = false;
  uint32_t wait = sb->service(sb);
  bool opened = Current_log.isOpen();
  timeValid = true;
  TEST_ASSERT_EQUAL_UINT32(1000, wait);
  TEST_ASSERT_FALSE(opened);
  SD.data(IOTA_HISTORY_LOG_PATH)->shortRead = true; // optional context unavailable
  uint32_t next = sb->service(sb);                            // initialize
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(T0 + 5, next, "the first entry isn't the next boundary");
  hostMillis += 2000; hostUTC = T0 + 5;
  runUntil(sb, T0 + 30);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(T0 + 5, Current_log.firstKey(), "the first entry isn't the next boundary");
  IotaLogRecord a, b;
  a.UNIXtime = T0 + 5;  Current_log.readKey(&a);
  b.UNIXtime = T0 + 10; Current_log.readKey(&b);
  TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-6, 2.0 / 3600, a.logHours, "the first entry doesn't hold the 2 s measured");
  TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-6, 5.0 / 3600, b.logHours - a.logHours, "the next entry isn't a full interval");
  delete sb;
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 24; T0 = (uint32_t)timegm(&t);
  for(int i = 0; i < 2; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[1]->_type = channelTypePower;
  inputChannel = chans; maxInputs = 2;
  integrations = new ScriptSet();
  SD.reset();
  UNITY_BEGIN();
  RUN_TEST(test_failed_quarantine_stops_logging);
  RUN_TEST(test_start_between_interval_boundaries);
  return UNITY_END();
}
