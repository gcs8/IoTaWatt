// One boot with a sealed import. Exercise the real selector, logger and command router.
#define IOTAWATT_XFER
#define IOTAWATT_LAB
#define IOTAWATT_HOST_HISTORY
#define CORE_3_0
#define IOTAWATT_HOST_WEB
#include <unity.h>
#include "host_web_deps.h"
#include "host_datalog_deps.h"
#include "host_sdfat.h"
#include "IotaLog.cpp"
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
#include "webGuard.cpp"
#include "webServer.cpp"
#include "webui.cpp"
#include "historyLog.cpp"

void authRequestReset(){}
String authChallenge(){ return "challenge"; }
bool auth(authLevel level){ return level == authAdmin && hostAuthResult; }
uint32_t __crc_val = 42;
void setUp(){}
void tearDown(){}

static uint8_t login[16]{};
static int command(const char* action, const char* key=nullptr, const char* value=nullptr, bool confirm=true);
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
  TEST_ASSERT_TRUE(Xfer::boot() && Xfer::imported);
  serviceBlock sb;
  integrations = new ScriptSet();
  maxInputs = 0;
  hostUTC = 2087942400;
  for(int i=0; i<20; ++i){
    dataLog(&sb);
    hostMillis += 5000;
    hostUTC += 5;
  }
  historyLog(&sb);
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  adminH1 = login;
  const auto before = Current_log.durableKey();
  for(const char* on : {"1", "0"}){
    TEST_ASSERT_EQUAL(200,command("sdro","on",on));
    card.readOnly = Lab::readOnly(); // apply the wrapper decision at the model's sector boundary
    for(int i=0; i<8; ++i){
      dataLog(&sb);
      hostMillis += 5000;
      hostUTC += 5;
    }
    if(*on == '1'){
      TEST_ASSERT_TRUE(card.counts.rejected && Boot::progress.logPending);
      TEST_ASSERT_EQUAL_UINT32(before,Current_log.durableKey());
    }
  }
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
}

// Stand in only for the physical sector writes and time service (real
// PCF8523 and NTP paths in test_ntp). Count attempts past the wrappers.
static unsigned sectors, rtcCalls;
extern "C" bool __real__ZN16DedicatedSpiCard11writeSectorEjPKh(void*,uint32_t,const uint8_t*){
  ++sectors; return true;
}
extern "C" bool __real__ZN16DedicatedSpiCard12writeSectorsEjPKhj(void*,uint32_t,const uint8_t*,uint32_t n){
  sectors += n; return true;
}
int Lab::writeRTC(bool restore, uint32_t epoch){
  ++rtcCalls;
  return restore || epoch == 2087942400 ? 200 : 400;
}
static int command(const char* action, const char* key, const char* value, bool confirm){
  server.reset(); webGuard = {};
  server._uri = "/command";
  server.argv["lab"] = action;
  if(key) server.argv[key] = value;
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
  TEST_ASSERT_EQUAL(409,command("rtcrestore"));
  SD.reset();
  TEST_ASSERT_TRUE(Xfer::boot());
  adminH1 = nullptr;
  TEST_ASSERT_EQUAL(403,command("sdro","on","1"));
  adminH1 = login;
  hostAuthResult = false;
  TEST_ASSERT_EQUAL(401,command("rtcrestore"));
  hostAuthResult = true;
  TEST_ASSERT_EQUAL(403,command("sdro","on","1",false));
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
  adminH1 = login;
  TEST_ASSERT_TRUE(Xfer::boot());
  Boot::begin(Boot::Software,"test");
  Lab::setRtcInjected(false);
  TEST_ASSERT_EQUAL(200,command("sdro","on","1"));
  refusedUpdates();
  for(int i=0; i<3; ++i){
    TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(nullptr,1,nullptr));
    TEST_ASSERT_FALSE(__wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(nullptr,1,nullptr,2));
    TEST_ASSERT_EQUAL(0,sectors);
    Boot::begin(Boot::Software,"test");
    TEST_ASSERT_TRUE(Xfer::boot());
    TEST_ASSERT_TRUE(Lab::readOnly());
  }
  TEST_ASSERT_EQUAL(200,command("sdro","on","0"));
  TEST_ASSERT_TRUE(__wrap__ZN16DedicatedSpiCard11writeSectorEjPKh(nullptr,1,nullptr));
  TEST_ASSERT_TRUE(__wrap__ZN16DedicatedSpiCard12writeSectorsEjPKhj(nullptr,1,nullptr,2));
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
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_scratch);
  RUN_TEST(test_interlocks);
  RUN_TEST(test_no_transfer);
  RUN_TEST(test_sector_rejection);
  return UNITY_END();
}
