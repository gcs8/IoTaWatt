// Drive the real Loop.cpp scheduler with a due service and no ADC or network hardware.
#include <unity.h>
#include "trace.h"
#include "serviceBlock.h"
#include "host_iotawatt.h"
#include "host_recovery.h"
#define IotaWatt_h
struct Channel { bool isActive() { return false; } } inactive;
static Channel* inputChannel[] = {&inactive, &inactive};
static uint8_t maxInputs;
static uint32_t lastCrossUs, bingoTime;
static bool sampling, serverAvailable, getNewConfig;
static float frequency;
static unsigned samples, calls;
static void setLedState() {}
static void samplePower(int, int) { samples++; }
static void authRequestReset() {}
static void authConsole() {}
static void wifiPortalPoll() {}
static void wifiRefreshName() {}
static struct { void handleClient() {} } server;
static bool updateConfig() { return false; }
static uint32_t UTCtime() { return 1700000000 + micros64() / 1000000; }
static uint64_t millisAtUTCTime(uint32_t t) { return uint64_t(t - 1700000000) * 1000; }

static serviceBlock* serviceQueue;
#include "Loop.cpp"

void setUp() { hostMillis = 1; calls = samples = bingoTime = 0; }
void tearDown() { while(serviceQueue){ auto s = serviceQueue; serviceQueue = s->next; delete s; } }

static void test_no_input_dispatch(){
  for(auto count : {0, 2}){
    maxInputs = count;
    calls = 0;
    NewService([](serviceBlock*){ calls++; return 0; }, T_stats);
    loop();
    TEST_ASSERT_EQUAL_UINT(1, calls);
    TEST_ASSERT_EQUAL_UINT(0, samples);
    TEST_ASSERT_FALSE(sampling);
  }
  // A parked task ID used to prevent even a terminating service from returning zero.
  Boot::ledger.tier = Boot::Restricted;
  for(auto task : {T_uploader, T_PVoutput}){
    NewService([](serviceBlock*){ return 0; }, task);
    loop();
    TEST_ASSERT_NULL(serviceQueue);
  }
}


static void test_absolute_deadline_waits_for_clock(){
  timeValid = false;
  NewService([](serviceBlock*){ return ++calls == 1 ? 1700000002u : 0u; }, T_stats);
  loop(); hostMillis += 3000; loop();
  unsigned early = calls;
  timeValid = true;
  loop();
  TEST_ASSERT_EQUAL_UINT(1, early);
  TEST_ASSERT_EQUAL_UINT(2, calls);
}

static void test_dispatch_across_wrap(){
  hostMillis = 0xfffffff0;
  auto schedule = [](uint32_t when, int id){
    auto s = new serviceBlock;
    s->scheduleTime = when;
    s->service = [id](serviceBlock*){ calls = calls * 10 + id; return 0; };
    AddService(s);
  };
  schedule(UTCtime() + 1, 3);
  schedule(32, 2);
  schedule(1, 1);
  loop(); loop();
  TEST_ASSERT_EQUAL_UINT(1, calls);
  hostMillis += 32;
  TEST_ASSERT_EQUAL_HEX32(0x10, millis());
  loop(); loop();
  TEST_ASSERT_EQUAL_UINT(12, calls);
  hostMillis += 1000;
  loop();
  TEST_ASSERT_EQUAL_UINT(123, calls);
}

using namespace Boot;
static void test_rtc_slots(){
  std::fill_n(RTC_USER_MEM, 128, 0xaaaaaaaa);
  for(unsigned i = 237; i <= 268; i++) RTC_USER_MEM[96 + i % 32] = uint8_t(i);
  begin(Exception, "test");                 // no valid slot, not evidence of a crash
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  TEST_ASSERT_EQUAL_UINT(13, ledger.priorTrace);
  RTC_USER_MEM[47] ^= 1;                 // discard the low-generation setup record before seeding wrap
  ledger.generation = UINT32_MAX - 1;
  restart(Admin);                           // B: UINT32_MAX
  begin(Software, "test");                 // A: 0
  TEST_ASSERT_EQUAL_UINT32(0, ledger.generation);
  begin(SoftWDT, "test");                  // B: 1, A was newer
  TEST_ASSERT_EQUAL_UINT(1, ledger.streak);
  RTC_USER_MEM[53] ^= 1;                    // torn payload, fallback to A
  begin(Exception, "test");
  TEST_ASSERT_EQUAL_UINT(1, ledger.streak);
  RTC_USER_MEM[47] ^= 1;
  RTC_USER_MEM[63] ^= 1;
  begin(HardwareWDT, "test");
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  for(int i = 0; i < 96; i++) if(i < 32 || i >= 64) TEST_ASSERT_EQUAL_HEX32(0xaaaaaaaa, RTC_USER_MEM[i]);
  TEST_ASSERT_FALSE(rtcLow());
  setRtcLow(true);
  begin(Software, "test");
  TEST_ASSERT_TRUE(rtcLow() && previous.valid() && ledger.valid());
  Ledger torn = ledger; torn.rtcLowMarker ^= 1;
  TEST_ASSERT_FALSE(torn.valid());
  begin(PowerOn,"test");
  TEST_ASSERT_FALSE(rtcLow());
  setRtcLow(true);
  setRtcLow(false);
  TEST_ASSERT_FALSE(rtcLow());
}

