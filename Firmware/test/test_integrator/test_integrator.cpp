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
#define IOTA_CURRENT_LOG_PATH "/iotawatt/iotalog.log"
#define IOTA_HISTORY_LOG_PATH "/iotawatt/histlog.log"
#include "logRotation.h"
#define IOTAWATT_HOST_WEB
#include "CSVquery.cpp"
#include "integrator.cpp"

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
  Script s("Net", "Wh", "#2000");
  integrator in; in.config(&s);
  auto sb = hostServices.back();
  auto* retiring = new integrator();
  Script old("Old", "Wh", "#2000");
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

static void test_integrate_power_offset(){
  SD.reset(); Current_log.begin("/current.log");
  maxInputs = 2;
  Script s("Net", "Wh", "@1*#2+#600");

  IotaLogRecord r; r.UNIXtime = 1700000000;
  Current_log.write(&r);
  // Replay ten minutes at zero input, then a gap with no logged hours.
  for(int i = 1; i <= 120; ++i){
    r.UNIXtime += 5; r.logHours = i / 720.0; Current_log.write(&r);
  }
  r.UNIXtime += 5; Current_log.write(&r);
  integrator in; in.config(&s);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  TEST_ASSERT_EQUAL(0, sb->service(sb));
  delete sb; hostServices.clear();
  // Live: -1 Wh over 3 logged seconds, doubled, plus 0.5 Wh.
  auto old = r; r.UNIXtime += 5; r.logHours += 3.0 / 3600; r.accum1[1] = -1;
  Current_log.write(&r); in.newLogEntry(&old, &r);
  maxInputs = 0;
  TEST_ASSERT_DOUBLE_WITHIN(1e-8, 100, in.run(nullptr, &r, WhTotal, '+'));
  TEST_ASSERT_DOUBLE_WITHIN(1e-8, -1.5, in.run(nullptr, &r, WhTotal, '-'));
}

static void test_retry_integral_without_double_counting(){
  SD.reset(); Current_log.begin("/current.log");
  IotaLogRecord r; r.UNIXtime = 1700000000;
  auto append = [&](){ r.UNIXtime += 5; r.logHours += 0.001; Current_log.write(&r); };
  append(); append(); append();
  Script s("Net", "Wh", "#2000");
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

static const char* netPath = IOTA_INTEGRATIONS_DIR "Net.log";

// Use different historical totals from the current script: replaying over
// a good record after mistaking an I/O error for EOF must be visible.
static void seedIntegration(int records){
  SD.reset();
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin("/current.log"));
  IotaLog history(32, 5, 366, 32);
  TEST_ASSERT_EQUAL_INT(0, history.begin(netPath));
  IotaLogRecord r;
  for(int i = 0; i < records + 3; ++i){
    r.UNIXtime = 1700000000 + i * 5; r.logHours = i * 0.001;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
    r.logHours = 100 + i;
    if(i < records) TEST_ASSERT_EQUAL_INT(0, history.write(&r));
  }
}

static void checkCatchup(integrator& in, serviceBlock* sb, int records){
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  IotaLogRecord r;
  for(int i = 0; i <= 3; ++i){
    TEST_ASSERT_EQUAL_INT(0, in.get_log()->readSerial(&r, records - 1 + i));
    TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey() - (3 - i) * 5, r.UNIXtime);
    TEST_ASSERT_EQUAL_DOUBLE(100 + records - 1 + 2 * i, r.logHours);
  }
  delete sb; hostServices.clear();
}

