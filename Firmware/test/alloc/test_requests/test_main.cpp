#include <unity.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstring>
#include "host_alloc.h"
#define IOTAWATT_HOST_FEED
#include "host_auth_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "webGuard.cpp"
#include "GetFeedData.cpp"
#include "xurl.cpp"
#include "auth.cpp"

static void test_auth_oom(){
  String record = String("realm:test\n") + calcH1("admin","test","fixture") + calcH1("user","test","reader");
  for(unsigned k : {1,2,3}){
    Alloc::Counter c;
    authLoad result;
    {
      Alloc::Scope fail(c,k);
      result = installPasswords(record,false);
    }
    TEST_ASSERT_EQUAL(1,c.failures);
    TEST_ASSERT_EQUAL(0,c.panics);
    TEST_ASSERT_EQUAL(authSlotUnreadable,result);
    TEST_ASSERT_NULL(adminH1);
    TEST_ASSERT_NULL(userH1);
    TEST_ASSERT_NULL(authRealm);
  }
}

void setUp(){}
void tearDown(){}

static void test_feed_busy_and_recovery(){
  // Warm the recorder first. Only the five required objects, two host
  // strings (MIME type and header) and the optional WebStream frame remain.
  server.responses.reserve(1);
  constexpr size_t hostStrings = 2;
  size_t required = 0;
  for(size_t k = 0; k <= required + 1; ++k){
    server.reset();
    server.client().rxWire.reserve(256);
    server.argv = {{"id", "[IPa,IPb]"}, {"start", "1700000000"}, {"end", "1700000000"}, {"interval", "5"}};
    serverAvailable = false;
    Alloc::Counter request;
    try {
      // The two throwing std::string allocations belong to the fake server.
      Alloc::Scope measure(request, k > required ? k + hostStrings : k);
      getFeedData();
    } catch(const Alloc::Panic&) {}
    TEST_ASSERT_EQUAL(0, request.panics);
    TEST_ASSERT_TRUE(serverAvailable);
    TEST_ASSERT_EQUAL(1, server.responses.size());
    TEST_ASSERT_EQUAL(k && k <= required ? 503 : 200, server.responses.front().code);
    if(!k || k > required){
      TEST_ASSERT_EQUAL(5 + hostStrings + 1, request.last);
      TEST_ASSERT_EQUAL(WebStream::maxFrameBytes, request.lastBytes);
      TEST_ASSERT_EQUAL(k ? 1 : 0, request.failures);
      required = request.last - hostStrings - 1;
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
    void* first = realloc(p, 48);
    bool grew = first != nullptr;
    if(first) p = static_cast<uint8_t*>(first);
    void* second = realloc(p, 64); // Inject Kth growth even at the limit
    if(second) p = static_cast<uint8_t*>(second);
    void* above = malloc(65);
    void* retry = malloc(64);
    refused = grew && !second && !above && retry;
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

static void test_mismatches_abort(){
  for(int pair=0; pair<4; ++pair){
    pid_t child = fork();
    if(!child){
      if(pair == 0) free(::operator new[](16));
      if(pair == 1) ::operator delete(malloc(16));
      if(pair == 2){
        void* (*volatile scalar)(size_t) = ::operator new;
        ::operator delete[](scalar(16));
      }
      if(pair == 3) free(realloc(::operator new(16),32));
      _exit(0);
    }
    TEST_ASSERT_TRUE(child > 0);
    int status;
    TEST_ASSERT_EQUAL(child, waitpid(child,&status,0));
    TEST_ASSERT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
  }
}

static void test_shrink_and_zero(){
  Alloc::Counter c;
  auto* p = static_cast<unsigned char*>(malloc(32));
  p[0] = 42;
  bool shrank, zero;
  {
    Alloc::Scope fail(c,1,1);
    auto* q = static_cast<unsigned char*>(realloc(p,16));
    shrank = q && q[0] == 42;
    if(q) p = q;
    auto* same = static_cast<unsigned char*>(realloc(p,16));
    shrank = shrank && same;
    if(same) p = same;
    void* token = ::operator new[](0);
    zero = token && !::operator new(0,std::nothrow) && !malloc(0) && !realloc(p,0);
    ::operator delete[](token);
  }
  TEST_ASSERT_TRUE(shrank && zero);
  TEST_ASSERT_EQUAL(2,c.total);
  TEST_ASSERT_EQUAL(0,c.failures);
}

static void test_other_entry_points(){
  Alloc::Counter c;
  constexpr auto align = std::align_val_t(64);
  bool ok;
  {
    Alloc::Scope measure(c);
    auto* a = static_cast<unsigned char*>(calloc(3,4));
    char* s = strdup("data");
    void* p = ::operator new[](48,align,std::nothrow);
    ok = a && !a[11] && s && !strcmp(s,"data") && p && !(uintptr_t(p)%64);
    free(a); free(s); ::operator delete[](p,align);
  }
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL(3,c.last);
  {
    Alloc::Scope fail(c,0,3);
    free(calloc(2,2)); free(strdup("abc"));
    ::operator delete(::operator new(4,align,std::nothrow),align);
  }
  TEST_ASSERT_EQUAL(3,c.failures);
}

static void test_panic_boundary(){
  size_t start = Alloc::panicCount();
  bool escaped = false;
  Alloc::Counter c;
  try {
    Alloc::Scope fail(c,1);
    ::operator delete(::operator new(128));
  } catch(const std::bad_alloc&) {} catch(const Alloc::Panic&){ escaped = true; }
  TEST_ASSERT_TRUE(escaped);
  TEST_ASSERT_EQUAL(start+1,Alloc::panicCount());
#ifdef IOTA_TEST_UMM
  size_t before = Alloc::panicCount();
  bool zeroFree, outOfScope = false;
  size_t initial, largest, restored;
  {
    void* preexisting = malloc(24000);
    Alloc::Arena heap(Alloc::Arena::Occupied);
    initial = heap.freeBytes(); largest = heap.maxBlock();
    void* token = ::operator new(0);
    void* smaller = realloc(preexisting,20000);
    zeroFree = token && smaller && heap.freeBytes() == initial;
    free(smaller ? smaller : preexisting);
    ::operator delete(token);
    try { ::operator delete[](::operator new[](20000)); }
    catch(const Alloc::Panic&){ outOfScope = true; }
    void* p = calloc(2,4096);
    bool charged = p && heap.freeBytes() < initial;
    free(p);
    restored = charged ? heap.freeBytes() : 0;
  }
  TEST_ASSERT_TRUE(zeroFree && outOfScope);
  TEST_ASSERT_EQUAL(before+1, Alloc::panicCount());
  TEST_ASSERT_EQUAL(26608,initial);
  TEST_ASSERT_EQUAL(18416,largest);
  TEST_ASSERT_EQUAL(initial,restored);
#endif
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

static void test_heap_pressure_after_shedding(){
#ifdef IOTA_TEST_UMM
  hostMillis = UINT32_MAX - 15000;
  ESP.restarts = 0;
  Boot::begin(Boot::PowerOn, "test");
  unsigned transient, early;
  bool shed;
  bool complete = true;
  Alloc::Counter samples;
  {
    Alloc::Arena heap;
    auto sample = [&](){
      ESP.freeHeap = heap.freeBytes();
      ESP.maxBlock = heap.maxBlock();
      hostMillis += 1000;
      Alloc::Scope count(samples);
      Boot::dispatched();
    };
    void* burst = malloc(25000);
    complete = burst && heap.freeBytes() < 6000 && heap.maxBlock() > 2048;
    sample();
    free(burst);
    sample();
    void* blocks[16];
    for(auto& p : blocks){
      p = malloc(1900);
      if(!p) complete = false;
    }
    for(int i = 0; i < 16; i += 2) free(blocks[i]);
    for(int i = 0; i < 30; i++) sample(); // 29 s across wrap, >15 KiB free
    shed = webGuardCheck(webGuard, webPoll, ESP.freeHeap, millis(), 0, false, ESP.maxBlock) == webGuardLowHeap
        && webGuard.heavy.shed;
    free(blocks[1]);                     // coalesce for one good sample
    sample();
    transient = ESP.restarts;
    blocks[1] = malloc(5700);            // consume the coalesced extent
    complete &= blocks[1] && heap.maxBlock() < 2048 && heap.freeBytes() > 6000;
    for(int i = 0; i < 30; i++) sample();
    early = ESP.restarts;
    sample();
    for(int i = 1; i < 16; i += 2) free(blocks[i]);
    ESP.freeHeap = ESP.maxBlock = heap.maxBlock();
  }
  TEST_ASSERT_TRUE(complete);
  TEST_ASSERT_TRUE(shed);
  TEST_ASSERT_EQUAL(0, samples.total);
  TEST_ASSERT_EQUAL(0, transient);
  TEST_ASSERT_EQUAL(0, early);
  TEST_ASSERT_EQUAL(1, ESP.restarts);
  TEST_ASSERT_EQUAL(Boot::Heap, Boot::ledger.intent);
#else
  TEST_IGNORE_MESSAGE("Build core3 first for the pinned UMM arena");
#endif
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_auth_oom);
  RUN_TEST(test_feed_busy_and_recovery);
  RUN_TEST(test_frame_oom_falls_back_to_stack);
  RUN_TEST(test_realloc_failure_keeps_ownership);
  RUN_TEST(test_mismatches_abort);
  RUN_TEST(test_shrink_and_zero);
  RUN_TEST(test_other_entry_points);
  RUN_TEST(test_panic_boundary);
  RUN_TEST(test_oom_panic_is_not_a_null_return);
  RUN_TEST(test_fragmentation_sheds_heavy_requests);
  RUN_TEST(test_heap_pressure_after_shedding);
  return UNITY_END();
}