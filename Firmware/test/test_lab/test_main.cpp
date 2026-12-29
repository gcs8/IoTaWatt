// One boot with a sealed import. Exercise the real selector, logger and command router.
#define IOTAWATT_XFER
#define IOTAWATT_LAB
#define IOTAWATT_LAB_INFLUX
#define IOTAWATT_HOST_HISTORY
#define CORE_3_0
#define IOTAWATT_HOST_WEB
#define IOTAWATT_HOST_FEED
#include <unity.h>
#include "host_web_deps.h"
#include "host_datalog_deps.h"
#include "host_sdfat.h"
#include "IotaLog.cpp"
#include "sdMedia.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "jsonSplit.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "dataLog.cpp"
#include "CSVquery.cpp"
#include "GetFeedData.cpp"
#include "webGuard.cpp"
constexpr int DNS_MAX_SERVERS = 2;
#include <lwip/udp.h>
static ip_addr_t servers[2];
static const ip_addr_t* dns_getserver(unsigned i){ return &servers[i]; }
static void dns_setserver(unsigned i, const ip_addr_t* ip){ servers[i] = *ip; }
static bool ip_addr_cmp(const ip_addr_t* a, const ip_addr_t* b){ return !memcmp(a,b,sizeof *a); }
static bool ip_addr_isany(const ip_addr_t* a){ return !(a->a | a->b | a->c | a->d); }
// Model blocking delays in the handler without sleeping on the host.
static void advanceDelay(unsigned long ms){ hostMillis += ms; }
#define delay advanceDelay
#include "webServer.cpp"
#undef delay
#include "webui.cpp"
#include "historyLog.cpp"

void authRequestReset(){}
String authChallenge(){ return "challenge"; }
bool auth(authLevel level){ return hostAuthResult && (level == authAdmin || level == authUser || level == authOpenMetrics); }
uint32_t __crc_val = 42;
void setUp(){}
void tearDown(){}

