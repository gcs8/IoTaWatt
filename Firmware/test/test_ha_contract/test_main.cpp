// Record the real routes, including CSVquery, SD file serving and Digest challenges.
#include <unity.h>
#include <fstream>
#define CORE_3_0                             // core 3 router; call handleRequest directly, not via the hook
#define IOTAWATT_HOST_WEB                     // CSVquery uses the web stand-ins (one fake server)
#include "host_auth_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "jsonSplit.cpp"                       // JsonSummary: the config+1 upload reads the device name
#include "xurl.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "CSVquery.cpp"
#include "webGuard.cpp"
#include "auth.cpp"
static bool headNoRAM;
static void* headRealloc(void* p, size_t n){ return headNoRAM ? nullptr : realloc(p,n); }
#define realloc headRealloc
#include "httpInput.h"
#undef realloc
#include "webServer.cpp"
#include "messageFile.h"
#include "webui.cpp"

void setUp() {}
void tearDown() {
  delete[] adminH1;
  adminH1 = nullptr;
  ESP.maxBlock = UINT32_MAX;
}
static std::ofstream capture;

static void get(std::string url, int expected = 200, unsigned heap = 40000){
  server.reset();
  // A short uploader dip *between* requests must not start a 503 hold.
  ESP.freeHeap = 5000;
  hostMillis += 1000;
  Boot::dispatched();
  ESP.freeHeap = heap;
  auto split = url.find('?');
  server._uri = url.substr(0, split).c_str();
  while(split != std::string::npos){
    auto eq = url.find('=', split + 1);
    auto next = url.find('&', eq);
    server.argv[url.substr(split + 1, eq - split - 1)] = url.substr(eq + 1, next - eq - 1);
    split = next;
  }
  handleRequest();
  TEST_ASSERT_EQUAL_MESSAGE(1, server.responses.size(), url.c_str());
  const auto& r = server.responses.front();
  TEST_ASSERT_EQUAL_MESSAGE(expected, r.code, url.c_str());
  const auto& body = !r.body.empty() ? r.body : !server.content.empty() ? server.content : server.client().written;
  TEST_ASSERT_FALSE_MESSAGE(body.empty(), url.c_str());
  if(server.client().headerDone) TEST_ASSERT_TRUE(server.client().finalChunk);
  if(capture.is_open()){
    JsonDocument row;
    row["url"] = url;
    row["status"] = r.code;
    row["type"] = r.type;
    row["challenge"] = server.sentHeaders["WWW-Authenticate"];
    if(url == "/config.txt" && expected == 200)
      row["hash"] = server.sentHeaders["X-configSHA256"];
    row["body"] = body;
    serializeJson(row, capture);
    capture << '\n';
  }
}

// Record the real challenge, then the payload independently. The loopback
// replay validates the client's Digest response before serving the payload.
static void digestGet(const std::string& url, unsigned heap = 40000){
  adminH1 = new uint8_t[16]{};
  get(url, 401, heap);
  delete[] adminH1;
  adminH1 = nullptr;
  get(url, 200, heap);
}

