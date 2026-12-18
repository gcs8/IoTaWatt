#include <unity.h>
#include "host_alloc.h"
#define IOTAWATT_HOST_FEED
#include "host_web_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "webGuard.cpp"
#include "GetFeedData.cpp"

void setUp(){}
void tearDown(){}

static void test_feed_busy_and_recovery(){
  // Two short IDs: the root, two list nodes, then two log records.
  for(size_t k = 1; k <= 6; ++k){
    server.reset();
    server.argv = {{"id", "[IPa,IPb]"}, {"start", "1700000000"}, {"end", "1700000000"}, {"interval", "5"}};
    serverAvailable = false;
    Alloc::Counter request;
    try {
      Alloc::Scope measure(request, k == 6 ? 0 : k);
      getFeedData();
    } catch(const Alloc::Panic&) {}
    TEST_ASSERT_EQUAL(0, request.panics);
    TEST_ASSERT_TRUE(serverAvailable);
    TEST_ASSERT_EQUAL(1, server.responses.size());
    TEST_ASSERT_EQUAL(k == 6 ? 200 : 503, server.responses.front().code);
    if(k == 6){
      TEST_ASSERT_TRUE(server.client().finalChunk);
      TEST_ASSERT_EQUAL_STRING("[[null,null]]", server.content.c_str());
    } else {
      TEST_ASSERT_EQUAL(1, request.failures);
      TEST_ASSERT_EQUAL_STRING("Busy", server.responses.front().body.c_str());
    }
  }
}

static void test_frame_oom_falls_back_to_stack(){
  server.reset();
  Alloc::Counter request;
  try {
    Alloc::Scope limit(request, 0, WebStream::maxFrameBytes - 1);
    WebStream stream;
    if(stream.begin("text/plain")){
      stream.write("ok", 2);
      stream.finish();
    }
  } catch(const Alloc::Panic&) {}
  TEST_ASSERT_EQUAL(1, request.failures);
  TEST_ASSERT_EQUAL(0, request.panics);
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_EQUAL_STRING("ok", server.content.c_str());
}

static void test_realloc_failure_keeps_ownership(){
  Alloc::Counter c;
  auto* p = static_cast<uint8_t*>(malloc(32));
  TEST_ASSERT_NOT_NULL(p);
  p[0] = 42;
  bool refused, preserved;
  {
    Alloc::Scope fail(c, 2, 64);
    void* first = realloc(p, 64); // at the limit: allowed
    bool atLimit = first != nullptr;
    if(first) p = static_cast<uint8_t*>(first);
    void* second = realloc(p, 64); // Kth even at the limit
    if(second) p = static_cast<uint8_t*>(second);
    void* above = malloc(65);
    void* retry = malloc(64);
    refused = atLimit && !second && !above && retry;
    preserved = p[0] == 42;
    free(above);
    free(retry);
    free(p);
  }
  TEST_ASSERT_TRUE(refused && preserved);
  TEST_ASSERT_EQUAL(4, c.total);
  TEST_ASSERT_EQUAL(2, c.failures);
  TEST_ASSERT_EQUAL(0, c.panics);
}

static void test_oom_panic_is_not_a_null_return(){
  Alloc::Counter c;
  for(bool array : {false, true}){
    try {
      Alloc::Scope fail(c, 1);
      ::operator delete[](::operator new[](0)); // abi.cpp excludes zero from panic
      if(array) ::operator delete[](::operator new[](64));
      else ::operator delete(::operator new(64));
    } catch(const Alloc::Panic& panic){
      TEST_ASSERT_EQUAL_STRING("OOM", panic.what());
    }
  }
  TEST_ASSERT_EQUAL(2, c.total);
  TEST_ASSERT_EQUAL(2, c.panics);
  TEST_ASSERT_EQUAL(1, c.last);
  TEST_ASSERT_EQUAL(64, c.panicBytes);
}

static void test_fragmentation_sheds_heavy_requests(){
#ifdef IOTA_TEST_UMM
  WebGuard guard;
  size_t freeBytes, maxBlock, restored;
  int fragmentation;
  webGuardReason reason;
  bool complete = true, refused, intact;
  {
    Alloc::Arena heap;
    // Alternate 1904-byte extents (including 4-byte header). No single
    // hole can fit a 2 KiB payload, even with > 15 KiB total free.
    void* blocks[16];
    for(auto& p : blocks){
      p = malloc(1900);
      if(!p) complete = false;
    }
    for(int i = 0; i < 16; i += 2) free(blocks[i]);
    freeBytes = heap.freeBytes();
    maxBlock = heap.maxBlock();
    fragmentation = heap.fragmentation();
    reason = webGuardCheck(guard, webHeavy, freeBytes, 0, 0, false, maxBlock);
    auto* p = static_cast<uint8_t*>(blocks[1]);
    if(p) p[0] = 42;
    void* grown = realloc(p, 8192);
    refused = !grown;
    intact = !grown && p && p[0] == 42;
    free(grown ? grown : p);
    for(int i = 3; i < 16; i += 2) free(blocks[i]);
    restored = heap.maxBlock();
  }
  TEST_ASSERT_TRUE(complete);
  TEST_ASSERT_EQUAL(15472, freeBytes);
  TEST_ASSERT_EQUAL(1904, maxBlock);
  TEST_ASSERT_GREATER_THAN(0, fragmentation);
  TEST_ASSERT_EQUAL(webGuardLowHeap, reason);
  TEST_ASSERT_TRUE(refused && intact);
  TEST_ASSERT_EQUAL(30 * 1024 - 16, restored); // two sentinel blocks
#else
  TEST_IGNORE_MESSAGE("Build core3 first for the pinned UMM arena");
#endif
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_feed_busy_and_recovery);
  RUN_TEST(test_frame_oom_falls_back_to_stack);
  RUN_TEST(test_realloc_failure_keeps_ownership);
  RUN_TEST(test_oom_panic_is_not_a_null_return);
  RUN_TEST(test_fragmentation_sheds_heavy_requests);
  return UNITY_END();
}