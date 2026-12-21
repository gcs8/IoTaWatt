#include <unity.h>
#include "host_alloc.h"
#include "host_datalog_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "dataLog.cpp"

void setUp(){}
void tearDown(){}

static void test_current_dispatch_budget(){
  ScriptSet empty;
  integrations = &empty;
  serviceBlock sb;
  sb.service = dataLog;
  hostUTC = 1700000000;
  hostMillis = 10000;
  Alloc::Counter current;
  uint32_t next = current.dispatch(sb); // initialization is not steady state
  TEST_ASSERT_GREATER_THAN(0, current.last);
  // Warm the first simulated SD page.
  hostUTC = next;
  hostMillis += 5000;
  next = sb.service(&sb);

  for(int i = 0; i < 3; ++i){
    hostUTC = next;
    hostMillis += 5000;
    next = current.dispatch(sb);
    TEST_ASSERT_EQUAL_UINT32(hostUTC, Current_log.lastKey());
    TEST_ASSERT_EQUAL_UINT32(hostUTC + 5, next);
    TEST_ASSERT_EQUAL(0, current.last);
  }
  JsonDocument cfg;
  deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2"}])");
  ScriptSet scripts(cfg.as<JsonArray>());
  integrator in;
  scripts.first()->setParm(&in);
  integrations = &scripts;
  for(int i = 0; i < 3; ++i){
    hostUTC = next;
    hostMillis += 5000;
    next = current.dispatch(sb);
    TEST_ASSERT_EQUAL_UINT32(hostUTC, Current_log.lastKey());
    TEST_ASSERT_EQUAL(0, current.last);
  }
  TEST_ASSERT_NULL(RecentLog::window);
  // Start a blocked generation with a readable tail. Fail the one large
  // allocation, not the host log capture for the diagnostic.
  SdMedia::rejected();
  Current_log.detachMedia(false);
  SdMedia::readOnly = true;
  TEST_ASSERT_EQUAL(0,Current_log.begin(IOTA_CURRENT_LOG_PATH));
  const auto stored = Current_log.lastKey();
  const auto messages = hostLog.size();
  hostUTC += 5;
  hostMillis += 5000;
  {
    Alloc::Scope fault(current,1);
    dataLog(&sb);
  }
  TEST_ASSERT_EQUAL(1,current.failures);
  TEST_ASSERT_NULL(RecentLog::window);
  TEST_ASSERT_EQUAL(messages+1,hostLog.size());
  for(int i=0;i<3;++i){
    hostUTC += 5;
    hostMillis += 5000;
    current.dispatch(sb);
    TEST_ASSERT_EQUAL(0,current.last);
    TEST_ASSERT_EQUAL(stored,logLastKey());
  }
  IotaLogRecord row;
  row.UNIXtime = stored;
  TEST_ASSERT_EQUAL(0,logReadKey(&row));
  TEST_ASSERT_EQUAL(messages+1,hostLog.size());
  SdMedia::mounted(0,25);
  integrations = nullptr;
}

static void test_window_lifetime(){
  IotaLogRecord seed;
  seed.accum1[0] = 1000000001.0;
  IotaInputChannel power(0);
  power.dataBucket.accum1 = 0.25;
  IotaInputChannel* channels[] = {&power};
  inputChannel = channels; maxInputs = 1;
  Alloc::Counter count;
#ifdef IOTA_TEST_UMM
  Alloc::Arena heap;
  const auto free = heap.freeBytes();
#endif
  for(bool remount : {false,true}){
    SdMedia::rejected();
    SdMedia::readOnly = true;
    hostUTC = 1800000000;
    const auto start = monotonicMillis();
    for(int i=0;i<12;++i){
      hostUTC += 5;
      hostMillis += 5000;
      {
        Alloc::Scope measure(count);
        RecentLog::observe(seed,start);
      }
      TEST_ASSERT_EQUAL(i ? 0 : 1,count.last);
      if(!i) TEST_ASSERT_LESS_THAN(1360,count.lastBytes); // double origins + 64-bit times
    }
    IotaLogRecord row;
    row.UNIXtime = hostUTC;
    TEST_ASSERT_EQUAL(0,logReadKey(&row));
    TEST_ASSERT_DOUBLE_WITHIN(0.001,1000000001.25,row.accum1[0]);
    // A long refusal, then a small load change across millis() wrap.
    hostMillis = start + UINT32_MAX - 2000;
    hostUTC += 4294900;
    for(int j=0; j<8; ++j){
      power.dataBucket.accum1 = 12000000.0 + j * 0.125;
      power.dataBucket.accum2 = 24000000.0 + j * 0.25;
      RecentLog::observe(seed,start);
      hostUTC += 5; hostMillis += 5000;
    }
    for(int j=0; j<8; ++j){
      row.UNIXtime = hostUTC - 40 + j * 5;
      TEST_ASSERT_EQUAL(0,logReadKey(&row));
      TEST_ASSERT_DOUBLE_WITHIN(0.001,j * 0.125,row.accum1[0] - 1012000001.0);
      TEST_ASSERT_DOUBLE_WITHIN(0.001,24000000.0 + j * 0.25,row.accum2[0]);
      TEST_ASSERT_DOUBLE_WITHIN(0.001,UINT32_MAX - 2000.0 + j * 5000,row.logHours * MS_PER_HOUR);
    }
    power.dataBucket.accum1 = 0.25;
#ifdef IOTA_TEST_UMM
    TEST_ASSERT_TRUE(heap.freeBytes() < free);
#endif
    if(remount) SdMedia::mounted(0,25);
    else SdMedia::advanceGeneration();
    TEST_ASSERT_NULL(RecentLog::window);
#ifdef IOTA_TEST_UMM
    TEST_ASSERT_EQUAL(free,heap.freeBytes());
#endif
  }
  inputChannel = nullptr; maxInputs = 0;
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_current_dispatch_budget);
  RUN_TEST(test_window_lifetime);
  return UNITY_END();
}