static void record_poll(){
  static IotaInputChannel* channels[2];
  inputChannel = channels;
  maxInputs = 2;
  for(int i = 0; i < 2; ++i){
    channels[i] = new IotaInputChannel(i);
    channels[i]->_vmult = 1;
    channels[i]->_type = i ? channelTypePower : channelTypeVoltage;
    channels[i]->_name = charstar(i ? "Main" : "Volts");
    channels[i]->active(true);
  }
  const char config[] = R"({"device":{"name":"IotaWatt"},"outputs":[{"name":"Double","units":"Watts","script":"@1+@1"}]})";
  auto file = SD.create(IOTA_CONFIG_PATH);
  file->size = sizeof(config)-1;
  file->writeAt(0, (const uint8_t*)config, file->size);
  ConfigFile active;
  TEST_ASSERT_TRUE(active.open(configSource()));
  memcpy(configSHA256, active.hash, sizeof configSHA256);
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, config));
  delete outputs;
  outputs = new ScriptSet(doc["outputs"].as<JsonArray>());
  integrations = new ScriptSet();
  Current_log.begin(IOTA_CURRENT_LOG_PATH);
  constexpr uint32_t start = 1795388400; // 2026-11-22 23:00 UTC
  IotaLogRecord r;
  for(unsigned sec = 0; sec <= 3630; sec += 5){
    r.UNIXtime = start + sec;
    r.logHours = sec / 3600.0;
    r.accum1[0] = 120 * r.logHours;
    r.accum1[1] = r.accum2[1] = 600 * r.logHours;
    TEST_ASSERT_EQUAL(0, Current_log.write(&r));
  }
  hostUTC = hostLocalTime = start + 3570;
  wifiConnectTime = start;
  channels[1]->_lastPhase = 0;
  statRecord.accum1[0] = 120;
  statRecord.accum2[0] = 60;
  statRecord.accum1[1] = statRecord.accum2[1] = 600;
  Boot::begin(Boot::PowerOn, "test");
  digestGet("/config.txt");
  // connect() and initial discovery each ask for Wi-Fi status.
  digestGet("/status?wifi=yes");
  digestGet("/status?wifi=yes");
  digestGet("/status?datalogs=yes");
  const std::string wh = "/query?select=[time.iso,Main.wh.d3,Double.wh.d3]&begin=";
  const std::string current = "/query?select=[Volts.volts,Main.watts,Double.watts]";
  auto poll = [&](unsigned offset){
    hostUTC = hostLocalTime = start + offset;
    digestGet("/status?inputs=yes&outputs=yes");
    digestGet("/query?show=series");
    digestGet(current + "&begin=s-30s&end=s&group=30s");
    digestGet("/query?select=[time.iso,Main.wh,Double.wh]&begin=d&end=s&group=all");
    digestGet(wh + "1795388400&end=s&group=all");
  };
  for(int day = 0; day < 2; ++day){
    poll(3570 + day * 60);
    digestGet(wh + (day ? "2026-11-22T23:59:30Z&end=2026-11-23T00:00:30Z" :
                          "2026-11-22T23:59:00Z&end=2026-11-22T23:59:30Z") + "&group=all");
  }
  for(auto policy : {"zero", "skip"})
    digestGet(current + "&begin=1795388370&end=1795388430&group=30s&missing=" + policy);

  // A capped unit must still challenge and answer a stats-only poll.
  for(int i = 0; i < 3; ++i){
    Boot::restart(Boot::Heap);
    Boot::begin(Boot::Software, "test");
  }
  digestGet("/status?stats=yes", 5000);
  TEST_ASSERT_EQUAL_STRING(R"({"stats":{"pressure_degraded":1}})", server.responses.at(0).body.c_str());

  // Keep the historical wire capture byte-identical. HA omits per-period
  // sensors and polls twice as often, including the zero-length daily range.
  if(capture.is_open()){
    capture.close();
    capture.open(std::string(getenv("IOTA_HA_CAPTURE")) + ".cadence");
  }
  Boot::begin(Boot::PowerOn,"test");
  digestGet("/status?wifi=yes");
  digestGet("/status?datalogs=yes");
  for(auto offset : {3570,3600,3630}) poll(offset);
}

// Outside the capture: exercise both sides of the admission boundary
// without adding synthetic controls to the HA wire contract.
static void test_pressure_status_login(){
  for(bool capped : {false, true}){
    Boot::begin(Boot::PowerOn, "test");
    if(capped) for(int i = 0; i < 3; ++i){
      Boot::restart(Boot::Heap);
      Boot::begin(Boot::Software, "test");
    }
    adminH1 = new uint8_t[16]{};
    for(auto url : {"/status", "/status?stats=yes"}){
      get(url, 401, 5000);
      TEST_ASSERT_TRUE(server.sentHeaders.count("WWW-Authenticate"));
    }
    delete[] adminH1;
    adminH1 = nullptr;
    get("/status?stats=yes", capped ? 200 : 503, 5000);
    if(capped) TEST_ASSERT_EQUAL_STRING(R"({"stats":{"pressure_degraded":1}})", server.responses.at(0).body.c_str());
    get("/status?inputs=yes&outputs=yes", 503, 5000);
  }
}