static uint8_t login[16]{};
static int command(const char* action, const char* key=nullptr, const char* value=nullptr, bool confirm=true, const char* minutes=nullptr);
static void recoverStep();
static void checkReadService(){
  auto get = [](const char* uri, std::map<std::string,std::string> args, const char* expected){
    server.reset(); webGuard = {};
    server._uri = uri;
    server.argv = args;
    handleRequest();
    TEST_ASSERT_EQUAL_MESSAGE(1,server.responses.size(),uri);
    TEST_ASSERT_EQUAL_MESSAGE(200,server.responses.front().code,uri);
    TEST_ASSERT_TRUE_MESSAGE(server.client().finalChunk,uri);
    TEST_ASSERT_TRUE_MESSAGE(server.content.find(expected) != std::string::npos,server.content.c_str());
  };
  // Both endpoints predate Current. Distinct power rules out a substitute
  // from an in-memory bucket, a zero-filled gap or the other log.
  get("/query",{{"select","[Main.watts]"},{"begin","2087942280"},{"end","2087942340"},{"group","60s"}},"4200");
  get("/feed/data.json",{{"id","IPMain"},{"start","2087942340"},{"end","2087942340"},{"interval","60"}},"[[4200.0]]");
  get("/query",{{"select","[Main.watts]"},{"begin","2087942410"},{"end","2087942415"},{"group","5s"}},"900");
  get("/query",{{"select","[Main.watts]"},{"begin","s-30s"},{"end","s"},{"group","30s"}},"900");
  get("/feed/list.json",{},"IPMain");
  get("/status",{},"\"sd_readonly\":true");
  get("/status",{{"stats",""}},"\"sd_readonly\":true");
  get("/metrics",{},"steadfast_sd_readonly 1\n");
}
static void test_scratch(){
  HostSdCard card;
  SD.reset();
  SD.mkdir(IMPORT_DIR);
  auto selector = SD.open(Xfer::choice, FILE_WRITE);
  selector.write(uint8_t(1));
  selector.close();
  uint8_t bytes[512];
  memset(bytes, 0x5a, sizeof bytes);
  for(auto path : {IMPORT_CURRENT, IMPORT_HISTORY, IMPORT_RECEIPT}){
    auto file = SD.open(path, FILE_WRITE);
    TEST_ASSERT_EQUAL(sizeof bytes, file.write(bytes,sizeof bytes));
    file.close();
  }
  SDFS.onBegin = [](SDFSConfig){
    hostCard->sectorGuard = nullptr;
    return static_cast<HostSdCard*>(hostCard)->remount();
  };
  SdMedia::phase = SdMedia::Offline;
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SdMedia::mounted(0,25);
  TEST_ASSERT_TRUE(Xfer::boot() && Xfer::imported);
  serviceBlock sb;
  integrations = new ScriptSet();
  IotaInputChannel power(0);
  IotaInputChannel* channels[] = {&power};
  inputChannel = channels; maxInputs = 1;
  power.active(true); power._type = channelTypePower; power._name = charstar("Main");
  power.setPower(900,900);
  metricsAccess() = MetricsAccess::Open;
  hostUTC = 2087942400;
  for(int i=0; i<20; ++i){
    dataLog(&sb);
    hostMillis += 5000;
    hostUTC += 5;
  }
  IotaLogRecord h;
  h.UNIXtime = 2087942280;
  TEST_ASSERT_EQUAL(0,History_log.write(&h));
  h.UNIXtime += 60; h.accum1[0] = 70; h.logHours = 1.0/60;
  TEST_ASSERT_EQUAL(0,History_log.write(&h));
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  adminH1 = login;
  const auto before = Current_log.durableKey();
  for(const char* on : {"1", "0"}){
    TEST_ASSERT_EQUAL(200,command("sdro","on",on));
    card.readOnly = Lab::readOnly(); // apply the wrapper decision at the model's sector boundary
    for(int i=0; i<(card.readOnly ? 720 : 50); ++i){
      dataLog(&sb);
      recoverStep();
      hostMillis += 5000;
      hostLocalTime = hostUTC += 5;
      if(card.readOnly && i%12 == 11) checkReadService();
    }
    if(*on == '1'){
      TEST_ASSERT_TRUE(card.counts.rejected && Boot::progress.logPending);
      TEST_ASSERT_TRUE(SdMedia::servingReadOnly() && !card.dirty());
      const auto rejected = card.counts.rejected;
      TEST_ASSERT_EQUAL(0,SdMedia::remounts);
      TEST_ASSERT_FALSE(SdMedia::open("/keep",FILE_WRITE));
      TEST_ASSERT_FALSE(SdMedia::remove(IMPORT_CURRENT));
      TEST_ASSERT_FALSE(SdMedia::mkdir("/private"));
      Settings::Slots slots(Settings::Config);
      TEST_ASSERT_FALSE(slots.begin());
      TEST_ASSERT_EQUAL(rejected,card.counts.rejected);
      TEST_ASSERT_TRUE(Current_log.durableKey() >= before);
    }
  }
  // Drain overdue service visits without stepping forward another interval.
  for(int i=0;i<800 && Current_log.lastKey()<hostUTC;++i) dataLog(&sb);
  TEST_ASSERT_FALSE(Boot::progress.logPending);
  TEST_ASSERT_TRUE(Current_log.durableKey() > before);
  for(auto path : {IMPORT_CURRENT, IMPORT_HISTORY, IMPORT_RECEIPT}){
    auto file = SD.open(path);
    uint8_t actual[512];
    TEST_ASSERT_EQUAL(sizeof bytes, file.size());
    TEST_ASSERT_EQUAL(sizeof bytes, file.read(actual,sizeof actual));
    TEST_ASSERT_EQUAL_MEMORY(bytes,actual,sizeof actual);
  }
  for(auto path : {"/iotawatt/lab/iotalog.log", "/iotawatt/lab/histlog.log"})
    TEST_ASSERT_TRUE(SD.open(path).size() >= sizeof(IotaLogRecord));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/lab/config.log"));
  Current_log.end(); History_log.end();
  SDFS.onBegin = nullptr;
  maxInputs = 0; inputChannel = nullptr; power.reset();
}

