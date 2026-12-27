// Drive the real Loop.cpp scheduler with a due service and no ADC or network hardware.
#include <unity.h>
#include "trace.h"
#include "serviceBlock.h"
#include "host_iotawatt.h"
#include "host_recovery.h"
#include "IotaLog.cpp"
#include "host_sdfat.h"
#define IotaWatt_h
struct Channel { bool active = false; bool isActive() { return active; } } inactive;
static Channel* inputChannel[] = {&inactive, &inactive};
static uint8_t maxInputs;
static uint32_t lastCrossUs, bingoTime;
static bool sampling, serverAvailable;
static uint8_t getNewConfig;
static float frequency;
static unsigned samples, calls;
static void setLedState() {}
static void samplePower(int, int) { ++samples; lastCrossUs = micros(); hostMicros += 2300; }
static void authRequestReset() {}
static void authConsole() {}
static void wifiPortalPoll() {}
static void wifiRefreshName() {}
static struct { unsigned visits = 0; void handleClient() { ++visits; } } server;
static bool updateConfig() { return false; }
static uint32_t UTCtime() { return 1700000000 + micros64() / 1000000; }
static uint64_t millisAtUTCTime(uint32_t t) { return uint64_t(t - 1700000000) * 1000; }

static serviceBlock* serviceQueue;
#define IOTAWATT_XFER
namespace Xfer {
  static unsigned slices;
  static bool quiet;
  bool probing(){ return quiet; }
  bool busy(){ return true; }
  void poll(uint32_t, const serviceBlock*){ ++slices; }
}
static struct { uint32_t durableKey() const { return 0; } } Current_log;
#include "Loop.cpp"

static void test_live_dispatch_priority(){
  maxInputs = 2; inactive.active = serverAvailable = true; frequency = 60;
  Xfer::slices = server.visits = 0;
  NewService([](serviceBlock*){ calls = samples; return 0; },T_datalog);
  loop();
  TEST_ASSERT_EQUAL(1,calls); // acquisition preceded the due logger
  TEST_ASSERT_EQUAL(0,Xfer::slices);
  loop();
  TEST_ASSERT_EQUAL(1,Xfer::slices);
  TEST_ASSERT_EQUAL(2,server.visits);
  Xfer::quiet = true;
  hostMicros = bingoTime;
  loop();
  TEST_ASSERT_EQUAL(200000,bingoTime-micros());
  Xfer::quiet = false;
  hostMicros = bingoTime;
  loop();
  TEST_ASSERT_LESS_THAN(5000,bingoTime-micros());
  inactive.active = serverAvailable = false;
  hostMicros = maxInputs = 0;
}