// Only a card with a History that was set aside adds the field (#165).
static void test_history_damaged_status(){
  Boot::begin(Boot::PowerOn, "test");
  for(uint32_t when : {0u, 1797037215u}){
    IotaLog::damagedHistory = when;
    get("/status?stats=yes");
    JsonDocument doc;
    const auto& body = server.responses.at(0).body;
    TEST_ASSERT_FALSE(deserializeJson(doc, body.empty() ? server.content : body));
    TEST_ASSERT_EQUAL(when != 0, !doc["stats"]["history_damaged"].isNull());
    TEST_ASSERT_EQUAL_UINT32(when, doc["stats"]["history_damaged"] | 0u);
  }
  IotaLog::damagedHistory = 0;
}

static void test_capped_status_budget(){
  Boot::begin(Boot::PowerOn, "test");
  for(int i = 0; i < 3; ++i){
    Boot::restart(Boot::Fragmentation);
    Boot::begin(Boot::Software, "test");
  }
  get("/status?stats=yes");
  {
    JsonDocument doc;
    const auto& body = server.responses.at(0).body;
    TEST_ASSERT_FALSE(deserializeJson(doc, body.empty() ? server.content : body));
    TEST_ASSERT_TRUE(doc["stats"]["build"] == "test");
    TEST_ASSERT_TRUE(doc["stats"]["pressure_degraded"] == 2);
  }
  ESP.maxBlock = 1024;
  digestGet("/status?stats=yes", 4096);
  TEST_ASSERT_EQUAL_STRING(R"({"stats":{"pressure_degraded":2}})", server.responses.at(0).body.c_str());
  hostLog.clear();
  get("/status?stats=yes", 503, 4095);
  TEST_ASSERT_TRUE(hostLog.empty()); // no extra logging work below the absolute floor
  TEST_ASSERT_TRUE(server.sentHeaders["Retry-After"] == "5");
  ESP.maxBlock = 1023;
  adminH1 = new uint8_t[16]{};
  get("/status", 503, 5000);
  TEST_ASSERT_FALSE(server.sentHeaders.count("WWW-Authenticate"));
}

