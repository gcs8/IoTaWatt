// Integrators (integrator.cpp): configuration and lifecycle with the real class, on the uploader
// stand-ins (scheduler, SD card, logs).
#include <unity.h>
#include <new>
#define IOTAWATT_HOST_INTEGRATOR
#include "host_uploader_deps.h"
#include "host_recovery.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#define IOTA_INTEGRATIONS_DIR "/iotawatt/integrations/"
#include "integrator.cpp"
#define IOTA_CURRENT_LOG_PATH "/iotawatt/iotalog.log"
#define IOTA_HISTORY_LOG_PATH "/iotawatt/histlog.log"
#include "logRotation.h"
#define IOTAWATT_HOST_WEB
#include "CSVquery.cpp"

static long arrays = 0;                          // live new[] allocations
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  void* p = malloc(n ? n : 1); if(p) ++arrays; return p;
}
void* operator new[](size_t n){ arrays++; void* p = malloc(n ? n : 1); if( ! p) throw std::bad_alloc(); return p; }
void  operator delete[](void* p) noexcept { if(p){ arrays--; free(p); } }
void  operator delete[](void* p, size_t) noexcept { if(p){ arrays--; free(p); } }

void setUp(void){
  hostServices.clear(); hostLog.clear();
  Current_log.~IotaLog(); new (&Current_log) IotaLog;
}
void tearDown(void){}

// D3: config() on an integrator that already exists (every config save) leaked its old name, and a
// save before its service first ran started a second service on the same object.
static void test_reconfig_no_leak_no_second_service(void){
  Script s("Net", "Wh", "@1");
  integrator* in = new integrator();
  TEST_ASSERT_TRUE(in->config(&s));
  size_t services = hostServices.size();
  long before = arrays;
  for(int i = 0; i < 10; i++) TEST_ASSERT_TRUE(in->config(&s));
  TEST_ASSERT_EQUAL_INT_MESSAGE(before, arrays, "config() leaked the old name");
  TEST_ASSERT_EQUAL_INT_MESSAGE((int)services, (int)hostServices.size(), "config() started another service");
  delete in;
  for(auto* b : hostServices) delete b;
  hostServices.clear();
}

static void test_integrator_waits_for_anchor(){
  SD.reset(); Current_log.begin("/current.log");
  IotaLogRecord r; r.UNIXtime = 1700000000;
  TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  Script s("Net", "Wh", "#2");
  integrator in; in.config(&s);
  auto sb = hostServices.back();
  auto* retiring = new integrator();
  Script old("Old", "Wh", "#2");
  retiring->config(&old);
  auto cleanup = hostServices.back();
  retiring->end();
  timeValid = false;
  uint32_t done = cleanup->service(cleanup);
  delete cleanup;
  uint32_t next = sb->service(sb);
  timeValid = true;
  TEST_ASSERT_EQUAL_UINT32(0, done);
  TEST_ASSERT_EQUAL_UINT32(1000, next);
  TEST_ASSERT_NULL(in.get_log());
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  TEST_ASSERT_TRUE(in.get_log() && in.get_log()->isOpen());
  delete sb; hostServices.clear();
}

static void test_retry_integral_without_double_counting(){
  SD.reset(); Current_log.begin("/current.log");
  IotaLogRecord r; r.UNIXtime = 1700000000;
  auto append = [&](){ r.UNIXtime += 5; r.logHours += 0.001; Current_log.write(&r); };
  append(); append(); append();
  Script s("Net", "Wh", "#2");
  integrator in; in.config(&s);
  auto sb = hostServices.back();
  SD.failCreate = true;
  uint32_t retry = sb->service(sb);
  SD.failCreate = false;
  TEST_ASSERT_TRUE(retry > hostUTC);
  TEST_ASSERT_TRUE(sb->service(sb));
  auto file = SD.data("/current.log");
  file->badSectors.insert(1); // readNext fails after one good interval
  retry = sb->service(sb); file->badSectors.clear();
  TEST_ASSERT_TRUE(retry > hostUTC);
  TEST_ASSERT_EQUAL_UINT32(r.UNIXtime - 5, in.get_log()->lastKey());
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  IotaLogRecord old = r; append();
  hostSDSpace = 0; in.newLogEntry(&old, &r); hostSDSpace = -1;
  TEST_ASSERT_EQUAL_UINT32(old.UNIXtime, in.get_log()->lastKey());
  sb = hostServices.back();
  for(int i=0; i<5 && sb->service(sb); i++){}
  IotaLogRecord sum;
  TEST_ASSERT_EQUAL_INT(0, in.get_log()->readSerial(&sum, 2));
  TEST_ASSERT_EQUAL_UINT32(r.UNIXtime, sum.UNIXtime);
  TEST_ASSERT_EQUAL_DOUBLE(6, sum.logHours); // sumPositive in the short record
  for(auto* b : hostServices) delete b;
  hostServices.clear();
}