// Stand in only for the physical sector writes and time service (real
// PCF8523 and NTP paths in test_ntp). Count attempts past the wrappers.
static unsigned sectors, rtcCalls;
extern "C" bool __real__ZN16DedicatedSpiCard11writeSectorEjPKh(SdMedia::Device*,uint32_t,const uint8_t*){
  ++sectors; return true;
}
extern "C" bool __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(SdMedia::Device*,uint32_t,const uint8_t*,uint32_t n){
  sectors += n; return true;
}
int Lab::writeRTC(bool restore, uint32_t epoch){
  ++rtcCalls;
  return restore || epoch == 2087942400 ? 200 : 400;
}
static int command(const char* action, const char* key, const char* value, bool confirm, const char* minutes){
  server.reset(); webGuard = {};
  server._uri = "/command";
  server.argv["lab"] = action;
  if(key) server.argv[key] = value;
  if(minutes) server.argv["minutes"] = minutes;
  if(confirm) server.reqHeaders["X-IotaWatt-Request"] = "1";
  handleRequest();
  return server.responses.size() == 1 ? server.responses.front().code : -1;
}
static void test_interlocks(){
  SD.reset();
  SD.open(LAB_DIR,FILE_WRITE).write(uint8_t(1)); // not a directory
  TEST_ASSERT_FALSE(Xfer::boot());
  adminH1 = login;
  TEST_ASSERT_EQUAL(409,command("sdro","on","1"));
  TEST_ASSERT_EQUAL(409,command("rtcset","utc","2087942400"));
  TEST_ASSERT_EQUAL(409,command("stall"));
  TEST_ASSERT_EQUAL(409,command("rtcrestore"));
  SD.reset();
  TEST_ASSERT_TRUE(Xfer::boot());
  adminH1 = nullptr;
  TEST_ASSERT_EQUAL(423,command("sdro","on","1"));
  adminH1 = login;
  hostAuthResult = false;
  TEST_ASSERT_EQUAL(401,command("rtcrestore"));
  hostAuthResult = true;
  TEST_ASSERT_EQUAL(428,command("sdro","on","1",false));
  TEST_ASSERT_EQUAL(400,command("sdro","on","2"));
  TEST_ASSERT_EQUAL(400,command("rtcset","utc","4294967296"));
  TEST_ASSERT_EQUAL(0,rtcCalls);
  TEST_ASSERT_FALSE(Lab::readOnly());
  TEST_ASSERT_EQUAL(200,command("rtcset","utc","2087942400"));
  TEST_ASSERT_EQUAL(1,ESP.restarts);
  Boot::begin(Boot::Software,"test");
  TEST_ASSERT_EQUAL(200,command("rtcrestore"));
  TEST_ASSERT_EQUAL(2,rtcCalls);
}
static void test_stall(){
  SD.reset();
  TEST_ASSERT_TRUE(Xfer::boot());
  adminH1 = login;
  hostMillis = UINT32_MAX - 500;
  const auto start = hostMillis;
  TEST_ASSERT_EQUAL(428,command("stall",nullptr,nullptr,false));
  hostAuthResult = false;
  TEST_ASSERT_EQUAL(401,command("stall"));
  hostAuthResult = true;
  TEST_ASSERT_EQUAL(400,command("stall","ms","20000"));
  Lab::setRtcInjected(true);
  TEST_ASSERT_EQUAL(409,command("stall"));
  Lab::setRtcInjected(false);
  Lab::setReadOnly(true);
  TEST_ASSERT_EQUAL(409,command("stall"));
  Lab::setReadOnly(false);
  TEST_ASSERT_EQUAL_UINT64(start,hostMillis);
  TEST_ASSERT_EQUAL(200,command("stall"));
  TEST_ASSERT_EQUAL_UINT64(start + 2000,hostMillis);
  hostMillis = start + 14999;
  TEST_ASSERT_EQUAL(429,command("stall"));
  TEST_ASSERT_EQUAL_UINT64(start + 14999,hostMillis);
  ++hostMillis;
  TEST_ASSERT_EQUAL(200,command("stall"));
  TEST_ASSERT_EQUAL_UINT64(start + 17000,hostMillis);
}
static void test_no_transfer(){
  WiFiClient client;
  for(auto method : {"GET", "PUT", "POST"})
    for(auto url : {"/xfer/test", "/xfer/test/0", "/xfer/test/discard", "/xfer/current", "/xfer/activate"})
      TEST_ASSERT_EQUAL(409,Xfer::take(method,url,client));
  TEST_ASSERT_FALSE(Xfer::busy());
}
static void refusedUpdates(){
  for(auto handler : {handleUpdateSD,handleUpdateMode,handleUpdateUpload,handleUpdateUploadDone}){
    server.reset();
    server.reqHeaders["X-IotaWatt-Update"] = "1";
    server.upload().status = UPLOAD_FILE_START;
    handler();
    TEST_ASSERT_EQUAL(1,server.responses.size());
    TEST_ASSERT_EQUAL(409,server.responses.front().code);
  }
}
static void test_sector_rejection(){
  HostSdCard card;
  SdMedia::phase = SdMedia::Offline;
  SDFS.onBegin = [](SDFSConfig){ return true; };
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SDFS.onBegin = nullptr;
  adminH1 = login;
  TEST_ASSERT_TRUE(Xfer::boot());
  // Private dispatch temporarily grants Ready for reads, never for writes.
  TEST_ASSERT_TRUE(SdMedia::open("/keep",FILE_WRITE));
  SdMedia::stage = SdMedia::Selector;
  TEST_ASSERT_TRUE(SdMedia::open("/keep"));
  TEST_ASSERT_FALSE(SdMedia::open("/keep",FILE_WRITE));
  SdMedia::Fat file;
  TEST_ASSERT_FALSE(file.open("/keep",O_RDWR));
  TEST_ASSERT_FALSE(SdMedia::writable(SdMedia::generation));
  TEST_ASSERT_FALSE(SdMedia::remove("/keep"));
  TEST_ASSERT_FALSE(SdMedia::mkdir("/private"));
  TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(&card,1,nullptr));
  SdMedia::stage = SdMedia::Idle;
  TEST_ASSERT_TRUE(SdMedia::remove("/keep"));
  TEST_ASSERT_TRUE(SdMedia::mkdir("/private"));
  Boot::begin(Boot::Software,"test");
  Lab::setRtcInjected(false);
  TEST_ASSERT_EQUAL(200,command("sdro","on","1"));
  refusedUpdates();
  for(int i=0; i<3; ++i){
    TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(&card,1,nullptr));
    TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(&card,1,nullptr,2));
    TEST_ASSERT_EQUAL(0,sectors);
    Boot::begin(Boot::Software,"test");
    TEST_ASSERT_TRUE(Xfer::boot());
    TEST_ASSERT_TRUE(Lab::readOnly());
  }
  TEST_ASSERT_EQUAL(200,command("sdro","on","0"));
  TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(&card,1,nullptr));
  TEST_ASSERT_FALSE(SdMedia::probeWrite());
  TEST_ASSERT_FALSE(SdMedia::probeWrite());
  TEST_ASSERT_TRUE(SdMedia::probeWrite());
  SdMedia::mounted(0,25);
  TEST_ASSERT_TRUE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(&card,1,nullptr));
  TEST_ASSERT_TRUE(__wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(&card,1,nullptr,2));
  TEST_ASSERT_EQUAL(3,sectors);
  TEST_ASSERT_EQUAL(200,command("sdro","on","1"));
  --RTC_USER_MEM[91]; // intervening non-lab boot: lab checkpoint no longer matches ledger
  Boot::begin(Boot::Software,"test");
  TEST_ASSERT_FALSE(Lab::readOnly());
  Lab::setReadOnly(true);
  ++__crc_val; // different image, same git build ID
  Boot::begin(Boot::Software,"test");
  TEST_ASSERT_FALSE(Lab::readOnly());
  TEST_ASSERT_TRUE(Lab::rtcInjected());
  Boot::begin(Boot::Software,"test");
  refusedUpdates();
  server.reset();
  handleStatus();
  TEST_ASSERT_TRUE(server.content.find("\"lab_rtc_injected\":true") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("\"lab_uploaders_suppressed\":true") != std::string::npos);
  server.reqHeaders["X-IotaWatt-Update"] = "1";
  Lab::setRtcInjected(false);
  TEST_ASSERT_EQUAL(localUpdateOK,localUpdateCheck());
  Lab::setReadOnly(true);
  Boot::begin(Boot::PowerOn,"test");
  TEST_ASSERT_FALSE(Lab::readOnly());
  TEST_ASSERT_TRUE(Lab::rtcInjected());
  // With the lab fault off, the shared production wrappers must still
  // reject a changed CID and never call either real write entry point.
  card.replaceCard();
  TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(&card,1,nullptr,2));
  TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(&card,1,nullptr));
  TEST_ASSERT_EQUAL(3,sectors);
  server.reset();
  handleStatus();
  TEST_ASSERT_TRUE(server.content.find("\"sd_ok\":false") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("\"sd_quiesced\":true") != std::string::npos);
  hasSD = true;
  SdMedia::phase = SdMedia::Ready; // next test starts with the byte store
}