// Same real router and Digest implementation, outside the HA capture.
static void test_metrics_token(){
  SD.reset(); hostFlashReset(); hostLog.clear();
  metricsAccess() = MetricsAccess::User;
  ESP.freeHeap = 40000;
  ESP.randomFill = [](uint8_t* dest,size_t n){ memset(dest,ESP.randomCalls,n); return dest; };
  auto edit = [](const char* json){
    server.reset(); server.argv["plain"] = base64encode((const uint8_t*)json,strlen(json)).c_str();
    handlePasswords();
  };
  auto request = [](const char* path,const std::string& token,HTTPMethod method = HTTP_GET){
    webGuard = {}; server.reset(); server._uri = path; server._method = method;
    server.reqHeaders["Authorization"] = "Bearer " + token;
    handleRequest();
    return server.responses.at(0).code;
  };
  edit(R"({"newadmin":"fixture","newuser":"reader","metricsToken":"generate"})");
  auto first = server.responses.at(0).body;
  TEST_ASSERT_EQUAL(32,first.size());
  TEST_ASSERT_TRUE(server.sentHeaders["Cache-Control"] == "no-store");
  authLoadPwds();
  TEST_ASSERT_EQUAL(200,request("/metrics",first));
  TEST_ASSERT_EQUAL(401,request("/metrics",std::string(32,'f')));
  TEST_ASSERT_EQUAL(401,request("/metrics",first,HTTP_POST));
  for(auto& route : webRoutes) if(route.fn != handleMetrics)
    TEST_ASSERT_EQUAL(401,request(route.uri,first,route.method));
  TEST_ASSERT_EQUAL(401,request("/config.txt",first));
  edit(R"({"oldadmin":"fixture","metricsToken":"rotate"})");
  auto second = server.responses.at(0).body;
  TEST_ASSERT_EQUAL(32,second.size());
  TEST_ASSERT_TRUE(second != first);
  hasSD = false; authNoCard();
  TEST_ASSERT_EQUAL(401,request("/metrics",first));
  TEST_ASSERT_EQUAL(200,request("/metrics",second));
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_ok 0") != std::string::npos);
  hasSD = true;
  edit(R"({"oldadmin":"fixture","readMode":"invalid"})");
  TEST_ASSERT_EQUAL(400,server.responses.at(0).code);
  hostFlashFailWrite = AuthMirror::B + sizeof(Settings::Header);
  edit(R"({"oldadmin":"fixture","readMode":"open","metricsToken":"clear"})");
  hostFlashFailWrite = 0;
  TEST_ASSERT_EQUAL(400,server.responses.at(0).code);
  TEST_ASSERT_EQUAL(401,request("/status",""));
  TEST_ASSERT_EQUAL(200,request("/metrics",second));
  edit(R"({"oldadmin":"fixture","readMode":"open"})");
  TEST_ASSERT_NOT_NULL(userH1);
  hasSD = false; authNoCard();
  TEST_ASSERT_EQUAL(200,request("/status",""));
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc,server.content));
  TEST_ASSERT_TRUE(doc["passwords"].isNull());
  TEST_ASSERT_EQUAL(401,request("/auth",second,HTTP_POST));
  String data;
  TEST_ASSERT_TRUE(AuthMirror::Pair().read(data));
  TEST_ASSERT_TRUE(data.indexOf(second.c_str()) < 0);
  for(auto& line : hostLog) TEST_ASSERT_TRUE(line.find(second) == std::string::npos);
  hasSD = true;
  edit(R"({"oldadmin":"fixture","readMode":"login","metricsToken":"clear"})");
  authNoCard();
  TEST_ASSERT_EQUAL(401,request("/metrics",second));
  ESP.randomFill = nullptr;
}

#ifdef IOTA_CORE_TEST
#include "httpCore.h"
#endif

int main(){
  setenv("TZ", "UTC", 1);
  tzset();
  UNITY_BEGIN();
  if(auto path = getenv("IOTA_HA_CAPTURE")){
    capture.exceptions(std::ios::badbit | std::ios::failbit);
    capture.open(path);
  }
  RUN_TEST(record_poll);
  if(capture.is_open()) capture.close();
  RUN_TEST(test_pressure_status_login);
  RUN_TEST(test_history_damaged_status);
  RUN_TEST(test_capped_status_budget);
#ifdef IOTA_CORE_TEST
  RUN_TEST(test_split_poll);
  RUN_TEST(test_late_request_beside_another);
  RUN_TEST(test_absolute_header_wait);
  RUN_TEST(test_head_memory);
  RUN_TEST(test_body_deadline);
  RUN_TEST(test_head_grammar);
  RUN_TEST(test_form_framing);
  RUN_TEST(test_argument_budget);
  RUN_TEST(test_core_uploads);
  RUN_TEST(test_core_remove);
  RUN_TEST(test_encoded_names);
  RUN_TEST(test_login_before_the_card);
  RUN_TEST(test_head_requests);
  RUN_TEST(test_password_needs_a_usable_name);
  RUN_TEST(test_edit_handover);
  RUN_TEST(test_edit_cancelled_at_handover);
  RUN_TEST(test_theme_cookie);
  RUN_TEST(test_other_headers);
  RUN_TEST(test_cross_site);
  RUN_TEST(test_browser_confirms);
  RUN_TEST(test_confirm_closes_once);
  RUN_TEST(test_check_sees_whole_head);
#endif
  RUN_TEST(test_metrics_token);
  return UNITY_END();
}