static void test_integral_resumes_after_nonfinite_or_unreadable_sector(){
  IotaInputChannel ch(0); IotaInputChannel *channels[] = {&ch}; inputChannel = channels; maxInputs = 1;
  for(bool io : {false, true}){
    Current_log.end(); SD.reset(); Current_log.begin("/current.log"); hostLog.clear();
    IotaLogRecord r;
    for(int i=0; i<7; i++){
      r.UNIXtime = 1700000000 + i*5; r.logHours = i*0.001;
      r.accum1[0] = !io && i == 3 ? NAN : i;
      Current_log.write(&r);
    }
    if(io) SD.data("/current.log")->badSectors.insert(1); // slots 2 and 3
    Script s("Net", "Wh", "@0"); integrator in; in.config(&s);
    auto sb = hostServices.back(); uint32_t next = 1;
    for(int i=0; i<30 && next; ++i) next = sb->service(sb);
    TEST_ASSERT_EQUAL_UINT32(0, next);
    TEST_ASSERT_EQUAL_UINT32(r.UNIXtime, in.get_log()->lastKey());
    IotaLogRecord sum; sum.UNIXtime = r.UNIXtime;
    TEST_ASSERT_EQUAL_INT(0, in.get_log()->readKey(&sum));
    TEST_ASSERT_EQUAL_DOUBLE(io ? 3 : 4, sum.logHours); // only adjacent valid samples
    unsigned gaps = 0;
    for(auto& line : hostLog) if(line.find("skipping gap") != std::string::npos) ++gaps;
    TEST_ASSERT_EQUAL_UINT(1, gaps);
    delete sb; hostServices.clear();
  }
  inputChannel = nullptr; maxInputs = 0;
}

static void test_recover_unreadable_integration_tail(){
  SD.reset(); Current_log.begin("/current.log");
  struct OpenIntegrator : integrator {
    OpenIntegrator(){ _log = new IotaLog(sizeof(intRecord), 5, 366, 32); }
  } in;
  Script s("Net", "Wh", "#2"); in.config(&s);
  auto log = in.get_log();
  const char* path = IOTA_INTEGRATIONS_DIR "Net.log";
  TEST_ASSERT_EQUAL_INT(0, log->begin(path));
  IotaLogRecord r;
  for(int i=0; i<=32; i++){
    r.UNIXtime = 1700000000 + i*5; r.logHours = i*0.001;
    Current_log.write(&r);
    r.logHours = 100 + i; // sumPositive in the short record
    if(i<32) log->write(&r);
  }
  SD.data(path)->badSectors.insert(1); // after open: slots 16..31, including the tail
  auto sb = hostServices.back(); uint32_t next = 1;
  for(int i=0; i<40 && next; i++) next = sb->service(sb);
  delete sb; hostServices.clear();
  TEST_ASSERT_EQUAL_UINT32(0, next);
  TEST_ASSERT_EQUAL_INT(0, log->readSerial(&r, 32));
  TEST_ASSERT_EQUAL_DOUBLE(117, r.logHours); // last readable sum (115) plus one interval
}

static void test_integration_selected_in_write_window(){
  setenv("TZ", "UTC", 1); tzset();
  SD.reset(); Current_log.begin("/current.log");
  IotaLogRecord r;
  for(int i=0; i<8; i++){
    r.UNIXtime = 1700000000 + i*5; r.logHours = i*0.001;
    Current_log.write(&r);
  }
  JsonDocument cfg;
  deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2"}])");
  integrations = new ScriptSet(cfg.as<JsonArray>());
  integrator in; in.config(integrations->first()); integrations->first()->setParm(&in);
  auto sb = hostServices.back(); sb->service(sb); sb->service(sb); delete sb; hostServices.clear();
  deserializeJson(cfg, R"([{"name":"Grid","units":"Watts","script":"!Net"}])");
  delete outputs; outputs = new ScriptSet(cfg.as<JsonArray>());
  hostLocalTime = hostUTC = Current_log.lastKey() + 5;
  server.argv = {{"select","[Grid.wh]"}, {"begin","s-30s"}, {"end","s"}, {"group","all"}};
  CSVquery q; TEST_ASSERT_TRUE(q.setup());
  uint8_t buf[64] = {}; q.readResult(buf, sizeof buf - 1);
  delete integrations; integrations = nullptr;
  TEST_ASSERT_EQUAL_STRING("[[10]]", (char*)buf); // five logged intervals, two Wh each
}