static void drainProbe(){
  TEST_ASSERT_EQUAL(1,hostServices.size());
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(0,sb->service(sb));
  delete sb;
  hostServices.clear();
}

static void test_dns_override(){
  Boot::begin(Boot::PowerOn,"test");
  Lab::setRtcInjected(false);
  TEST_ASSERT_TRUE(Xfer::boot());
  TEST_ASSERT_EQUAL(0,Current_log.begin(LIVE_CURRENT));
  IotaLogRecord firstRecord; firstRecord.UNIXtime = hostUTC;
  TEST_ASSERT_EQUAL(0,Current_log.write(&firstRecord));
  const ip_addr_t first{192,0,2,11}, second{192,0,2,22}, target{192,0,2,53}, empty{};
  servers[0] = first; servers[1] = second;
  auto arm = [](const char* minutes=nullptr){ return command("dnsset","ip","192.0.2.53",true,minutes); };
  adminH1 = nullptr;
  TEST_ASSERT_EQUAL(423,arm());
  adminH1 = login;
  hostAuthResult = false;
  TEST_ASSERT_EQUAL(401,arm());
  hostAuthResult = true;
  TEST_ASSERT_EQUAL(428,command("dnsset","ip","192.0.2.53",false));
  WiFi.connected = false;
  TEST_ASSERT_EQUAL(409,arm());
  WiFi.connected = true;
  TEST_ASSERT_EQUAL(409,command("dnsset","ip","192.0.2.22"));
  for(auto bad : {"0", "61", "1x", "", "4294967297"}) TEST_ASSERT_EQUAL(400,arm(bad));
  for(auto bad : {"0.0.0.0", "256.2.3.4", "1.2.3", "1..2.3", "1.2.3.4."})
    TEST_ASSERT_EQUAL(400,command("dnsset","ip",bad));
  TEST_ASSERT_TRUE(ip_addr_cmp(&first,&servers[0])); TEST_ASSERT_TRUE(ip_addr_cmp(&second,&servers[1]));
  TEST_ASSERT_TRUE(hostServices.empty());
  hostMillis = UINT32_MAX - 500;
  TEST_ASSERT_EQUAL(200,arm());
  refusedUpdates();
  TEST_ASSERT_EQUAL(409,command("sdro","on","1"));
  TEST_ASSERT_EQUAL(409,arm("60"));
  TEST_ASSERT_EQUAL(428,command("dnsrestore",nullptr,nullptr,false));
  server.reset(); handleStatus();
  TEST_ASSERT_TRUE(server.content.find("\"lab_dns_override\":true") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("\"lab_dns_remaining_s\":1800") != std::string::npos);
  TEST_ASSERT_TRUE(ip_addr_cmp(&target,&servers[0])); TEST_ASSERT_TRUE(ip_addr_cmp(&target,&servers[1]));
  hostHttpReplies.push_back({0,""});
  auto sb = hostServices.back();
  for(int i=0;i<5 && hostHttpLog.empty();++i) sb->service(sb);
  TEST_ASSERT_EQUAL(1,hostHttpLog.size());
  TEST_ASSERT_TRUE(hostHttpLog.back().url.find(".invalid:8086/query") != std::string::npos);
  Current_log.end();
  TEST_ASSERT_EQUAL(1,hostHttpHeld);
  servers[1] = first; // DHCP replaced the secondary during a pending lookup
  hostMillis += 1799999;
  TEST_ASSERT_EQUAL(1,Lab::dnsPoll());
  TEST_ASSERT_TRUE(ip_addr_cmp(&target,&servers[1]));
  server.reset(); handleStatus();
  TEST_ASSERT_TRUE(server.content.find("\"lab_dns_interrupted\":true") != std::string::npos);
  ++hostMillis;
  TEST_ASSERT_EQUAL(0,Lab::dnsPoll()); // no HTTP client to trigger expiry
  TEST_ASSERT_TRUE(ip_addr_cmp(&first,&servers[0])); TEST_ASSERT_TRUE(ip_addr_cmp(&second,&servers[1]));
  TEST_ASSERT_EQUAL(0,hostHttpHeld);
  drainProbe();
  servers[1] = empty;
  TEST_ASSERT_EQUAL(200,arm("60"));
  TEST_ASSERT_EQUAL(3600,Lab::dnsPoll());
  TEST_ASSERT_EQUAL(200,command("dnsrestore"));
  TEST_ASSERT_TRUE(ip_addr_cmp(&first,&servers[0])); TEST_ASSERT_TRUE(ip_addr_cmp(&empty,&servers[1]));
  drainProbe();
  TEST_ASSERT_EQUAL(200,arm());
  // Discard the host scheduler as the device does on reboot, without restoring DNS.
  Lab::probe->end();
  drainProbe();
  Boot::begin(Boot::Software,"test");
  servers[0] = second; servers[1] = first; // new boot's DHCP, not the previous snapshot
  TEST_ASSERT_EQUAL(0,Lab::dnsPoll());
  TEST_ASSERT_EQUAL(200,command("dnsrestore"));
  TEST_ASSERT_TRUE(ip_addr_cmp(&second,&servers[0])); TEST_ASSERT_TRUE(ip_addr_cmp(&first,&servers[1]));
  server.reset(); handleStatus();
  TEST_ASSERT_TRUE(server.content.find("\"lab_dns_override\":false") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("lab_dns_remaining_s") == std::string::npos);
}

