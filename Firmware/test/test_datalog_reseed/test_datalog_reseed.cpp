// Both services keep function-static boot state. Start them in a fresh process.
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

void setUp(){}
void tearDown(){}

static void test_truncated_current_reseeds_from_history(){
  constexpr uint32_t start = 1795560000;
  SD.reset();
  Current_log.setDays(1);
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(0, History_log.begin(IOTA_HISTORY_LOG_PATH));
  for(int s = 0; s < 17280 + 5000; ++s){
    IotaLogRecord r;
    r.UNIXtime = start + 5 * s;
    r.logHours = s / 720.0;
    r.accum1[0] = s * 100.0 / 12;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
    if(s % 12 == 0) TEST_ASSERT_EQUAL_INT(0, History_log.write(&r));
  }
  TEST_ASSERT_EQUAL_INT(1856, History_log.lastSerial());
  Current_log.end();
  History_log.end();
  auto stale = SD.data(IOTA_CURRENT_LOG_PATH);
  stale->size = 4000 * 256;
  // Present the damaged file on the first upgrade, not just a normal reboot.
  SD.remove("/iotawatt/config.log");
  Current_log.upstreamUpgrade();
  hostUTC = start + 5 * (17280 + 5000);
  auto backup = std::string(IOTA_CURRENT_LOG_PATH) + ".damaged-" + std::to_string(localTime());
  serviceBlock service;
  // Start up and log through the next whole minute plus three samples.
  for(int i = 0; i < 16; ++i){
    uint32_t next = dataLog(&service);
    TEST_ASSERT_TRUE(next > 0);
    if(next > hostUTC){
      hostMillis += (next - hostUTC) * 1000;
      hostUTC = next;
    }
  }
  for(int i = 0; i < 4 && !synchronized; ++i) historyLog(nullptr);
  TEST_ASSERT_TRUE(synchronized);
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, History_log.readSerial(&r, 1857));
  TEST_ASSERT_TRUE(r.logHours >= 1856 / 60.0);
  TEST_ASSERT_EQUAL_DOUBLE(185600, r.accum1[0]);
  TEST_ASSERT_TRUE(SD.data(backup.c_str()) == stale);
  TEST_ASSERT_EQUAL_INT(0, Current_log.readSerial(&r, 0));
  TEST_ASSERT_EQUAL_DOUBLE(1856 / 60.0, r.logHours);
  TEST_ASSERT_EQUAL_DOUBLE(185600, r.accum1[0]);
  Current_log.end();
  History_log.end();
  bool moved = false;
  TEST_ASSERT_EQUAL_INT(0, History_log.begin(IOTA_HISTORY_LOG_PATH, &moved));
  TEST_ASSERT_FALSE(moved);
  TEST_ASSERT_EQUAL_INT(1857, History_log.lastSerial());
}

int main(int, char**){
  integrations = new ScriptSet();
  Boot::begin(Boot::PowerOn, "test");
  UNITY_BEGIN();
  RUN_TEST(test_truncated_current_reseeds_from_history);
  return UNITY_END();
}