void setUp() {
  hostMillis = 1;
  calls = samples = bingoTime = 0;
  ESP.freeHeap = 40000;
  ESP.maxBlock = UINT32_MAX;
}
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
  rememberRate(2);
  begin(Software,"test");
  TEST_ASSERT_EQUAL(2,SdMedia::rateHint);
  RTC_USER_MEM[89] ^= 1;
  begin(Software,"test");
  TEST_ASSERT_EQUAL(0,SdMedia::rateHint); // interrupted hint cannot change the boot clock
  rememberRate(1);
  Ledger torn = ledger; torn.rtcLowMarker ^= 1;
  TEST_ASSERT_FALSE(torn.valid());
  begin(PowerOn,"test");
  begin(Software,"test");
  TEST_ASSERT_EQUAL(0,SdMedia::rateHint); // power loss followed by a cardless warm boot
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
  for(Tag tag : {None, Admin, Update, Wifi, Calendar, DataStall, Heap, Http, Supervisor, Fragmentation}){
    const bool crash = tag == None || tag == Supervisor;
    for(Tier tier : {Normal, Restricted, QueryTrial, UploadTrial}){
      for(unsigned streak : {0, 1, 2, 3, 255}){
        Ledger state{};
        state.phase = streak ? Probation : Healthy;
        state.streak = streak;
        state.tier = tier;
        state.intent = tag;
        state.begin(Software, true);
        const bool trial = tier == QueryTrial || tier == UploadTrial;
        TEST_ASSERT_EQUAL_UINT(streak + (crash && streak < 255), state.streak);
        TEST_ASSERT_EQUAL_UINT(crash && (trial || streak >= 2) ? Restricted : tier, state.tier);
        TEST_ASSERT_EQUAL_UINT(crash && trial, state.failures);
      }
    }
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

static void test_storage_restart_cap(){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  for(int i = 0; i < 2; ++i){
    restart(DataStall);
    begin(Software, "test");
  }
  restart(DataStall);
  TEST_ASSERT_EQUAL(2, ESP.restarts);
  TEST_ASSERT_EQUAL(None, ledger.intent);
  TEST_ASSERT_EQUAL(Normal, ledger.tier);
  recorded(true);
  restart(DataStall);
  TEST_ASSERT_EQUAL(3, ESP.restarts);
}

static void test_policy_restarts_are_not_crashes(){
  begin(PowerOn, "test");
  begin(Exception, "test");
  for(Tag tag : {Heap, Http, Http, DataStall, DataStall, DataStall}){
    recorded(true); // separate incidents, not a boot loop
    restart(tag);
    begin(Software, "test");
    TEST_ASSERT_EQUAL_UINT(Normal, ledger.tier);
    TEST_ASSERT_EQUAL_UINT(1, ledger.streak);
  }
  for(int i = 0; i < 260; ++i){ restart(Heap); begin(Software, "test"); }
  TEST_ASSERT_EQUAL_UINT(3, ledger.restarts(DataStall));
  TEST_ASSERT_EQUAL_UINT(255, ledger.restarts(Heap));
  TEST_ASSERT_EQUAL_UINT(2, ledger.restarts(Http));
  Ledger torn = ledger;
  torn.reserved[0] ^= 1;
  TEST_ASSERT_FALSE(torn.valid());
  begin(Software, "test");                 // no tag left
  restart(Supervisor);
  begin(Software, "test");
  TEST_ASSERT_EQUAL_UINT(Restricted, ledger.tier);
  UpdateIntent receipt{};
  for(int i = 0; i < 2; ++i){ restart(Fragmentation); begin(Software, "test"); }
  ledger.reserved[1] |= Ledger::ScriptFault;
  planUpdate(receipt);
  restart(Update);
  begin(Software, "test");                  // eboot returned to the original image
  TEST_ASSERT_TRUE(updateIntent(previous, receipt));
  TEST_ASSERT_EQUAL_UINT(1, ledger.pressureDegraded());
  TEST_ASSERT_EQUAL_UINT(2, ledger.restarts(Fragmentation));
  TEST_ASSERT_TRUE(ledger.held(Ledger::HeapHeld) && ledger.held(Ledger::FragmentHeld));
  TEST_ASSERT_TRUE(ledger.suppressOutputs());
  planUpdate(receipt);                      // checksum pair, not counters
  begin(Software, "new");
  TEST_ASSERT_TRUE(updateIntent(previous, receipt));
  for(Tag tag : {DataStall, Heap, Http}) TEST_ASSERT_EQUAL_UINT(0, ledger.restarts(tag));
}

static void seconds(unsigned count, unsigned heap, unsigned block, bool logging = false){
  ESP.freeHeap = heap;
  ESP.maxBlock = block;
  while(count--){
    hostMillis += 1000;
    if(logging && count % 5 == 0) recorded();
    dispatched();
  }
}

static void test_heap_reboot_requires_recovery_to_rearm(){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  seconds(31, 6000, 2048);                 // both floors inclusive
  seconds(2, 5999, 4096);
  hostMillis += 30000;                     // a blind gap is not sustained pressure
  seconds(30, 5999, 4096);
  TEST_ASSERT_EQUAL_UINT(0, ESP.restarts);
  seconds(1, 5999, 4096);                  // no datalog or web traffic needed
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  begin(Software, "test");
  seconds(10, 24000, 12000);              // boot-time headroom isn't recovery
  seconds(65, 5999, 4096);
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  seconds(601, 6000, 2048, true);
  seconds(16, 5999, 4096);
  seconds(15, 16000, 2047);               // pressure continued, cause changed
  TEST_ASSERT_EQUAL_UINT(2, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT(Heap, ledger.intent);
}

static void test_pressure_recovery_cancels_grace(){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  hostLog.clear();
  SdMedia::phase = SdMedia::Stopped;
  for(int i = 0; i < 42; ++i){
    seconds(85, 5000, 4096);
    seconds(1, 6000, 4096);              // one recovery observation, still shedding
  }
  seconds(90, 5000, 4096);
  auto early = ESP.restarts;
  seconds(1, 5000, 4096);
  SdMedia::phase = SdMedia::Ready;
  TEST_ASSERT_EQUAL_UINT(0, early);
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT(Heap, ledger.intent);
  TEST_ASSERT_EQUAL_UINT(7, hostLog.size()); // at most once per ten minutes, not per episode
}

static void test_fragmentation_continues_without_write(){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  seconds(1801, 16000, 8191);
  SdMedia::phase = SdMedia::Stopped;
  recorded();
  // A detached handle set during remount or read-only service is not
  // evidence that a failed flush landed. Neither needs another write.
  SdMedia::phase = SdMedia::Private;
  seconds(10, 16000, 8191);
  SdMedia::phase = SdMedia::Ready;
  SdMedia::blocked = true;
  seconds(49, 16000, 8191);
  auto early = ESP.restarts;
  seconds(1, 16000, 8191);
  SdMedia::blocked = false;
  TEST_ASSERT_EQUAL_UINT(0, early);
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT(Fragmentation, ledger.intent);
}

static unsigned slowPressureSync(){
  struct SlowCard : HostSdCard {
    bool stall = false;
    unsigned waits = 0;
    bool sync(HostHandle& h) override {
      if(!stall) return HostSdCard::sync(h);
      ++waits;
      hostMicros += 250000; // synthetic blocking sync, not a measured device timeout
      hostMillis += 250;
      return false;
    }
  } card;
  IotaLog log;
  if(log.begin("/slow.log")) return 0;
  begin(PowerOn, "test");
  ESP.restarts = hostMicros = 0;
  samplerHealth = {};
  ESP.freeHeap = 5000;
  maxInputs = 2; inactive.active = true; frequency = 60;
  card.stall = true;
  NewService([](serviceBlock*){ return 1; }, T_stats);
  while(!ESP.restarts && hostMillis < 95000){
    loop();
    hostMicros += 1000;
    hostMillis = 1 + hostMicros / 1000;
  }
  card.stall = inactive.active = false;
  maxInputs = 0;
  return card.waits;
}

static void test_slow_pressure_sync_leaves_sampler_turns(){
  const unsigned waits = slowPressureSync();
  printf("pressure: waits=%u maxGapMs=%u samples=%u elapsedMs=%u\n",
         waits, samplerHealth.maxLoopGapMs, samples, millis());
  TEST_ASSERT_EQUAL_UINT(Heap, ledger.intent);
  TEST_ASSERT_INT_WITHIN(3, 252, samplerHealth.maxLoopGapMs);
  TEST_ASSERT_INT_WITHIN(1, 11, waits);
  TEST_ASSERT_GREATER_THAN_UINT(12000, samples);
}

static void test_fragmentation_waits_for_write(){
  hostMillis = UINT32_MAX - 60000;
  begin(PowerOn, "test");
  ESP.restarts = 0;
  seconds(1800, 16000, 8191);
  recorded();                              // 1799 s since first observation
  TEST_ASSERT_EQUAL_UINT(0, ESP.restarts);
  seconds(2, 16000, 8191);
  TEST_ASSERT_EQUAL_UINT(0, ESP.restarts);
  ESP.maxBlock = 8192;                     // recovered at the write itself
  recorded();
  TEST_ASSERT_EQUAL_UINT(0, ESP.restarts);
  seconds(1801, 16000, 8191);
  recorded();
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
  begin(Software, "test");
  TEST_ASSERT_EQUAL_UINT(Fragmentation, ledger.lastTag);
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  seconds(1801, 16000, 8191);
  recorded();
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts); // tight baseline: don't reboot twice
  seconds(1801, 16000, 8192, true);
  seconds(1801, 16000, 8191);
  recorded();
  TEST_ASSERT_EQUAL_UINT(2, ESP.restarts);
}

static void healthy(uint32_t minutes){
  for(uint32_t s = 0; s <= minutes * 60; s += 5){
    recorded();
    dispatched();
    hostMillis += 5000;
  }
}

// Reboot through both RTC slots, with healthy dispatch and logging even
// under pressure. Short boot headroom must never count as recovery.
static void cycles(unsigned good, unsigned low, Tag cause){
  begin(PowerOn, "test");
  ESP.restarts = 0;
  for(unsigned elapsed = 0; elapsed < 86400; elapsed += good + low){
    seconds(good, 24000, 12000, true);
    seconds(low, cause == Heap ? 5000 : 16000, 4096, true);
    if(ledger.intent != None){
      TEST_ASSERT_EQUAL_UINT(cause, ledger.intent);
      hostMillis = 0;
      begin(Software, "test");
    }
  }
  TEST_ASSERT_EQUAL_UINT(0, ledger.streak);
  TEST_ASSERT_EQUAL_UINT(Normal, ledger.tier);
}

static void test_short_headroom_does_not_rearm(){
  cycles(31, 31, Heap);
  TEST_ASSERT_EQUAL_UINT(1, ESP.restarts);
}

static void test_daily_heap_budget(){
  cycles(601, 31, Heap);
  TEST_ASSERT_EQUAL_UINT(3, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT(1, ledger.pressureDegraded());
  seconds(86400, 24000, 12000, true);
  TEST_ASSERT_EQUAL_UINT(1, ledger.pressureDegraded());
  seconds(1, 24000, 12000, true);
  TEST_ASSERT_EQUAL_UINT(0, ledger.pressureDegraded());
  seconds(31, 5000, 4096);
  TEST_ASSERT_EQUAL_UINT(4, ESP.restarts);
}

static void test_daily_fragmentation_budget(){
  cycles(1801, 1801, Fragmentation);
  TEST_ASSERT_EQUAL_UINT(3, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT(2, ledger.pressureDegraded());
  seconds(31, 5000, 4096); // fragmentation limit doesn't disable critical recovery
  TEST_ASSERT_EQUAL_UINT(Heap, ledger.intent);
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
  restart(Heap);
  begin(Software, "old");
  TEST_ASSERT_TRUE(ledger.held(Ledger::HeapHeld));
  restart(Update);
  begin(Software, "fixed");
  TEST_ASSERT_FALSE(ledger.held(Ledger::HeapHeld));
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
  RUN_TEST(test_live_dispatch_priority);
  RUN_TEST(test_no_input_dispatch);
  RUN_TEST(test_absolute_deadline_waits_for_clock);
  RUN_TEST(test_dispatch_across_wrap);
  RUN_TEST(test_rtc_slots);
  RUN_TEST(test_reset_classes);
  RUN_TEST(test_policy_restarts_are_not_crashes);
  RUN_TEST(test_storage_restart_cap);
  RUN_TEST(test_heap_reboot_requires_recovery_to_rearm);
  RUN_TEST(test_fragmentation_waits_for_write);
  RUN_TEST(test_pressure_recovery_cancels_grace);
  RUN_TEST(test_fragmentation_continues_without_write);
  RUN_TEST(test_slow_pressure_sync_leaves_sampler_turns);
  RUN_TEST(test_long_build_keeps_streak);
  RUN_TEST(test_new_build_clears_backoff);
  RUN_TEST(test_short_headroom_does_not_rearm);
  RUN_TEST(test_daily_heap_budget);
  RUN_TEST(test_daily_fragmentation_budget);
  RUN_TEST(test_dispatch_supervisor);
  RUN_TEST(test_progress_and_trials);
  return UNITY_END();
}