// A clock jump must not turn catch-up into a lap of unchanged totals.
static void test_gap_carries_once(){
  seedIntegration(1);
  IotaLogRecord before, after;
  TEST_ASSERT_EQUAL(0, Current_log.readSerial(&before, 3));
  after = before;
  after.UNIXtime += 360 * 86400;
  after.logHours += 0.001;
  TEST_ASSERT_EQUAL(0, Current_log.write(&after));
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  auto saved = hostUTC;
  hostUTC = after.UNIXtime;
  bingoTime = micros(); // one append at most
  for(int i = 0; i < 4; ++i) sb->service(sb);
  uint32_t held = in.get_log()->lastKey();
  ntpSynced = true;
  hostUTC = before.UNIXtime; // corrected back, Current still ahead
  sb->service(sb);
  uint32_t corrected = in.get_log()->lastKey();
  hostUTC = after.UNIXtime;
  sb->service(sb);
  uint32_t carried = in.get_log()->lastKey();
  sb->service(sb);
  uint32_t done = sb->service(sb);
  hostUTC = saved; ntpSynced = false; bingoTime = 0x7FFFFFFF;
  delete sb; hostServices.clear();
  TEST_ASSERT_EQUAL_UINT32(before.UNIXtime, held);
  TEST_ASSERT_EQUAL_UINT32(held, corrected);
  TEST_ASSERT_EQUAL_UINT32(after.UNIXtime - 5, carried);
  TEST_ASSERT_EQUAL_UINT32(0, done);
  TEST_ASSERT_EQUAL(5, in.get_log()->lastSerial());
  IotaLogRecord inside = before; inside.UNIXtime += 86400;
  TEST_ASSERT_DOUBLE_WITHIN(1e-8, 106, in.run(nullptr, &inside, WhTotal, '+'));
  TEST_ASSERT_DOUBLE_WITHIN(1e-8, 2, in.run(&before, &after, Wh, '+'));
}

// Replacement Current has no pre-gap neighbour. Its first sample is a
// baseline, not a delta. A clock correction must still veto the jump.
static void test_replacement_current_gap(){
  seedIntegration(1);
  TEST_ASSERT_EQUAL(0, Current_log.end());
  TEST_ASSERT_EQUAL(0, Current_log.begin("/replacement.log"));
  IotaLogRecord r;
  const uint32_t first = 1700000000 + 360 * 86400;
  r.UNIXtime = first; r.logHours = 10;
  TEST_ASSERT_EQUAL(0, Current_log.write(&r));
  r.UNIXtime += 5; r.logHours += 0.001;
  TEST_ASSERT_EQUAL(0, Current_log.write(&r));
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back();
  auto saved = hostUTC;
  hostUTC = r.UNIXtime; bingoTime = micros();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  sb->service(sb);
  auto held = in.get_log()->lastKey();
  ntpSynced = true; hostUTC = 1700000060;
  sb->service(sb);
  auto corrected = in.get_log()->lastKey();
  hostUTC = r.UNIXtime;
  sb->service(sb);
  sb->service(sb);
  auto done = sb->service(sb);
  delete sb; hostServices.clear();
  hostUTC = saved; ntpSynced = false; bingoTime = 0x7FFFFFFF;
  TEST_ASSERT_EQUAL_UINT32(1700000000, held);
  TEST_ASSERT_EQUAL_UINT32(held, corrected);
  TEST_ASSERT_EQUAL(0, done);
  TEST_ASSERT_EQUAL(2, in.get_log()->lastSerial());
  TEST_ASSERT_EQUAL(0, in.get_log()->readSerial(&r, 1));
  TEST_ASSERT_EQUAL_UINT32(first, r.UNIXtime);
  TEST_ASSERT_EQUAL_DOUBLE(100, r.logHours);
  TEST_ASSERT_EQUAL(0, in.get_log()->readSerial(&r, 2));
  TEST_ASSERT_DOUBLE_WITHIN(1e-8, 102, r.logHours);
}

static void test_integration_rows_do_not_retry_oldest(){
  seedIntegration(100);
  SD.data(netPath)->badSectors = {0};
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  checkCatchup(in, hostServices.back(), 100);
  IotaLogRecord live; live.UNIXtime = in.get_log()->firstKey() - 3600;
  TEST_ASSERT_EQUAL_DOUBLE(2000, in.run(nullptr, &live, Watts, '+'));
  TEST_ASSERT_TRUE(isnan(in.run(nullptr, &live, WhTotal, '+')));
  IotaLogRecord a, b;
  a.UNIXtime = Current_log.lastKey() - 5;
  b.UNIXtime = Current_log.lastKey(); b.logHours = 1;
  TEST_ASSERT_EQUAL_DOUBLE(2, in.run(&a, &b, Wh, '+')); // warm both endpoints
  unsigned before = FatFile::reads;
  for(int i = 0; i < 1000; ++i) TEST_ASSERT_EQUAL_DOUBLE(2, in.run(&a, &b, Wh, '+'));
  TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
}

