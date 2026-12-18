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
  // Do not charge growth of the shim watchdog history or first SD page.
  hostLogWDT->armedAt.reserve(16);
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
  integrations = nullptr;
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_current_dispatch_budget);
  return UNITY_END();
}