// The lab image uses the same private Selector and Publish as production.
static const uint8_t sdRatesMHz[] = {25,8,4};
static bool mountSDAt(uint8_t,bool){ return SdMedia::begin(); }
static void detachSDUsers(bool){
  for(auto b : hostServices){ TEST_ASSERT_EQUAL(T_datalog,b->taskID); delete b; }
  hostServices.clear();
}
static void resumeSDUsers(bool){}
void authRetryAfterMount(bool){}
void authPublishLegacy(){}
static bool loadConfig(bool){ return true; }
void publishConfigFallback(bool){}
void reportFlashFallback(bool){}
#include "sdRecovery.h"
static void recoverStep(){ SdRecovery::dispatch(nullptr); }

static void test_lab_replacement(){
  HostSdCard card;
  SD.reset();
  SDFS.onBegin = [](SDFSConfig){
    hostCard->sectorGuard = nullptr; // model drops hostCard during partition init
    return static_cast<HostSdCard*>(hostCard)->remount();
  };
  SdMedia::phase = SdMedia::Offline;
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SdMedia::mounted(0,25);
  TEST_ASSERT_TRUE(Xfer::boot() && Lab::scratch);
  card.replaceCard();
  TEST_ASSERT_FALSE(SdMedia::check(&card));
  for(int i=0; i<10 && SdMedia::stage != SdMedia::Publish; ++i) SdRecovery::dispatch(nullptr);
  TEST_ASSERT_EQUAL(SdMedia::Publish,SdMedia::stage);
  TEST_ASSERT_FALSE(Lab::scratch || SD.exists(LAB_DIR));
  SdRecovery::dispatch(nullptr);
  TEST_ASSERT_TRUE(hasSD && Lab::scratch && SD.exists(LAB_DIR));
  SDFS.onBegin = nullptr;
}