static void test_integration_persistent_tail_is_saved_then_rebuilt(){
  seedIntegration(17);
  auto file = SD.data(netPath);
  file->badSectors = {1};
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back();
  for(int i = 1; i < 40; ++i){
    uint32_t next = sb->service(sb);
    TEST_ASSERT_TRUE(next > hostUTC);
    hostUTC = next;
    TEST_ASSERT_TRUE(SD.data(netPath) == file);
  }
  // Live power needs only the stats sample. A total also has no old record,
  // but substituting that power for energy would corrupt /feed and PVOutput.
  IotaLogRecord sample;
  sample.UNIXtime = Current_log.lastKey();
  TEST_ASSERT_EQUAL_DOUBLE(2000, in.run(nullptr, &sample, Watts, '+'));
  TEST_ASSERT_TRUE(isnan(in.run(nullptr, &sample, WhTotal, '+')));
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  TEST_ASSERT_TRUE(SD.data((std::string(netPath) + ".damaged-" + std::to_string(localTime())).c_str()) == file);
  TEST_ASSERT_EQUAL_STRING("quarantined", in.health());
  TEST_ASSERT_EQUAL(integrator::resetBusy, in.resetLog());
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), in.get_log()->lastKey());
  delete sb; hostServices.clear();
}

static void test_transient_tail_fault_does_not_replay_over_newest(){
  seedIntegration(17);
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back(); auto file = SD.data(netPath);
  file->badSectors.insert(1); // only the newest record and preformat, not the previous sector
  unsigned writes = File::writes;
  uint32_t next = sb->service(sb);
  file->badSectors.clear();
  TEST_ASSERT_EQUAL_UINT32(hostUTC + 1, next);
  TEST_ASSERT_EQUAL_UINT(writes, File::writes);
  TEST_ASSERT_EQUAL_UINT(1, hostLog.size()); // Started, no persistent fault
  checkCatchup(in, sb, 17);
}

static void checkPersistentFault(serviceBlock* sb, unsigned started = 1){
  unsigned writes = File::writes;
  for(unsigned i = 0; i < 32; ++i){
    uint32_t next = sb->service(sb);
    TEST_ASSERT_EQUAL_UINT32(hostUTC + (i < 9 ? 1u << i : 300u), next);
    hostUTC = next;
  }
  TEST_ASSERT_EQUAL_UINT(writes, File::writes);
  TEST_ASSERT_EQUAL_UINT(started + 1, hostLog.size()); // just one warning
  TEST_ASSERT_NOT_EQUAL(std::string::npos, hostLog.back().find("Net"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, hostLog.back().find("persistent"));
}

static void test_integration_open_fault_backs_off_until_remount(){
  seedIntegration(17);
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back(); auto file = SD.data(netPath);
  file->shortRead = true;
  checkPersistentFault(sb);
  TEST_ASSERT_TRUE(file == SD.data(netPath));
  // Remount the same bytes via a fresh handle. The old one still fails.
  auto mounted = SD.create(netPath);
  mounted->size = file->size; mounted->pages = file->pages;
  checkCatchup(in, sb, 17);
}

static void test_integration_no_baseline_reprobes_new_tail(){
  seedIntegration(1);
  struct OpenIntegrator : integrator {
    OpenIntegrator(){ _log = new IotaLog(sizeof(intRecord), 5, 366, 32); }
  } in;
  Script s("Net", "Wh", "#2000"); in.config(&s);
  auto sb = hostServices.back(); auto file = SD.data(netPath);
  auto log = in.get_log();
  TEST_ASSERT_EQUAL_INT(0, log->begin(netPath));
  file->badSectors.insert(0);
  checkPersistentFault(sb);
  // A remount replaces the stale handle and reveals a newer baseline.
  auto mounted = SD.create(netPath);
  mounted->size = file->size; mounted->pages = file->pages;
  IotaLog other(32, 5, 366, 32);
  TEST_ASSERT_EQUAL_INT(0, other.begin(netPath));
  IotaLogRecord r; r.UNIXtime = 1700000005; r.logHours = 101;
  TEST_ASSERT_EQUAL_INT(0, other.write(&r));
  TEST_ASSERT_EQUAL_INT(0, other.end());
  r.UNIXtime = 1700000020; r.logHours = 0.004;
  TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  checkCatchup(in, sb, 2);
}

static void test_integration_append_fault_preserves_pending_delta(){
  seedIntegration(17);
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back(); auto file = SD.data(netPath);
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  hostLog.clear();
  file->failSeek = true;
  checkPersistentFault(sb, 0);
  file->failSeek = false;
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, in.get_log()->readSerial(&r, 19));
  TEST_ASSERT_EQUAL_DOUBLE(122, r.logHours);
  delete sb; hostServices.clear();
}