static void test_rotate_future_integration(){
  History_log.end(); SD.reset();
  const char* path = IOTA_INTEGRATIONS_DIR "Net.log";
  const char* backup = IOTA_INTEGRATIONS_DIR "Net.log.ahead-1800000000";
  JsonDocument cfg;
  deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2"}])");
  ScriptSet scripts(cfg.as<JsonArray>());
  integrations = &scripts;
  auto start = [](integrator& in, uint32_t epoch){
    TEST_ASSERT_EQUAL_INT(0,Current_log.begin(IOTA_CURRENT_LOG_PATH));
    IotaLogRecord r;
    for(int i=0;i<3;++i){
      r.UNIXtime = epoch + 5*i; r.logHours = i*0.001;
      TEST_ASSERT_EQUAL_INT(0,Current_log.write(&r));
    }
    auto script = integrations->first();
    in.config(script); script->setParm(&in);
    auto sb = hostServices.back();
    TEST_ASSERT_EQUAL_UINT32(1,sb->service(sb));
    TEST_ASSERT_EQUAL_UINT32(0,sb->service(sb));
    delete sb; hostServices.clear();
    TEST_ASSERT_EQUAL_UINT32(epoch+10,in.get_log()->lastKey());
  };
  {
    integrator old;
    start(old,1900000020);
    TEST_ASSERT_EQUAL_INT(0,History_log.begin(IOTA_HISTORY_LOG_PATH));
    IotaLogRecord r; r.UNIXtime = 1900000020;
    TEST_ASSERT_EQUAL_INT(0,History_log.write(&r));
    auto saved = SD.data(path);
    TEST_ASSERT_TRUE(rotateLogs(1800000000));
    // Check before destruction: removing a configured integrator normally unlinks its live name.
    TEST_ASSERT_FALSE(old.get_log()->isOpen());
    TEST_ASSERT_TRUE(saved && SD.data(backup)==saved && !SD.exists(path));
  }
  integrator fresh;
  start(fresh,1800000000);
  IotaLogRecord prev, next;
  prev.UNIXtime = 1800000010; prev.logHours = 0.002;
  next.UNIXtime = 1800000015; next.logHours = 0.003;
  TEST_ASSERT_EQUAL_INT(0,Current_log.write(&next));
  fresh.newLogEntry(&prev,&next);
  IotaLogRecord sum;
  TEST_ASSERT_EQUAL_INT(0,fresh.get_log()->readSerial(&sum,2));
  TEST_ASSERT_EQUAL_UINT32(next.UNIXtime,sum.UNIXtime);
  TEST_ASSERT_EQUAL_DOUBLE(6,sum.logHours); // 3 new intervals, no future baseline
  SD.renameAcrossSectors(path,IOTA_INTEGRATIONS_DIR "Net.log.ahead-1800000001",1);
  TEST_ASSERT_FALSE(sdRemove(IOTA_INTEGRATIONS_DIR "Net.log.ahead-1800000001"));
  TEST_ASSERT_TRUE(fresh.get_log()->isOpen() && SD.exists(path) && SD.exists(backup));
  TEST_ASSERT_TRUE(fresh.get_log()->closeForRotation());
  TEST_ASSERT_FALSE(sdRemove(IOTA_INTEGRATIONS_DIR "Net.log.ahead-1800000001"));
  integrations = nullptr;
}

static void test_integrator_bingo_wrap(){
  struct Guard { ~Guard(){ hostMicros = 0; bingoTime = 0x7FFFFFFF; } } guard;
  SD.reset(); Current_log.begin("/current.log");
  IotaLogRecord r;
  for(int i = 0; i <= 6; i++){
    r.UNIXtime = 1700000000 + i * 5; r.logHours = i * 0.001;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  }
  Script s("Net", "Wh", "#2");
  integrator in; in.config(&s);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb)); // initialize -> integrate_s
  // Past wrap: micros wrapped past bingoTime -> must yield (10) after one record.
  hostMicros = 0x00000100u; bingoTime = 0xFFFFFF00u;
  TEST_ASSERT_EQUAL_UINT32(10, sb->service(sb));
  TEST_ASSERT_EQUAL_UINT32(1700000005, in.get_log()->lastKey());
  // Before wrap: micros 4096 us before wrap, bingoTime wrapped 256 us past wrap (4352 us ahead > 2500 us margin).
  // Must NOT yield prematurely; finishes the rest of the log.
  hostMicros = 0xFFFFF000u; bingoTime = 0x00000100u;
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  TEST_ASSERT_EQUAL_UINT32(1700000030, in.get_log()->lastKey());
  delete sb; hostServices.clear();
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_integral_resumes_after_nonfinite_or_unreadable_sector);
  RUN_TEST(test_integrator_waits_for_anchor);
  RUN_TEST(test_retry_integral_without_double_counting);
  RUN_TEST(test_reconfig_no_leak_no_second_service);
  RUN_TEST(test_recover_unreadable_integration_tail);
  RUN_TEST(test_integration_selected_in_write_window);
  RUN_TEST(test_rotate_future_integration);
  RUN_TEST(test_integrator_bingo_wrap);
  return UNITY_END();
}