// Exercise the Files path with the real synchronized writer and HA router.
// The rig's scratch tree is protected; model a product mount at the ordinary paths.
static void test_history_download_and_latest(){
  HostSdCard card;
  SdMedia::phase = SdMedia::Offline;
  SDFS.onBegin = [](SDFSConfig){ return true; };
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SDFS.onBegin = nullptr;
  SdMedia::mounted(0,25);
  TEST_ASSERT_EQUAL(0,Current_log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL(0,History_log.begin(IOTA_HISTORY_LOG_PATH));
  hostLocalTime = hostUTC = 1795560000;
  IotaLogRecord r;
  synchronized = true;
  for(int i=1371; i>=0; --i){
    r.UNIXtime = hostUTC - i*60;
    r.logHours = (1371-i)/60.;
    r.accum1[0] = r.logHours * 120;
    r.accum1[1] = r.logHours * 900;
    logtoHistory(&r);
  }
  TEST_ASSERT_TRUE(synchronized && History_log.isOpen());
  TEST_ASSERT_EQUAL(hostUTC,History_log.lastKey());
  for(int i=10; i>=0; --i){
    r.UNIXtime = hostUTC - i*5;
    r.logHours = (1371*60-i*5)/3600.;
    r.accum1[0] = r.logHours * 120;
    r.accum1[1] = r.logHours * 900;
    TEST_ASSERT_EQUAL(0,Current_log.write(&r));
  }
  TEST_ASSERT_TRUE(card.dirty()); // one unrelated half-sector to evict at open
  const auto before = card.counts;
  const unsigned cid = card.cidReads;
  server.reset(); webGuard = {};
  server._uri = IOTA_HISTORY_LOG_PATH;
  server.argv = {{"download","true"}};
  server.client().ackMs = 70; // below the 10 s budget at 2920 bytes per flight
  const uint32_t start = millis();
  SdMedia::startVisit();
  handleRequest();
  TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
  printf("History: %zu bytes in %u simulated ms, %u network writes, %u CID, %u SD writes\n",
         server.content.size(), millis()-start, server.client().writes, card.cidReads-cid,
         card.counts.total()-before.total());
  TEST_ASSERT_EQUAL(351232,server.contentLength);
  TEST_ASSERT_EQUAL(server.contentLength,server.content.size());
  TEST_ASSERT_FALSE(server.client().stopped);
  TEST_ASSERT_LESS_THAN(10000, millis()-start);
  std::string expected(server.contentLength, 0);
  SD.data(IOTA_HISTORY_LOG_PATH)->readAt(0,(uint8_t*)expected.data(),expected.size());
  TEST_ASSERT_TRUE(server.content == expected);
  TEST_ASSERT_EQUAL(1,card.counts.total()-before.total());
  TEST_ASSERT_EQUAL(2,card.cidReads-cid);
  TEST_ASSERT_TRUE(History_log.isOpen());

  IotaInputChannel voltage(0), power(1);
  IotaInputChannel* channels[] = {&voltage,&power};
  inputChannel = channels; maxInputs = 2;
  voltage.active(true); voltage._type = channelTypeVoltage; voltage._name = charstar("Voltage");
  voltage._vmult = 1;
  power.active(true); power._type = channelTypePower; power._name = charstar("CT1");
  server.reset(); server._uri = "/query";
  server.argv = {{"select","[Voltage.volts,CT1.watts]"},{"begin","s-30s"},{"end","s"},{"group","30s"}};
  const auto after = card.counts;
  SdMedia::startVisit();
  handleRequest();
  TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
  TEST_ASSERT_EQUAL_STRING("[[120,900]]",server.content.c_str());
  TEST_ASSERT_EQUAL(1,server.client().writes);
  TEST_ASSERT_EQUAL(2,card.counts.reads-after.reads);
  TEST_ASSERT_EQUAL(3,card.cidReads-cid);
  TEST_ASSERT_EQUAL(after.total(),card.counts.total());
  Current_log.end(); History_log.end(); synchronized = false;
  inputChannel = nullptr; maxInputs = 0; voltage.reset(); power.reset();
}

// Independently restored logs can have increasing hours but unrelated Wh.
static void test_query_separate_logs(){
  HostSdCard card;
  SdMedia::phase = SdMedia::Offline;
  SDFS.onBegin = [](SDFSConfig){ return true; };
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SDFS.onBegin = nullptr;
  SdMedia::mounted(0,25);
  IotaInputChannel power(0);
  IotaInputChannel* channels[] = {&power};
  inputChannel = channels; maxInputs = 1;
  power.active(true); power._type = channelTypePower; power._name = charstar("Main");
  TEST_ASSERT_EQUAL(0,History_log.begin("/old.log"));
  TEST_ASSERT_EQUAL(0,Current_log.begin("/new.log"));
  IotaLogRecord r;
  r.UNIXtime = 1767006000;
  TEST_ASSERT_EQUAL(0,History_log.write(&r));
  r.UNIXtime += 3600; r.logHours = 1; r.accum1[0] = 100;
  TEST_ASSERT_EQUAL(0,History_log.write(&r));
  const uint32_t first = r.UNIXtime + 3*86400 + 5; // five seconds past noon
  for(unsigned t : {0u,5u,55u,595u,3600u}){
    r.UNIXtime = first + t; r.logHours = 1 + t/3600.; r.accum1[0] = 5100 + t/4.;
    TEST_ASSERT_EQUAL(0,Current_log.write(&r));
  }
  hostLocalTime = hostUTC = r.UNIXtime;
  auto query = [](const char* begin, const char* end, const char* group, const char* missing,
                  const char* expected, const char* select = "[Main.wh]"){
    server.reset(); webGuard = {}; server._uri = "/query";
    server.argv = {{"select",select},{"begin",begin},{"end",end},{"group",group},
                   {"header","yes"},{"coverage","yes"},{"missing",missing}};
    handleRequest();
    TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
    TEST_ASSERT_TRUE(server.client().finalChunk);
    TEST_ASSERT_TRUE_MESSAGE(server.content.find(expected) != std::string::npos,server.content.c_str());
  };
  query("d","s","all","zero", R"("data":[[900]],"measuredSeconds":3600})");
  query("1767009600","s","all","zero", R"("data":[[null]],"measuredSeconds":null})");
  query("1767006000","1767010080","all","zero", R"("data":[[null]],"measuredSeconds":null})");
  query("d","s","1d","zero", R"("data":[[null]]})");
  // Only the wholly empty groups can disappear. Keep the two partial rows at their own times.
  query("1767009000","1767269400","auto","skip", R"("data":[[1767009000,null],[1767268200,null]]})",
        "[time.utc.unix,Main.wh]");

  // The integration log still has the morning's 900 W. Its delta must
  // start with Current, not the requested midnight printed after it.
  IotaLog saved(32,5,366,32);
  TEST_ASSERT_EQUAL(0,saved.begin(LAB_DIR "/integrations/Grid.log"));
  IotaLogRecord sum;
  for(int t : {-43205,-25,0,5,55,3600}){
    sum.UNIXtime = first + t;
    sum.logHours = (43205 + t)/4.; // sumPositive in an integration record
    TEST_ASSERT_EQUAL(0,saved.write(&sum));
  }
  TEST_ASSERT_EQUAL(0,saved.end());
  JsonDocument cfg;
  deserializeJson(cfg, R"([{"name":"Grid","units":"Wh","script":"@0"}])");
  ScriptSet grid(cfg.as<JsonArray>());
  auto* previous = integrations;
  integrations = &grid;
  integrator in;
  grid.first()->setParm(&in);
  TEST_ASSERT_TRUE(in.config(grid.first()));
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1,sb->service(sb));
  TEST_ASSERT_EQUAL(0,sb->service(sb));
  delete sb; hostServices.pop_back();
  deserializeJson(cfg, R"([{"name":"Import","units":"Watts","script":"!+Grid"}])");
  ScriptSet imports(cfg.as<JsonArray>());
  auto* priorOutputs = outputs;
  outputs = &imports;
  const char* columns = "[Import.wh.d2,Import.watts,time.utc.unix]";
  query("d","s","all","null", R"("data":[[900,900,1767225600]],"measuredSeconds":3600})", columns);
  query("1767268780","1767268810","all","zero", R"("data":[[1.25,900,1767268780]],"measuredSeconds":5})", columns);
  query("1767268740","1767268860","1m","skip", R"("data":[[null,null,1767268800]]})", columns);
  outputs = priorOutputs;
  integrations = previous;
  Current_log.end(); History_log.end();
  inputChannel = nullptr; maxInputs = 0; power.reset();
}

int main(){
  setenv("TZ","UTC",1); tzset(); // match device calendar arithmetic
  UNITY_BEGIN();
  RUN_TEST(test_scratch);
  RUN_TEST(test_interlocks);
  RUN_TEST(test_stall);
  RUN_TEST(test_no_transfer);
  RUN_TEST(test_sector_rejection);
  RUN_TEST(test_dns_override);
  RUN_TEST(test_lab_replacement);
  RUN_TEST(test_history_download_and_latest);
  RUN_TEST(test_query_separate_logs);
  return UNITY_END();
}