static void test_wrapped_integration_distinguishes_tail_from_older_hole(){
  SD.reset();
  IotaLog history(32, 5, 0, 0); // 720 slots
  TEST_ASSERT_EQUAL_INT(0, history.begin(netPath));
  IotaLogRecord r;
  for(int i = 0; i <= 800; ++i){
    r.UNIXtime = 1700000000 + i * 5; r.logHours = i;
    TEST_ASSERT_EQUAL_INT(0, history.write(&r));
  }
  TEST_ASSERT_EQUAL_INT(0, history.end());
  auto file = SD.data(netPath);
  file->badSectors.insert(5); // slot 80, in the middle of the file
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, history.begin(netPath));
  file->badSectors = {4}; // earlier hole with a readable, newer record
  TEST_ASSERT_EQUAL_INT(0, history.begin(netPath));
  TEST_ASSERT_EQUAL_INT(0, history.readSerial(&r, 800));
  TEST_ASSERT_EQUAL_DOUBLE(800, r.logHours);
  // A known short overwrite is not a read error on the newest record.
  file->badSectors.clear();
  r.UNIXtime += 5;
  hostSDSpace = 0;
  int rc = history.write(&r);
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, rc);
  TEST_ASSERT_EQUAL_INT(0, history.write(&r));
}

static void test_current_recovers_during_tail_health_check(){
  seedIntegration(1);
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  auto current = SD.data("/current.log");
  current->shortRead = true;
  for(int i = 0; i < 6; ++i) hostUTC = sb->service(sb);
  current->shortRead = false;
  FatFile::failNextBoundaryRead = true; // final failed slot zero, healthy tail probe
  uint32_t next = sb->service(sb);
  for(int i = 0; next && i < 4; ++i) next = sb->service(sb);
  TEST_ASSERT_EQUAL_UINT32(0, next);
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, in.get_log()->readSerial(&r, 3));
  TEST_ASSERT_EQUAL_DOUBLE(106, r.logHours); // all three intervals recovered
  delete sb; hostServices.clear();
}

static unsigned messages(const char* text){
  unsigned count = 0;
  for(auto& line : hostLog) if(line.find(text) != std::string::npos) ++count;
  return count;
}

static void test_flapping_integration_requires_six_good_appends(){
  seedIntegration(17);
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back(); auto file = SD.data(netPath);
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  hostLog.clear();
  file->failSeek = true;
  checkPersistentFault(sb, 0);
  file->failSeek = false;
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb)); // three good appends
  IotaLogRecord r; r.UNIXtime = Current_log.lastKey();
  TEST_ASSERT_EQUAL_INT(0, Current_log.readKey(&r));
  for(int i = 0; i < 8; ++i){
    auto old = r; r.UNIXtime += 5; r.logHours += 0.001;
    TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
    file->failSeek = i == 0 || i == 7;
    in.newLogEntry(&old, &r);
    if(file->failSeek){
      sb = hostServices.back();
      for(int j = 0; j < 7; ++j) hostUTC = sb->service(sb);
      file->failSeek = false;
      TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
    }
    TEST_ASSERT_EQUAL_UINT(i == 7 ? 2 : 1, messages("persistent"));
    TEST_ASSERT_EQUAL_UINT(i >= 5 ? 1 : 0, messages("recovered"));
  }
  for(auto* b : hostServices) delete b;
  hostServices.clear();
}