static void test_reset_classes(){
  for(Tag tag : {Admin, Update, Wifi, Calendar}){
    begin(PowerOn, "test");
    restart(tag);
    uint32_t committed = ledger.generation;
    restart(DataStall);                  // SYS timer while ESP.restart() is suspended
    TEST_ASSERT_EQUAL_UINT32(committed, ledger.generation);
    begin(Software, "test");
    TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
    TEST_ASSERT_EQUAL_UINT(tag, ledger.lastTag);
    begin(Software, "test");
    TEST_ASSERT_EQUAL_UINT(1, ledger.streak);  // the intent was spent
    restart(tag);
    begin(Exception, "test");                // a fault can't be excused by a plan
    TEST_ASSERT_EQUAL_UINT(2, ledger.streak);
  }
  for(Tag tag : {None, DataStall, Heap, Http, Supervisor}){
    ledger.phase = Healthy;
    ledger.streak = 0;
    ledger.intent = tag;
    ledger.begin(Software, true);
    TEST_ASSERT_EQUAL_UINT(tag != None, ledger.streak);
  }
  begin(PowerOn, "test");
  begin(Wake, "test");
  begin(External, "test");
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  begin(HardwareWDT, "test");
  begin(SoftWDT, "test");
  TEST_ASSERT_EQUAL_UINT(Normal, ledger.tier);
  begin(Exception, "test");
  TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
}

static void healthy(uint32_t minutes){
  for(uint32_t s = 0; s <= minutes * 60; s += 5){
    recorded();
    dispatched();
    hostMillis += 5000;
  }
}

static void test_long_build_keeps_streak(){
  const char* build = "a1b2c3d-dirty";
  begin(PowerOn, build);
  for(int i = 0; i < 3; i++) begin(Exception, build);
  TEST_ASSERT_EQUAL_UINT(3, ledger.streak);
  TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
}

static void test_new_build_clears_backoff(){
  begin(PowerOn, "old");
  for(int i = 0; i < 3; i++) begin(Exception, "old");
  retry();
  begin(SoftWDT, "old");
  TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
  TEST_ASSERT_EQUAL_UINT(1, ledger.failures);
  restart(Update);
  begin(Software, "fixed");
  TEST_ASSERT_EQUAL_UINT(Update, ledger.lastTag);
  TEST_ASSERT_EQUAL_UINT(Normal, ledger.tier);
  TEST_ASSERT_EQUAL_UINT(0, ledger.failures);
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  begin(Exception, "fixed");
  TEST_ASSERT_EQUAL_UINT(1, ledger.streak);
}

static void test_dispatch_supervisor(){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  hostMillis = UINT32_MAX - 30000;
  dispatched();
  hostMillis += 899999;
  recorded();                          // no completed dispatch
  supervise();
  TEST_ASSERT_EQUAL_UINT(0, ESP.restarts);
  hostMillis++;
  supervise();
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  begin(Software, "test");
  TEST_ASSERT_EQUAL_UINT(Supervisor, ledger.lastTag);
  TEST_ASSERT_EQUAL_UINT64(hostMillis, previous.uptime());
  TEST_ASSERT_EQUAL_UINT(1, ledger.streak);
}

static void test_progress_and_trials(){
  begin(PowerOn, "test");
  for(int i = 0; i < 3; i++) begin(SoftWDT, "test");
  healthy(9);
  hostMillis += 60000;
  dispatched();
  TEST_ASSERT_EQUAL_UINT(3, ledger.streak);
  healthy(10);
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
  for(unsigned minutes : {30, 60, 120, 240, 360, 360}){
    if(ledger.tier == Restricted) retry();
    TEST_ASSERT_EQUAL_UINT(QueryTrial, ledger.tier);
    healthy(10);
    TEST_ASSERT_EQUAL_UINT(UploadTrial, ledger.tier);
    begin(Exception, "test");
    TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
    healthy(minutes - 1);
    TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
    healthy(1);
    TEST_ASSERT_EQUAL_UINT(QueryTrial, ledger.tier);
  }
  healthy(10);
  TEST_ASSERT_EQUAL_UINT(UploadTrial, ledger.tier);
  healthy(10);
  TEST_ASSERT_EQUAL_UINT(Normal, ledger.tier);
  TEST_ASSERT_EQUAL_UINT(0, ledger.failures);
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_no_input_dispatch);
  RUN_TEST(test_absolute_deadline_waits_for_clock);
  RUN_TEST(test_dispatch_across_wrap);
  RUN_TEST(test_rtc_slots);
  RUN_TEST(test_reset_classes);
  RUN_TEST(test_long_build_keeps_streak);
  RUN_TEST(test_new_build_clears_backoff);
  RUN_TEST(test_dispatch_supervisor);
  RUN_TEST(test_progress_and_trials);
  return UNITY_END();
}