static void test_readd_during_integration_backoff(){
  seedIntegration(17);
  Script s("Net", "Wh", "#2000"); auto old = new integrator(); old->config(&s);
  auto retiring = hostServices.back();
  TEST_ASSERT_EQUAL_UINT32(1, retiring->service(retiring));
  hostLog.clear(); auto file = SD.data(netPath);
  file->failSeek = true;
  checkPersistentFault(retiring, 0);
  file->failSeek = false;
  old->end();
  integrator fresh; fresh.config(&s);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  auto replacement = SD.data(netPath);
  TEST_ASSERT_EQUAL_UINT32(0, retiring->service(retiring));
  TEST_ASSERT_TRUE(replacement && replacement == SD.data(netPath));
  TEST_ASSERT_TRUE(file != replacement);
  TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
  delete retiring; delete sb; hostServices.clear();
}

static void test_nonfinite_integration_tail_reports_rebase(){
  seedIntegration(16);
  {
    IotaLog history(32, 5, 366, 32);
    TEST_ASSERT_EQUAL_INT(0, history.begin(netPath));
    IotaLogRecord r; r.UNIXtime = 1700000080; r.logHours = 116; r.Export = NAN;
    TEST_ASSERT_EQUAL_INT(0, history.write(&r));
    TEST_ASSERT_EQUAL_INT(0, history.end());
  }
  Script s("Net", "Wh", "#2000"); integrator in; in.config(&s);
  auto sb = hostServices.back(); uint32_t next = 1;
  for(int i = 0; i < 12 && next; ++i) next = sb->service(sb);
  delete sb; hostServices.clear();
  TEST_ASSERT_EQUAL_UINT32(0, next);
  TEST_ASSERT_EQUAL_UINT(0, messages("I/O failure"));
  TEST_ASSERT_EQUAL_UINT(1, messages("non-finite integration tail at serial 16, totals resume from serial 15"));
}

static void test_recover_unreadable_integration_tail(){
  SD.reset(); Current_log.begin("/current.log");
  struct OpenIntegrator : integrator {
    OpenIntegrator(){ _log = new IotaLog(sizeof(intRecord), 5, 366, 32); }
  } in;
  Script s("Net", "Wh", "#2000"); in.config(&s);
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
  TEST_ASSERT_EQUAL_UINT(1, messages("unreadable integration tail at serial 31, totals resume from serial 15"));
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
  deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2000"}])");
  integrations = new ScriptSet(cfg.as<JsonArray>());
  integrator in; in.config(integrations->first()); integrations->first()->setParm(&in);
  auto sb = hostServices.back(); sb->service(sb); sb->service(sb); delete sb; hostServices.clear();
  deserializeJson(cfg, R"([{"name":"Grid","units":"Watts","script":"!Net"}])");
  delete outputs; outputs = new ScriptSet(cfg.as<JsonArray>());
  hostLocalTime = hostUTC = Current_log.lastKey() + 5;
  server.argv = {{"select","[Grid.wh]"}, {"begin","s-30s"}, {"end","s"}, {"group","all"}};
  CSVquery q; TEST_ASSERT_TRUE(q.setup());
  uint8_t buf[64] = {}; q.readResult(buf, sizeof buf - 1);
  TEST_ASSERT_EQUAL_STRING("[[10]]", (char*)buf); // five logged intervals, two Wh each
  // The same request now reaches a real sample past the integration tail.
  r.UNIXtime = hostUTC; r.logHours += 0.001;
  TEST_ASSERT_EQUAL_INT(0, Current_log.write(&r));
  CSVquery lag; TEST_ASSERT_TRUE(lag.setup());
  buf[lag.readResult(buf, sizeof buf - 1)] = 0;
  delete integrations; integrations = nullptr;
  TEST_ASSERT_EQUAL_STRING("[[null]]", (char*)buf);
}

static void test_rotate_future_integration(){
  History_log.end(); SD.reset();
  const char* path = IOTA_INTEGRATIONS_DIR "Net.log";
  const char* backup = IOTA_INTEGRATIONS_DIR "Net.log.ahead-1800000000";
  JsonDocument cfg;
  deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2000"}])");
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
  Script s("Net", "Wh", "#2000");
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

// A lost sector around midnight costs both days a few seconds of energy, not all of it.
static void test_lost_sector_keeps_both_days(){
  IotaInputChannel ch(0); IotaInputChannel *channels[] = {&ch}; inputChannel = channels; maxInputs = 1;
  Current_log.end(); SD.reset(); Current_log.begin("/current.log");
  const uint32_t midnight = 1700006400;
  IotaLogRecord r;
  for(uint32_t t = midnight - 3600; t <= midnight + 3600; t += 5){
    r.UNIXtime = t; Current_log.write(&r);
    r.logHours += 1.0/720; r.accum1[0] += (t < midnight + 1800 ? 1000 : -500) / 720.0;
  }
  JsonDocument doc; deserializeJson(doc, R"([{"name":"grid","script":"@0"}])");
  delete integrations; integrations = new ScriptSet(doc.as<JsonArray>());
  integrator in; in.config(integrations->first()); integrations->first()->setParm(&in);
  auto sync = []{ auto sb = hostServices.back(); hostServices.pop_back(); for(int i=0; i<5000 && sb->service(sb); i++){} delete sb; };
  sync();
  Script import("in", "Wh", "!+grid");
  auto wh = [&](uint32_t begin, uint32_t end){
    IotaLogRecord a, b; a.UNIXtime = begin; b.UNIXtime = end;
    TEST_ASSERT_EQUAL_INT(0, Current_log.readKey(&a)); TEST_ASSERT_EQUAL_INT(0, Current_log.readKey(&b));
    return import.run(&a, &b);
  };
  TEST_ASSERT_DOUBLE_WITHIN(2, 500, wh(midnight, midnight+3600));
  auto file = SD.data(IOTA_INTEGRATIONS_DIR "grid.log");
  uint32_t at = 0;
  for(uint32_t p = 0, k; p < file->size; p += 32){ file->readAt(p, (uint8_t*)&k, 4); if(k == midnight) at = p; }
  TEST_ASSERT_TRUE(at);
  const std::vector<uint8_t> blank(512); file->writeAt(at / 512 * 512, blank.data(), 512);
  in.remount(); sync();
  TEST_ASSERT_DOUBLE_WITHIN(25, 1000, wh(midnight-3595, midnight));  // 80 s at 1 kW are 22 Wh
  TEST_ASSERT_DOUBLE_WITHIN(25, 500, wh(midnight, midnight+3600));
  delete integrations; integrations = nullptr;
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_integral_resumes_after_nonfinite_or_unreadable_sector);
  RUN_TEST(test_integrator_waits_for_anchor);
  RUN_TEST(test_integrate_power_offset);
  RUN_TEST(test_gap_carries_once);
  RUN_TEST(test_replacement_current_gap);
  RUN_TEST(test_retry_integral_without_double_counting);
  RUN_TEST(test_reconfig_no_leak_no_second_service);
  RUN_TEST(test_integration_rows_do_not_retry_oldest);
  RUN_TEST(test_integration_persistent_tail_is_saved_then_rebuilt);
  RUN_TEST(test_transient_tail_fault_does_not_replay_over_newest);
  RUN_TEST(test_integration_open_fault_backs_off_until_remount);
  RUN_TEST(test_integration_no_baseline_reprobes_new_tail);
  RUN_TEST(test_integration_append_fault_preserves_pending_delta);
  RUN_TEST(test_wrapped_integration_distinguishes_tail_from_older_hole);
  RUN_TEST(test_current_recovers_during_tail_health_check);
  RUN_TEST(test_recover_unreadable_integration_tail);
  RUN_TEST(test_nonfinite_integration_tail_reports_rebase);
  RUN_TEST(test_flapping_integration_requires_six_good_appends);
  RUN_TEST(test_readd_during_integration_backoff);
  RUN_TEST(test_integration_selected_in_write_window);
  RUN_TEST(test_rotate_future_integration);
  RUN_TEST(test_integrator_bingo_wrap);
  RUN_TEST(test_lost_sector_keeps_both_days);
  return UNITY_END();
}
