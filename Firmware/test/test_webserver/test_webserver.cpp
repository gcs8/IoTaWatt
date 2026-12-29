// Web server handlers (webServer.cpp) against a fake ESP8266WebServer that records every
// response: /status, /vcal, /command, passwords, feed list, directory listing and /query.
#if F_CPU == 80000000L
#define IOTAWATT_XFER
#endif
#include <unity.h>
#include <new>

static int failQueryAlloc = 0;
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  if(failQueryAlloc && !--failQueryAlloc) return nullptr;
  return ::operator new(n);
}
static size_t hostFailNothrowArraySize = 0;
static unsigned hostFailedNothrowArrays = 0;
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  if(hostFailNothrowArraySize && n == hostFailNothrowArraySize){
    ++hostFailedNothrowArrays;
    return nullptr;
  }
  return malloc(n ? n : 1);
}
void* operator new[](size_t n){ void* p = malloc(n ? n : 1); if(!p) throw std::bad_alloc(); return p; }
void  operator delete[](void* p) noexcept { free(p); }
void  operator delete[](void* p, size_t) noexcept { free(p); }
#define CORE_3_0                             // exercise the real request hook
#define IOTAWATT_HOST_WEB                     // CSVquery uses the web stand-ins (one fake server)
#include "host_web_deps.h"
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
#include "webServer.cpp"
#include "messageFile.h"
#include "webui.cpp"
#include <zlib.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
void authRequestReset(){}
String authChallenge(){ return "challenge"; }
static bool hostAdminResult = true;                     // auth.cpp isn't under test here: logged in, at
bool auth(authLevel l) { return l == authAdmin ? hostAuthResult && hostAdminResult : l == authOpenMetrics || hostAuthResult; }   // which level

static uint32_t T0;
static IotaInputChannel* chans[3];

static JsonDocument lastJson(int expectCode = 200){
  TEST_ASSERT_FALSE(server.responses.empty());
  const HostResponse& r = server.responses.back();
  TEST_ASSERT_EQUAL_INT_MESSAGE(expectCode, r.code, r.body.c_str());
  const std::string& body = r.body.empty() ? server.content : r.body;     // streamed replies go to content
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, body), body.c_str());
  return d;
}
static void request(std::initializer_list<std::pair<const char*, std::string>> a){
  server.reset(); for(auto& kv : a) server.argv[kv.first] = kv.second;
}
static std::string b64(const std::string& s){            // standard base64 (as the browser's btoa)
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o; uint32_t v = 0; int bits = -6;
  for(unsigned char c : s){ v = ((v << 8) | c) & 0xFFFFFF; bits += 8; while(bits >= 0){ o += t[(v >> bits) & 63]; bits -= 6; } }
  if(bits > -6) o += t[((v << 8) >> (bits + 8)) & 63];
  while(o.size() % 4) o += '=';
  return o;
}

void setUp(void){
  for(auto& count : LogIO::errors) count = 0;
  LogIO::last = LogIO::None;
  LogIO::reset();
  RemoteLog::sender = {}; hostUDP = {};
  server.reset(); hostLog.clear(); ESP.restarts = 0; WiFi.disconnects = 0; hostSavedPwds = 0;
  webSender = 0; // webRequestHook() clears it for every request, but most tests start at the router
  delete[] adminH1; adminH1 = nullptr; delete[] userH1; userH1 = nullptr; authOptions = {};
}
void tearDown(void){
  hostPortal = false; WiFi = {};
  webCloseSetupNetwork();
}

// Validate the wire subset we emit: one HELP/TYPE pair per contiguous
// family, quoted labels, numeric samples, no duplicate series or extra lines.
static bool validMetrics(const std::string& body){
  std::istringstream input(body);
  std::map<std::string,bool> families, series;
  std::string line, name;
  bool needSample = false;
  while(std::getline(input,line)){
    if(line.rfind("# HELP steadfast_",0) == 0){
      auto end = line.find(' ',7);
      if(needSample || end == std::string::npos || end+1 == line.size()) return false;
      name = line.substr(7,end-7);
      if(!families.emplace(name,true).second || !std::getline(input,line)) return false;
      if(line != "# TYPE " + name + " gauge" && line != "# TYPE " + name + " counter") return false;
      needSample = true;
      continue;
    }
    if(name.empty() || line.rfind(name,0)) return false;
    size_t i = name.size();
    if(line[i] == '{'){
      do {
        auto key = ++i;
        i = line.find_first_not_of("abcdefghijklmnopqrstuvwxyz_",i);
        if(i == key || i == std::string::npos || line.compare(i,2,"=\"")) return false;
        for(i += 2; i < line.size() && line[i] != '"'; ++i){
          if(line[i] == '\\' && (++i == line.size() || !strchr("n\"\\",line[i]))) return false;
        }
        if(i == line.size()) return false;
        ++i;
      } while(line[i] == ',');
      if(line[i++] != '}') return false;
    }
    if(line[i] != ' ' || !series.emplace(line.substr(0,i),true).second) return false;
    char* end;
    const char* number = line.c_str()+i+1;
    strtod(number,&end);
    if(end == number || *end) return false;
    needSample = false;
  }
  return !needSample && !series.empty() && body.back() == '\n';
}

static void test_log_operation_failures(){
  auto stats = [](){
    request({{"stats", "yes"}}); handleStatus();
    return lastJson();
  };
  auto initial = stats();
  TEST_ASSERT_TRUE(initial["stats"]["sd_last_failed_op"] == "none");
  TEST_ASSERT_TRUE(initial["stats"]["sd_io_errors"]["open"] == 0);

  const char* path = "/fault.log";
  IotaLog probe(256, 5, 1, 0);
  SD.failCreate = true;
  int rc = probe.begin(path);
  SD.failCreate = false;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, rc);
  TEST_ASSERT_EQUAL(IotaLog::OK, probe.begin(path));
  auto disk = SD.data(path);
  IotaLogRecord rec;
  rec.UNIXtime = T0;
  hostSDSpace = 12;
  rc = probe.write(&rec);
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, rc);
  TEST_ASSERT_EQUAL(IotaLog::OK, probe.write(&rec));
  TEST_ASSERT_EQUAL(IotaLog::OUT_OF_RANGE, probe.write(&rec));
  TEST_ASSERT_TRUE(stats()["stats"]["sd_last_failed_op"] == "write");
  auto size = disk->size;
  disk->size = 0;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,probe.readSerial(&rec,0));
  disk->size = size;
  TEST_ASSERT_TRUE(stats()["stats"]["sd_io_errors"]["read"] == 1);
  disk->failSeek = true;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, probe.readSerial(&rec, 0));
  disk->failSeek = false;
  disk->shortRead = true;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, probe.readSerial(&rec, 0));
  disk->shortRead = false;
  TEST_ASSERT_EQUAL(IotaLog::OK, probe.readSerial(&rec, 0));
  TEST_ASSERT_TRUE(stats()["stats"]["sd_last_failed_op"] == "read");

  rec.UNIXtime += 5;
  disk->failSync = true;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, probe.write(&rec));
  TEST_ASSERT_FALSE(IotaLog::syncAll());
  disk->failSync = false;
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  SdMedia::mhz = 8;
  SdMedia::remounts = 3;
  SdMedia::cidFailures = 7;
  auto status = stats();
  TEST_ASSERT_TRUE(status["stats"]["sd_remounts_total"] == 3);
  TEST_ASSERT_TRUE(status["stats"]["sd_mhz"] == 8);
  TEST_ASSERT_TRUE(status["stats"]["sd_cid_failures_total"] == 7);
  TEST_ASSERT_TRUE(status["stats"]["sd_recovery"] == 0);
  SdMedia::ioFault = true; // mounted during cooldown: status still served
  auto suspect = stats();
  SdMedia::ioFault = false;
  TEST_ASSERT_TRUE(suspect["stats"]["sd_ok"] && suspect["stats"]["sd_recovery"] == 9);
  auto counts = status["stats"]["sd_io_errors"].as<JsonObject>();
  TEST_ASSERT_TRUE(status["stats"]["sd_last_failed_op"] == "sync");
  TEST_ASSERT_TRUE(status["stats"]["log_write_errors"].is<uint32_t>());
  TEST_ASSERT_TRUE(status["stats"]["sd_ok"].is<bool>() && status["stats"]["log_failed"].is<bool>());
  TEST_ASSERT_TRUE(counts["read"] == 2);
  for(auto op : {"open", "seek", "write"}) TEST_ASSERT_TRUE_MESSAGE(counts[op] == 1, op);
  TEST_ASSERT_TRUE(counts["sync"] == 2 && counts["rename"] == 0);
  metricsAccess() = MetricsAccess::Open;
  request({}); handleMetrics();
  metricsAccess() = MetricsAccess::Off;
  TEST_ASSERT_TRUE(validMetrics(server.content));
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_remounts_total 3\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_mhz 8\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_recovery 0\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_cid_failures_total 7\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("# TYPE steadfast_sd_io_errors_total counter\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_io_errors_total{operation=\"sync\"} 2\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sd_last_failed_op{operation=\"sync\"} 1\n") != std::string::npos);

  disk->failSync = true;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, probe.end());
  SD.failRename = true;
  bool moved = IotaLog::quarantine(path, "/fault.saved");
  SD.failRename = false;
  TEST_ASSERT_FALSE(moved);
  TEST_ASSERT_TRUE(SD.remove(path));
  status = stats();
  TEST_ASSERT_TRUE(status["stats"]["sd_io_errors"]["close"] == 1);
  TEST_ASSERT_TRUE(status["stats"]["sd_io_errors"]["rename"] == 1);
  TEST_ASSERT_TRUE(status["stats"]["sd_last_failed_op"] == "rename");
}

static void test_metrics_slow_reader(){
  webGuard = {};
  metricsAccess() = MetricsAccess::Open;
  request({}); server._uri = "/metrics";
  hostFailNothrowArraySize = WebStream::maxFrameBytes;
  server.millisPerChunk = 2900; // each frame fits the 3 s budget, not the whole scrape
  uint32_t start = hostMillis;
  handleRequest();
  hostFailNothrowArraySize = 0;
  metricsAccess() = MetricsAccess::Off;
  webGuard = {};
  TEST_ASSERT_EQUAL(200,server.responses.back().code);
  TEST_ASSERT_EQUAL_UINT32(15000,uint32_t(hostMillis - start));
  TEST_ASSERT_TRUE(server.client().stopped && !server.client().finalChunk);
}

static void test_metrics_stream_and_access(){
  auto get = [](unsigned shortAt = 0){
    request({}); server._uri = "/metrics"; server.client().shortAt = shortAt;
    handleRequest(); return server.responses.back().code;
  };
  hostMillis = 24691356420ULL; // half the uptime is 12345678.210000 seconds
  webGuard = {};
  TEST_ASSERT_EQUAL(404,get());
  metricsAccess() = MetricsAccess::User;
  hostAuthResult = false;
  TEST_ASSERT_EQUAL(401,get());
  metricsAccess() = MetricsAccess::Open;
  TEST_ASSERT_EQUAL(200,get());
  TEST_ASSERT_EQUAL(authUser,webLevel("/status",HTTP_GET));
  TEST_ASSERT_EQUAL(authUser,webLevel("/metrics",HTTP_POST));
  hasSD = false;
  auto noCardLevel = webLevel("/metrics",HTTP_GET);
  int anonymous = get();
  hostAuthResult = true; hostAdminResult = false;
  int authenticated = get();
  hasSD = true;
  TEST_ASSERT_EQUAL(authMetrics,noCardLevel);
  TEST_ASSERT_EQUAL(401,anonymous);
  TEST_ASSERT_EQUAL(503,authenticated);
  metricsAccess() = MetricsAccess::User;
  ESP.freeHeap = WEB_GUARD_HEAVY_HEAP-1;
  TEST_ASSERT_EQUAL(503,get());
  TEST_ASSERT_TRUE(server.content.empty());
  ESP.freeHeap = WEB_GUARD_HEAVY_HEAP;
  webGuard = {};
  hostFailNothrowArraySize = WebStream::maxFrameBytes;
  char* old = chans[1]->_name;
  std::string label = std::string(1050,'x') + "\"\\\nload\xff\xe9";
  chans[1]->_name = label.data();
  Boot::begin(Boot::PowerOn, "test");
  for(int i = 0; i < 3; ++i){
    Boot::restart(Boot::Fragmentation);
    Boot::begin(Boot::Software, "test");
  }
  for(int i = 0; i < 2; ++i){
    Boot::restart(Boot::DataStall);
    Boot::begin(Boot::Software, "test");
  }
  Boot::progress.logWriteErrors = 7;
  samplerHealth = {};
  const uint32_t start = UINT32_MAX-40;
  samplerHealth.visit(start);
  samplerHealth.visit(start+100); // first bucket spans the millis() wrap
  samplerHealth.sampleUs = micros64()/2;
  sampleAttempts = uint64_t(UINT32_MAX) + 1;
  statRecord.accum1[0] = 120.5; statRecord.accum1[1] = 912; statRecord.accum1[2] = 1.4;
  TEST_ASSERT_EQUAL(200,get());
  sampleAttempts = 0;
  chans[1]->_name = old;
  hostFailNothrowArraySize = 0;
  TEST_ASSERT_TRUE(server.client().writes > server.content.size()/256 && server.client().finalChunk);
  TEST_ASSERT_TRUE(server.responses.back().type == "text/plain; version=0.0.4; charset=utf-8");
  TEST_ASSERT_TRUE(validMetrics(server.content));
  TEST_ASSERT_TRUE(server.content.find("steadfast_pressure_degraded 2\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_log_stalled 1\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_log_write_errors_total 7\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_storage_state 3\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("# TYPE steadfast_loop_gap_max_seconds gauge\nsteadfast_loop_gap_max_seconds 0.1\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("# TYPE steadfast_sampling_seconds_total counter\nsteadfast_sampling_seconds_total 12345678.210000\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sample_attempts_total 4294967296\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_log_age_seconds NaN\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find(R"(\"\\\nload??"} 912)") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find(R"(steadfast_input_power_watts{channel="2",name="Spare"} 0)") != std::string::npos);
  TEST_ASSERT_TRUE(statRecord.accum1[2] == 1.4);
  // A stray GET above must not hide the stall from the next scraper.
  samplerHealth.visit(start+125);
  TEST_ASSERT_EQUAL(200,get());
  TEST_ASSERT_TRUE(server.content.find("steadfast_loop_gap_max_seconds 0.1\n") != std::string::npos);
  // Keep visiting every 25 ms. Only the previous bucket holds the stall now.
  uint32_t elapsed = 150;
  for(; elapsed < 300000; elapsed += 25) samplerHealth.visit(start+elapsed);
  TEST_ASSERT_EQUAL(200,get());
  TEST_ASSERT_TRUE(server.content.find("steadfast_loop_gap_max_seconds 0.1\n") != std::string::npos);
  for(; elapsed <= 300125; elapsed += 25) samplerHealth.visit(start+elapsed);
  TEST_ASSERT_EQUAL(200,get(2));
  TEST_ASSERT_TRUE(server.client().stopped && !server.client().finalChunk);
  samplerHealth.visit(start+300130); // a failed scrape must not discard the 25 ms gap
  TEST_ASSERT_EQUAL(200,get());
  TEST_ASSERT_TRUE(server.content.find("steadfast_loop_gap_max_seconds 0.025\n") != std::string::npos);
  TEST_ASSERT_TRUE(server.content.find("steadfast_sampling_seconds_total 12345678.210000\n") != std::string::npos);
  ESP.freeHeap = 40000; hostAdminResult = true; webGuard = {};
  request({{"stats", ""}, {"outputs", "yes"}}); server._uri = "/status"; handleRequest();
  auto status = lastJson();
  TEST_ASSERT_TRUE(status["stats"]["pressure_degraded"] == 2);
  TEST_ASSERT_TRUE(status["stats"]["log_stalled"] == true && status["stats"]["storage_state"] == 3);
  TEST_ASSERT_TRUE(status["stats"]["log_write_errors"] == 7);
  TEST_ASSERT_TRUE(status["stats"]["max_loop_gap_ms"] == 100);
  TEST_ASSERT_TRUE(status["stats"]["sampling_duty"] == 0.5);
  samplerHealth = {};
  TEST_ASSERT_TRUE(status["outputs"][0]["value"].is<double>());
  Boot::begin(Boot::PowerOn, "test");
  metricsAccess() = MetricsAccess::Off;
}

static void test_status_stats_wifi_passwords_device(void){
  spiSkips = 13; sampleSkips = 17;
  samplesPerCycle = 643.25f; cycleSampleRate = 39.75f; frequency = 59.96f; programStartTime = hostUTC - 4185;
  hostMillis = 4185000; RTCrunning = false; RTClowBat = true;
  wifiConnectTime = hostUTC - 100; deviceName = (char*)"house";
  request({{"stats", ""}, {"wifi", ""}, {"passwords", ""}, {"device", ""}});
  handleStatus();
  JsonDocument d = lastJson();
  TEST_ASSERT_FLOAT_WITHIN(0.001, 643.25f, d["stats"]["cyclerate"].as<float>());
  TEST_ASSERT_EQUAL_STRING("Steadfast", d["stats"]["product"].as<const char*>());
  TEST_ASSERT_EQUAL_UINT32(4185, d["stats"]["runseconds"].as<uint32_t>());
  TEST_ASSERT_TRUE(d["stats"]["wifi_restarts"] == 3);
  TEST_ASSERT_TRUE(d["stats"]["syslog_sent"] == 0 && d["stats"]["syslog_dropped"] == 0);
  TEST_ASSERT_TRUE(d["stats"]["cpu_mhz"] == F_CPU / 1000000);
  TEST_ASSERT_TRUE(d["stats"]["spi_skips"] == 13 && d["stats"]["sample_skips"] == 17);
  TEST_ASSERT_TRUE(d["stats"]["rtc_ok"] == false && d["stats"]["lowbat"] == true);
  TEST_ASSERT_TRUE(d["stats"]["time_conflict"] == false);
  RTCrunning = true; RTClowBat = false;
  TEST_ASSERT_EQUAL_STRING(IOTAWATT_VERSION, d["stats"]["version"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("TestNet", d["wifi"]["SSID"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", d["wifi"]["IP"].as<const char*>());
  TEST_ASSERT_EQUAL_INT(-61, d["wifi"]["RSSI"].as<int>());
  TEST_ASSERT_TRUE(d["passwords"]["admin"] == false);
  TEST_ASSERT_EQUAL(1,d["passwords"].size());
  TEST_ASSERT_EQUAL_STRING("house", d["device"]["name"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("NONE", d["device"]["update"].as<const char*>());
  // Unset STA IP while wifiConnectTime != 0 must match Core 3.1.2 IPAddress::toString().
  IPAddress savedIP = WiFi.staIP;
  WiFi.staIP = IPAddress(0, 0, 0, 0);
  request({{"wifi", ""}});
  handleStatus();
  WiFi.staIP = savedIP;
  TEST_ASSERT_EQUAL_STRING("(IP unset)", lastJson()["wifi"]["IP"].as<const char*>());
}

static void test_status_password_visibility(){
  adminH1 = new uint8_t[16]{};
  authSource = AuthSource::Flash;
  authOptions.mode = ReadMode::Open;
  hostAdminResult = false;
  request({{"passwords","yes"}}); handleStatus();
  TEST_ASSERT_EQUAL(401,server.responses.at(0).code);
  request({{"passwords","yes"},{"wifi","yes"}}); handleStatus();
  hostAdminResult = true;
  TEST_ASSERT_TRUE(lastJson()["passwords"].isNull());
  request({{"passwords","yes"}}); handleStatus();
  auto d = lastJson();
  TEST_ASSERT_TRUE(d["passwords"]["readMode"] == "open");
  TEST_ASSERT_TRUE(d["passwords"]["authSource"] == "flash");
  TEST_ASSERT_EQUAL(5,d["passwords"].size());
  authSource = AuthSource::None;
}

static void test_status_inputs_and_outputs(void){
  IotaInputChannel power(1);
  power._type = channelTypePower;
  power.active(true);
  power.setPower(0, 0);
  hostMillis += 2500;
  power.ageBuckets(millis());
  hostMillis += 250;
  power.setPower(3600, 3600);
  auto saved = chans[1];
  chans[1] = &power;
  request({{"inputs", ""}}); handleStatus();
  chans[1] = saved;
  auto gaps = lastJson();
  TEST_ASSERT_TRUE(gaps["inputs"][1]["sample_gap_seconds"] == 1.75);
  TEST_ASSERT_TRUE(gaps["inputs"][2]["sample_gap_seconds"].isNull());

  chans[1]->_sampleFault = BadAref;
  statRecord = IotaLogRecord(); statRecord.accum1[0] = 120.5; statRecord.accum2[0] = 60;
  statRecord.accum1[1] = 900; statRecord.accum2[1] = 1000;            // 900 W, 1000 VA: PF 0.9
  statRecord.accum1[2] = 1.4;                                          // |W| < 2: reported as 0
  request({{"inputs", ""}, {"outputs", ""}});
  handleStatus();
  JsonDocument d = lastJson();
  JsonArray in = d["inputs"];
  TEST_ASSERT_TRUE(in[0]["sample_fault"].isNull() && in[1]["sample_fault"] == 5);
  chans[1]->_sampleFault = SampleOK;
  TEST_ASSERT_EQUAL_INT(3, in.size());
  TEST_ASSERT_FLOAT_WITHIN(0.01, 120.5, in[0]["Vrms"].as<float>());
  TEST_ASSERT_EQUAL_STRING("900", in[1]["Watts"].as<const char*>());   // Watts is a string in the API
  TEST_ASSERT_FLOAT_WITHIN(0.0001, 0.9, in[1]["Pf"].as<float>());
  TEST_ASSERT_EQUAL_STRING("0", in[2]["Watts"].as<const char*>());
  JsonArray out = d["outputs"];
  TEST_ASSERT_EQUAL_STRING("Total", out[0]["name"].as<const char*>());
  TEST_ASSERT_FLOAT_WITHIN(0.01, 901.4, out[0]["value"].as<float>());   // @1+@2 uses measured watts
  statRecord.accum1[2] = -1.5;
  request({{"inputs", ""}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["inputs"][2]["Watts"] == "0");
  request({{"outputs", ""}}); handleStatus();
  TEST_ASSERT_FLOAT_WITHIN(0.01, 898.5, lastJson()["outputs"][0]["value"].as<float>());
  chans[0]->_sampleFault = chans[1]->_sampleFault = NoVoltage;
  request({{"inputs", ""}}); handleStatus();
  d = lastJson();
  chans[0]->_sampleFault = chans[1]->_sampleFault = SampleOK;
  TEST_ASSERT_TRUE(d["inputs"][0]["sample_fault"] == 2 && d["inputs"][0]["Vrms"] == 0);
  TEST_ASSERT_TRUE(d["inputs"][1]["Watts"] == "0" && d["inputs"][1]["Pf"] == 0);
  statRecord.accum1[1] = INFINITY;
  request({{"inputs", ""}, {"outputs", ""}}); handleStatus();
  d = lastJson(); statRecord.accum1[1] = 900;
  TEST_ASSERT_TRUE(d["inputs"][1]["Watts"].isNull() && d["outputs"][0]["value"].isNull());
}

static void test_previous_boot_stats(){
  Boot::begin(Boot::PowerOn, "test");
  request({{"stats", ""}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["stats"]["previous_boot"].isNull());
  Boot::progress.logPending = true;       // first write failed, no successful record yet
  request({{"stats", ""}}); handleStatus();
  auto first = lastJson();
  TEST_ASSERT_TRUE(first["stats"]["log_pending"] == true);
  TEST_ASSERT_TRUE(first["stats"]["log_age_s"].isNull());
  Boot::restart(Boot::Admin);
  Boot::begin(Boot::Software, "test");
  hostMillis = 12000; ESP.freeHeap = 23456;
  Boot::dispatched();
  auto trace = Boot::ledger.priorTrace;
  hostMillis = 0; ESP.freeHeap = 40000;
  Boot::begin(Boot::Exception, "fixed");
  hostMillis = 2000; Boot::dispatched();  // original RTC slot can now be overwritten
  request({{"stats", ""}}); handleStatus();
  auto d = lastJson();
  JsonObject prior = d["stats"]["previous_boot"];
  TEST_ASSERT_TRUE(prior["uptime_ms"] == 12000);
  TEST_ASSERT_TRUE(prior["min_heap"] == 23456 && prior["min_block"] == 23456);
  TEST_ASSERT_TRUE(prior["reset_reason"] == int(Boot::Software));
  TEST_ASSERT_TRUE(prior["restart_tag"] == int(Boot::Admin));
  TEST_ASSERT_TRUE(prior["prior_trace"] == trace);
  TEST_ASSERT_TRUE(d["stats"]["min_heap"] == 40000);
  TEST_ASSERT_TRUE(d["stats"]["reset_reason"] == int(Boot::Exception));
  Boot::recorded();
  hostMillis += 45000; Boot::dispatched();  // stale for recovery, still useful for diagnostics
  request({{"stats", ""}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["stats"]["log_age_s"] == 45);
  TEST_ASSERT_TRUE(lastJson()["stats"]["log_stalled"] == true);
}

static void test_recovery_routes(){
  statRecord.accum1[1] = 900;
  statRecord.accum1[2] = 0;
  Boot::begin(Boot::PowerOn, "test");
  for(unsigned i = 0; i < 32; ++i) RTC_USER_MEM[96 + i] = i;
  RTC_USER_MEM[127] |= (T_Script << 8) | (T_ScriptDone << 16);
  for(int i = 0; i < 3; ++i) Boot::begin(Boot::Exception, "test");
  for(auto path : {"/query", "/feed/data.json", "/feed/list.json", "/data.csv"}){
    request({{"download", "yes"}}); server._uri = path; handleRequest();
    TEST_ASSERT_EQUAL_INT(503, server.responses.at(0).code);
    TEST_ASSERT_TRUE(server.sentHeaders.count("Retry-After"));
  }
  request({{"stats", ""}, {"inputs", ""}, {"outputs", ""}}); server._uri = "/status"; handleRequest();
  auto d = lastJson();
  TEST_ASSERT_TRUE(d["stats"]["safe_mode"].as<bool>());
  TEST_ASSERT_EQUAL_INT(3, d["inputs"].size());
  TEST_ASSERT_EQUAL_STRING("Total", d["outputs"][0]["name"].as<const char*>());
  TEST_ASSERT_TRUE(d["outputs"][0]["value"] == 900);
  for(int parse : {5, 30}){
    RTC_USER_MEM[127] = 31 | (T_Script << 8) | (parse << 16);
    Boot::begin(Boot::Exception, "test");
    TEST_ASSERT_FALSE(Boot::ledger.suppressOutputs());
  }
  // A fault *during* evaluation, then an unrelated warm boot, must not
  // execute the script again until a trial. Ring wraps at slot 31.
  RTC_USER_MEM[127] = 31 | (T_Script << 8) | (T_ScriptRun << 16);
  Boot::begin(Boot::SoftWDT, "test");
  RTC_USER_MEM[127] = 31;
  Boot::begin(Boot::External, "test");
  request({{"outputs", ""}}); server._uri = "/status"; handleRequest();
  d = lastJson();
  TEST_ASSERT_EQUAL_STRING("Total", d["outputs"][0]["name"].as<const char*>());
  TEST_ASSERT_TRUE(d["outputs"][0]["value"].isNull());
  request({{"safemode", "exit"}}); server._uri = "/command"; handleRequest();
  TEST_ASSERT_EQUAL_INT(423, server.responses.at(0).code);
  TEST_ASSERT_EQUAL_UINT(Boot::Restricted, Boot::ledger.tier);
  adminH1 = new uint8_t[16]{};
  request({{"safemode", "exit"}}); server._uri = "/command"; handleRequest();
  TEST_ASSERT_EQUAL_INT(200, server.responses.at(0).code);
  TEST_ASSERT_EQUAL_UINT(Boot::QueryTrial, Boot::ledger.tier);
  request({{"outputs", ""}}); server._uri = "/status"; handleRequest();
  TEST_ASSERT_TRUE(lastJson()["outputs"][0]["value"] == 900);
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  Boot::ledger.tier = Boot::Normal;
  hasSD = false;
  request({{"stats", ""}}); server._uri = "/status"; handleRequest();
  TEST_ASSERT_TRUE(lastJson()["stats"]["sd_ok"] == false);
  request({}); handleRequest();
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  request({{"restart", ""}}); server._uri = "/command"; handleRequest();
  TEST_ASSERT_EQUAL_INT(503, server.responses.at(0).code);
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  hasSD = true;
}

static void test_status_uploaders_and_datalogs(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config("{\"revision\":1,\"url\":\"http://x:8086\",\"database\":\"d\",\"postInterval\":10,"
                             "\"outputs\":[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"}]}"));
  hostWebUploaders = {u};
  PVoutput_uploader pv; PVoutput = &pv;
  JsonDocument id; deserializeJson(id, "[{\"name\":\"solar\",\"units\":\"Wh\",\"script\":\"@1\"},{\"name\":\"nolog\",\"units\":\"Wh\",\"script\":\"@2\"}]");
  delete integrations; integrations = new ScriptSet(id.as<JsonArray>());
  integrator withLog, noLog;
  withLog.config(integrations->first());
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
  integrations->first()->setParm(&withLog); integrations->first()->next()->setParm(&noLog);
  request({{"uploaders", ""}, {"datalogs", ""}});
  handleStatus();
  JsonDocument d = lastJson();
  TEST_ASSERT_EQUAL_STRING("influxDB", d["uploaders"][0]["id"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("PVoutput", d["uploaders"][1]["id"].as<const char*>());
  JsonArray logs = d["datalogs"];
  TEST_ASSERT_EQUAL_STRING("Current", logs[0]["id"].as<const char*>());
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), logs[0]["lastkey"].as<uint32_t>());
  TEST_ASSERT_EQUAL_INT(3, logs.size());                               // integration without an open log skipped (B5)
  TEST_ASSERT_EQUAL_STRING("solar", logs[2]["id"].as<const char*>());
  hostWebUploaders.clear(); PVoutput = nullptr; delete u;
  for(auto* b : hostServices) delete b;                     // the device's scheduler owns these
  hostServices.clear();
  delete integrations; integrations = new ScriptSet();
}

static const char* netLog = IOTA_INTEGRATIONS_DIR "Net.log";

static void startNet(integrator& in){
  Current_log.end(); History_log.end(); SD.reset(); webGuard = {};
  timeValid = hasSD = true;
  TEST_ASSERT_EQUAL(0, Current_log.begin(LIVE_CURRENT));
  IotaLog prior(32, 5, 366, 32);
  TEST_ASSERT_EQUAL(0, prior.begin(netLog));
  for(unsigned i=0; i<20; ++i){
    IotaLogRecord r; r.UNIXtime = T0 + i*5; r.logHours = i * .001;
    TEST_ASSERT_EQUAL(0, Current_log.write(&r));
    r.logHours = 100 + i; // distinguish historical totals from a replay
    if(i<17) TEST_ASSERT_EQUAL(0, prior.write(&r));
  }
  JsonDocument cfg; deserializeJson(cfg, R"([{"name":"Net","units":"Wh","script":"#2000"}])");
  delete integrations; integrations = new ScriptSet(cfg.as<JsonArray>());
  integrations->first()->setParm(&in);
  in.config(integrations->first());
}

static int resetNet(bool crossSite = false){
  request({{"resetintegration","Net"}}); server._uri = "/command";
  if(crossSite) server.reqHeaders["Sec-Fetch-Site"] = "cross-site";
  handleRequest();
  return server.responses.at(0).code;
}

static void health(const char* state, unsigned failures, int age){
  request({{"integrations","yes"}});
  unsigned before = hostFailedNothrowArrays;
  hostFailNothrowArraySize = WebStream::maxFrameBytes;
  handleStatus();
  hostFailNothrowArraySize = 0;
  TEST_ASSERT_EQUAL(before, hostFailedNothrowArrays); // only the stack frame for health
  TEST_ASSERT_TRUE(server.client().finalChunk);
  std::string want = std::string(R"({"integrations":[{"name":"Net","state":")") + state +
    R"(","failures":)" + std::to_string(failures) + R"(,"last_error_age_s":)" +
    (age < 0 ? "null" : std::to_string(age)) + "}]}";
  TEST_ASSERT_EQUAL_STRING(want.c_str(), server.content.c_str());
}

static void finishNet(serviceBlock* sb){
  TEST_ASSERT_EQUAL(0, sb->service(sb));
  delete sb; hostServices.pop_back();
}

static void test_admin_integration_reset(){
  integrator in; startNet(in);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  auto prior = SD.data(netLog);
  auto marker = SD.data("/iotawatt/config.log");
  TEST_ASSERT_NOT_NULL(marker.get());
  auto bytes = marker->pages;
  IotaLogRecord a, b;
  a.UNIXtime = T0 + 5; b.UNIXtime = T0 + 10; b.logHours = 1;
  TEST_ASSERT_EQUAL_DOUBLE(1, in.run(&a, &b, Wh, '+')); // warm both cached endpoints
  health("ok", 0, -1);
  TEST_ASSERT_EQUAL(423, resetNet()); // no admin password
  adminH1 = new uint8_t[16]{};
  hostAdminResult = false;
  TEST_ASSERT_EQUAL(401, resetNet());
  hostAdminResult = true;
  TEST_ASSERT_EQUAL(428, resetNet(true));
  TEST_ASSERT_TRUE(SD.data(netLog) == prior && in.get_log()->isOpen());
  hostLog.clear();
  TEST_ASSERT_EQUAL(200, resetNet());
  TEST_ASSERT_EQUAL(409, resetNet());
  TEST_ASSERT_EQUAL(1, hostLog.size());
  TEST_ASSERT_TRUE(SD.data((std::string(netLog) + ".damaged-" + std::to_string(localTime())).c_str()) == prior);
  health("quarantined", 0, -1);
  sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  TEST_ASSERT_EQUAL(409, resetNet());
  finishNet(sb);
  health("ok", 0, -1);
  IotaLogRecord r;
  TEST_ASSERT_EQUAL(0, in.get_log()->readSerial(&r, 18));
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), r.UNIXtime);
  TEST_ASSERT_EQUAL_DOUBLE(38, r.logHours);
  TEST_ASSERT_EQUAL_DOUBLE(2, in.run(&a, &b, Wh, '+'));
  TEST_ASSERT_EQUAL(1, hostLog.size());
  ++hostUTC;
  TEST_ASSERT_EQUAL(409, resetNet()); // late duplicate, even after the replay
  TEST_ASSERT_TRUE(marker == SD.data("/iotawatt/config.log") && marker->pages == bytes);
  delete integrations; integrations = new ScriptSet();
}

static void expectResetFailure(const char* message){
  hostLog.clear();
  TEST_ASSERT_EQUAL(500, resetNet());
  TEST_ASSERT_EQUAL(1, hostLog.size());
  TEST_ASSERT_EQUAL_STRING(message, hostLog.front().c_str());
}

static void test_reset_missing_file(){
  integrator in; startNet(in);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  adminH1 = new uint8_t[16]{};
  TEST_ASSERT_TRUE(SD.remove(netLog));
  expectResetFailure("Net: integration reset failed: unsafe or unreadable file chain");
  TEST_ASSERT_TRUE(in.get_log()->isOpen());
  delete integrations; integrations = new ScriptSet();
}

static void test_reset_close_failure(){
  integrator in; startNet(in);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  adminH1 = new uint8_t[16]{};
  failSyncAt = 2; // sdUnique closes the path and directory entry before the writer
  expectResetFailure("Net: integration reset failed: could not close log");
  sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  delete integrations; integrations = new ScriptSet();
}

static void test_failed_backup_resumes_original(){
  integrator in; startNet(in);
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  auto prior = SD.data(netLog);
  auto backup = std::string(netLog) + ".damaged-" + std::to_string(localTime());
  auto existing = SD.create(backup.c_str());
  adminH1 = new uint8_t[16]{};
  expectResetFailure("Net: integration reset failed: backup rename failed");
  TEST_ASSERT_TRUE(SD.data(netLog) == prior && SD.data(backup.c_str()) == existing);
  sb = hostServices.back();
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  finishNet(sb);
  IotaLogRecord r;
  TEST_ASSERT_EQUAL(0, in.get_log()->readSerial(&r, 19));
  TEST_ASSERT_EQUAL_DOUBLE(122, r.logHours);
  delete integrations; integrations = new ScriptSet();
}

static void test_reset_stalled_integration(){
  integrator in; startNet(in);
  auto sb = hostServices.back(); auto prior = SD.data(netLog);
  prior->badSectors.insert(1);
  health("recovering", 0, -1);
  for(int i=0; i<6; ++i) hostUTC = sb->service(sb);
  adminH1 = new uint8_t[16]{};
  SD.failRename = true;
  expectResetFailure("Net: integration reset failed: backup rename failed"); // backoff threshold
  SD.failRename = false;
  health("backoff", 7, 0);
  for(int i=7; i<12; ++i) hostUTC = sb->service(sb);
  hostMillis += 17000;
  health("backoff", 12, 17);
  wifiConnectTime = 0;
  request({{"wifi","yes"}}); handleStatus();
  TEST_ASSERT_EQUAL_STRING(R"({"wifi":{"connecttime":0}})", server.content.c_str());
  auto count = hostServices.size();
  TEST_ASSERT_EQUAL(200, resetNet());
  TEST_ASSERT_EQUAL(count, hostServices.size());
  TEST_ASSERT_EQUAL(1, sb->service(sb));
  health("quarantined", 0, 17);
  finishNet(sb);
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), in.get_log()->lastKey());
  health("ok", 0, 17);
  delete integrations; integrations = new ScriptSet();
}

static void test_message_tail(){
  auto file = SD.open(IOTA_MESSAGE_LOG_PATH, FILE_WRITE);
  file.write("first\r\nlast\r\n");
  request({});
  sendMsgFile(SdMedia::open(IOTA_MESSAGE_LOG_PATH), INT32_MIN);
  TEST_ASSERT_EQUAL(file.size(), server.contentLength);
  TEST_ASSERT_EQUAL_STRING("first\r\nlast\r\n",server.content.c_str());
  file.close();
  auto full = SD.data(IOTA_MESSAGE_LOG_PATH);
  full->size = MessageFile::limit;
  auto write = []{ return MessageFile::append((const uint8_t*)"line",4); };
  TEST_ASSERT_TRUE(write());
  auto current = SD.data(IOTA_MESSAGE_LOG_PATH);
  TEST_ASSERT_EQUAL(4, current->size);
  const char* backup = "/iotawatt/iotamsgs.old";
  TEST_ASSERT_TRUE(SD.data(backup) == full);
  current->size = MessageFile::limit;
  TEST_ASSERT_TRUE(write());
  TEST_ASSERT_TRUE(SD.data(backup) == current);
  SD.renameAcrossSectors(backup, IOTA_HISTORY_LOG_PATH, 1);
  SD.data(IOTA_MESSAGE_LOG_PATH)->size = MessageFile::limit;
  TEST_ASSERT_FALSE(write());
  TEST_ASSERT_TRUE(SD.data(backup) == current && SD.data(IOTA_HISTORY_LOG_PATH) == current);
  TEST_ASSERT_EQUAL(MessageFile::limit, SD.data(IOTA_MESSAGE_LOG_PATH)->size);
}

static void test_delete_depth(){
  for(int levels : {6,7}){
    SD.reset();
    String path;
    for(int i=0; i<levels; ++i){ path += "/d"; TEST_ASSERT_TRUE(SD.mkdir(path)); }
    String leaf = path + "/file";
    for(auto& name : {leaf, String("/d/a")}){ auto file = SD.open(name, FILE_WRITE); file.write("data"); file.close(); }
    request({{"path","/d"}}); handleDelete();
    TEST_ASSERT_EQUAL(levels == 7, SD.exists("/d/a"));             // refused before anything is gone
    TEST_ASSERT_EQUAL_INT(levels == 6 ? 200 : 409, server.responses.at(0).code);
    TEST_ASSERT_EQUAL(levels == 7, SD.exists(leaf));
    TEST_ASSERT_EQUAL(levels == 7, SD.exists("/d"));
  }
}

// Thousands of files kept the loop in one request past the datalog watchdog.
static void test_delete_count(){
  SD.reset(); SD.mkdir("/d"); SD.mkdir("/d/sub");
  for(int i = 0; i < 100; ++i){                                  // 100 files and the folder they are in
    auto file = SD.open(("/d/sub/" + std::to_string(i)).c_str(), FILE_WRITE); file.write("x"); file.close();
  }
  request({{"path","/d"}}); handleDelete();
  TEST_ASSERT_EQUAL(409, server.responses.at(0).code);
  TEST_ASSERT_TRUE(server.responses.at(0).body.find("100") != std::string::npos);
  TEST_ASSERT_TRUE(SD.exists("/d/sub/0") && SD.exists("/d/sub/99"));
  File::failNext = 50;                                           // not read to its end: that isn't few
  request({{"path","/d"}}); handleDelete();
  TEST_ASSERT_EQUAL(409, server.responses.at(0).code);
  TEST_ASSERT_TRUE(SD.exists("/d/sub/0"));
  SD.remove("/d/sub/99");
  request({{"path","/d"}}); handleDelete();
  TEST_ASSERT_EQUAL(200, server.responses.at(0).code);
  TEST_ASSERT_FALSE(SD.exists("/d/sub/0"));
}

static void test_shared_chain_delete(){
  Current_log.end(); History_log.end(); SD.reset();
  Boot::begin(Boot::PowerOn, "cut");
  auto file = SD.open(IOTA_CURRENT_LOG_PATH,FILE_WRITE); file.write("log"); file.close();
  const char* twin = IOTA_CURRENT_LOG_PATH ".ahead-1";
  SD.renameAcrossSectors(IOTA_CURRENT_LOG_PATH,twin,1); // power loss between sector writes
  TEST_ASSERT_TRUE(SD.data(twin) == SD.data(IOTA_CURRENT_LOG_PATH));
  request({{"path",twin}}); handleDelete();
  TEST_ASSERT_EQUAL_INT(409,server.responses.at(0).code);
  TEST_ASSERT_FALSE(hostLog.empty());
  request({{"deletelog","current"}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(409,server.responses.at(0).code);
  TEST_ASSERT_TRUE(SD.exists(twin) && SD.exists(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(0,ESP.restarts);
  // Re-quarantine leaves two backups, neither of them the live name.
  const char* second = IOTA_CURRENT_LOG_PATH ".damaged-2";
  SD.rename(IOTA_CURRENT_LOG_PATH,second);
  request({{"path",second}}); handleDelete();
  TEST_ASSERT_EQUAL_INT(409,server.responses.at(0).code);
  TEST_ASSERT_TRUE(SD.data(second)==SD.data(twin));
  file = SD.open("/iotawatt/free",FILE_WRITE); file.write("other"); file.close();
  request({{"path","/iotawatt/free"}}); handleDelete();
  TEST_ASSERT_EQUAL_INT(200,server.responses.at(0).code);
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/free"));
  // An alias in a different directory has no sibling, but another open
  // log owns the chain. Do not close either writer on a refused command.
  TEST_ASSERT_EQUAL_INT(0,History_log.begin(IOTA_HISTORY_LOG_PATH));
  IotaLogRecord rec; rec.UNIXtime = 1800000000;
  TEST_ASSERT_EQUAL_INT(0,History_log.write(&rec));
  SD.renameAcrossSectors(IOTA_HISTORY_LOG_PATH,"/alias",1);
  for(int i=0;i<8;++i){ rec.UNIXtime += 60; TEST_ASSERT_EQUAL(0,History_log.write(&rec)); }
  SD.create(IOTA_MESSAGE_LOG_PATH)->size = 4096;
  SD.renameAcrossSectors(IOTA_MESSAGE_LOG_PATH,"/also.txt",1);
  for(auto name : {"/alias","/also.txt"}){
    request({{"download","true"}});
    TEST_ASSERT_TRUE(loadFromSdCard(name));
    TEST_ASSERT_TRUE(server.content.size()>1460 && server.content.size()==server.contentLength);
    TEST_ASSERT_FALSE(webPollDownload()); // never park a live chain, even under another name
  }
  request({{"path","/alias"}}); handleDelete();
  TEST_ASSERT_EQUAL_INT(409,server.responses.at(0).code);
  TEST_ASSERT_TRUE(History_log.isOpen() && SD.exists("/alias"));
}

// A FAT allocation is not a file identity. Reuse an imported chain's first
// sector, wrap at one day, then cut at (17280 - 720) / 2 on the newer lap.
static void test_current_replacement_does_not_inherit_origin(){
  for(auto action : {"current", "both", "rotate", "damage", "missing"}){
    Current_log.end(); History_log.end(); SD.reset();
    Boot::begin(Boot::PowerOn, "reuse");
    auto old = SD.create(IOTA_CURRENT_LOG_PATH);
    for(int i = 0; i < 800; ++i){
      IotaLogRecord r; r.serial = 720 + i; r.UNIXtime = T0 + 5 * i;
      old->writeAt(i * 256, (uint8_t*)&r, sizeof r);
    }
    old->size = 800 * 256;
    Current_log.upstreamUpgrade();
    TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
    TEST_ASSERT_EQUAL_INT(720, Current_log.firstSerial());
    auto receipt = SD.data("/iotawatt/config.log");
    TEST_ASSERT_NOT_NULL(receipt.get());
    auto imported = receipt->pages;
    if(!strcmp(action, "rotate")){
      SD.failRename = true;
      TEST_ASSERT_FALSE(rotateLogs(hostUTC));
      SD.failRename = false;
      TEST_ASSERT_TRUE(receipt->pages == imported);
      TEST_ASSERT_TRUE(rotateLogs(hostUTC));
    } else if(!strcmp(action, "damage")){
      Current_log.end();
      old->pages.clear();
      bool moved = false;
      TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
      TEST_ASSERT_TRUE(moved);
      ++hostLocalTime; // distinct quarantine names
    } else if(!strcmp(action, "missing")){
      Current_log.end();
      SD.remove(IOTA_CURRENT_LOG_PATH); // interruption before receipt retirement
    } else {
      request({{"deletelog",action}}); handleCommand();
      TEST_ASSERT_EQUAL_INT(200, server.responses.at(0).code);
    }
    bool retired = receipt->pages != imported;
    auto& log = Current_log;
    TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
    log.setDays(1);
    auto fresh = SD.data(IOTA_CURRENT_LOG_PATH);
    TEST_ASSERT_TRUE(fresh && fresh != old);
    fresh->sector = old->sector;
    for(int i = 0; i < 17280 + 9000; ++i){
      IotaLogRecord r; r.UNIXtime = T0 + 5 * i;
      TEST_ASSERT_EQUAL_INT(0, log.write(&r));
    }
    log.end();
    bool moved = false;
    TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_FALSE(moved);
    TEST_ASSERT_EQUAL_INT(9000, log.firstSerial());
    TEST_ASSERT_EQUAL_INT(26279, log.lastSerial());
    log.end();
    fresh->size = 8280 * 256;
    TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_TRUE_MESSAGE(moved, action);
    if(strcmp(action, "missing")) TEST_ASSERT_TRUE_MESSAGE(retired, action);
    TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
    log.end();
  }
}

static void test_delete_both_with_one_log(){
  for(auto path : {IOTA_CURRENT_LOG_PATH,IOTA_HISTORY_LOG_PATH}){
    Current_log.end(); History_log.end(); SD.reset();
    Boot::begin(Boot::PowerOn,"one-log");
    auto file = SD.open(path,FILE_WRITE); file.write("one"); file.close();
    request({{"deletelog","both"}}); handleCommand();
    TEST_ASSERT_EQUAL_INT(200,server.responses.at(0).code);
    TEST_ASSERT_FALSE(SD.exists(path));
  }
}

static void test_time_status_and_rotation(){
  Boot::begin(Boot::PowerOn, "clock");
  webGuard = {};
  hostTime.source = TimePolicy::Ntp2;
  hostTime.ahead = true;
  hostTime.step = {hostUTC, TimePolicy::Ntp2, -3600, hostMillis + TimePolicy::week};
  request({{"stats", ""}}); handleStatus();
  auto data = lastJson();
  auto stats = data["stats"];
  TEST_ASSERT_TRUE(stats["time_source"] == "ntp2" && stats["log_ahead"] == true);
  TEST_ASSERT_TRUE(stats["rtc_lowbat"] == RTClowBat && stats["time_step"]["delta"] == -3600);
  TEST_ASSERT_TRUE(stats["time_step"]["source"] == "ntp2" && stats["time_step"]["when"] == hostUTC);
  hostMillis = hostTime.step.expires;
  request({{"stats", ""}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["stats"]["time_step"].isNull());

  Current_log.end(); History_log.end(); SD.reset();
  TEST_ASSERT_EQUAL_INT(0,Current_log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(0,History_log.begin(IOTA_HISTORY_LOG_PATH));
  auto current = SD.data(IOTA_CURRENT_LOG_PATH), history = SD.data(IOTA_HISTORY_LOG_PATH);
  auto rotate = [](bool crossSite){
    request({{"rotatelogs","yes"}}); server._uri = "/command";
    if(crossSite) server.reqHeaders["Sec-Fetch-Site"] = "cross-site";
    handleRequest();
    return server.responses.at(0).code;
  };
  TEST_ASSERT_EQUAL_INT(423,rotate(false)); // no admin password
  adminH1 = new uint8_t[16]{};
  hostAdminResult = false;
  TEST_ASSERT_EQUAL_INT(401,rotate(false));
  hostAdminResult = true;
  TEST_ASSERT_EQUAL_INT(428,rotate(true));
  TEST_ASSERT_EQUAL_INT(0,ESP.restarts);
  auto suffix = std::string(".ahead-") + std::to_string(hostUTC);
  auto c = std::string(IOTA_CURRENT_LOG_PATH) + suffix;
  auto prior = SD.create(c.c_str());
  TEST_ASSERT_FALSE(rotateLogs(hostUTC));
  TEST_ASSERT_TRUE(SD.data(c.c_str()) == prior && SD.data(IOTA_CURRENT_LOG_PATH) == current);
  ++hostUTC;
  SD.failRename = true;
  TEST_ASSERT_FALSE(rotateLogs(hostUTC));
  SD.failRename = false;
  TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == current && SD.data(IOTA_HISTORY_LOG_PATH) == history);
  TEST_ASSERT_EQUAL_INT(0,Current_log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(0,History_log.begin(IOTA_HISTORY_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(200,rotate(false));
  TEST_ASSERT_EQUAL_INT(1,ESP.restarts);
  suffix = std::string(".ahead-") + std::to_string(hostUTC);
  TEST_ASSERT_TRUE(SD.data((IOTA_CURRENT_LOG_PATH + suffix).c_str()) == current);
  TEST_ASSERT_TRUE(SD.data((IOTA_HISTORY_LOG_PATH + suffix).c_str()) == history);
  TEST_ASSERT_FALSE(SD.exists(IOTA_CURRENT_LOG_PATH) || SD.exists(IOTA_HISTORY_LOG_PATH));
  hostTime = {};
}

static void test_vcal(void){
  request({{"channel", "0"}}); handleVcal();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);            // missing cal
  request({{"channel", "9"}, {"cal", "10"}}); handleVcal();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);            // B26: out of range
  request({{"channel", "0"}, {"cal", "10.5"}}); handleVcal();
  JsonDocument d = lastJson();
  TEST_ASSERT_FLOAT_WITHIN(0.01, 121.5, d["vrms"].as<float>());
}

static void test_command(void){
  request({{"vtphase", "1"}, {"refchan", "0"}}); handleCommand();
  TEST_ASSERT_EQUAL_STRING("Phase Shift chan 1 ref 0, 1.25", server.responses.back().body.c_str());
  request({{"vtphase", "7"}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  request({{"vtphase", "1"}, {"refchan", "-1"}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  request({{"vtphase", "1"}, {"refchan", "0"}, {"shift", "65535"}}); handleCommand();     // B125: a 128 KB buffer
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  request({{"sample", "5"}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  hostSampleCycleRc = 3; request({{"sample", "1"}}); handleCommand();
  TEST_ASSERT_EQUAL_STRING("Sample Channel 1, return code 3", server.responses.back().body.c_str());
  hostSampleCycleRc = 0; request({{"sample", "1"}}); handleCommand();
  TEST_ASSERT_EQUAL_STRING("samples", server.responses.back().body.c_str());
  request({{"restart", ""}}); handleCommand();
  TEST_ASSERT_EQUAL_STRING("ok", server.responses.front().body.c_str());
  TEST_ASSERT_EQUAL_INT(1, ESP.restarts);
  Boot::begin(Boot::Software, "test");
  auto disk = SD.data(IOTA_CURRENT_LOG_PATH);
  disk->failSync = true;
  request({{"restart", ""}}); server._uri = "/command"; handleRequest();
  disk->failSync = false;
  TEST_ASSERT_EQUAL_INT(200, server.responses.at(0).code);
  TEST_ASSERT_NOT_NULL(strstr(server.responses.front().body.c_str(), "sync failed"));
  TEST_ASSERT_EQUAL_INT(2, ESP.restarts);
  request({{"disconnect", ""}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(1, WiFi.disconnects);
  request({{"deletelog", "neither"}}); handleCommand();
  TEST_ASSERT_EQUAL_INT(400, server.responses.front().code);
  request({{"bogus", ""}}); handleCommand();
  TEST_ASSERT_EQUAL_STRING("Unrecognized request", server.responses.back().body.c_str());
}

static void postPasswords(const std::string& json){ request({{"plain", b64(json)}}); handlePasswords(); }

static void test_passwords(void){
  postPasswords("{\"newadmin\":\"secret\",\"newuser\":\"viewer\",\"localAccess\":\"true\"}");   // no admin yet
  TEST_ASSERT_EQUAL_STRING("Passwords reset.", server.responses.back().body.c_str());
  TEST_ASSERT_NOT_NULL(adminH1); TEST_ASSERT_NOT_NULL(userH1);
  TEST_ASSERT_EQUAL(ReadMode::Lan,authOptions.mode);                                       // quoted "true" (jBool)
  TEST_ASSERT_EQUAL_INT(1, hostSavedPwds);
  TEST_ASSERT_EQUAL_STRING(calcH1("admin", deviceName, "secret").c_str(), bin2hex(adminH1, 16).c_str());
  postPasswords("{\"newadmin\":\"x\"}");                               // B10: current password required
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  postPasswords("{\"oldadmin\":\"wrong\",\"newadmin\":\"x\"}");
  TEST_ASSERT_EQUAL_STRING("Current admin password invalid.", server.responses.back().body.c_str());
  SD.failCreate = true;
  postPasswords("{\"oldadmin\":\"secret\",\"newadmin\":\"\",\"localAccess\":false}");
  SD.failCreate = false;
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  TEST_ASSERT_NOT_NULL(adminH1); TEST_ASSERT_NOT_NULL(userH1);
  TEST_ASSERT_EQUAL(ReadMode::Lan,authOptions.mode);
  postPasswords("{\"oldadmin\":\"secret\",\"newadmin\":\"\"}");       // correct: clears the passwords
  TEST_ASSERT_EQUAL_STRING("Passwords reset.", server.responses.back().body.c_str());
  TEST_ASSERT_NULL(adminH1); TEST_ASSERT_NULL(userH1);
  request({{"plain", b64("{not json")}}); handlePasswords();
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  request({{"plain", b64(std::string("{\"newadmin\":\"") + std::string(1200, 'A') + "\"}")}});   // B140: valid JSON, but
  handlePasswords();                                                                         // far larger than a password request
  TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, "a large /auth body was decoded and copied");
  TEST_ASSERT_NULL_MESSAGE(adminH1, "the oversized body was taken");
  std::string longPwd(200, 'p');                                     // ... but long passphrases still fit
  postPasswords("{\"oldadmin\":\"" + longPwd + "\",\"newadmin\":\"" + longPwd + "\",\"newuser\":\"" + longPwd + "\"}");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("Passwords reset.", server.responses.back().body.c_str(), "three 200-character passwords were refused");
  postPasswords("{\"oldadmin\":\"" + longPwd + "\",\"newadmin\":\"\"}");
  TEST_ASSERT_NULL(adminH1);
}

static void test_feed_list(void){
  request({}); handleGetFeedList();
  JsonDocument d = lastJson();
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_EQUAL_STRING("Voltage", d[0]["tag"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("Volts", d[0]["name"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("IVVolts", d[0]["id"].as<const char*>());   // VT: one voltage feed
  TEST_ASSERT_EQUAL_STRING("IPMain", d[1]["id"].as<const char*>());    // CT: power and energy feeds
  TEST_ASSERT_EQUAL_STRING("IEMain", d[2]["id"].as<const char*>());
  bool total = false; for(JsonObject o : d.as<JsonArray>()) total |= String(o["id"].as<const char*>()) == "OPTotal";
  TEST_ASSERT_TRUE(total);
}

// B140: deleting an ESP (SPIFFS) file that isn't there said OK; it answers BAD PATH, as for the SD card.
static void test_spiffs_delete_answer(void){
  hostSpiffs["/a.txt"] = "x";
  request({{"path", "/esp_spiffs/a.txt"}}); handleDelete();
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_INT(0, hostSpiffs.count("/a.txt"));
  request({{"path", "/esp_spiffs/a.txt"}}); handleDelete();
  TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, "a missing ESP file was reported deleted");
}

static void test_directory_listing(void){
  SD.reset(); SD.mkdir("/iotawatt");
  SD.create("/index.htm"); SD.create("/iotawatt/iotamsgs.txt");
  request({{"dir", "/"}}); printDirectory();
  JsonDocument d = lastJson();
  TEST_ASSERT_EQUAL_STRING("esp_spiffs", d[0]["name"].as<const char*>());
  bool dir = false, file = false;
  for(JsonObject o : d.as<JsonArray>()){
    dir |= String(o["name"].as<const char*>()) == "iotawatt" && String(o["type"].as<const char*>()) == "dir";
    file |= String(o["name"].as<const char*>()) == "index.htm" && String(o["type"].as<const char*>()) == "file";
  }
  TEST_ASSERT_TRUE(dir); TEST_ASSERT_TRUE(file);
  request({{"dir", "/nope"}}); printDirectory();
  TEST_ASSERT_EQUAL_INT(500, server.responses.back().code);
}

// B27 at the web layer: a headerless JSON /query past the time budget aborts the transfer.
static void test_query_streaming_and_timeout_abort(void){
  request({{"select", "[time.utc.unix,Main.watts]"}, {"begin", std::to_string(T0)}, {"end", std::to_string(T0 + 7200)},
           {"group", "1h"}, {"format", "json"}});
  handleQuery();
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, server.content), server.content.c_str());
  TEST_ASSERT_EQUAL_INT(2, d.size());
  TEST_ASSERT_FALSE(server.client().stopped);
  // One successful 1.2 s chunk, then a stalled peer on the second write.
  request({{"select", "[time.utc.unix,Main.watts]"}, {"begin", std::to_string(T0)}, {"end", std::to_string(T0 + 3 * 3600)},
           {"group", "5s"}, {"format", "json"}, {"limit", "none"}});
  server.millisPerChunk = 1200;
  server.client().stallAt = 2;
  auto start = millis();
  handleQuery();
  TEST_ASSERT_EQUAL_UINT32(4200, millis()-start);
  TEST_ASSERT_FALSE(server.client().finalChunk);
  TEST_ASSERT_TRUE(server.client().stopped);                            // transfer aborted: no final chunk
  JsonDocument partial; TEST_ASSERT_TRUE((bool)deserializeJson(partial, server.content));   // incomplete, not a valid array
  bool logged = false; for(auto& l : hostLog) logged |= l.find("time limit reached") != std::string::npos;
  TEST_ASSERT_TRUE(logged);
}

static void test_dst_unsigned_range(void){
  for(uint32_t begin : {2147483647u, 2147483648u, 2208988800u, UINT32_MAX - 60}){
    request({{"begin", std::to_string(begin)}, {"end", std::to_string(begin + 60)}});
    handleDSTtest();
    auto& r = server.responses.back();
    TEST_ASSERT_EQUAL_INT(200, r.code);
    TEST_ASSERT_TRUE(r.body.rfind("UTC " + std::to_string(begin) + ",", 0) == 0);
    TEST_ASSERT_TRUE(r.body.find("\r\nUTC " + std::to_string(begin + 60) + ",") != std::string::npos);
    TEST_ASSERT_EQUAL_INT(2, std::count(r.body.begin(), r.body.end(), '\n'));
  }
  for(const char* bad : {"", "-1", "+1", "42x", "4294967296", "9"}){
    request({{"begin", bad}, {"end", "8"}}); handleDSTtest();
    TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
    request({{"begin", "10"}, {"end", bad}}); handleDSTtest();
    TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  }
}

// ---- InfluxDB v1 reconfiguration (here, not in test_uploaders: that suite replaces operator
// new/delete to count heap use, which hides allocation mismatches from AddressSanitizer) ----
// B63: a new configuration with a retention policy freed the old one with delete instead of
// delete[] (AddressSanitizer: alloc-dealloc-mismatch).
static void test_influxdb_v1_reconfig_retention(void){
  influxDB_uploader* u = new influxDB_uploader;
  for(int rev = 1; rev <= 2; rev++){
    std::string cfg = "{\"type\":\"influxdb\",\"revision\":" + std::to_string(rev) + ",\"url\":\"http://influx.lan:8086\","
      "\"database\":\"iotawatt\",\"retp\":\"autogen\",\"postInterval\":10,"
      "\"outputs\":[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"}]}";
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  }
  delete u;
  for(serviceBlock* b : hostServices) delete b;                     // the stand-in scheduler's blocks
  hostServices.clear();
}

// The data plane (user login): readings and status only. Directory listings and diagnostics need admin
// (Docs/api.rst); the endpoints Home Assistant and other integrations read stay user-level.
static void test_user_login_gets_data_only(void){
  hostAdminResult = false;
  auto get = [](const char* uri, std::initializer_list<std::pair<const char*, std::string>> a) -> int {
    request(a); server._uri = uri; server._method = HTTP_GET; webGuard = WebGuard(); handleRequest();
    return server.responses.empty() ? 0 : server.responses.back().code;
  };
  TEST_ASSERT_EQUAL_INT(401, get("/list", {{"dir", "/iotawatt"}}));
  TEST_ASSERT_EQUAL_INT(401, get("/DSTtest", {{"begin", "0"}, {"end", "0"}}));
  TEST_ASSERT_EQUAL_INT(401, get("/config.txt", {}));
  TEST_ASSERT_EQUAL_INT(200, get("/status", {{"wifi", "yes"}}));
  TEST_ASSERT_EQUAL_INT(200, get("/status", {{"inputs", "yes"}, {"outputs", "yes"}}));
  TEST_ASSERT_EQUAL_INT(200, get("/feed/list.json", {}));
  TEST_ASSERT_NOT_EQUAL(401, get("/query", {{"show", "series"}}));
  hostAdminResult = true;
}

// F18: the Wi-Fi page's network change: validated, answered, then started; one at a time. The scan
// answers 202 while it runs.
static void test_wifi_change_and_scan(void){
  hostWifiSwitches.clear(); hostWifiSwitching = false;
  auto post = [](const char* ssid, const char* psk) -> const HostResponse& {
    request({{"ssid", ssid}, {"psk", psk}}); server._uri = "/wifi"; server._method = HTTP_POST; webGuard = WebGuard(); handleRequest();
    return server.responses.back();
  };
  TEST_ASSERT_EQUAL_INT(400, post("", "longenough").code);
  TEST_ASSERT_EQUAL_INT(400, post("Home", "short").code);
  TEST_ASSERT_EQUAL_INT(0, (int)hostWifiSwitches.size());
  hostWifiRefuse = true;
  int refused = post("Home", "longenough").code;
  hostWifiRefuse = false;
  TEST_ASSERT_EQUAL_INT(503, refused);
  const HostResponse& ok = post("Home", "longenough");
  TEST_ASSERT_EQUAL_INT(202, ok.code);
  TEST_ASSERT_TRUE(ok.body.find("goes back to TestNet") != std::string::npos);
  TEST_ASSERT_EQUAL_INT(1, (int)hostWifiSwitches.size());
  TEST_ASSERT_EQUAL_STRING("Home", hostWifiSwitches[0].first.c_str());
  hostWifiSwitching = true;
  TEST_ASSERT_EQUAL_INT(409, post("Other", "longenough").code);
  hostWifiSwitching = false;
  hostWifiScan = "";
  request({}); server._uri = "/wifi/scan"; server._method = HTTP_GET; handleRequest();
  TEST_ASSERT_EQUAL_INT(202, server.responses.back().code);
  hostWifiScan = "[{\"ssid\":\"Home\",\"rssi\":-50}]";
  request({}); server._uri = "/wifi/scan"; server._method = HTTP_GET; handleRequest();
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING(hostWifiScan.c_str(), server.responses.back().body.c_str());
  hostAdminResult = false;                                         // control plane: admin only
  TEST_ASSERT_EQUAL_INT(401, post("Home", "longenough").code);
  hostAdminResult = true;
}

static void useSetupSocket(){
  server.client().netifIndex = SOFTAP_IF + 1;
  server.client().local = WiFi.softAPIP();
}

static void checkLanStatus(){
  request({{"stats", ""}}); server._uri = "/status";
  server.client().ip = IPAddress(192,168,4,20);
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE,
                    webRequestHook("GET", "/status", &server.client(), nullptr));
  handleRequest();
  TEST_ASSERT_TRUE(lastJson()["stats"].is<JsonObject>());
}

static void test_routed_peer_before_setup(){
  WiFi.staIP = IPAddress(10,20,0,5);
  checkLanStatus();
}

static void test_buffered_ap_socket_when_station_reuses_address(){
  hostPortal = true; WiFi.mode |= WIFI_AP; webSetupNetwork();
  request({});
  auto& client = server.client();
  client.netifIndex = SOFTAP_IF + 1;
  client.ip = IPAddress(192,168,4,20);
  client.local = WiFi.softAPIP();
  hostPortal = false; WiFi.mode = 1; WiFi.staIP = client.local;
  webCloseSetupNetwork();
  webPollSetupNetwork();
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, webRequestHook("POST", "/edit", &client, nullptr));
  handleRequest();
  TEST_ASSERT_TRUE(client.stopped && server.responses.empty());
  checkLanStatus(); // same addresses, new connection on STA
}

static void test_lost_socket_binding_never_reaches_lan(){
  hostPortal = true; WiFi.mode |= WIFI_AP; webSetupNetwork();
  request({{"stats", ""}}); server._uri = "/status";
  auto& client = server.client();
  client.netifIndex = SOFTAP_IF + 1; client.local = WiFi.softAPIP();
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, webRequestHook("GET", "/status", &client, nullptr));
  client.netifIndex = 0; client.local = IPAddress(); // PCB lost while parsing headers
  handleRequest();
  TEST_ASSERT_TRUE(client.stopped && server.responses.empty());
}

static void test_routed_peer_during_setup(){
  WiFi.staIP = IPAddress(10,20,0,5);
  hostPortal = true; WiFi.mode |= WIFI_AP; webSetupNetwork();
  checkLanStatus();
}

static void test_routed_peer_immediately_after_close(){
  WiFi.staIP = IPAddress(10,20,0,5);
  WiFi.mode |= WIFI_AP; webSetupNetwork();
  WiFi.mode = 1; webCloseSetupNetwork();
  checkLanStatus();
}

static void test_station_leased_setup_address(){
  WiFi.staIP = WiFi.softAPIP();
  checkLanStatus();
  webSetupNetwork(); webCloseSetupNetwork(); // a new STA socket is usable immediately
  checkLanStatus();
}

static void test_routed_peer_after_setup_drain(){
  WiFi.staIP = IPAddress(10,20,0,5);
  WiFi.mode |= WIFI_AP; webSetupNetwork();
  WiFi.mode = 1; webCloseSetupNetwork();
  request({}); server.client().netifIndex = SOFTAP_IF + 1; server.client().ip = IPAddress(192,168,4,20);
  hostMillis += 15000; webPollSetupNetwork(); // even beyond the former drain deadline
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, webRequestHook("POST", "/edit", &server.client(), nullptr));
  checkLanStatus();
}

static void test_station_lan_overlaps_default_setup_subnet(){
  WiFi.staIP = IPAddress(192,168,4,20); wifiConnectTime = 1;
  for(bool open : {false, true}){
    hostPortal = open;
    if(open){ WiFi.apIP = IPAddress(192,168,244,1); webSetupNetwork(); }
    request({{"stats", ""}, {"wifi", ""}}); server._uri = "/status";
    server.client().ip = IPAddress(192,168,4,50);
    TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, webRequestHook("GET", "/status", &server.client(), nullptr));
    handleRequest();
    auto status = lastJson();
    TEST_ASSERT_TRUE(status["stats"].is<JsonObject>());
    TEST_ASSERT_EQUAL_STRING("192.168.244.1", status["wifi"]["setupIP"].as<const char*>());
  }
  server.client().netifIndex = SOFTAP_IF + 1; server.client().ip = IPAddress(192,168,244,50);
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, webRequestHook("POST", "/edit", &server.client(), nullptr));
}

static void test_fallback_setup_origin(){
  hostPortal = true; WiFi.apIP = IPAddress(192,168,244,1); webSetupNetwork();
  auto submit = [](const char* host, const char* origin){
    request({{"ssid", "test"}}); useSetupSocket(); server._uri = "/wifi"; server._method = HTTP_POST;
    server.reqHeaders["Host"] = host; server.reqHeaders["Origin"] = origin;
    handleRequest(); return server.responses.back().code;
  };
  TEST_ASSERT_EQUAL(202, submit("192.168.244.1", "http://192.168.244.1"));
  TEST_ASSERT_EQUAL(428, submit("192.168.4.1", "http://192.168.244.1"));
  TEST_ASSERT_EQUAL(428, submit("192.168.244.1", "http://192.168.4.1"));
  request({}); useSetupSocket(); handleRequest();
  TEST_ASSERT_EQUAL_STRING("http://192.168.244.1/", server.sentHeaders["Location"].c_str());
}

static void test_setup_peer_on_station_address(){
  hostPortal = true; WiFi.mode |= WIFI_AP; webSetupNetwork();
  request({{"stats", ""}}); server._uri = "/status";
  auto& client = server.client();
  client.netifIndex = SOFTAP_IF + 1; client.ip = IPAddress(192,168,4,73); // local address is still the station's
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, webRequestHook("GET", "/status", &client, nullptr));
  handleRequest();
  TEST_ASSERT_EQUAL(302, server.responses.back().code); // captive redirect, not LAN data
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, webRequestHook("POST", "/wifi", &client, nullptr));
  for(auto path : {"/edit", "/update/upload", "/auth"})
    TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, webRequestHook("POST", path, &client, nullptr));
}

static void test_buffered_setup_socket_after_close(){
  webSetupNetwork();
  hostPortal = false; WiFi.mode = 1; // SDK already dropped the AP mode bit
  request({});
  auto& client = server.client();
  auto hook = [&](){ return webRequestHook("GET", "/", &client, nullptr); };
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, hook()); // live LAN
  client.netifIndex = SOFTAP_IF + 1; client.local = WiFi.softAPIP();
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook());
  client.local = WiFi.localIP(); client.ip = IPAddress(192,168,4,254);
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook());
  client.netifIndex = STATION_IF + 1; client.ip = IPAddress(192,168,5,1);
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, hook());
}

static void test_ap_hook_preserves_lan_polling(){
  hostPortal = true; WiFi.mode |= WIFI_AP; webSetupNetwork(); hostSetupUses = 0;
  request({{"stats", ""}}); server._uri = "/status";
  auto hook = [](const char* method, const char* path){
    return webRequestHook(method, path, &server.client(), nullptr);
  };
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, hook("GET", "/status"));
  handleRequest();
  TEST_ASSERT_TRUE(lastJson()["stats"].is<JsonObject>());
  TEST_ASSERT_EQUAL(0, hostSetupUses);
  server.client().local = IPAddress(); // not a valid STA endpoint during a mode change
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook("GET", "/status"));
  request({}); useSetupSocket();
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook("POST", "/update/upload"));
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook("POST", "/edit"));
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, hook("GET", "/"));
  server.reqHeaders["Host"] = "192.168.4.1"; handleRequest();
  TEST_ASSERT_EQUAL(200, server.responses.back().code);
  TEST_ASSERT_EQUAL(1, hostSetupUses);
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE, hook("POST", "/wifi"));
  hostPortal = false; // AP mode still draining
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP, hook("POST", "/wifi"));
}

static void test_setup_portal_is_only_for_local_admin_wifi_changes(){
  hostPortal = true; webSetupNetwork();
  hostWifiSwitches.clear();
  request({}); useSetupSocket(); server._uri = "/command"; server.argv["restart"] = "yes";
  handleRequest();
  TEST_ASSERT_EQUAL(302, server.responses.back().code);
  TEST_ASSERT_EQUAL(0, ESP.restarts);
  request({}); useSetupSocket(); server.reqHeaders["Host"] = "192.168.4.1";
  hostAdminResult = false; handleRequest(); hostAdminResult = true;
  TEST_ASSERT_EQUAL(401, server.responses.back().code);
  auto submit = [](const char* origin, const char* host = "192.168.4.1"){
    request({{"ssid", "test"}}); useSetupSocket(); server._uri = "/wifi"; server._method = HTTP_POST;
    server.reqHeaders["Host"] = host; server.reqHeaders["Origin"] = origin;
    handleRequest();
    return server.responses.back().code;
  };
  TEST_ASSERT_EQUAL(428, submit("http://other.invalid"));
  TEST_ASSERT_EQUAL(428, submit("http://192.168.4.1", "other.invalid"));
  hostAdminResult = false;
  TEST_ASSERT_EQUAL(401, submit("http://192.168.4.1"));
  hostAdminResult = true;
  TEST_ASSERT_TRUE(hostWifiSwitches.empty());
  TEST_ASSERT_EQUAL(202, submit("http://192.168.4.1"));
  TEST_ASSERT_EQUAL(1, hostWifiSwitches.size());
}

// ---- overload guard (webGuard.cpp) ----
static void test_guard_cost(void){
  TEST_ASSERT_EQUAL_INT(webPoll, webRequestCost("/status"));
  TEST_ASSERT_EQUAL_INT(webPoll, webRequestCost("/query"));
  TEST_ASSERT_EQUAL_INT(webHeavy, webRequestCost("/feed/data.json"));
  TEST_ASSERT_EQUAL_INT(webHeavy, webRequestCost("/feed/list.json"));
  TEST_ASSERT_EQUAL_INT(webLight, webRequestCost("/"));
  TEST_ASSERT_EQUAL_INT(webLight, webRequestCost("/index.htm"));
  TEST_ASSERT_EQUAL_INT(webLight, webRequestCost("/statusx"));
  TEST_ASSERT_EQUAL_INT(webLight, webRequestCost("/nullreq"));
  TEST_ASSERT_EQUAL_INT(webLight, webRequestCost(nullptr));
  TEST_ASSERT_EQUAL_INT(webHeavy, webRequestCost("/status", true));    // stats
  TEST_ASSERT_EQUAL_INT(webPoll, webRequestCost("/query", true));
}

// A burst of WEB_GUARD_BURST heavy requests passes, the next is too fast; tokens come back one per
// WEB_GUARD_REFILL_MS, never more than the burst, also across the millis() wrap. Light requests
// never take a token.
static void test_guard_bucket(void){
  for(uint32_t start : {1000u, 0xFFFFF000u}){
    WebGuard g; uint32_t t = start;
    for(int i = 0; i < WEB_GUARD_BURST; i++) TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t));
    TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t));
    TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webLight, 40000, t));
    t += WEB_GUARD_REFILL_MS - 1;
    TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t));
    t += 1;
    TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t));
    TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t));
    t += 3600000;                                                      // an hour idle: full burst, no more
    for(int i = 0; i < WEB_GUARD_BURST; i++) TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t));
    TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t));
    for(int i = 0; i < 50; i++){                                      // steady 1 per refill period: all pass
      t += WEB_GUARD_REFILL_MS;
      TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t));
    }
  }
}

// Each caller has its own bucket: one polling too fast doesn't take the others' requests. A fifth
// caller reuses the least recently used bucket (fresh, full).
static void test_guard_per_client(void){
  WebGuard g; uint32_t t = 1000;
  const uint32_t ha = 0x0A01A8C0, ui = 0x0B01A8C0, script = 0x0C01A8C0;
  for(int i = 0; i < 50; i++) webGuardCheck(g, webHeavy, 40000, t, script);       // flat out
  TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t, script));
  for(int i = 0; i < WEB_GUARD_BURST; i++){
    TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t, ha));
    TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t, ui));
  }
  TEST_ASSERT_EQUAL_INT(webGuardTooFast, webGuardCheck(g, webHeavy, 40000, t, ha));
  t += 10;
  webGuardCheck(g, webHeavy, 40000, t, 4);                                         // 4th caller
  t += 10;
  webGuardCheck(g, webHeavy, 40000, t, 5);                                         // 5th: reuses script's (oldest)
  t += 10;
  TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t, script)); // back fresh, evicting ha
  TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 40000, t, ha));     // ha too (fresh again)
}

// B142: a Digest 401 challenge reaches no handler, so it takes no token; the authenticated request that
// follows takes one. Without the fix the challenges alone spend the burst, and the integration's first
// real request is answered 503 (Home Assistant polls with Digest, so every request is a challenge first).
static void test_guard_challenge_is_free(void){
  webGuard = WebGuard();
  hostMillis = 500000;
  for(int i = 0; i < 20; i++){
    hostAuthResult = false;                          // as an unauthenticated request arrives
    request({{"wifi", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
    hostAuthResult = true;                           // restored before the assert, so a failure doesn't leak
    TEST_ASSERT_EQUAL_INT_MESSAGE(401, server.responses.back().code, "a challenge was charged (and then refused)");
  }
  for(int i = 0; i < WEB_GUARD_BURST; i++){
    request({{"wifi", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
    TEST_ASSERT_NOT_EQUAL_MESSAGE(503, server.responses.back().code, "the burst was spent on challenges");
  }
  request({{"wifi", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
  TEST_ASSERT_EQUAL_INT_MESSAGE(503, server.responses.back().code, "the bucket must still protect the handler");
  hostAuthResult = true;
}

// B142: one Home Assistant poll is 7 heavy requests back to back (connect() runs twice: /status?wifi
// twice, then inputs&outputs, show=series and three selects; its Digest handshakes are free now). A
// burst of 6 covered three of them, so the poll was refused 503 partway through; 10 covers it.
static void test_guard_home_assistant_poll(void){
  webGuard = WebGuard();
  hostMillis = 600000;
  auto heavy = [](const char* uri, std::initializer_list<std::pair<const char*, std::string>> a) -> int {
    hostMillis += 20;                                  // one request round trip on the LAN
    request(a); server._uri = uri; server._method = HTTP_GET; handleRequest();
    return server.responses.empty() ? 0 : server.responses.back().code;
  };
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/status", {{"wifi", "yes"}}), "poll 1 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/status", {{"wifi", "yes"}}), "poll 2 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/status", {{"inputs", "yes"}, {"outputs", "yes"}}), "poll 3 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/query", {{"show", "series"}}), "poll 4 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/query", {{"select", "[time,Main.watts]"}, {"begin", "s-30s"}, {"end", "s"}, {"group", "30s"}}), "poll 5 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/query", {{"select", "[time.iso,Main.watts]"}, {"begin", "y"}, {"end", "s"}, {"group", "all"}}), "poll 6 of 7 refused");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(503, heavy("/query", {{"select", "[time,Main.watts]"}, {"begin", "s-30s"}, {"end", "s"}, {"group", "30s"}}), "poll 7 of 7 refused");
  webGuard = WebGuard();                               // the boundary: a full burst is served, one more is not
  hostMillis += 10;
  for(int i = 0; i < WEB_GUARD_BURST; i++){
    request({{"wifi", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
    TEST_ASSERT_NOT_EQUAL_MESSAGE(503, server.responses.back().code, "inside the burst");
  }
  request({{"wifi", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
  TEST_ASSERT_EQUAL_INT_MESSAGE(503, server.responses.back().code, "past the burst");
}

// B127: a query whose client went away stops at once, instead of reading the rest of the log for nobody
// (it used to run out its whole 60 s budget).
static void test_query_stops_when_client_gone(void){
  auto run = [](int writesBeforeGone) -> size_t {
    server.reset(); server._uri = "/query"; server._method = HTTP_GET;
    server.argv = {{"select", "[time.utc.unix,Main.watts]"}, {"begin", std::to_string(T0)},
                   {"end", std::to_string(T0 + 3600)}, {"group", "5s"}, {"format", "csv"}};
    webGuard = WebGuard();
    server.sendsBeforeGone = writesBeforeGone;
    handleQuery();
    return server.content.size();
  };
  size_t full = run(-1);
  TEST_ASSERT_TRUE_MESSAGE(full > 3 * WebStream::maxFrameBytes, "the fixture must give several chunks");
  size_t partial = run(3);
  TEST_ASSERT_TRUE_MESSAGE(partial <= 3 * WebStream::maxFrameBytes, "the query kept streaming to a client that had gone");
  TEST_ASSERT_TRUE_MESSAGE(partial < full, "nothing was cut short");
}

static void test_graph_progress_and_continuation(){
  auto graph = [](unsigned ms, const char* format){
    request({{"select","[time.unix,Main.watts,Spare.watts,Total.watts,Volts.volts]"},{"begin","s-3h"},{"end","s"},
             {"group","10s"},{"header","yes"},{"format",format}});
    server.millisPerChunk = ms;
    handleQuery();
  };
  graph(0,"json");
  auto expected = server.content;
  auto start = millis();
  graph(200,"json");
  printf("Graph: %zu bytes in %u ms\n",server.content.size(),millis()-start);
  TEST_ASSERT_TRUE(server.client().finalChunk && millis()-start > 3000 && server.content == expected);
  hostReadMs = 60;
  start = millis();
  graph(1200,"json");
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000,millis()-start);
  auto d = lastJson();
  TEST_ASSERT_TRUE(server.client().finalChunk && d["timeout"] == true && d["limit"].as<uint32_t>() > T0);
  start = millis();
  graph(1200,"csv");
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000,millis()-start);
  hostReadMs = 0;
  TEST_ASSERT_TRUE(server.client().finalChunk && server.content.find("(time limit)") != std::string::npos);
}

// The same long CSV on both transports. A 250 ms log read crosses
// the hard cap mid-row (9,750 ms -> 10,000), after a successful frame.
static void test_csv_hard_expiry(){
  std::string complete;
  for(bool http10 : {false,true}){
    for(unsigned readMs : {0u,250u}){
      request({{"select","[time.iso,Main.watts,Spare.watts,Total.watts,Volts.volts]"},
               {"begin","s-3h"},{"end","s"},{"group","10s"},{"format","csv"}});
      auto& c = server.client(); c.http10 = http10;
      uint32_t start = millis();
      hostReadMs = readMs;
      handleQuery();
      hostReadMs = 0;
      TEST_ASSERT_EQUAL(200, server.responses.at(0).code);
      TEST_ASSERT_EQUAL(!http10 && !readMs, c.finalChunk);
      TEST_ASSERT_EQUAL(http10 || readMs, c.stopped);
      if(!readMs){
        if(!http10) complete = server.content;
        TEST_ASSERT_TRUE(server.content == complete);
      } else {
        TEST_ASSERT_EQUAL_UINT32(10000, millis()-start);
        TEST_ASSERT_TRUE(!server.content.empty() && server.content.size() < complete.size());
        TEST_ASSERT_TRUE(complete.compare(0,server.content.size(),server.content) == 0);
      }
    }
  }
}

static void test_query_oom_and_retry(){
  for(bool series : {true, false}){
    // Scratch space, the query itself, both columns and both endpoint records.
    for(int k=0; k <= (series ? 1 : 5); ++k){
      for(bool fault : {true, false}){
        if(series) request({{"show","series"}});
        else request({{"select","[time,Main.wh]"},{"begin","y"},{"end","s"},{"group","all"}});
        hostFailNothrowArraySize = fault && !k ? (series ? 64 : 24) : 0;
        failQueryAlloc = fault ? k : 0;
        handleQuery();
        failQueryAlloc = 0;
        hostFailNothrowArraySize = 0;
        TEST_ASSERT_EQUAL(1, server.responses.size());
        TEST_ASSERT_EQUAL(fault ? 503 : 200, server.responses.front().code);
        TEST_ASSERT_EQUAL(!fault, server.client().finalChunk);
        if(fault) TEST_ASSERT_TRUE(server.content.empty() && !server.client().writes);
      }
    }
  }
}

static void test_query_total_budget(){
  request({{"select","[Main.wh]"},{"begin","y"},{"end","s"},{"group","all"}});
  hostReadMs = 5000;
  handleQuery(); hostReadMs = 0;
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  TEST_ASSERT_FALSE(server.client().writes);
  TEST_ASSERT_TRUE(server.sentHeaders.count("Retry-After"));
  request({{"select","[time.unix,Main.watts]"},{"begin","s-3h"},{"end","s"},{"group","5s"}});
  server.millisPerChunk = 2400;
  auto start = millis();
  handleQuery();
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000, millis()-start);
  TEST_ASSERT_TRUE(server.client().stopped && !server.client().finalChunk);
}

static void test_slow_query_setup(){
  // A single group prefetches both endpoints before committing to a 200.
  auto query = [](uint32_t readMs){
    request({{"select","[Main.wh]"},{"begin","d"},{"end","s"},{"group","all"}});
    hostReadMs = readMs;
    uint32_t start = millis();
    handleQuery(); hostReadMs = 0;
    TEST_ASSERT_EQUAL_UINT32(2*readMs, millis()-start);
    TEST_ASSERT_EQUAL(1,server.responses.size());
  };
  query(4899);
  TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
  TEST_ASSERT_TRUE(server.client().finalChunk && !server.client().stopped);
  for(auto delayMs : {4950, 4900}){
    query(delayMs);
    TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
    TEST_ASSERT_FALSE(server.client().writes);
    TEST_ASSERT_EQUAL_STRING("60",server.sentHeaders["Retry-After"].c_str());
    TEST_ASSERT_TRUE(server.responses.at(0).body.find("/xfer/") == std::string::npos);
  }
}

static void test_stream_low_heap_stack_fallback(){
  // Below WEB_GUARD_MIN_HEAP + 1024 + 2048 headroom, WebStream skips heap alloc
  // and falls back to the 256 B stack buffer while preserving headers, framing, and body.
  const char* wantStatus = R"({"inputs":[{"channel":0,"Vrms":120.5,"Hz":60,"phase":0},{"channel":1,"Watts":"900","Pf":0.9,"phase":0,"lastphase":0},{"channel":2,"Watts":"0","Pf":0,"phase":0,"lastphase":0}],"outputs":[{"name":"Total","units":"Watts","value":900}]})";
  chans[1]->_lastPhase = chans[2]->_lastPhase = 0;
  statRecord = IotaLogRecord(); statRecord.accum1[0] = 120.5; statRecord.accum2[0] = 60;
  statRecord.accum1[1] = 900; statRecord.accum2[1] = 1000;

  // Low-heap fallback: header written separately, body chunked in <=243 B frames.
  ESP.freeHeap = 8000;
  ESP.maxBlock = 7500;
  request({{"inputs","yes"},{"outputs","yes"}});
  handleStatus();
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_TRUE(server.client().writes >= 2);
  TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", server.client().capturedHeader);
  TEST_ASSERT_EQUAL_STRING(wantStatus, server.content.c_str());

  // Multi-chunk query over 256 B stack fallback.
  request({{"select","[time.utc.unix,Main.watts]"},{"begin",std::to_string(T0)},{"end",std::to_string(T0 + 300)},{"group","5s"},{"format","csv"}});
  handleQuery();
  TEST_ASSERT_TRUE(server.client().finalChunk);
  std::string fallbackCsv = server.content;
  unsigned fallbackWrites = server.client().writes;

  // Null-allocation branch: gate passes (large maxBlock), but new(std::nothrow) returns null.
  // Must fall back cleanly to the 256 B stack buffer with identical headers, framing, and body.
  ESP.freeHeap = 40000;
  ESP.maxBlock = UINT32_MAX;
  hostFailedNothrowArrays = 0;
  hostFailNothrowArraySize = WebStream::maxFrameBytes;
  request({{"inputs","yes"},{"outputs","yes"}});
  handleStatus();
  unsigned nullStatusWrites = server.client().writes;
  bool nullStatusFinal = server.client().finalChunk;
  std::string nullStatusHeader = server.client().capturedHeader;
  std::string nullStatusBody = server.content;
  request({{"select","[time.utc.unix,Main.watts]"},{"begin",std::to_string(T0)},{"end",std::to_string(T0 + 300)},{"group","5s"},{"format","csv"}});
  handleQuery();
  hostFailNothrowArraySize = 0;
  TEST_ASSERT_EQUAL_UINT32(2, hostFailedNothrowArrays);
  TEST_ASSERT_TRUE(nullStatusFinal);
  TEST_ASSERT_TRUE(nullStatusWrites >= 2);
  TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", nullStatusHeader.c_str());
  TEST_ASSERT_EQUAL_STRING(wantStatus, nullStatusBody.c_str());
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_EQUAL_UINT32(fallbackWrites, server.client().writes);
  TEST_ASSERT_EQUAL_STRING(fallbackCsv.c_str(), server.content.c_str());

  // Healthy heap: 1024 B heap coalescing path produces identical body in fewer writes.
  ESP.freeHeap = 40000;
  ESP.maxBlock = UINT32_MAX;
  request({{"select","[time.utc.unix,Main.watts]"},{"begin",std::to_string(T0)},{"end",std::to_string(T0 + 300)},{"group","5s"},{"format","csv"}});
  handleQuery();
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_EQUAL_STRING(fallbackCsv.c_str(), server.content.c_str());
  TEST_ASSERT_TRUE(server.client().writes < fallbackWrites);
}

static void test_stream_connection_scope(){
  request({{"show","series"}});
  server.client().setTimeout(7890);
  server.client().setNoDelay(false);
  server.client().sawNoDelay = false;
  handleQuery();
  TEST_ASSERT_EQUAL(7890,server.client().getTimeout());
  TEST_ASSERT_TRUE(server.client().sawNoDelay);
  TEST_ASSERT_FALSE(server.client().getNoDelay());
  TEST_ASSERT_EQUAL_UINT32(1, server.client().writes); // header + chunk + 0\r\n\r\n coalesced into 1 write
}

static void test_stream_deadline(){
  for(int kind=0; kind<3; ++kind){
    if(kind==0) request({{"stats","yes"},{"inputs","yes"}});
    if(kind==1) request({{"show","series"}});
    if(kind==2) request({{"select","[Main.watts]"},{"begin","d"},{"end","s"},{"group","5s"}});
    server.millisPerChunk = 10000;
    auto start = millis();
    if(kind==0) handleStatus(); else handleQuery();
    TEST_ASSERT_TRUE(server.client().stopped && !server.client().finalChunk);
    TEST_ASSERT_LESS_OR_EQUAL(3000, millis()-start);
  }
}

static void test_stream_short_write(){
  for(bool http10 : {false,true}){
    request({{"show","series"}});
    auto& c = server.client(); c.capture = true; c.http10 = http10;
    handleQuery();
    TEST_ASSERT_EQUAL(http10,c.stopped);
    TEST_ASSERT_EQUAL_UINT32(1, c.writes);
    char size[16]; snprintf(size,sizeof size,"%zx\r\n",server.content.size());
    auto wire = c.written.substr(c.written.find("\r\n\r\n")+4);
    TEST_ASSERT_TRUE(wire == (http10 ? server.content : size + server.content + "\r\n0\r\n\r\n"));
  }
  // Single-write short write on small response.
  request({{"show","series"}});
  server.client().shortAt = 1;
  handleQuery();
  TEST_ASSERT_TRUE(server.client().stopped && !server.client().finalChunk);
  TEST_ASSERT_EQUAL(1, server.client().writes);
  // Multi-chunk short write: first frame, middle frame, and final frame.
  request({{"select","[time.utc.unix,Main.watts]"},{"begin",std::to_string(T0)},{"end",std::to_string(T0 + 3600)},
           {"group","5s"},{"format","csv"}});
  handleQuery();
  unsigned totalWrites = server.client().writes;
  TEST_ASSERT_TRUE(totalWrites >= 3);
  for(unsigned fail : {1u, 2u, totalWrites}){
    request({{"select","[time.utc.unix,Main.watts]"},{"begin",std::to_string(T0)},{"end",std::to_string(T0 + 3600)},
             {"group","5s"},{"format","csv"}});
    auto& c = server.client(); c.shortAt = fail;
    handleQuery();
    TEST_ASSERT_TRUE(c.stopped && !c.finalChunk);
    TEST_ASSERT_EQUAL(fail, c.writes);
  }
}

static void test_guard_recovery(){
  webGuard = {};
  auto get = [](const char* uri, unsigned heap, unsigned block, bool stats=false){
    request({}); server._uri = uri;
    if(stats) server.argv["stats"] = "yes";
    else if(server._uri == "/query") server.argv["show"] = "series";
    else server.argv["wifi"] = "yes";
    ESP.freeHeap = heap; ESP.maxBlock = block;
    handleRequest();
    ESP.freeHeap = 40000; ESP.maxBlock = UINT32_MAX;
    return server.responses.back().code;
  };
  TEST_ASSERT_EQUAL(503,get("/list",7000,4500));
  TEST_ASSERT_EQUAL(503,get("/status",9999,4500,true));
  TEST_ASSERT_EQUAL(200,get("/status",7000,2048));
  TEST_ASSERT_EQUAL(200,get("/query",7000,2048));
  TEST_ASSERT_EQUAL(503,get("/query",7000,1500));
  ESP.freeHeap = 7000; ESP.maxBlock = 4500;
  hostMillis += 250; webPollSetupNetwork();
  hostMillis += 3000; webPollSetupNetwork();
  hostMillis += 26750;
  TEST_ASSERT_EQUAL(200,get("/query",7000,4500));
  TEST_ASSERT_EQUAL(503,get("/feed/list.json",7000,4500));
  TEST_ASSERT_EQUAL(503,get("/feed/data.json",7000,4500));
  request({}); server._uri = "/edit"; server._method = HTTP_POST;
  server.upload().status = UPLOAD_FILE_START;
  ESP.freeHeap = 9000; handleFileUpload(); ESP.freeHeap = 40000;
  TEST_ASSERT_EQUAL(503,server.responses.back().code);
  TEST_ASSERT_TRUE(server.client().stopped);
  server.upload().status = UPLOAD_FILE_ABORTED; handleFileUpload();
  webGuard = {};
}

static void test_fragmented_heap_sheds_queries_first(){
  webGuard = {};
  auto get = [](bool status, uint32_t block){
    ESP.maxBlock = block;
    if(status) request({{"inputs","yes"},{"outputs","yes"}});
    else request({{"show","series"}});
    server._uri = status ? "/status" : "/query";
    handleRequest();
    ESP.maxBlock = UINT32_MAX;
    return server.responses.back().code;
  };
  TEST_ASSERT_EQUAL(200, get(false, 3500));
  TEST_ASSERT_EQUAL(200, get(true, 3500));
  request({{"download","yes"},{"show","series"}}); server._uri = "/data.csv";
  ESP.maxBlock = 1500; handleRequest(); ESP.maxBlock = UINT32_MAX;
  TEST_ASSERT_EQUAL(503, server.responses.back().code);
  TEST_ASSERT_EQUAL(503, get(false, 4500));
  hostMillis += 2500;
  TEST_ASSERT_EQUAL(503, get(true, 1000)); // restart the recovery timer
  TEST_ASSERT_EQUAL(503, get(true, 4500));
  hostMillis += 1000;
  TEST_ASSERT_EQUAL(503, get(false, 4500));
  hostMillis += 2000;
  TEST_ASSERT_EQUAL(200, get(false, 4500));
  webGuard = {};
}

static void test_guard_low_heap(void){
  WebGuard g;
  TEST_ASSERT_EQUAL_INT(webGuardLowHeap, webGuardCheck(g, webLight, WEB_GUARD_MIN_HEAP - 1, 0));
  TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webLight, WEB_GUARD_MIN_HEAP, 0));
  TEST_ASSERT_EQUAL_INT(webGuardLowHeap, webGuardCheck(g, webHeavy, WEB_GUARD_MIN_HEAP - 1, 0));
  TEST_ASSERT_EQUAL_INT(webGuardLowHeap, webGuardCheck(g, webHeavy, 10000, UINT32_MAX-2000, 0, true, 4096));
  TEST_ASSERT_EQUAL_INT(webGuardOK, webGuardCheck(g, webHeavy, 10000, 1000, 0, true, 4096));
  TEST_ASSERT_EQUAL_UINT32(5, webGuardRetryAfter(webGuardLowHeap));
  TEST_ASSERT_EQUAL_UINT32(1, webGuardRetryAfter(webGuardTooFast));
}

// Through the dispatcher: a caller polling /status too fast gets 503 + Retry-After, the web UI is
// still served, and low memory refuses everything; refusals are logged at most once a minute.
static void test_guard_in_handleRequest(void){
  SD.reset(); hostLog.clear(); webGuard = WebGuard(); ESP.freeHeap = 40000; hostMillis = 5000;
  auto get = [](const char* uri) -> const HostResponse& {
    request({}); server._uri = uri; server._method = HTTP_GET; handleRequest();
    TEST_ASSERT_FALSE(server.responses.empty()); return server.responses.back();
  };
  for(int i = 0; i < WEB_GUARD_BURST; i++) TEST_ASSERT_EQUAL_INT(200, get("/status").code);
  const HostResponse& r = get("/status");
  TEST_ASSERT_EQUAL_INT(503, r.code);
  TEST_ASSERT_EQUAL_STRING("1", server.sentHeaders["Retry-After"].c_str());
  TEST_ASSERT_EQUAL_STRING("Busy, try again shortly\r\n", r.body.c_str()); // kit backs off all routes
  TEST_ASSERT_EQUAL_INT(503, get("/query").code);
  TEST_ASSERT_EQUAL_INT(200, get("/api/v1/info").code);
  TEST_ASSERT_EQUAL_INT(200, get("/").code);                          // embedded web UI: light
  hostMillis += WEB_GUARD_REFILL_MS;
  TEST_ASSERT_EQUAL_INT(200, get("/status").code);
  size_t logged = 0; for(auto& l : hostLog) logged += l.find("webServer: busy") != std::string::npos;
  TEST_ASSERT_EQUAL_INT(1, logged);                                    // once, not per refusal

  ESP.freeHeap = WEB_GUARD_MIN_HEAP - 1; hostMillis += 60000;
  TEST_ASSERT_EQUAL_INT(503, get("/api/v1/info").code);
  TEST_ASSERT_EQUAL_INT(503, get("/").code);
  TEST_ASSERT_EQUAL_STRING("5", server.sentHeaders["Retry-After"].c_str());
  logged = 0; for(auto& l : hostLog) logged += l.find("low memory") != std::string::npos;
  TEST_ASSERT_EQUAL_INT(2, logged);
  ESP.freeHeap = 40000; webGuard = WebGuard();

        // Other callers aren't refused because one polls too fast (B78); the menu bar's device status
        // is light (B79); refusals after the last log line (the first was logged at once, 3 more
        // since) are logged by the next request a minute on (B81).
  hostLog.clear();
  for(int i = 0; i < WEB_GUARD_BURST + 3; i++) get("/status");                    // 192.168.1.10, flat out
  TEST_ASSERT_EQUAL_INT(503, get("/status").code);
  request({}); server._uri = "/status"; server._method = HTTP_GET; server._client.ip = IPAddress(192, 168, 1, 20);
  handleRequest();
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  request({{"device", "yes"}}); server._uri = "/status"; server._method = HTTP_GET; handleRequest();
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);                        // .10 again, but light
  size_t before = hostLog.size();
  hostMillis += 60000;
  TEST_ASSERT_EQUAL_INT(200, get("/").code);
  TEST_ASSERT_EQUAL_INT((int)before + 1, (int)hostLog.size());
  TEST_ASSERT_TRUE(hostLog.back().find("and 3 for coming too fast") != std::string::npos);
  ESP.freeHeap = 40000; webGuard = WebGuard();
}

// ---- embedded web UI (webui.cpp) ----
static std::string gunzip(const uint8_t* d, size_t n){
  z_stream z{}; inflateInit2(&z, 16 + MAX_WBITS);
  z.next_in = (Bytef*)d; z.avail_in = n; std::string out; char buf[16384]; int rc;
  do { z.next_out = (Bytef*)buf; z.avail_out = sizeof buf; rc = inflate(&z, Z_NO_FLUSH); out.append(buf, sizeof buf - z.avail_out); }
  while(rc == Z_OK);
  inflateEnd(&z); TEST_ASSERT_EQUAL_INT(Z_STREAM_END, rc); return out;
}
static std::string readRepoFile(const char* name){
  std::ifstream f(std::string("../SD/") + name, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str();
}

// Every embedded file decompresses to exactly the SD/ source it was built from.
static void test_webui_embedded_matches_sources(void){
  TEST_ASSERT_EQUAL_INT(11, WEBUI_COUNT);
  TEST_ASSERT_EQUAL_STRING("tables.txt", webuiFiles[WEBUI_TABLES].name);
  for(int i = 0; i <= WEBUI_TABLES; i++){
    const webuiFile& f = webuiFiles[i];
    std::string src = readRepoFile(f.name);
    TEST_ASSERT_TRUE_MESSAGE(src.size() > 0, f.name);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(src.size(), f.len, f.name);
    TEST_ASSERT_TRUE_MESSAGE(gunzip(f.gz, f.gzLen) == src, f.name);
  }
}

static void test_webui_find(void){
  TEST_ASSERT_NOT_NULL(webuiFind("/index.htm"));
  TEST_ASSERT_NOT_NULL(webuiFind("/INDEX.HTM"));                       // FAT names are case-insensitive
  TEST_ASSERT_NOT_NULL(webuiFind("iotanav.js"));
  TEST_ASSERT_EQUAL_STRING("text/css", webuiFind("/CnfStyle.css")->type);
  TEST_ASSERT_EQUAL_STRING("text/css", webuiFind("/bootstrap.min.css")->type);
  TEST_ASSERT_EQUAL_STRING("application/javascript", webuiFind("/bootstrap.min.js")->type);
  TEST_ASSERT_EQUAL_STRING("application/javascript", webuiFind("/iotanav.js")->type);
  TEST_ASSERT_EQUAL_STRING("application/javascript", webuiFind("/prism.min.js")->type);  // file editor
  TEST_ASSERT_EQUAL_STRING("application/javascript", webuiFind("/codearea.js")->type);
  const char* not_embedded[] = {"/config.txt", "/recovery/", "/recovery/login", "/favicon.ico", "/", "", "/index.htm/", "/index.html",
                                "/iotawatt/index.htm", "/index.htm.src", "/index", "/graph.htm", "/graph.js",
                                "/graph2.htm", "/graph2.js", "/uplot.min.js", "/uplot.min.css", nullptr};
  for(int i = 0; not_embedded[i]; i++) TEST_ASSERT_NULL_MESSAGE(webuiFind(not_embedded[i]), not_embedded[i]);
  TEST_ASSERT_NULL(webuiFind(nullptr));
}

static const HostResponse& getPath(const char* uri, std::initializer_list<std::pair<const char*, std::string>> a = {}){
  request(a); server._uri = uri; server.reqHeaders["Accept-Encoding"] = "gzip, deflate";   // as browsers send
  TEST_ASSERT_TRUE(loadFromSdCard(String(uri)));
  TEST_ASSERT_FALSE(server.responses.empty()); return server.responses.back();
}

static int staticGet(const char* uri, const char* encoding = "", const std::string& match = ""){
  request({}); server._uri = uri; webGuard = WebGuard();
  if(*encoding) server.reqHeaders["Accept-Encoding"] = encoding;
  if(!match.empty()) server.reqHeaders["If-None-Match"] = match;
  handleRequest();
  TEST_ASSERT_EQUAL_UINT(1, server.responses.size());
  return server.responses.front().code;
}

static void test_theme_static_isolation(){
  SD.reset();
  SD.create("/iotawatt/auth.gz")->size = 12;
  TEST_ASSERT_EQUAL_INT(404, staticGet("/iotawatt/auth", "gzip"));
  for(auto path : {"/backup/app-deadbeef.js", "/themes/x/app-deadbeef0.js",
                   "/user/export-20261221.csv", "/export-20261221.csv"}){
    SD.create(path)->size = 1;
    TEST_ASSERT_EQUAL_INT(200, staticGet(path));
    TEST_ASSERT_EQUAL_STRING("no-cache", server.sentHeaders["Cache-Control"].c_str());
  }
}

static void test_theme_passive_documents(){
  SD.reset();
  for(auto path : {"/themes/x/icon.SVG", "/themes/x/feed.xml"}){
    SD.create((std::string(path)+".gz").c_str())->size = 2;
    TEST_ASSERT_EQUAL_INT(200, staticGet(path, "gzip"));
    TEST_ASSERT_EQUAL_STRING("nosniff", server.sentHeaders["X-Content-Type-Options"].c_str());
    TEST_ASSERT_EQUAL_STRING("default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'; "
        "base-uri 'none'; form-action 'none'", server.sentHeaders["Content-Security-Policy"].c_str());
  }
}

static void test_theme_head(){
  SD.reset(); auto gz = SD.create("/themes/x/app.js.gz"); gz->size = 12;
  TEST_ASSERT_EQUAL_INT(200, staticGet("/themes/x/app.js", "gzip"));
  auto headers = server.sentHeaders;
  unsigned reads = gz->reads;
  for(auto encoding : {"gzip", "gzip;q=0"}){
    request({}); server._uri = "/themes/x/app.js"; server._method = HTTP_HEAD;
    server.reqHeaders["Accept-Encoding"] = encoding;
    handleRequest();
    bool accepts = !strcmp(encoding, "gzip");
    TEST_ASSERT_EQUAL_INT(accepts ? 200 : 406, server.responses.at(0).code);
    if(accepts){
      TEST_ASSERT_TRUE(headers == server.sentHeaders);
      TEST_ASSERT_EQUAL_UINT(12, server.contentLength);
    }
    TEST_ASSERT_TRUE(server.content.empty() && server.responses.at(0).body.empty());
    TEST_ASSERT_EQUAL_UINT(reads, gz->reads);
  }
  request({}); server._uri = "/themes/x/app.js"; server._method = HTTP_HEAD;
  server.reqHeaders["Accept-Encoding"] = "gzip";
  server.reqHeaders["If-None-Match"] = headers.at("ETag");
  server.contentLength = 0;
  handleRequest();
  TEST_ASSERT_EQUAL_INT(304, server.responses.at(0).code);
  TEST_ASSERT_EQUAL_UINT(12, server.contentLength);
  TEST_ASSERT_TRUE(headers == server.sentHeaders);
  TEST_ASSERT_TRUE(server.content.empty() && server.responses.at(0).body.empty());
  TEST_ASSERT_EQUAL_UINT(reads, gz->reads);
}

static int entry(const char* uri, const char* cookie = "",
                 std::initializer_list<std::pair<const char*, std::string>> args = {}){
  request(args); server._uri = uri; webGuard = WebGuard();
  server.reqHeaders["Accept-Encoding"] = "gzip";
  server.reqHeaders["Cookie"] = cookie;
  handleRequest();
  TEST_ASSERT_EQUAL_UINT(1, server.responses.size());
  return server.responses.front().code;
}

static void test_theme_preference(){
  SD.reset();
  hostAdminResult = false;
  int code = entry("/", "sf_theme=classic", {{"theme", "board"}});
  hostAdminResult = true;
  TEST_ASSERT_EQUAL_INT(302, code);
  TEST_ASSERT_EQUAL_STRING("/", server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL_STRING("no-store", server.sentHeaders["Cache-Control"].c_str());
  TEST_ASSERT_EQUAL_STRING("sf_theme=board; Path=/; SameSite=Lax; Max-Age=31536000", server.sentHeaders["Set-Cookie"].c_str());
  TEST_ASSERT_EQUAL_INT(302, entry("/index.htm", "sf_theme=board", {{"theme", ""}}));
  TEST_ASSERT_EQUAL_STRING("sf_theme=; Path=/; SameSite=Lax; Max-Age=0", server.sentHeaders["Set-Cookie"].c_str());
  for(auto id : {"../a", "a/b", "a", "0a", "Board", "boArd", "api", "lib", "board\r\nX: x", "abcdefghijklmnopqrstuvwx"}){
    TEST_ASSERT_EQUAL_INT(400, entry("/", "", {{"theme", id}}));
    TEST_ASSERT_TRUE(server.sentHeaders.empty());
  }
}

static void test_theme_head_does_not_set_cookie(){
  SD.reset();
  TEST_ASSERT_EQUAL_INT(302, entry("/", "", {{"theme", "board"}}));
  TEST_ASSERT_TRUE(server.sentHeaders.count("Set-Cookie"));

  request({{"theme", "board"}}); server._uri = "/"; server._method = HTTP_HEAD;
  webGuard = WebGuard();
  handleRequest();
  TEST_ASSERT_EQUAL_UINT(1, server.responses.size());
  TEST_ASSERT_FALSE(server.sentHeaders.count("Set-Cookie"));
}

static void assertClassic(int status){
  TEST_ASSERT_EQUAL_INT(200, status);
  const auto& body = server.responses.at(0).body;
  TEST_ASSERT_TRUE(gunzip((const uint8_t*)body.data(), body.size()) == readRepoFile("index.htm"));
  TEST_ASSERT_FALSE(server.sentHeaders.count("Location"));
}

// A theme was chosen but can't be shown. The built-in UI gets its name.
static void assertStandsIn(int status, const char* id){
  TEST_ASSERT_EQUAL_INT(302, status);
  const auto expected = std::string("/?ui=classic&fallback=missing:") + id;
  TEST_ASSERT_EQUAL_STRING(expected.c_str(), server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL_STRING("no-store", server.sentHeaders["Cache-Control"].c_str());
}

// gzip.compress(b"x", mtime=0)
static const std::string packedPage("\x1f\x8b\x08\0\0\0\0\0\x02\x03\xab\0\0\x83\x16\xdc\x8c\x01\0\0\0", 21);
static auto store(const char* path, const std::string& bytes){
  auto f = SD.create(path);
  f->writeAt(0, (const uint8_t*)bytes.data(), bytes.size()); f->size = bytes.size();
  return f;
}

static void test_theme_entry(){
  SD.reset();
  SD.create("/themes/board/theme.json")->size = 2;
  SD.create("/themes/board/index.htm")->size = 1;
  TEST_ASSERT_EQUAL_INT(302, entry("/index.htm", "a=1; sf_theme=board; other=xyz"));
  TEST_ASSERT_EQUAL_STRING("/themes/board/", server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL_STRING("no-store", server.sentHeaders["Cache-Control"].c_str());
  TEST_ASSERT_EQUAL_INT(200, entry("/themes/board/", "sf_theme=board", {{"theme", "classic"}}));
  TEST_ASSERT_FALSE(server.sentHeaders.count("Set-Cookie"));
  assertClassic(entry("/", "not_sf_theme=board"));
  assertClassic(entry("/", "sf_theme=board/.."));
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=board", {{"ui", "embedded"}}));
  TEST_ASSERT_EQUAL_STRING("/recovery?fallback=forced_recovery", server.sentHeaders["Location"].c_str());
  assertClassic(entry("/", "sf_theme=board", {{"ui", "classic"}}));
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=board", {{"theme", "recovery"}}));
  TEST_ASSERT_EQUAL_STRING("/recovery?fallback=forced_recovery", server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL_INT(200, entry("/recovery", "sf_theme=board", {{"theme", "board"}}));
  auto headers = server.sentHeaders;
  auto length = server.responses.at(0).body.size();
  request({}); server._uri = "/recovery"; server._method = HTTP_HEAD;
  server.contentLength = 0;
  handleRequest();
  TEST_ASSERT_EQUAL_INT(200, server.responses.at(0).code);
  TEST_ASSERT_TRUE(headers == server.sentHeaders);
  TEST_ASSERT_EQUAL_UINT(length, server.contentLength);
  TEST_ASSERT_TRUE(server.content.empty() && server.responses.at(0).body.empty());
  Boot::ledger.tier = Boot::Restricted;
  assertClassic(entry("/", "sf_theme=board"));
  Boot::ledger.tier = Boot::Normal;
  hasSD = false;
  assertClassic(entry("/", "sf_theme=board"));
  hasSD = true;
}

// Join the page from flash with its policy, as a browser would.
static std::string flashPage(const char* uri){
  const auto& r = server.responses.at(0);
  TEST_ASSERT_EQUAL_INT_MESSAGE(200, r.code, uri);
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  TEST_ASSERT_FALSE(server.sentHeaders.count("Location"));
  return gunzip((const uint8_t*)r.body.data(), r.body.size());
}

static bool policyAllows(const std::string& page, const char* open, const char* close){
  auto from = page.find(open);
  TEST_ASSERT_TRUE(from != std::string::npos);
  from += strlen(open);
  SHA256 sha;
  uint8_t digest[32];
  sha.update(page.data() + from, page.find(close, from) - from);
  sha.finalize(digest, sizeof digest);
  std::string source = "'sha256-" + b64(std::string((char*)digest, sizeof digest)) + "'";
  return server.sentHeaders["Content-Security-Policy"].find(source) != std::string::npos;
}

// Nothing on the card, in the config or in the boot state may replace the
// rescue page or its client, move it or make it touch the card.
static void test_recovery_from_flash(){
  SD.reset();
  for(auto path : {"/recovery", "/recovery.gz", "/recovery.htm", "/recovery/index.htm", "/steadfast-api.v1.js", "/steadfast-api.v1.js.gz"})
    SD.create(path)->size = 1;
  strcpy(Theme::device, "gone");
  const std::string library = gunzip(webuiFiles[WEBUI_RECOVERY + 1].gz, webuiFiles[WEBUI_RECOVERY + 1].gzLen);
  for(bool card : {true, false}) for(bool sdPages : {false, true})
  for(auto tier : {Boot::Normal, Boot::Restricted, Boot::QueryTrial, Boot::UploadTrial}){
    hasSD = card; webuiFromSD = sdPages; Boot::ledger.tier = tier;
    const unsigned opens = SD.opens;
    for(auto uri : {"/recovery", "/Recovery", "/recovery/", "/Recovery/", "/recovery/index.htm", "/recovery/INDEX.HTM"}){
      entry(uri, "sf_theme=gone", {{"ui", "embedded"}, {"theme", "board"}, {"download", "true"}});
      auto page = flashPage(uri);
      TEST_ASSERT_TRUE(page.find("<title>Recovery</title>") != std::string::npos);
      TEST_ASSERT_TRUE(page.find(" src=") == std::string::npos && page.find("@import") == std::string::npos);
      TEST_ASSERT_EQUAL_STRING("text/html", server.responses.at(0).type.c_str());
      TEST_ASSERT_TRUE(policyAllows(page, "<script type=\"module\">", "</script>"));
      TEST_ASSERT_TRUE(policyAllows(page, "<style>", "</style>"));
      const auto& csp = server.sentHeaders["Content-Security-Policy"];
      TEST_ASSERT_EQUAL_UINT(0, csp.find("default-src 'none'; "));
      TEST_ASSERT_TRUE(csp.find("unsafe") == std::string::npos && csp.find("http") == std::string::npos);
      TEST_ASSERT_TRUE(csp.find("frame-ancestors 'none'") != std::string::npos);
    }
    for(auto method : {HTTP_GET, HTTP_POST}){
      request({}); server._uri = "/steadfast-api.v1.js"; server._method = method; webGuard = WebGuard();
      handleRequest();
      TEST_ASSERT_TRUE(flashPage("library") == library);
      TEST_ASSERT_EQUAL_STRING("application/javascript", server.responses.at(0).type.c_str());
      request({}); server._uri = "/recovery"; server._method = method;
      handleRequest();
      TEST_ASSERT_TRUE(flashPage("page").find("<title>Recovery</title>") != std::string::npos);
    }
    TEST_ASSERT_EQUAL_UINT(opens, SD.opens);
  }
  hasSD = true; webuiFromSD = false; Boot::ledger.tier = Boot::Normal; Theme::device[0] = 0;
}

// A card can add nothing to the names the firmware owns, and flash answers only
// under the exact ones. Try every form of each name.
static void test_recovery_names_are_reserved(){
  static const char* const names[] = {"/recovery", "/login", "/steadfast-api.v1.js"};
  static const char* const forms[] = {"", ".gz", ".src", ".gz.src", ".src.gz", ".src.src", "/", "/index.htm", "/index.htm.gz", "/index.htm.src",
                                      "/x.htm", "/x.js.gz", "/a/b.htm", "/.src", "/login", "/login/", "/login/index.htm", "/login.gz", "/login.src",
                                      "/login/x.htm", ".gz/", ".gz/x.htm", ".src/", ".src/x.htm"};
  static const char* const args[][2] = {{"a", "1"}, {"download", "true"}, {"download", "yes"}, {"textpos", "0"}, {"ui", "embedded"}};
  adminH1 = new uint8_t[16]{};
  std::string wrong;
  unsigned served = 0;
  // A name is a file or a folder on a card, so seed one kind at a time.
  for(bool folders : {false, true}){
    SD.reset();
    for(auto name : names) for(auto form : forms){
      std::string path = std::string(name) + form;
      if((strchr(form, '/') != nullptr) != folders || path.back() == '/') continue;
      if(folders && (!strcmp(form, "/login") || !strcmp(form, "/.src"))) continue;
      auto f = SD.create(path.c_str()); f->writeAt(0, (const uint8_t*)"hostile", 7); f->size = 7;
    }
    const unsigned opens = SD.opens;
    for(auto name : names) for(auto form : forms) for(int spelling = 0; spelling < 3; ++spelling){
      std::string uri = std::string(name) + form;
      for(size_t i = 0; i < uri.size(); ++i) if(spelling == 1 || (spelling == 2 && i % 2)) uri[i] = toupper(uri[i]);
      const std::string rest = form;
      const bool plain = rest.empty() || rest == "/" || rest == "/index.htm";
      const bool page = name == names[0] && plain, client = name == names[2] && rest.empty();
      const bool login = (name == names[1] && plain) || (name == names[0] && (rest == "/login" || rest == "/login/" || rest == "/login/index.htm"));
      for(auto method : {HTTP_GET, HTTP_HEAD, HTTP_POST, HTTP_PUT, HTTP_DELETE}) for(auto& arg : args)
      for(unsigned bits = 0; bits < 16; ++bits){
        hasSD = bits & 1; webuiFromSD = bits & 2; hostAdminResult = bits & 4;
        request({{arg[0], arg[1]}}); server._uri = uri.c_str(); server._method = method; webGuard = WebGuard();
        if(bits & 8) server.reqHeaders["Accept-Encoding"] = "gzip";
        handleRequest();
        const int code = server.responses.size() == 1 ? server.responses[0].code : -1;
        const int expected = page || client ? 200 : !hostAdminResult ? 401 : login ? 302 : hasSD ? 404 : 503;
        const bool policy = server.sentHeaders.count("Content-Security-Policy");
        std::string all = server.content;
        for(auto& r : server.responses) all += r.body;
        const bool flash = server.sentHeaders.count("Content-Encoding");
        served += flash;
        if(wrong.empty() && (code != expected || policy != page || flash != (page || client) || SD.opens != opens ||
                             all.find("hostile") != std::string::npos))
          wrong = uri + " method " + std::to_string(method) + " " + arg[0] + " bits " + std::to_string(bits) + ": " + std::to_string(code) +
                  ", expected " + std::to_string(expected);
      }
    }
    // Spellings the exact match can't see are refused, not normalized.
    for(auto uri : {"//recovery/x.htm", "/./recovery/x.htm", "/recovery./x.htm", "/recovery//x.htm", "/user/../recovery/x.htm", "//recovery.gz",
                    "/recovery.gz.", "/recovery.gz ", "/login.", "/steadfast-api.v1.js.", "//steadfast-api.v1.js", "recovery.gz", "recovery", "login.src",
                    "steadfast-api.v1.js.src", "steadfast-api.v1.js"}) for(bool card : {false, true}){
      hasSD = card; hostAdminResult = true;
      int code = entry(uri);
      if(wrong.empty() && ((code != 400 && code != 404 && code != 503) || server.content.find("hostile") != std::string::npos)) wrong = uri;
    }
  }
  hasSD = hostAdminResult = true; webuiFromSD = false;
  TEST_ASSERT_EQUAL_STRING("", wrong.c_str());
  TEST_ASSERT_EQUAL_UINT(2 * 4 * 3 * 5 * 5 * 16, served);

  // A user's own files with similar names keep working, at their usual level.
  for(auto path : {"/recovery-notes.txt", "/recovery.txt", "/recovery.htm", "/recovery.gzip", "/recovery.gz.txt", "/recovery.srcs", "/recoverykit.htm",
                   "/loginfo.txt", "/login.htm", "/logins.gz", "/steadfast-api.v1.json", "/steadfast-api.v2.js", "/steadfast-api.v1.js.map"}){
    auto f = SD.create(path); f->writeAt(0, (const uint8_t*)"own", 3); f->size = 3;
    for(bool admin : {true, false}){
      hostAdminResult = admin;
      int code = entry(path);
      hostAdminResult = true;
      TEST_ASSERT_EQUAL_INT_MESSAGE(200, code, path);
      TEST_ASSERT_EQUAL_STRING_MESSAGE("own", server.content.c_str(), path);
    }
  }
  auto f = SD.create("/logins/index.htm"); f->writeAt(0, (const uint8_t*)"own", 3); f->size = 3;
  TEST_ASSERT_EQUAL_INT(200, entry("/logins/"));
  TEST_ASSERT_EQUAL_INT(200, entry("/loginfo.txt.src"));
}

// Follow /recovery/login to /login and on, decoding the query as the core does.
static std::string loginTarget(const std::string& to){
  TEST_ASSERT_EQUAL_INT(302, entry("/recovery/login", "", {{"to", to}}));
  std::string next = server.sentHeaders["Location"], decoded;
  TEST_ASSERT_EQUAL_UINT(0, next.find("/login?to="));
  TEST_ASSERT_TRUE(next.find_first_of("#&+ \r\n\\", 10) == std::string::npos);
  for(size_t i = 10; i < next.size(); ++i){
    if(next[i] == '%'){ decoded += char(std::stoi(next.substr(i + 1, 2), nullptr, 16)); i += 2; }
    else decoded += next[i];
  }
  TEST_ASSERT_EQUAL_INT(302, entry("/login", "", {{"to", decoded}}));
  TEST_ASSERT_EQUAL_STRING("no-store", server.sentHeaders["Cache-Control"].c_str());
  auto end = server.sentHeaders["Location"];
  TEST_ASSERT_EQUAL_INT(302, entry("/login", "", {{"to", to}}));   // asked directly
  TEST_ASSERT_EQUAL_STRING(end.c_str(), server.sentHeaders["Location"].c_str());
  return end;
}

static void test_recovery_login(){
  SD.reset();
  SD.create("/login")->size = 1;
  for(auto to : {"/", "/recovery", "/recovery#themes", "/themes/board/", "/themes/board/#/setup/inputs", "/themes/board/#/x%20y&z+1"})
    TEST_ASSERT_EQUAL_STRING(to, loginTarget(to).c_str());
  for(auto to : {"", "themes/board/", "//evil.example/", "/\\evil.example/", "http://evil.example/", "/a\r\nX: x", "/a b",
                 "/\t/evil.example", "/command?restart", "/caf\xc3\xa9", "/a\x7f"})   // char is unsigned on the ESP8266
    TEST_ASSERT_EQUAL_STRING("/recovery", loginTarget(to).c_str());
  TEST_ASSERT_EQUAL_UINT(128, loginTarget("/" + std::string(127, 'a')).size());
  TEST_ASSERT_EQUAL_STRING("/recovery", loginTarget("/" + std::string(128, 'a')).c_str());
  // As folders both lead through /login, whose login covers every route.
  for(auto uri : {"/recovery/login/", "/recovery/login/index.htm", "/login/", "/Login/index.htm"}){
    TEST_ASSERT_EQUAL_INT_MESSAGE(302, entry(uri, "", {{"to", "/themes/board/"}}), uri);
    TEST_ASSERT_EQUAL_STRING("/login?to=/themes/board/", server.sentHeaders["Location"].c_str());
  }
  // A viewer gets the challenge, with or without a card, in either case and
  // for every method. The page itself stays readable.
  hostAdminResult = false;
  adminH1 = new uint8_t[16]{};
  std::string failed;
  for(bool card : {true, false}) for(auto uri : {"/recovery/login", "/Recovery/LOGIN", "/login", "/Login", "/login/", "/recovery/login/"})
  for(auto method : {HTTP_GET, HTTP_HEAD, HTTP_POST}){
    hasSD = card;
    request({{"to", "/themes/board/"}}); server._uri = uri; server._method = method; webGuard = WebGuard();
    handleRequest();
    if(server.responses.size() != 1 || server.responses[0].code != 401 || server.sentHeaders.count("Location")) failed = uri;
  }
  if(entry("/recovery") != 200) failed = "/recovery";
  hostAdminResult = true;
  int cardless = entry("/recovery/login");
  hasSD = true;
  TEST_ASSERT_EQUAL_STRING("", failed.c_str());
  TEST_ASSERT_EQUAL_INT(302, cardless);
  TEST_ASSERT_EQUAL_INT(authAdmin, webLevel("/login", HTTP_GET));
}

static void test_theme_bookmark(){
  SD.reset();
  SD.create("/themes/x/app.js")->size = 1;
  for(auto uri : {"/themes/gone/", "/themes/gone", "/Themes/gone/index.htm", "/themes/x/"}){
    TEST_ASSERT_EQUAL_INT(404, entry(uri, "sf_theme=gone"));
    const auto& r = server.responses.at(0);
    TEST_ASSERT_EQUAL_STRING("text/html", r.type.c_str());
    TEST_ASSERT_TRUE(r.body.find("<a href=/>") != std::string::npos && r.body.find("<a href=/recovery>") != std::string::npos);
    TEST_ASSERT_TRUE(r.body.find("gone") == std::string::npos); // the path is untrusted
    TEST_ASSERT_FALSE(server.sentHeaders.count("Location"));
  }
  assertStandsIn(entry("/", "sf_theme=gone"), "gone");        // where the first link leads: no loop
  assertClassic(entry("/", "sf_theme=gone", {{"ui", "classic"}, {"fallback", "missing:gone"}}));
  for(auto uri : {"/themes/gone/app.js", "/themes/gone/a/index.htm", "/gone", "/themesx/", "/user/gone/"}){
    TEST_ASSERT_EQUAL_INT(404, entry(uri));
    TEST_ASSERT_EQUAL_STRING("text/plain", server.responses.at(0).type.c_str());
    TEST_ASSERT_TRUE(server.responses.at(0).body.find("Not found: ") == 0);
  }
}

// setConfig() reads the phase curves from the card's copy. Offer the same models.
static void test_tables_spare(){
  SD.reset();
  const auto stock = readRepoFile("tables.txt");
  for(bool sdPages : {false, true}) for(auto tier : {Boot::Normal, Boot::Restricted}){
    webuiFromSD = sdPages; Boot::ledger.tier = tier;
    SD.remove("/tables.txt");
    entry("/tables.txt");
    TEST_ASSERT_TRUE(flashPage("tables") == stock);
    TEST_ASSERT_EQUAL_STRING("text/plain; charset=utf-8", server.responses.at(0).type.c_str());
    auto f = SD.create("/tables.txt"); f->writeAt(0, (const uint8_t*)"{}", 2); f->size = 2;
    TEST_ASSERT_EQUAL_INT(200, entry("/tables.txt"));
    TEST_ASSERT_EQUAL_STRING("{}", server.content.c_str());
  }
  webuiFromSD = false; Boot::ledger.tier = Boot::Normal;
  hasSD = false;
  entry("/tables.txt");
  hasSD = true;
  TEST_ASSERT_TRUE(flashPage("tables") == stock);
}

static void test_theme_fallback(){
  SD.reset(); strcpy(Theme::device, "board");
  store("/themes/board/index.htm.gz", packedPage);
  SD.create("/themes/board/theme.json")->size = 2;
  SD.create("/themes/home/index.htm")->size = 1;
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=home")); // incomplete install
  TEST_ASSERT_EQUAL_STRING("/themes/board/?fallback=missing:home", server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=../bad"));
  TEST_ASSERT_EQUAL_STRING("/themes/board/", server.sentHeaders["Location"].c_str());
  SD.create("/themes/home/theme.json")->size = 2;
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=home"));
  TEST_ASSERT_EQUAL_STRING("/themes/home/", server.sentHeaders["Location"].c_str());
  assertClassic(entry("/", "sf_theme=classic"));
  SD.remove("/themes/board/index.htm.gz");
  assertStandsIn(entry("/"), "board");
  SD.mkdir("/themes/board/index.htm");
  assertStandsIn(entry("/", "sf_theme=board"), "board");
  assertStandsIn(entry("/", "sf_theme=gone"), "gone"); // the browser's own choice comes first
  strcpy(Theme::device, "classic");
  assertStandsIn(entry("/", "sf_theme=gone"), "gone");
  assertClassic(entry("/"));
  strcpy(Theme::device, "a23456789-123456789-123"); // the longest name fits
  assertStandsIn(entry("/"), "a23456789-123456789-123");
  Theme::device[0] = 0;
}

// A browser shows its own error for a broken gzip page. Find that before the redirect.
static void test_theme_damaged_page(){
  SD.reset(); strcpy(Theme::device, "board");
  SD.create("/themes/board/theme.json")->size = 2;
  // A page of so many stored bytes that says it unpacks to length.
  auto page = [](size_t stored, uint32_t length){
    std::string s = packedPage.substr(0, 10) + std::string(stored - 14, 'd');
    for(int i = 0; i < 4; ++i) s += char(length >> 8*i);
    return s;
  };
  const std::string text(40, 't');
  for(auto& bad : {std::string("this is not gzip, but long enough"), std::string("\x1f\x8b\x08"), packedPage.substr(0, 19), packedPage + text,
                   std::string(21, '\0'), packedPage.substr(0, 17) + std::string(4, '\0'), "\x1f\x8b\x07" + packedPage.substr(3),
                   page(1000, 1032001), page(5000, 1), page(262145, 900000)}){
    store("/themes/board/index.htm.gz", bad);
    assertStandsIn(entry("/"), "board");
    TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info"));
    TEST_ASSERT_TRUE(lastJson()["theme"]["reason"] == "missing" && lastJson()["theme"]["served"] == "classic");
    for(auto uri : {"/themes/board/", "/themes/board", "/themes/board/index.htm"}){ // an old tab or a bookmark
      TEST_ASSERT_EQUAL_INT(404, entry(uri));
      TEST_ASSERT_TRUE(server.responses.at(0).body.find("<a href=/recovery>") != std::string::npos);
      TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Encoding"));
    }
    TEST_ASSERT_EQUAL_INT(200, entry("/themes/board/index.htm.gz")); // Recovery's Verify reads what is there
    TEST_ASSERT_TRUE(server.content == bad);
  }
  for(auto& good : {packedPage, page(1000, 1032000), page(90000, 300000), page(262144, 900000), page(5000, 4980)}){
    auto file = store("/themes/board/index.htm.gz", good);
    TEST_ASSERT_EQUAL_INT(302, entry("/"));
    TEST_ASSERT_EQUAL_STRING("/themes/board/", server.sentHeaders["Location"].c_str());
    TEST_ASSERT_EQUAL_UINT(2, file->reads); // not the whole file
    TEST_ASSERT_EQUAL_INT(200, entry("/themes/board/"));
    TEST_ASSERT_TRUE(server.content == good);
  }
  Theme::device[0] = 0;
}

static void test_theme_info(){
  SD.reset();
  // Neither a file nor its negotiated gzip sibling may shadow discovery.
  for(auto path : {"/api/v1/info", "/api/v1/info.gz"}){
    auto file = SD.create(path);
    file->writeAt(0, (const uint8_t*)"shadow", 6); file->size = 6;
  }
  unsigned opens = SD.opens;
  TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info"));
  TEST_ASSERT_EQUAL_UINT(opens, SD.opens);
  TEST_ASSERT_TRUE(lastJson()["api"] == 1);

  strcpy(Theme::device, "board");
  store("/themes/board/index.htm.gz", packedPage);
  SD.create("/themes/board/theme.json")->size = 2;
  char* saved = deviceName;
  deviceName = (char*)"M\"eter\\\n\x01";
  SdMedia::readOnly = SdMedia::blocked = true;
  TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info", "sf_theme=gone"));
  auto d = lastJson();
  TEST_ASSERT_TRUE(d["name"] == deviceName);
  TEST_ASSERT_TRUE(server.content.find("\\u0001") != std::string::npos);
  deviceName = saved;
  TEST_ASSERT_TRUE(d["theme"]["default"] == "board" && d["theme"]["selected"] == "gone");
  TEST_ASSERT_TRUE(d["theme"]["override"] == "gone" && d["theme"]["served"] == "board");
  TEST_ASSERT_TRUE(d["theme"]["reason"] == "missing");
  SdMedia::readOnly = SdMedia::blocked = false;
  TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info"));
  d = lastJson();
  TEST_ASSERT_TRUE(d["theme"]["reason"] == "ok" && d["theme"]["served"] == "board");
  SdMedia::phase = SdMedia::Mounting;
  TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info"));
  SdMedia::phase = SdMedia::Ready;
  TEST_ASSERT_TRUE(lastJson()["theme"]["reason"] == "no_sd");
  Theme::device[0] = 0;
  TEST_ASSERT_EQUAL_INT(200, entry("/api/v1/info", "sf_theme=gone"));
  d = lastJson();
  TEST_ASSERT_TRUE(d["theme"]["reason"] == "missing" && d["theme"]["served"] == "classic");
}

static void test_theme_install_checks(){
  SD.reset();
  auto manifest = SD.create("/themes/board/theme.json");
  auto index = SD.create("/themes/board/index.htm");
  index->size = 1;
  assertStandsIn(entry("/", "sf_theme=board"), "board"); // empty manifest
  manifest->size = 2; index->size = 0;
  assertStandsIn(entry("/", "sf_theme=board"), "board"); // empty index
  SD.remove("/themes/board/index.htm");
  store("/themes/board/index.htm.gz", packedPage);
  request({}); server.reqHeaders["Cookie"] = "sf_theme=board";
  handleRequest(); // no Accept-Encoding
  assertStandsIn(server.responses.at(0).code, "board");
  TEST_ASSERT_EQUAL_INT(302, entry("/", "sf_theme=board"));
  // Change cards during the plain index open. The gzip index is valid,
  // but belongs to a different generation than the manifest.
  SD.onOpen = []{ SD.onOpen = SdMedia::advanceGeneration; };
  assertStandsIn(entry("/", "sf_theme=board"), "board");
}

static void test_theme_legacy_root(){
  SD.reset(); webuiFromSD = true;
  auto f = SD.create("/index.htm"); f->writeAt(0, (const uint8_t*)"custom", 6); f->size = 6;
  for(auto cookie : {"", "sf_theme=missing", "sf_theme=classic"}){
    TEST_ASSERT_EQUAL_INT(200, entry("/", cookie));
    TEST_ASSERT_EQUAL_STRING("custom", server.content.c_str());
  }
  strcpy(Theme::device, "classic");
  TEST_ASSERT_EQUAL_INT(200, entry("/index.htm"));
  TEST_ASSERT_EQUAL_STRING("custom", server.content.c_str());
  Theme::device[0] = 0;
  SD.create("/themes/board/theme.json")->size = 2;
  SD.create("/themes/board/index.htm")->size = 1;
  TEST_ASSERT_EQUAL_INT(200, entry("/", "sf_theme=board", {{"download", "true"}}));
  TEST_ASSERT_EQUAL_STRING("application/octet-stream", server.responses.at(0).type.c_str());
  TEST_ASSERT_EQUAL_STRING("custom", server.content.c_str());
  webuiFromSD = false;
}

// auth() is stubbed here: allow user reads but never grant admin.
static void test_viewer_discovery(){
  SD.reset();
  const char* info = "/api/v1/info";
  hostAdminResult = false;
  adminH1 = new uint8_t[16]{};
  authOptions.mode = ReadMode::Lan;
  hostAuthResult = true; // local reads allowed
  int local = staticGet(info);
  bool challenged = server.sentHeaders.count("WWW-Authenticate");
  userH1 = new uint8_t[16]{};
  authOptions.mode = ReadMode::Login;
  hostAuthResult = false; // user password required
  int anonymous = staticGet(info);
  bool challenge = server.sentHeaders.count("WWW-Authenticate");
  hostAuthResult = true; // logged in as user
  int user = staticGet(info);
  int sibling = staticGet("/api/v1/other"), nested = staticGet("/api/v1/info/x");
  hostAdminResult = true;
  TEST_ASSERT_EQUAL_INT(200, local);
  TEST_ASSERT_FALSE(challenged);
  TEST_ASSERT_EQUAL_INT(authUser, webLevel(info, HTTP_GET));
  TEST_ASSERT_EQUAL_INT(authAdmin, sdLevel(info));
  TEST_ASSERT_EQUAL_INT(401, anonymous);
  TEST_ASSERT_TRUE(challenge);
  TEST_ASSERT_EQUAL_INT(200, user);
  TEST_ASSERT_EQUAL_INT(401, sibling);
  TEST_ASSERT_EQUAL_INT(401, nested);
  TEST_ASSERT_EQUAL_INT(authAdmin, webLevel("/API/v1/info", HTTP_GET));
}

static void test_theme_read_boundary(){
  SD.reset(); SD.create("/themes/x/index.htm")->size = 1;
  hostAdminResult = false;
  int folder = staticGet("/themes/x"), mixed = staticGet("/THEMES/x/");
  int traversal = staticGet("/themes/x/../iotawatt/auth.txt");
  int backup = staticGet("/backup/config.txt"), other = staticGet("/themes-old/x/index.htm");
  hostAdminResult = true;
  TEST_ASSERT_EQUAL_INT(200, folder);
  TEST_ASSERT_EQUAL_INT(200, mixed);
  TEST_ASSERT_EQUAL_INT(400, traversal);
  TEST_ASSERT_EQUAL_INT(401, backup);
  TEST_ASSERT_EQUAL_INT(401, other);
  TEST_ASSERT_EQUAL_INT(authAdmin, webLevel("/edit", HTTP_POST));
}

static void test_theme_representation(){
  SD.reset();
  const char* url = "/themes/x/app-3f9a1c2e.mjs";
  auto gz = SD.create("/themes/x/app-3f9a1c2e.mjs.gz");
  gz->writeAt(0, (const uint8_t*)"stored", 6); gz->size = 6;
  for(auto encoding : {"", "notgzip", "br, gzip;q=0.00, deflate"}){
    TEST_ASSERT_EQUAL_INT(406, staticGet(url, encoding));
    TEST_ASSERT_EQUAL_STRING("gzip required", server.responses.back().body.c_str());
    TEST_ASSERT_EQUAL_STRING("Accept-Encoding", server.sentHeaders["Vary"].c_str());
  }
  SD.create(url)->size = 3;
  TEST_ASSERT_EQUAL_INT(200, staticGet(url, "br, GZip;q=0.5"));
  TEST_ASSERT_EQUAL_STRING("text/javascript", server.responses.back().type.c_str());
  TEST_ASSERT_EQUAL_STRING("stored", server.content.c_str());
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  TEST_ASSERT_EQUAL_STRING("Accept-Encoding", server.sentHeaders["Vary"].c_str());
  TEST_ASSERT_EQUAL_STRING("private, max-age=31536000, immutable", server.sentHeaders["Cache-Control"].c_str());
  TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Security-Policy"));
  auto tag = server.sentHeaders["ETag"];
  TEST_ASSERT_FALSE(tag.empty());
  TEST_ASSERT_EQUAL_INT(200, staticGet(url, "gzip;q=0", tag));
  TEST_ASSERT_EQUAL_UINT(3, server.content.size());
  TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Encoding"));
  TEST_ASSERT_EQUAL_STRING("Accept-Encoding", server.sentHeaders["Vary"].c_str());
  TEST_ASSERT_EQUAL_INT(200, staticGet("/themes/x/app-3f9a1c2e.mjs.gz", "gzip"));
  TEST_ASSERT_EQUAL_STRING("application/octet-stream", server.responses.back().type.c_str());
  TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Encoding")); // installer verifies stored bytes
  TEST_ASSERT_EQUAL_STRING("stored", server.content.c_str());
}

static void test_theme_document_revalidation(){
  SD.reset(); auto f = store("/themes/x/index.htm.gz", packedPage);
  TEST_ASSERT_EQUAL_INT(200, staticGet("/themes/x/", "gzip"));
  TEST_ASSERT_EQUAL_STRING("text/html", server.responses.back().type.c_str());
  TEST_ASSERT_EQUAL_STRING("no-cache", server.sentHeaders["Cache-Control"].c_str());
  auto csp = server.sentHeaders["Content-Security-Policy"];
  TEST_ASSERT_EQUAL_STRING("default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
      "img-src 'self' data:; font-src 'self'; connect-src 'self'; frame-ancestors 'none'; "
      "base-uri 'self'; form-action 'self'", csp.c_str());
  auto tag = server.sentHeaders["ETag"];
  TEST_ASSERT_TRUE(tag.rfind("W/\"21-", 0) == 0);
  // The host ESP emits the same byte sequence for each random fill.
  uint32_t nonce;
  ESP.random(reinterpret_cast<uint8_t*>(&nonce), sizeof nonce);
  char suffix[12]; snprintf(suffix, sizeof suffix, "-%x\"", unsigned(nonce));
  TEST_ASSERT_EQUAL_STRING(suffix, tag.c_str() + tag.rfind('-'));
  unsigned reads = f->reads;
  TEST_ASSERT_EQUAL_INT(304, staticGet("/themes/x/", "gzip", tag));
  TEST_ASSERT_TRUE(server.content.empty() && server.responses.back().body.empty());
  TEST_ASSERT_EQUAL_UINT(reads + 2, f->reads); // gzipIntact(), not the page
  TEST_ASSERT_TRUE(server.sentHeaders["ETag"] == tag && server.sentHeaders["Content-Security-Policy"] == csp);
  ++f->modified;
  TEST_ASSERT_EQUAL_INT(200, staticGet("/themes/x/", "gzip", tag));
  TEST_ASSERT_TRUE(server.sentHeaders["ETag"] != tag);
  store("/themes/x/index.htm.gz", packedPage); // same size and time as initial file, new cluster
  TEST_ASSERT_EQUAL_INT(200, staticGet("/themes/x/", "gzip", tag));
  TEST_ASSERT_TRUE(server.sentHeaders["ETag"] != tag);
}

static void test_theme_types_and_flash_validator(){
  SD.reset();
  for(auto pair : {std::pair{"theme.json", "application/json"}, {"icon.svg", "image/svg+xml"},
                   {"a.woff2", "font/woff2"}, {"a.webp", "image/webp"}, {"a.txt", "text/plain; charset=utf-8"},
                   {"app.webmanifest", "application/manifest+json"}, {"app-deadbee.js", "application/javascript"}}){
    auto path = std::string("/themes/x/") + pair.first;
    SD.create(path.c_str())->size = 1;
    TEST_ASSERT_EQUAL_INT(200, staticGet(path.c_str(), "gzip"));
    TEST_ASSERT_EQUAL_STRING(pair.second, server.responses.back().type.c_str());
    TEST_ASSERT_EQUAL_STRING("no-cache", server.sentHeaders["Cache-Control"].c_str());
  }
  TEST_ASSERT_EQUAL_INT(200, staticGet("/", "gzip"));
  TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Security-Policy")); // classic still uses inline scripts
  auto tag = server.sentHeaders["ETag"];
  TEST_ASSERT_EQUAL_STRING("\"" WEBUI_ID "-0\"", tag.c_str());
  TEST_ASSERT_EQUAL_INT(304, staticGet("/", "gzip", tag));
  TEST_ASSERT_TRUE(server.responses.back().body.empty());
  TEST_ASSERT_EQUAL_INT(200, staticGet("/edit", "gzip", tag));
}

// Default: the embedded copy is served (gzip), whether or not the SD card has one.
static void test_webui_served_embedded(void){
  SD.reset(); webuiFromSD = false;
  const HostResponse& r = getPath("/");
  TEST_ASSERT_EQUAL_INT(200, r.code); TEST_ASSERT_EQUAL_STRING("text/html", r.type.c_str());
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  TEST_ASSERT_TRUE(gunzip((const uint8_t*)r.body.data(), r.body.size()) == readRepoFile("index.htm"));
  auto f = SD.create("/iotanav.js"); f->writeAt(0, (const uint8_t*)"stale", 5); f->size = 5;
  const HostResponse& g = getPath("/iotanav.js");
  TEST_ASSERT_EQUAL_STRING("application/javascript", g.type.c_str());
  TEST_ASSERT_TRUE(gunzip((const uint8_t*)g.body.data(), g.body.size()) == readRepoFile("iotanav.js"));
  TEST_ASSERT_TRUE(getPath("/edit").body.size() > 0);                  // /edit -> edit.htm, embedded
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
}

// B75: a client that doesn't accept gzip gets the SD copy when there is one (else still the gzip);
// ?download=true downloads the embedded copy.
static void test_webui_without_gzip(void){
  SD.reset(); webuiFromSD = false;
  auto f = SD.create("/iotanav.js"); f->writeAt(0, (const uint8_t*)"plain js", 8); f->size = 8;
  request({}); server._uri = "/iotanav.js"; TEST_ASSERT_TRUE(loadFromSdCard(String("/iotanav.js")));
  TEST_ASSERT_EQUAL_STRING("plain js", server.content.c_str());
  TEST_ASSERT_EQUAL_INT(0, server.sentHeaders.count("Content-Encoding"));
  request({}); server._uri = "/index.htm"; TEST_ASSERT_TRUE(loadFromSdCard(String("/index.htm")));   // no SD copy
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  const HostResponse& d = getPath("/index.htm", {{"download", "true"}});
  TEST_ASSERT_EQUAL_STRING("application/octet-stream", d.type.c_str());
}

// Override on: the SD copy wins when present; embedded is the fallback and ?ui=embedded the rescue.
static void test_webui_sd_override(void){
  SD.reset(); webuiFromSD = true;
  auto f = SD.create("/index.htm"); f->writeAt(0, (const uint8_t*)"<html>custom</html>", 19); f->size = 19;
  getPath("/");
  TEST_ASSERT_EQUAL_STRING("<html>custom</html>", server.content.c_str());   // streamed from SD
  TEST_ASSERT_EQUAL_INT(0, server.sentHeaders.count("Content-Encoding"));
  TEST_ASSERT_FALSE(server.sentHeaders.count("Content-Security-Policy"));
  const HostResponse& r = getPath("/", {{"ui", "embedded"}});
  TEST_ASSERT_EQUAL_STRING("gzip", server.sentHeaders["Content-Encoding"].c_str());
  TEST_ASSERT_TRUE(gunzip((const uint8_t*)r.body.data(), r.body.size()) == readRepoFile("index.htm"));
  const HostResponse& c = getPath("/cnfstyle.css");                    // not on SD: embedded fallback
  TEST_ASSERT_TRUE(gunzip((const uint8_t*)c.body.data(), c.body.size()) == readRepoFile("cnfstyle.css"));
  webuiFromSD = false;
}

// Non-UI files are never answered from the firmware.
static void test_webui_leaves_other_files_alone(void){
  SD.reset(); webuiFromSD = false;
  auto f = SD.create("/tables.txt"); f->writeAt(0, (const uint8_t*)"{}", 2); f->size = 2;
  getPath("/tables.txt");
  TEST_ASSERT_EQUAL_STRING("{}", server.content.c_str());
  request({}); server._uri = "/favicon.ico";
  TEST_ASSERT_FALSE(loadFromSdCard(String("/favicon.ico")));          // not on SD, not embedded: 404 path
}

// B106: an /edit upload gets exactly one answer: 200 when the file was written, the refusal (423) or
// 500 when the file couldn't be created, not that and then 200 as well. A broken-off upload leaves the
// file it was replacing as it was, and no partial copy.
static std::string sdText(const char* p){
  auto d = SD.data(p); if( ! d) return "<missing>";
  std::string c(d->size, 0); d->readAt(0, (uint8_t*)c.data(), d->size); return c;
}
static void upload(const char* name, const char* data, bool finish = true){
  HTTPUpload& u = server.upload();
  u.filename = name; u.status = UPLOAD_FILE_START; handleFileUpload();
  if(data){ memcpy(u.buf, data, strlen(data)); u.currentSize = strlen(data); u.status = UPLOAD_FILE_WRITE; handleFileUpload(); }
  u.status = finish ? UPLOAD_FILE_END : UPLOAD_FILE_ABORTED; handleFileUpload();
  if(finish) handleUploadDone();
}
// S37: an /edit upload without the admin login is answered at its start and its connection closed, so
// the server reads no more of the body (it used to keep reading: no sampling or logging meanwhile, and a
// datalog WDT restart after 300 s). The library then usually reports the upload aborted (a small upload
// it already buffered can still reach the done handler, which only answers to a closed connection).
// Nothing is created. (On core 3 the request hook refuses it even earlier, before the START.)
static void test_upload_login_refused_at_start(void){
  SD.reset(); hostAuthResult = true; hostAdminResult = false;          // a user login isn't admin
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  HTTPUpload& u = server.upload();
  u.filename = "/b146.txt"; u.status = UPLOAD_FILE_START; handleFileUpload();
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "a refused upload wasn't answered at once");
  TEST_ASSERT_EQUAL_INT(401, server.responses.back().code);
  TEST_ASSERT_TRUE_MESSAGE(server.client().stopped, "the connection stayed open: the body would still be read");
  u.status = UPLOAD_FILE_ABORTED; handleFileUpload();                  // the library's next read fails
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_FALSE_MESSAGE(SD.exists("/b146.txt.part"), "a refused upload created a file");
  TEST_ASSERT_FALSE(SD.exists("/b146.txt"));
  hostAdminResult = true;                                              // the client's retry, with its login
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  u.filename = "/b146.txt"; u.status = UPLOAD_FILE_START; handleFileUpload();
  memcpy(u.buf, "ok", 2); u.currentSize = 2; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  handleUploadDone();
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_TRUE(SD.exists("/b146.txt"));
  SD.remove("/b146.txt");
}
// B146: curl --digest first sends the POST without a body, to get the challenge. With no file part the
// upload handler never runs, and the done handler answered "No file" without a challenge, so curl had no
// nonce and gave up. Without the login it gets the challenge; with it, still "No file".
static void test_upload_without_file_challenges_first(void){
  SD.reset(); hostAuthResult = true; hostAdminResult = false;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  handleUploadDone();
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "answered more or less than once");
  TEST_ASSERT_EQUAL_INT_MESSAGE(401, server.responses.back().code, "a bodyless POST without the login got no challenge");
  hostAdminResult = true;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  handleUploadDone();
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, "a logged-in POST without a file");
}

static void test_syslog_and_metrics_upload(){
  SD.reset(); configSource() = Legacy; hostAuthResult = hostAdminResult = true;
  const char* good = R"({"syslog":{"host":"192.0.2.4","port":5514}})";
  auto post = [](const char* json){
    server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
    server.reqHeaders["X-configSHA256"] = base64encode(configSHA256,32).c_str();
    upload(IOTA_CONFIG_NEW_PATH,json);
    return server.responses.back().code;
  };
  TEST_ASSERT_EQUAL(200,post(good));
  getNewConfig = false;
  TEST_ASSERT_EQUAL(400,post(R"({"metrics":"public"})"));
  TEST_ASSERT_FALSE(getNewConfig);
  TEST_ASSERT_EQUAL(0,Settings::Slots(Settings::Config).newest());
  for(const char* s : {R"({"host":"splunk.local"})", R"({"host":"192.0.2.4","port":"514"})",
                       R"({"enabled":false})", R"({"host":"192.0.2.4","enabled":false})", R"({"host":"2001:db8::1"})",
                       R"({"host":"127.4.5.6"})", R"({"host":"192.0.2.256"})", R"({"host":"192.0.2.4\u0000extra"})",
                       R"({"host":"192.0.2.4","port":0})", R"({"host":"192.0.2.4","port":65536})", "[]"}){
    auto body = std::string("{\"syslog\":") + s + "}";
    TEST_ASSERT_EQUAL_MESSAGE(400,post(body.c_str()),s);
    TEST_ASSERT_FALSE(getNewConfig);
    TEST_ASSERT_EQUAL(0,Settings::Slots(Settings::Config).newest());
  }
  server.reset();
  TEST_ASSERT_TRUE(loadFromSdCard("/CONFIG.TXT"));
  TEST_ASSERT_EQUAL_STRING(good,server.content.c_str());
}

static void test_config_upload_limits(){
  SD.reset(); configSource() = Legacy; hostAuthResult = hostAdminResult = true;
  for(int extra : {0,1}){
    server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
    server.reqHeaders["X-configSHA256"] = base64encode(configSHA256,32).c_str();
    HTTPUpload& u = server.upload();
    u.filename = IOTA_CONFIG_NEW_PATH; u.status = UPLOAD_FILE_START; handleFileUpload();
    std::string json = R"({"nested":[[[[[[[[[[1]]]]]]]]]]})";
    json.resize(16384 + extra, ' ');
    for(size_t pos=0; pos<json.size(); pos+=sizeof u.buf){
      u.currentSize = std::min(sizeof u.buf, json.size()-pos);
      memcpy(u.buf, json.data()+pos, u.currentSize);
      u.status = UPLOAD_FILE_WRITE; handleFileUpload();
    }
    u.status = UPLOAD_FILE_END; handleFileUpload(); handleUploadDone();
    TEST_ASSERT_EQUAL_INT(extra ? 413 : 200, server.responses.at(0).code);
  }
}

// B129: an upload of the pending configuration (/config+1.txt) must carry the hash of the configuration its
// sender saw, which the web page always sends; without it a stale copy could be put in place.
static void test_config_upload_needs_the_hash(void){
  SD.reset(); configSource() = Legacy; hostAuthResult = hostAdminResult = true;
  auto c = SD.create("/config+1.txt"); c->writeAt(0, (const uint8_t*)"{\"old\":1}", 9); c->size = 9;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  upload("/config+1.txt", "{\"new\":1}");                                  // no X-configSHA256 header
  TEST_ASSERT_EQUAL_INT_MESSAGE(409, server.responses.back().code, "a config upload without the hash was accepted");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("{\"old\":1}", sdText("/config+1.txt").c_str(), "the stale config was replaced");
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = std::string(base64encode(configSHA256, 32).c_str());   // as the page sends it
  upload("/config+1.txt", "");
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("Invalid settings file\r\n",server.responses.back().body.c_str());
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = base64encode(configSHA256, 32).c_str();
  upload("/config+1.txt", "{\"inputs\":[oops]}");
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("{\"old\":1}", sdText("/config+1.txt").c_str());
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = base64encode(configSHA256, 32).c_str();
  upload("/config+1.txt", "{\"new\":1}");
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("{\"old\":1}", sdText("/config+1.txt").c_str()); // legacy staging untouched
  TEST_ASSERT_FALSE(SD.exists("/config+1.txt.part"));
  std::string hash = server.sentHeaders["X-configSHA256"];
  server.reset();
  TEST_ASSERT_TRUE(loadFromSdCard("/CONFIG.TXT"));
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("{\"new\":1}", server.content.c_str());
  TEST_ASSERT_EQUAL_STRING(hash.c_str(), server.sentHeaders["X-configSHA256"].c_str());
  // Bytes land in the inactive slot before END. A bad section may not
  // publish even when a complete, valid first sector has already synced.
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = hash;
  HTTPUpload& u = server.upload();
  u.filename = IOTA_CONFIG_NEW_PATH; u.status = UPLOAD_FILE_START; handleFileUpload();
  u.status = UPLOAD_FILE_WRITE;
  std::string head = "{\"inputs\":[" + std::string(600,' ');
  memcpy(u.buf,head.data(),head.size()); u.currentSize = head.size(); handleFileUpload();
  TEST_ASSERT_EQUAL_UINT8('{', SD.data("/iotawatt/config.b")->byteAt(sizeof(Settings::Header)));
  memcpy(u.buf,"oops]}",6); u.currentSize = 6; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload(); handleUploadDone();
  TEST_ASSERT_EQUAL_INT(400,server.responses.back().code);
  TEST_ASSERT_EQUAL_INT(0,Settings::Slots(Settings::Config).newest());
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = hash;
  u.filename = IOTA_CONFIG_NEW_PATH; u.status = UPLOAD_FILE_START; handleFileUpload();
  u.status = UPLOAD_FILE_WRITE; u.currentSize = sizeof u.buf;
  memset(u.buf,' ',sizeof u.buf);
  for(size_t sent=0; sent<=Settings::ConfigMax; sent+=sizeof u.buf) handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload(); handleUploadDone();
  TEST_ASSERT_EQUAL_INT(1,server.responses.size());
  TEST_ASSERT_EQUAL_INT(413,server.responses.back().code);
  TEST_ASSERT_EQUAL_INT(0,Settings::Slots(Settings::Config).newest());
}

static void test_invalid_startup_config_can_be_repaired(){
  SD.reset(); configSource() = Legacy; validConfig = false; getNewConfig = false;
  hostAuthResult = hostAdminResult = true;
  memset(configSHA256,0,32);
  File broken = SD.open(IOTA_CONFIG_PATH, FILE_WRITE);
  broken.write("{bad"); broken.close();
  server.reset();
  TEST_ASSERT_TRUE(loadFromSdCard(IOTA_CONFIG_PATH));
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("{bad", server.content.c_str());
  std::string hash = server.sentHeaders["X-configSHA256"];
  SHA256 expected;
  uint8_t digest[32];
  expected.reset(); expected.update("{bad",4); expected.finalize(digest,32);
  TEST_ASSERT_EQUAL_STRING(base64encode(digest,32).c_str(),hash.c_str());
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = hash;
  upload(IOTA_CONFIG_NEW_PATH,"{}");
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_TRUE(getNewConfig);
  validConfig = true;
}

// B145: with passwords set, a configuration naming another device is refused at the upload, not kept
// half-applied: the name is the Digest realm, so it can't change, and leaving the other name on the SD
// card would show it on the Setup page and log "name stays" at every boot.
static void test_config_upload_from_another_device(void){
  SD.reset(); configSource() = Legacy; hostAuthResult = hostAdminResult = true;
  getNewConfig = false;
  String mine = "{\"device\":{\"name\":\"IotaWatt\"},\"inputs\":[{\"channel\":0}]}";
  String theirs = "{\"device\":{\"name\":\"Other\"},\"inputs\":[{\"channel\":0}]}";
  deviceName = charstar("IotaWatt");                                       // the stand-in's is a literal
  uint8_t hash[16] = {0}; adminH1 = hash;                                  // passwords are set
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = std::string(base64encode(configSHA256, 32).c_str());
  upload("/config+1.txt", theirs.c_str());
  TEST_ASSERT_EQUAL_INT_MESSAGE(409, server.responses.back().code, "another device's configuration was accepted");
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "the answer was sent twice");
  TEST_ASSERT_FALSE_MESSAGE(getNewConfig, "the refused configuration would be installed");
  TEST_ASSERT_FALSE_MESSAGE(SD.exists("/config+1.txt"), "the refused configuration was left on the card");
  bool said = false; for(auto& l : hostLog) said |= l.find("Restore refused") != std::string::npos;
  TEST_ASSERT_TRUE_MESSAGE(said, "nothing was logged");

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  server.reqHeaders["X-configSHA256"] = std::string(base64encode(configSHA256, 32).c_str());
  upload("/config+1.txt", mine.c_str());                                   // this device's own name: accepted
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_TRUE(getNewConfig);
  adminH1 = nullptr;
}

// Drive the real loop around the parked socket, with only the device
// boundaries stubbed. Other handler tests use the fixture scheduler.
namespace MeterLoop {
static serviceBlock* serviceQueue;
void AddService(serviceBlock*);
static uint32_t lastCrossUs;
static bool sampling;
static void samplePower(int,int){ hostMicros += 22000; lastCrossUs = micros(); hostMicros += 1000; }
static void setLedState(){}
static void authConsole(){}
static void wifiPortalPoll(){}
static void wifiRefreshName(){}
static bool updateConfig(){ return false; }
static uint64_t millisAtUTCTime(uint32_t){ return 0; }
#define IotaWatt_h
#include "Loop.cpp"
#undef IotaWatt_h
}

static const std::string editHead = "--b\r\nContent-Disposition: form-data; name=\"data\"; filename=\"/keep.txt\"\r\n\r\n";
static std::string editHeaders(size_t size){
  return "Content-Type: multipart/form-data; boundary=b\r\nContent-Length: " + std::to_string(size) + "\r\n\r\n";
}
static auto startEdit(const std::string& wire){
  request({}); server._uri = "/edit"; server._method = HTTP_POST;
  auto& c = server.client(); c.idleMs = 1; c.received = "POST /edit HTTP/1.1\r\n" + wire;
  // The core's part (test_ha_contract runs the real one): collect the head,
  // read the request line, run the hook, then drop whatever the hook left.
  String line;
  TEST_ASSERT_EQUAL(1,HttpInput::head.poll(c));
  TEST_ASSERT_TRUE(HttpInput::head.readLine(line));
  auto result = webRequestHook("POST", "/edit", &c, nullptr);
  HttpInput::head.reset();
  return result;
}
static void finishEdit(){
  unsigned visits = 0;
  while(webPollEdit()) TEST_ASSERT_TRUE(++visits <= 12000);
  TEST_ASSERT_TRUE(server.client().stopped);
}

// 50 Hz: wait 2 ms, acquire one cycle, process for 1 ms. A service
// consumes all remaining slack, so HTTP gets just one turn per sample.
static void busyEdit(const std::string& wire){
  SD.reset(); webGuard = {};
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_IS_HANDLED, startEdit(wire));
  auto& c = server.client();
  c.span = 1460;
  bingoTime = micros()+1500;
  TEST_ASSERT_TRUE(webPollEdit());
  TEST_ASSERT_EQUAL(wire.size()-wire.find("\r\n\r\n")-4,c.received.size());
  auto savedHz = frequency;
  frequency = 50;
  unsigned visits = 0, services = 0, dispatches = server.dispatches;
  auto attempts = MeterLoop::sampleAttempts;
  uint32_t start = millis();
  hostMicros = UINT32_MAX-2000;
  bingoTime = 0;
  MeterLoop::NewService([&](serviceBlock*){
    ++services;
    hostMicros = bingoTime;
    return c.stopped ? 0u : 1u;
  },T_datalog,nullptr);
  while(!c.stopped && visits++ < 500){
    size_t before = c.received.size();
    auto tick = micros();
    MeterLoop::loop();
    if(!c.stopped) TEST_ASSERT_LESS_OR_EQUAL(6144, before-c.received.size());
    hostMillis += (micros()-tick)/1000;
  }
  frequency = savedHz;
  hostMicros = 0; bingoTime = 0x7FFFFFFF;
  TEST_ASSERT_TRUE(c.stopped);
  TEST_ASSERT_EQUAL(dispatches,server.dispatches);
  TEST_ASSERT_EQUAL(visits,services);
  TEST_ASSERT_EQUAL(visits,MeterLoop::sampleAttempts-attempts);
  printf("edit: %u visits at 50 Hz, %u ms\n", visits,unsigned(millis()-start));
  TEST_ASSERT_FALSE(webPollEdit());
  TEST_ASSERT_EQUAL(1, server.responses.size());
  TEST_ASSERT_EQUAL(200,server.responses.front().code);
  TEST_ASSERT_LESS_THAN_UINT32(9700,millis()-start);
}

static void test_edit_busy_headers(){
  std::string extra;
  for(int i=0; i<18; ++i) extra += "X-Hint-" + std::to_string(i) + ": value\r\n";
  auto body = editHead + "ok\r\n--b--\r\n";
  busyEdit(extra + editHeaders(body.size()) + body);
  TEST_ASSERT_EQUAL_STRING("ok", sdText("/keep.txt").c_str());
}

static void test_edit_empty_poll(){
  SD.reset(); webGuard = {};
  startEdit(editHeaders(10000) + editHead + std::string(2048,'x'));
  auto& c = server.client();
  auto start = millis();
  hostYieldUs = 1000; // a blocking yield loop must expire, not hang the test
  while(!c.received.empty()) TEST_ASSERT_TRUE(webPollEdit());
  auto part = SD.data("/keep.txt.part");
  auto staged = part ? part->size : 0;
  bool owned = webPollEdit();
  hostYieldUs = 0;
  auto elapsed = millis()-start;
  c.gone = true;
  finishEdit();
  TEST_ASSERT_TRUE(owned);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(2,elapsed); // at most one empty peek per visit
  TEST_ASSERT_EQUAL(3*512,staged); // aligned, not a whole HTTPUpload buffer
  TEST_ASSERT_FALSE(SD.exists("/keep.txt.part"));
}

static void test_edit_boundary_auth(){
  std::string wire = "Content-Type: multipart/form-data; boundary=" + std::string(71,'b') + "\r\nContent-Length: 1\r\n\r\n";
  hostAdminResult = false;
  startEdit(wire); finishEdit();
  hostAdminResult = true;
  TEST_ASSERT_EQUAL(401,server.responses.at(0).code);
  startEdit(wire); finishEdit();
  TEST_ASSERT_EQUAL(400,server.responses.at(0).code);
}

// The wait for the head counts toward the ten seconds, and the hand-over
// does not start them again.
static void test_edit_one_clock(){
  SD.reset(); webGuard = {};
  const std::string body = editHead + "ok\r\n--b--\r\n";
  for(uint32_t late : {0u,1u}){
    request({}); server._uri = "/edit"; server._method = HTTP_POST;
    auto& c = server.client();
    hostMillis = UINT32_MAX-1000;
    c.received = "POST /edit HTTP/1.1\r\n";
    TEST_ASSERT_EQUAL(0,HttpInput::head.poll(c));
    hostMillis += 1900;
    c.received = editHeaders(body.size());
    TEST_ASSERT_EQUAL(1,HttpInput::head.poll(c));
    String line;
    TEST_ASSERT_TRUE(HttpInput::head.readLine(line));
    TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_REQUEST_IS_HANDLED,webRequestHook("POST","/edit",&c,nullptr));
    TEST_ASSERT_NULL(HttpInput::head.bytes);
    hostMillis += 9699-1900-1+late;
    c.received = body.substr(0,body.size()-1);
    TEST_ASSERT_TRUE(webPollEdit());
    c.received = body.substr(body.size()-1);
    ++hostMillis;
    finishEdit();
    TEST_ASSERT_EQUAL(late ? 503 : 200,server.responses.at(0).code);
    TEST_ASSERT_EQUAL(!late,SD.exists("/keep.txt"));
    SD.reset();
  }
  // No head, no upload. The core never calls the hook like this.
  request({});
  HttpInput::head.start = millis();
  webRequestHook("POST","/edit",&server.client(),nullptr);
  finishEdit();
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  TEST_ASSERT_TRUE(server.responses.at(0).body == "Upload unavailable\r\n");
}

static void test_edit_cancel_before_publish(){
  SD.reset(); webGuard = {};
  for(int cancel=0; cancel<8; ++cancel){
    std::string body = editHead + std::string(5000,'x') + "\r\n--b--\r\n";
    auto start = millis();
    startEdit(editHeaders(body.size()) + body);
    auto& c = server.client();
    for(int i=0; i<32 && !c.received.empty(); ++i) webPollEdit();
    TEST_ASSERT_TRUE(c.received.empty());
    TEST_ASSERT_TRUE(SD.exists("/keep.txt.part") && !SD.exists("/keep.txt"));
    if(cancel == 0) c.gone = true;
    if(cancel == 1) hostMillis += 9700u - uint32_t(millis()-start);
    if(cancel == 3) ++authRevision;
    if(cancel == 4) SdMedia::rejected();
    if(cancel == 5) c.netifIndex = SOFTAP_IF+1;
    if(cancel == 6) c.local = IPAddress(192,0,2,99);
    if(cancel == 7) SdMedia::stage = SdMedia::Inspect; // still Ready, same generation
    if(cancel == 2){
      SdMedia::advanceGeneration(); // replacement already Ready, same staging name
      SD.reset(); SD.create("/keep.txt.part");
    }
    finishEdit();
    SdMedia::stage = SdMedia::Idle;
    TEST_ASSERT_FALSE(SD.exists("/keep.txt"));
    bool fenced = cancel == 2 || cancel == 4 || cancel == 7;
    TEST_ASSERT_EQUAL(fenced, SD.exists("/keep.txt.part"));
    if(fenced){ SdMedia::blocked = false; SD.reset(); }
    if(!cancel || cancel == 5 || cancel == 6) TEST_ASSERT_TRUE(server.responses.empty());
    else TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  }
}

static void test_edit_fragmented_config(){
  SD.reset(); webGuard = {}; configSource() = Legacy; getNewConfig = false;
  std::string body = editHead;
  body.replace(body.find("/keep.txt"),9,IOTA_CONFIG_NEW_PATH);
  body += "{\"new\":1}" + std::string(2100,' ') + "\r\n--b--";
  const std::string head = "X-configSHA256: " + std::string(base64encode(configSHA256,32).c_str()) +
                           "\r\n" + editHeaders(body.size());
  for(bool cancel : {true,false}){
    startEdit(head);
    auto& c = server.client();
    TEST_ASSERT_FALSE(c.stopped);
    for(char ch : body){
      c.received += ch;
      TEST_ASSERT_TRUE(webPollEdit());
    }
    TEST_ASSERT_TRUE(pendingConfig && !getNewConfig);
    c.gone = cancel;
    finishEdit();
    TEST_ASSERT_FALSE(pendingConfig);
    TEST_ASSERT_EQUAL(!cancel,getNewConfig);
    if(cancel) TEST_ASSERT_EQUAL(Legacy,configSource());
    else TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
  }
  getNewConfig = false; configSource() = Legacy;
}

static void test_edit_flash_without_writable_sd(){
  hostSpiffs.clear(); webGuard = {};
  auto body = editHead + "new\r\n--b--\r\n";
  body.insert(body.find("/keep.txt"),"/esp_spiffs");
  SdMedia::readOnly = SdMedia::blocked = true;
  startEdit(editHeaders(body.size()) + body);
  while(!server.client().received.empty() && !server.client().stopped) webPollEdit();
  SdMedia::advanceGeneration();
  SdMedia::stage = SdMedia::Reset;
  hasSD = false;
  finishEdit();
  hasSD = true;
  SdMedia::stage = SdMedia::Idle;
  SdMedia::readOnly = SdMedia::blocked = false;
  TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
  TEST_ASSERT_TRUE(hostSpiffs["/keep.txt"] == "new");
}

static void test_edit_flash_stage(){
  hostSpiffs = {{"/keep.txt","old"}}; webGuard = {};
  request({{"path","/esp_spiffs/.edit-01ab89ef"}}); handleCreate();
  TEST_ASSERT_EQUAL(423,server.responses.at(0).code);
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  upload("/esp_spiffs/~/keep.txt", "reserved");
  TEST_ASSERT_EQUAL(423,server.responses.at(0).code);
  std::string body = editHead + std::string(4096,'x') + "\r\n--b--\r\n";
  body.insert(body.find("/keep.txt"),"/esp_spiffs");
  for(bool cancel : {true,false}){
    startEdit(editHeaders(body.size()) + body);
    for(int i=0; i<32 && !server.client().received.empty(); ++i) webPollEdit();
    TEST_ASSERT_TRUE(hostSpiffs.at("/keep.txt") == "old");
    server.client().gone = cancel;
    finishEdit();
    TEST_ASSERT_EQUAL(1,hostSpiffs.size());
    TEST_ASSERT_TRUE(hostSpiffs.at("/keep.txt") == (cancel ? "old" : std::string(4096,'x')));
  }
}

static void test_edit_request_budget(){
  SD.reset(); webGuard = {};
  auto post = [](size_t size, const std::string& body, const std::string& extra = ""){
    auto start = millis();
    startEdit(extra + editHeaders(size) + body);
    finishEdit();
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000, millis()-start);
    TEST_ASSERT_EQUAL(1, server.responses.size());
  };
  const auto& head = editHead;
  const std::string body = head + "ok\r\n--b--\r\n";
  post(body.size(),body,"Sec-Fetch-Site: cross-site\r\n");
  TEST_ASSERT_EQUAL(428,server.responses.front().code);
  TEST_ASSERT_FALSE(SD.exists("/keep.txt"));
  post(32u << 20, head); // the client still has the rest of the body to send
  TEST_ASSERT_EQUAL(413,server.responses.front().code);
  TEST_ASSERT_TRUE(server.responses.front().body.find("/xfer/") != std::string::npos);
  auto full = head + std::string(1u<<20,'x') + "\r\n--b--\r\n";
  post(full.size()+1,head);
  TEST_ASSERT_EQUAL(413,server.responses.front().code);
  busyEdit(editHeaders(full.size()) + full);
  TEST_ASSERT_TRUE(sdText("/keep.txt") == std::string(1u<<20,'x'));
  post(body.size(),body);
  TEST_ASSERT_EQUAL(200,server.responses.front().code);
  hostSDSpace = 1;
  post(body.size(),body);
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL(500,server.responses.front().code);
  TEST_ASSERT_FALSE(SD.exists("/keep.txt.part"));
  const auto parts = head + "partial\r\n" + body;
  post(parts.size(),parts);
  TEST_ASSERT_EQUAL(400, server.responses.front().code);
  post(10000,head + std::string(4096,'x')); // stalls inside the next file block
  TEST_ASSERT_EQUAL(503,server.responses.front().code);
  TEST_ASSERT_FALSE(SD.exists("/keep.txt.part"));
  TEST_ASSERT_EQUAL_STRING("ok", sdText("/keep.txt").c_str());
}

// With expensive yields, even a single frame on the fourth visit used to
// consume the service slot. The logger must get through on a fast connection.
static void test_download_service_slot(){
  SD.reset(); webGuard = {}; ESP.maxBlock = ESP.freeHeap = 40000;
  SD.create("/export.dat")->size = 351000;
  request({{"download","true"}}); server._uri = "/export.dat";
  handleRequest();
  auto saved = frequency;
  frequency = 60; bingoTime = 0; hostYieldUs = 1800;
  unsigned services = 0;
  MeterLoop::NewService([&](serviceBlock*){ ++services; return 1u; },T_datalog,nullptr);
  for(int i=0;i<12;++i) MeterLoop::loop();
  MeterLoop::retireLogServices();
  hostYieldUs = 0; frequency = saved;
  TEST_ASSERT_EQUAL(3,services);
  TEST_ASSERT_TRUE(server.content.size() && server.content.size()<351000);
  webGuard.heavy.shed = true;
  TEST_ASSERT_TRUE(webPollDownload() && server.client().stopped);
  TEST_ASSERT_FALSE(webPollDownload());
  webGuard = {};
  request({{"download","true"}}); server._uri = "/export.dat"; ESP.freeHeap = 6500;
  handleRequest();
  ESP.freeHeap = 40000;
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  TEST_ASSERT_FALSE(webPollDownload());
}

// A set-aside Current is downloadable over a slow link. While the reply owns
// the server the real loop must still take samples, including at the cap.
static void test_download_visits(){
  const char* path = IOTA_CURRENT_LOG_PATH ".damaged-23";
  std::string data(351000,'\0');
  for(size_t i=0;i<data.size();++i) data[i]=char(i*23+(i>>10));
  SD.reset(); ESP.maxBlock = ESP.freeHeap = 40000;
  auto f = SD.open(path,FILE_WRITE);
  TEST_ASSERT_EQUAL(data.size(),f.write((const uint8_t*)data.data(),data.size()));
  f.close();
  // Losing the original handle during admission must not turn into a 200 for zero bytes.
  request({{"download","true"}}); server._uri = path; webGuard = {};
  SD.onOpen = []{ SD.onOpen = SdMedia::advanceGeneration; };
  handleRequest();
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  SD.create(IOTA_MESSAGE_LOG_PATH)->size = 12;
  request({{"download","true"}}); server._uri = path;
  SD.onOpen = []{ SD.onOpen = []{ SD.onOpen = SdMedia::advanceGeneration; }; };
  handleRequest();
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  // A failed relative lookup is not evidence that the message chain is absent.
  request({{"download","true"}}); server._uri = path; SD.failLookup = IOTA_MESSAGE_LOG_PATH;
  handleRequest();
  SD.failLookup.clear();
  TEST_ASSERT_EQUAL(503,server.responses.at(0).code);
  auto saved = frequency;
  frequency = 50;
  for(unsigned ack : {60u,120u,1500u,100u}){
    request({{"download","true"}}); server._uri = path; webGuard = {};
    auto& c = server.client(); c.ackMs = ack;
    ESP.maxBlock = ack==60 ? 9000 : 40000;
    if(ack==60) c.stallAt = 2; // one body write returns zero after its 5 ms timeout
    uint32_t start = millis();
    handleRequest();
    TEST_ASSERT_EQUAL(200,server.responses.at(0).code);
    TEST_ASSERT_EQUAL(data.size(),server.contentLength);
    TEST_ASSERT_TRUE(millis()-start < 10);
    unsigned dispatches = server.dispatches;
    auto attempts = MeterLoop::sampleAttempts;
    samplerHealth = {}; bingoTime = 0;
    while(!c.stopped && server.content.size()<data.size()){
      auto tick = millis();
      MeterLoop::loop();
      TEST_ASSERT_EQUAL(dispatches,server.dispatches);
      if(ack==60){
        c.stall = 0;
        TEST_ASSERT_TRUE(c.unacked <= 1460 + 256); // never queue a ninth small segment
      }
      if(ack==100 && !c.stopped && !server.content.empty()){
        SdMedia::advanceGeneration(); // removal and remount between visits
        SD.reset(); SD.create(path)->size = data.size();
      }
      // The fake ADC takes 23 ms; a due service consumes any remaining slack.
      uint32_t work = millis()-tick;
      hostMicros += work*1000;
      if(int32_t(bingoTime-micros())>0) hostMicros = bingoTime;
      hostMillis += 23 + (work<7 ? 7-work : 0);
      TEST_ASSERT_TRUE(millis()-tick <= 40 && millis()-start < 120100);
    }
    TEST_ASSERT_TRUE(MeterLoop::sampleAttempts-attempts > 1);
    TEST_ASSERT_TRUE(samplerHealth.maxLoopGapMs <= 40);
    if(ack==60 || ack==120) TEST_ASSERT_TRUE(!c.stopped && server.content==data);
    else {
      TEST_ASSERT_TRUE(c.stopped && !server.content.empty() && server.content.size()<data.size());
      if(ack==1500) TEST_ASSERT_TRUE(millis()-start >= 120000);
      else TEST_ASSERT_TRUE(millis()-start < 250);
    }
    if(!c.stopped) TEST_ASSERT_TRUE(millis()-server.downloadEnded <= 30);
    TEST_ASSERT_FALSE(webPollDownload());
    TEST_ASSERT_FALSE(c.getNoDelay());
    TEST_ASSERT_EQUAL(5000,c.getTimeout());
  }
  frequency = saved; hostMicros = 0; bingoTime = 0x7FFFFFFF;
}

static void test_slow_file_streams(){
  SD.reset(); SD.create("/long.txt")->size = 32768;
  for(bool tail : {true,false}){
    request({}); if(tail) server.argv["textpos"] = "0";
    server.millisPerChunk = tail ? 2900 : 5000;
    auto start = millis();
    TEST_ASSERT_TRUE(loadFromSdCard("/long.txt"));
    TEST_ASSERT_EQUAL_UINT32(tail ? 10000 : 3000, millis()-start);
    TEST_ASSERT_TRUE(server.client().stopped && server.content.size() < 32768);
  }
}

// Faults around the exchange: none may put in stale or missing bytes, or leave neither file.
static void test_upload_publish_faults(void){
  hostAuthResult = hostAdminResult = true;
  for(int fault = 0; fault < 3; ++fault){
    SD.reset();
    auto put = [](const char* path, const char* text){ auto f = SD.open(path, FILE_WRITE); f.write(text); f.close(); };
    put("/keep.txt", "old");
    if(fault == 0){ put("/keep.txt.part", "stale"); SD.missOnce = "/keep.txt.part"; }   // its lookup fails once
    server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
    HTTPUpload& u = server.upload();
    u.filename = "/keep.txt"; u.status = UPLOAD_FILE_START; handleFileUpload();
    memcpy(u.buf, "new", 3); u.currentSize = 3; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
    if(fault == 1) SD.onOpen = []{ SD.data("/keep.txt.part")->size = 0; };              // the close didn't reach the card
    if(fault == 2) SD.failRename = true;
    u.status = UPLOAD_FILE_END; handleFileUpload(); handleUploadDone();
    TEST_ASSERT_EQUAL(1, server.responses.size());
    TEST_ASSERT_EQUAL(500, server.responses.at(0).code);
    if(fault < 2) TEST_ASSERT_EQUAL_STRING("old", sdText("/keep.txt").c_str());
    else {
      TEST_ASSERT_EQUAL_STRING("new", sdText("/keep.txt.part").c_str());
      TEST_ASSERT_TRUE(server.responses.at(0).body.find("/keep.txt.part") != std::string::npos);
    }
  }
  SD.reset(); SD.onOpen = nullptr;
}

static void test_upload_answers(void){
  SD.reset(); hostAuthResult = hostAdminResult = true;
  auto k = SD.create("/keep.txt"); k->writeAt(0, (const uint8_t*)"old", 3); k->size = 3;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  upload("/keep.txt", "new");
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_EQUAL_INT(200, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("new", sdText("/keep.txt").c_str());

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  SD.renameAcrossSectors("/keep.txt","/twin.txt",1);
  upload("/keep.txt", "unsafe");
  TEST_ASSERT_EQUAL(409,server.responses.at(0).code);
  TEST_ASSERT_FALSE(SD.exists("/keep.txt.part"));
  TEST_ASSERT_EQUAL_STRING("new",sdText("/twin.txt").c_str());
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  upload("/keep.txt", "partial", false);                         // the connection broke off
  TEST_ASSERT_EQUAL_STRING_MESSAGE("new", sdText("/keep.txt").c_str(), "an aborted upload lost the file");

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  upload("/config.txt", "{}");                                   // protected
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "a refused upload was answered twice");
  TEST_ASSERT_EQUAL_INT(423, server.responses.back().code);

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  SD.failCreate = true;
  upload("/new.txt", "x");
  SD.failCreate = false;
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "a failed upload was answered twice");
  TEST_ASSERT_EQUAL_INT_MESSAGE(500, server.responses.back().code, "a file that couldn't be created got 200");

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;     // a directory of that name
  SD.mkdir("/adir");
  upload("/adir", "x");
  TEST_ASSERT_EQUAL_INT(500, server.responses.back().code);
  TEST_ASSERT_FALSE_MESSAGE(SD.exists("/adir.part"), "the .part was left behind");

  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;     // aborted: the core calls no
  upload("/keep.txt", "x", false);                                       // final handler; the next POST
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;     // without a file still gets 400
  handleUploadDone();
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "a POST without a file after an abort got no answer");
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
}

// #195: a 403 can cut the caller off from the meter. host_web_deps.h stops on one that goes through
// send(). This finds the raw answers too, and the branches no test runs. Reading another server's 403 is fine.
static void test_no_403_in_the_sources(void){
  unsigned files = 0;
  for(auto& entry : std::filesystem::recursive_directory_iterator("IotaWatt")){
    const auto ext = entry.path().extension();
    if(ext != ".cpp" && ext != ".h" && ext != ".ino") continue;
    ++files;
    std::ifstream in(entry.path());
    std::string line;
    for(unsigned n = 1; std::getline(in, line); ++n){
      line = std::regex_replace(line, std::regex("//.*|responseHTTPcode\\(\\) == 403"), "");
      const auto where = entry.path().string() + ":" + std::to_string(n);
      TEST_ASSERT_FALSE_MESSAGE(std::regex_search(line, std::regex("\\b(403|[Ff]orbidden)\\b")), where.c_str());
    }
  }
  TEST_ASSERT_GREATER_THAN(50, files);
}

// B107: a request for the auth file gets one 423, not 423 and then 404.
static void test_protected_file_one_answer(void){
  SD.reset();
  for(const char* path : {"/iotawatt/auth.txt", "/IoTaWatt/AUTH.A", "/iotawatt/auth.b", "/iotawatt/config.a"}){
    auto a = SD.create(path); a->writeAt(0, (const uint8_t*)"S", 1); a->size = 1;
    server.reset(); server._uri = path;
    handleRequest();
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)server.responses.size(), "answered twice");
    TEST_ASSERT_EQUAL_INT(423, server.responses.back().code);
  }
}

// B108: a "newadmin" that isn't a string is refused, and the passwords stay.
static void test_password_not_string(void){
  hostAuthResult = hostAdminResult = true;
  for(const char* nonString : {"1", "true", "[\"x\"]", "{}"}){
    delete[] adminH1; adminH1 = new uint8_t[16];
    hex2bin(adminH1, calcH1("admin", deviceName, "old").c_str(), 16);
    String oldH1 = bin2hex(adminH1, 16);
    postPasswords(std::string("{\"oldadmin\":\"old\",\"newadmin\":") + nonString + "}");
    TEST_ASSERT_NOT_NULL_MESSAGE(adminH1, nonString);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(oldH1.c_str(), bin2hex(adminH1, 16).c_str(), nonString);
    TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, nonString);
    delete[] userH1; userH1 = new uint8_t[16];
    hex2bin(userH1, calcH1("user", deviceName, "reader").c_str(), 16);
    String userBefore = bin2hex(userH1, 16);
    postPasswords(std::string("{\"oldadmin\":\"old\",\"newuser\":") + nonString + "}");
    TEST_ASSERT_NOT_NULL_MESSAGE(userH1, nonString);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(userBefore.c_str(), bin2hex(userH1, 16).c_str(), nonString);
    TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, nonString);
  }
}

static void expectUnavailable(){
  TEST_ASSERT_EQUAL_INT(1, server.responses.size());
  TEST_ASSERT_EQUAL_INT(503, server.responses.front().code);
  TEST_ASSERT_TRUE(server.sentHeaders.count("Retry-After"));
  TEST_ASSERT_TRUE(server.content.empty());
}

static void test_query_readiness_and_single_group(){
  auto poll = [](){
    request({{"select", "[Main.watts]"}, {"begin", "s-30s"}, {"end", "s"}, {"group", "30s"}});
    handleQuery();
  };
  timeValid = false;
  request({{"show", "series"}}); handleQuery();
  TEST_ASSERT_TRUE(lastJson()["series"].size() > 0);
  poll(); timeValid = true;
  expectUnavailable();
  auto file = SD.data(IOTA_CURRENT_LOG_PATH);
  file->badSectors.insert(Current_log.lastSerial() / 2);   // only the second endpoint fails
  poll(); file->badSectors.clear();
  expectUnavailable();
  RTCrunning = false; // validated holdover remains usable without a live RTC
  poll(); TEST_ASSERT_EQUAL_INT(500, lastJson()[0][0].as<int>());
  RTCrunning = true;
  Current_log.end(); poll();
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH));
  expectUnavailable();
}

static void test_query_damaged_midnight(){
  auto daily = [](){
    request({{"select", "[time.iso,Main.wh]"}, {"begin", "d"}, {"end", "s"}, {"group", "all"}});
    handleQuery();
  };
  request({{"select", "[time.iso,Main.wh.d3]"}, {"begin", "2026-11-23T01:00:00"},
           {"end", "2026-11-23T02:00:00"}, {"group", "all"}});
  handleQuery();
  TEST_ASSERT_EQUAL_STRING("[[\"2026-11-23T01:00:00\",500]]", server.content.c_str());
  daily(); // warm the midnight lookup before replaying the bad timestamp and accumulator
  TEST_ASSERT_EQUAL_STRING("[[\"2026-11-23T00:00:00\",1500]]", server.content.c_str());
  auto file = SD.data(IOTA_CURRENT_LOG_PATH);
  std::vector<uint8_t> saved(65 * 256);  // exhaust the bounded search for a readable first record
  file->readAt(0, saved.data(), saved.size());
  IotaLogRecord bad; bad.accum1[1] = -1.314159265358979e28;
  for(unsigned i=0; i<65; i++) file->writeAt(i*256, (uint8_t*)&bad, 256);
  bad.UNIXtime = T0;
  int rc = Current_log.readKey(&bad);
  daily(); file->writeAt(0, saved.data(), saved.size());
  TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, rc);
  expectUnavailable();
}

static void test_query_stream_fault_and_abort(){
  auto stream = [](){
    request({{"select", "[Main.watts]"}, {"begin", std::to_string(T0)}, {"end", std::to_string(T0+50)},
             {"group", "10s"}, {"missing", "zero"}});
    handleQuery();
  };
  auto file = SD.data(IOTA_CURRENT_LOG_PATH);
  file->badSectors.insert(2); // no fresh record at +20: neither adjacent interval is valid
  stream(); file->badSectors.clear();
  TEST_ASSERT_EQUAL_STRING("[[500],[null],[null],[500],[500]]", server.content.c_str());
  hostReadFail = true; stream(); hostReadFail = false;
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_EQUAL_STRING("[[null],[null],[null]", server.content.c_str());
}

static void test_ha_poll_during_log_write(){
  auto check = [](const char* series, const char* begin, const char* end, const char* group, const char* expected){
    request({{"select", series}, {"begin", begin}, {"end", end}, {"group", group}});
    hostLocalTime = hostUTC = Current_log.lastKey() + 5;
    handleQuery();
    hostLocalTime = hostUTC = Current_log.lastKey();
    TEST_ASSERT_EQUAL_INT(200, server.responses.front().code);
    TEST_ASSERT_EQUAL_STRING("application/json", server.responses.front().type.c_str());
    TEST_ASSERT_TRUE(server.client().finalChunk);
    TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", server.client().capturedHeader);
    TEST_ASSERT_EQUAL_STRING(expected, server.content.c_str());
  };
  check("[Main.watts]", "s-30s", "s", "30s", "[[500]]");
  check("[Main.watts]", "s-60s", "s", "30s", "[[500],[500]]");
  check("[time.iso,Main.wh]", "d", "s", "all", "[[\"2026-11-23T00:00:00\",1500]]");
  check("[time.iso,Main.wh.d3]", "2026-11-23T02:59:30Z", "2026-11-23T03:00:05Z", "all", "[[\"2026-11-23T02:59:30\",4.167]]");
}

static void test_partial_groups_ending_after_device_clock(){
  request({{"select", "[time.iso,Main.wh.d3]"}, {"begin", "2026-11-23T02:59:30Z"},
           {"end", "2026-11-23T03:00:05Z"}, {"group", "all"}});
  handleQuery();
  TEST_ASSERT_EQUAL_STRING("[[\"2026-11-23T02:59:30\",4.167]]", server.content.c_str());
  request({{"select", "[Main.wh]"}, {"begin", "d"}, {"end", "d+1d"}, {"group", "all"}});
  handleQuery();
  TEST_ASSERT_EQUAL_STRING("[[1500]]", server.content.c_str());
}

static void test_future_groups_complete(){
  auto last = Current_log.lastKey();
  for(auto missing : {"null", "zero", "skip"}){
    request({{"select", "[Main.watts]"}, {"begin", std::to_string(last-10)}, {"end", std::to_string(last+40)},
             {"group", "10s"}, {"missing", missing}});
    handleQuery();
    TEST_ASSERT_FALSE(server.client().stopped);
    const char* expected = *missing == 'n' ? "[[500],[null],[null],[null],[null]]" :
                           *missing == 'z' ? "[[500],[0],[0],[0],[0]]" : "[[500]]";
    TEST_ASSERT_EQUAL_STRING(expected, server.content.c_str());
  }
}

// Count requested bytes, not ASan redzones. Track only allocations born in this
// window. No allocations in the callbacks (which also see malloc from ArduinoJson).
namespace Heap {
  static struct Entry { const volatile void* ptr; size_t size; } live[256];
  static bool enabled;
  static size_t bytes, peak, overall;
  static void start(){ bytes = peak = overall = 0; enabled = true; }
  static void resetPeak(){ peak = bytes; }
  static void stop(){ enabled = false; for(auto& e : live) e = {}; }
}
extern "C" void __sanitizer_malloc_hook(const volatile void* p, size_t n){
  if(!Heap::enabled || !p) return;
  for(auto& e : Heap::live) if(!e.ptr){
    e = {p, n}; Heap::bytes += n;
    if(Heap::bytes > Heap::peak) Heap::peak = Heap::bytes;
    if(Heap::peak > Heap::overall) Heap::overall = Heap::peak;
    return;
  }
  abort();
}
extern "C" void __sanitizer_free_hook(const volatile void* p){
  if(Heap::enabled && p) for(auto& e : Heap::live) if(e.ptr == p){
    Heap::bytes -= e.size; e = {}; return;
  }
}

// As on the device only one handler executes at a time. Three clients poll
// round-robin while a backlog POST is queued, then again during HTTPwait.
static size_t run_ha_with_influx_replay(uint32_t maxBlock, const char* label){
  const uint32_t savedMaxBlock = ESP.maxBlock;
  ESP.maxBlock = maxBlock;
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(R"({"revision":1,"url":"http://influx.lan:8086","database":"energy","postInterval":10,"outputs":[{"name":"Main","units":"Watts","script":"@1"}]})"));
  auto* sb = hostServices.back();
  hostHttpReplies.push_back({200, "{\"results\":[{\"series\":[{\"name\":\"Main\",\"columns\":[\"time\",\"last\"],\"values\":[[" + std::to_string(T0) + ",1]]}]}]}"});
  hostHttpReplies.push_back({204, ""});
  for(int i=0; i<20 && u._state != Uploader::write_s; ++i) sb->service(sb);
  TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
  chans[1]->_lastPhase = chans[2]->_lastPhase = 0;
  statRecord = IotaLogRecord(); statRecord.accum1[0] = 120.5; statRecord.accum2[0] = 60;
  statRecord.accum1[1] = 900; statRecord.accum2[1] = 1000;
  server.content.reserve(4096); server.responses.reserve(1);
  Heap::start();
  sb->service(sb);
  TEST_ASSERT_EQUAL(Uploader::HTTPpost_s, u._state);
  auto upload = Heap::peak;
  for(int phase=0; phase<2; ++phase){
    webGuard = {}; hostMillis += 30000;
    auto poll = [&](const char* name, const char* path, auto args, const char* expected){
      for(int client=1; client<=3; ++client){
        request(args); server._uri = path; server._client.ip = IPAddress(10,0,0,client);
        auto base = Heap::bytes; Heap::resetPeak();
        handleRequest();
        auto peak = Heap::peak - base;
        const auto& r = server.responses.at(0);
        const auto& body = r.body.empty() ? server.content : r.body;
        if(!phase && client == 1) printf("HEAP %s:%s %zu\n", label, name, peak);
        TEST_ASSERT_EQUAL(200, r.code);
        TEST_ASSERT_EQUAL_STRING("application/json", r.type.c_str());
        TEST_ASSERT_TRUE(server.client().finalChunk);
        TEST_ASSERT_EQUAL_STRING("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", server.client().capturedHeader);
        TEST_ASSERT_EQUAL_STRING(expected, body.c_str());
      }
    };
    using Args = std::initializer_list<std::pair<const char*, std::string>>;
    poll("status", "/status", Args{{"inputs","yes"},{"outputs","yes"}},
         R"({"inputs":[{"channel":0,"Vrms":120.5,"Hz":60,"phase":0},{"channel":1,"Watts":"900","Pf":0.9,"phase":0,"lastphase":0},{"channel":2,"Watts":"0","Pf":0,"phase":0,"lastphase":0}],"outputs":[{"name":"Total","units":"Watts","value":900}]})");
    poll("series", "/query", Args{{"show","series"}},
         R"({"series":[{"name":"Volts","unit":"Volts"},{"name":"Main","unit":"Watts"},{"name":"Spare","unit":"Watts"},{"name":"Total","unit":"Watts"}]})");
    poll("current", "/query", Args{{"select","[Main.watts,Spare.watts]"},{"begin","s-30s"},{"end","s"},{"group","30s"}}, "[[500,0]]");
    poll("daily", "/query", Args{{"select","[time.iso,Main.wh]"},{"begin","d"},{"end","s"},{"group","all"}}, R"([["2026-11-23T00:00:00",1500]])");
    poll("iso", "/query", Args{{"select","[time.iso,Main.wh.d3]"},{"begin","2026-11-23T02:59:30Z"},{"end","2026-11-23T03:00:00Z"},{"group","all"}}, R"([["2026-11-23T02:59:30",4.167]])");
    server.reset(); Heap::resetPeak(); sb->service(sb);
    upload = std::max(upload, Heap::peak);
  }
  Heap::stop();
  const size_t overall = Heap::overall;
  printf("HEAP %s upload %zu replay %zu payload %zu\n", label, upload, overall, hostHttpLog.back().body.size());
  TEST_ASSERT_EQUAL(Uploader::checkWrite_s, u._state);
  hostHttpLog.clear(); hostHttpLog.shrink_to_fit();
  delete sb; hostServices.pop_back(); webGuard = {};
  ESP.maxBlock = savedMaxBlock;
  return overall;
}

static void test_ha_with_influx(){
  // Below the 9,072 B WebStream heap gate (256 B stack fallback): peak must not exceed main's 4,839 B.
  const size_t fallbackPeak = run_ha_with_influx_replay(WEB_GUARD_MIN_HEAP + WebStream::maxFrameBytes + 2048 - 1, "fallback");
  TEST_ASSERT_LESS_OR_EQUAL(4839, fallbackPeak);
  // Above the gate (transient 1,024 B coalescing buffer): peak is bounded by fallback + maxFrameBytes.
  const size_t heapPeak = run_ha_with_influx_replay(UINT32_MAX, "heap");
  TEST_ASSERT_LESS_OR_EQUAL(fallbackPeak + WebStream::maxFrameBytes, heapPeak);
}

// Exercise the real log writer including re-entry from a storage diagnostic.
struct Print {
  virtual size_t write(uint8_t) = 0;
  void print(const String& s){ for(char c : s.str()) write(c); }
  void println(){ print("\r\n"); }
};
static struct {
  std::string bytes;
  size_t write(uint8_t c){ bytes += c; return 1; }
  size_t write(const uint8_t* data, size_t n){ bytes.append((const char*)data, n); return n; }
} logSerial;
#define Serial logSerial
#define IotaWatt_h
#include "messageLog.h"
#include "remoteLog.cpp"
#include "messageLog.cpp"
#undef log
#undef Serial
#undef IotaWatt_h

static void test_remote_messages(){
  auto& remote = RemoteLog::sender;
  auto& packets = hostUDP.packets;
  messageLog logger;
  auto line = [&](const char* text){ logger.print(text); logger.endMsg(); };
  SD.reset(); hasSD = false;
  line("off");
  TEST_ASSERT_TRUE(!hostUDP.opens && !remote.packet && !remote.dropped);
  remote.configure({{192,0,2,4},5514});
  char* previousName = deviceName;
  deviceName = (char*)"test box";
  timeValid = false;
  line("SD unavailable.\nStill running.");
  TEST_ASSERT_EQUAL(1, packets.size());
  TEST_ASSERT_EQUAL_STRING("<131>1 - test_box steadfast - - - SD unavailable.Still running.",packets.back().c_str());
  TEST_ASSERT_FALSE(SD.exists(IOTA_MESSAGE_LOG_PATH));
  hasSD = timeValid = true;
  hostUTC = 1795561084;
  std::string text(600,'X');
  line(text.c_str());
  std::string wire = "<134>1 2026-11-24T22:58:04Z test_box steadfast - - - " + text;
  TEST_ASSERT_EQUAL(2, packets.size());
  TEST_ASSERT_TRUE(wire.substr(0,480) == packets.back());
  TEST_ASSERT_TRUE(SD.open(IOTA_MESSAGE_LOG_PATH).readString().endsWith((text+"\r\n").c_str()));
  WiFi.connected = false;
  line("offline");
  TEST_ASSERT_EQUAL(1,hostUDP.opens);
  WiFi.connected = true;
  for(unsigned failure : {2u,3u,4u}){ hostUDP.failure = failure; line("lost"); }
  hostUDP.failure = 0;
  line("online");
  TEST_ASSERT_EQUAL(4,packets.size());
  TEST_ASSERT_EQUAL_STRING("<132>1 2026-11-24T22:58:04Z test_box steadfast - - - 4 lines dropped",packets.back().c_str());
  request({{"stats",""}}); handleStatus();
  auto status = lastJson();
  TEST_ASSERT_TRUE(status["stats"]["syslog_sent"] == 4 && status["stats"]["syslog_dropped"] == 4);
  TEST_ASSERT_EQUAL(1,hostUDP.opens);
  TEST_ASSERT_EQUAL(6,hostUDP.allocations);
  TEST_ASSERT_EQUAL(hostUDP.allocations,hostUDP.frees);
  remote.configure({});
  TEST_ASSERT_EQUAL(1,hostUDP.closes);
  TEST_ASSERT_FALSE(remote.packet);
  deviceName = previousName;
  remote = {};
}

static void test_remote_boundaries(){
  auto& remote = RemoteLog::sender;
  auto& packets = hostUDP.packets;
  remote.configure({{192,0,2,4},5514});
  char* previousName = deviceName;
  deviceName = (char*)"test \xc3\xa9!";
  hasSD = false; timeValid = true; hostUTC = 1795561084;
  messageLog logger;
  auto line = [&](const std::string& text){ logger.print(text.c_str()); logger.endMsg(); };
  const std::string header = "<134>1 2026-11-24T22:58:04Z test___! steadfast - - - ";
  for(std::string ch : {"é","€","🔥"}){
    std::string pad(480-header.size()-ch.size(),'x');
    line(pad+ch+"!");
    TEST_ASSERT_TRUE(packets.back() == header+pad+ch);
    for(size_t n=1; n<ch.size(); ++n){
      pad += 'x';
      line(pad+ch);
      TEST_ASSERT_TRUE(packets.back() == header+pad);
    }
  }
  for(auto s : {"ADC fault", "FAILURE", "eRrOr"}){ line(s); TEST_ASSERT_EQUAL('1',packets.back()[3]); }
  for(auto s : {"Restart command", "Invalid configuration"}){ line(s); TEST_ASSERT_EQUAL('2',packets.back()[3]); }
  deviceName = previousName; hasSD = true;
  remote = {};
}

static void test_remote_low_heap(){
  auto& remote = RemoteLog::sender;
  remote = {};
  remote.configure({{192,0,2,4},5514});
  auto block = ESP.maxBlock;
  ESP.maxBlock = 4095;
  remote.append((const uint8_t*)"test",4,true);
  ESP.maxBlock = block;
  TEST_ASSERT_TRUE(!remote.packet && !hostUDP.opens && remote.pending == 1 && remote.dropped == 1);
  hostUDP.failure = 1;
  remote.append((const uint8_t*)"test",4,true);
  TEST_ASSERT_TRUE(hostUDP.opens == 1 && !hostUDP.allocations && remote.pending == 2);
  remote = {};
}

static void test_remote_burst(){
  auto& remote = RemoteLog::sender;
  remote.configure({{192,0,2,4},5514});
  messageLog logger;
  auto emit = [&]{ logger.print("entry"); logger.endMsg(); };
  hasSD = false;
  hostMillis = UINT32_MAX-50;
  for(int i=0; i<21; ++i) emit();
  TEST_ASSERT_TRUE(remote.sent == 20 && remote.dropped == 1);
  hostMillis += 99; emit();
  TEST_ASSERT_TRUE(remote.sent == 20 && remote.dropped == 2);
  ++hostMillis; emit();
  TEST_ASSERT_EQUAL(21,remote.sent);
  hostMillis += 200; emit();
  TEST_ASSERT_TRUE(remote.sent == 23 && !remote.pending);
  TEST_ASSERT_TRUE(hostUDP.packets.back().find("2 lines dropped") != std::string::npos);
  hasSD = true;
  remote = {};
}

static void test_nested_message(){
  static messageLog logger;
  SD.reset();
  SD.onOpen = []{ logger.print("nested"); logger.endMsg(); };
  logger.print("outer"); logger.endMsg();
  TEST_ASSERT_TRUE(logSerial.bytes.find("nested\r\n") != std::string::npos);
  auto body = SD.open(IOTA_MESSAGE_LOG_PATH).readString();
  TEST_ASSERT_TRUE(body.endsWith("outer\r\n") && body.indexOf("nested") < 0);
}

static void test_message_scan_cache(){
  SD.reset();
  auto append = []{ return MessageFile::append((const uint8_t*)"log", 3); };
  auto current = SD.create(IOTA_MESSAGE_LOG_PATH);
  current->size = 1;
  unsigned scans = SD.directoryScans;
  for(unsigned i = 0; i < 100; ++i) TEST_ASSERT_TRUE(append());
  TEST_ASSERT_EQUAL_UINT(1, SD.directoryScans - scans);
  TEST_ASSERT_EQUAL_UINT(301, current->size);

  SD.create("/iotawatt/unrelated")->size = 1;
  TEST_ASSERT_TRUE(sdRemove("/iotawatt/unrelated"));
  scans = SD.directoryScans;
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_EQUAL_UINT(scans, SD.directoryScans);

  hostSDSpace = 1; // a partial append with no space for the alternate
  TEST_ASSERT_FALSE(append());
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL_UINT(305, current->size);
  scans = SD.directoryScans;
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_EQUAL_UINT(1, SD.directoryScans - scans);

  // A failed rename may already have linked .old. Retry on the same mount must see the twin.
  current->size = MessageFile::limit - 3;
  SD.failRename = true;
  TEST_ASSERT_FALSE(MessageFile::append((const uint8_t*)"long", 4));
  SD.failRename = false;
  SD.renameAcrossSectors(IOTA_MESSAGE_LOG_PATH, "/iotawatt/iotamsgs.old", 1);
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_TRUE(SD.open("/iotawatt/iotamsgs.alt").readString() == "log");
  TEST_ASSERT_EQUAL_UINT(MessageFile::limit - 3, current->size);
}

static void test_message_tail_after_transient_failure(){
  SD.reset();
  auto append = [](const char* line){ return MessageFile::append((const uint8_t*)line, strlen(line)); };
  TEST_ASSERT_TRUE(append("before\n"));
  hostSDSpace = 0;
  bool saved = append("full\n");
  hostSDSpace = -1;
  TEST_ASSERT_FALSE(saved);
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotamsgs.alt"));
  TEST_ASSERT_TRUE(append("after\n"));
  TEST_ASSERT_TRUE(sdUnique(IOTA_MESSAGE_LOG_PATH));
  request({{"textpos","-4000"}});
  TEST_ASSERT_TRUE(loadFromSdCard(IOTA_MESSAGE_LOG_PATH));
  TEST_ASSERT_EQUAL(strlen("before\nafter\n"),server.contentLength);
}

static void test_torn_message_rename(){
  SD.reset();
  auto full = SD.create(IOTA_MESSAGE_LOG_PATH);
  full->size = MessageFile::limit;
  SD.renameAcrossSectors(IOTA_MESSAGE_LOG_PATH, "/iotawatt/iotamsgs.old", 1);
  TEST_ASSERT_TRUE(MessageFile::append((const uint8_t*)"boot",4));
  TEST_ASSERT_EQUAL(MessageFile::limit, full->size);
  TEST_ASSERT_TRUE(SD.data("/iotawatt/iotamsgs.old") == full);
  TEST_ASSERT_TRUE(SD.open("/iotawatt/iotamsgs.alt").readString() == "boot");
  request({{"textpos","-10000"}});
  TEST_ASSERT_TRUE(loadFromSdCard(IOTA_MESSAGE_LOG_PATH));
  TEST_ASSERT_EQUAL(4,server.contentLength);
}

static void test_status_stream_matches_arduinojson(void){
  auto compare = [](auto val, const char* label){
    JsonDocument doc;
    doc.set(val);
    std::string ref;
    serializeJson(doc, ref);
    server.reset();
    {
      StatusStream out;
      TEST_ASSERT_TRUE(out.begin(appJson_P));
      out.scalar(val);
      out.finish();
    }
    TEST_ASSERT_EQUAL_STRING_MESSAGE(ref.c_str(), server.content.c_str(), label);
  };
  compare(nullptr, "nullptr");
  compare(true, "true");
  compare(false, "false");
  compare((const char*)nullptr, "null_cstr");
  compare("", "empty");
  compare("plain ASCII 0123456789", "plain");
  compare("quote\"backslash\\ctrl\b\f\n\r\tend", "escapes");
  compare("utf8: café ⚡ 日本語", "utf8");
  compare(F("flash\"key\\tab\tline\n"), "flash_string");
  compare(String("str\"val\\\r\n"), "arduino_string");
  // All 255 non-NUL byte values must match ArduinoJson 7.4.3 byte-for-byte.
  std::string allBytes;
  for(int c = 1; c < 256; ++c) allBytes.push_back(char(c));
  compare(allBytes.c_str(), "all_255_bytes");
  compare(int8_t(-128), "int8_min");
  compare(int8_t(127), "int8_max");
  compare(uint8_t(0), "uint8_0");
  compare(uint8_t(255), "uint8_255");
  compare(int16_t(-32768), "int16_min");
  compare(int32_t(INT32_MIN), "int32_min");
  compare(int32_t(INT32_MAX), "int32_max");
  compare(uint32_t(0), "uint32_0");
  compare(uint32_t(UINT32_MAX), "uint32_max");
  compare(int64_t(INT64_MIN), "int64_min");
  compare(int64_t(INT64_MAX), "int64_max");
  compare(uint64_t(UINT64_MAX), "uint64_max");
  for(float fv : {0.0f, -0.0f, 1.0f, -1.0f, 59.96f, 643.25f, 39.75f, 0.1234567f, 1e-6f, 1e12f, NAN, INFINITY, -INFINITY}){
    compare(fv, "float");
  }
  for(double dv : {0.0, -0.0, -0.4, -0.5, 0.5, 0.9, 1.5, 120.5, 999999.9, 0.123456789, 1e-9, 1e15, double(NAN), double(INFINITY), -double(INFINITY)}){
    compare(dv, "double");
  }
}

#ifndef IOTAWATT_XFER
static void test_release_import_paths(){
  TEST_ASSERT_FALSE(protectedSettings("/iotawatt/xfer"));
  TEST_ASSERT_FALSE(protectedSettings("/iotawatt/xfer/test.bin"));
  TEST_ASSERT_TRUE(protectedSettings("/iotawatt/config.log"));
}
#else
static const char zeroSector[] = "X-IotaWatt-SHA256: 076a27c79e5ace2a3d47f9dd2e83e4ff6ea8872b3c2218f66c92b89b55f36560\r\n";
static int transfer(const char* method, const char* url, const char* headers = "", unsigned sectors = 1){
  std::string block = std::string("X-IotaWatt-Request: 1\r\n") + headers + "\r\n";
  HostClient client;
  client.received = block + std::string(sectors*512,'\0');
  int rc = Xfer::take(method,url,client);
  if(rc) return rc;
  auto session = std::move(Xfer::session);
  while(!rc){
    bool moved = false;
    rc = session->step(false,moved);
    if(!moved && !rc) rc = 408;
  }
  return session->tx.close(rc,session->start);
}
static void startXfer(){
  SD.reset(); webGuard = {}; hasSD = validConfig = true;
  hostAdminResult = hostAuthResult = true;
  adminH1 = new uint8_t[16]{};
  TEST_ASSERT_TRUE(Xfer::boot());
}
static void test_xfer_no_password(){
  SD.reset(); webGuard = {}; hasSD = validConfig = true;
  hostAdminResult = hostAuthResult = true; // normal Files policy would admit
  TEST_ASSERT_NULL(adminH1);
  TEST_ASSERT_EQUAL(423,transfer("POST","/xfer/activate"));
  TEST_ASSERT_EQUAL(423,transfer("GET","/xfer/test"));
  TEST_ASSERT_EQUAL(423,transfer("PUT","/xfer/current/0","Content-Length: 512\r\n"));
  TEST_ASSERT_FALSE(SD.exists(IMPORT_DIR));
}
static void test_xfer_headers(){
  startXfer();
  for(auto bad : {"X-IotaWatt-Request: 1", "X-IotaWatt-SHA256: short",
                   "X-IotaWatt-SHA256: z000000000000000000000000000000000000000000000000000000000000000"}){
    std::string headers = std::string("Content-Length: 512\r\n") + bad + "\r\n";
    TEST_ASSERT_EQUAL(400,transfer("PUT","/xfer/current/0",headers.c_str()));
    TEST_ASSERT_FALSE(SD.exists(IMPORT_CURRENT));
  }
}
static void test_xfer_resume(){
  Current_log.end(); History_log.end(); startXfer();
  for(auto* ch : chans) ch->_sampleFault = NoVoltage;
  TEST_ASSERT_TRUE(Xfer::noSignal());
  chans[1]->_sampleFault = SampleOK;
  TEST_ASSERT_FALSE(Xfer::noSignal());
  chans[1]->_sampleFault = SpiBusy;
  TEST_ASSERT_FALSE(Xfer::noSignal());
  for(auto* ch : chans) ch->_sampleFault = SampleOK;
  const char* len = "Content-Length: 512\r\n";
  hostAdminResult = false;
  TEST_ASSERT_EQUAL(401,transfer("PUT","/xfer/current/0",len));
  TEST_ASSERT_EQUAL(401,transfer("GET","/xfer/current"));
  hostAdminResult = true;
  TEST_ASSERT_EQUAL(400,transfer("PUT","/xfer/current/0","Content-Length: 512\r\nTransfer-Encoding: chunked\r\n"));
  TEST_ASSERT_EQUAL(400,transfer("PUT","/xfer/current/4294967296",len));
  TEST_ASSERT_FALSE(SD.exists(IMPORT_CURRENT));
  TEST_ASSERT_EQUAL(408,transfer("PUT","/xfer/current/0","Content-Length: 1024\r\n"));
  TEST_ASSERT_EQUAL(512,SD.data(IMPORT_CURRENT)->size);
  TEST_ASSERT_EQUAL(409,transfer("PUT","/xfer/current/0",len));
  TEST_ASSERT_EQUAL(409,transfer("PUT","/xfer/current/1024",len));
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/current/512",len));
  TEST_ASSERT_EQUAL(1024,SD.data(IMPORT_CURRENT)->size);
  std::string wrong(zeroSector);
  wrong[wrong.size()-3] = '1';
  TEST_ASSERT_EQUAL(422,transfer("GET","/xfer/current/0/512",wrong.c_str()));
  hostSDSpace = 7;
  TEST_ASSERT_EQUAL(500,transfer("PUT","/xfer/current/1024",len));
  hostSDSpace = -1;
  SD.data(IMPORT_CURRENT)->failSync = true;
  TEST_ASSERT_EQUAL(500,transfer("GET","/xfer/current"));
}
static void test_xfer_admission(){
  startXfer();
  auto denied = [](const char* headers, const char* expected){
    HostClient c;
    c.received = headers;
    TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_MUST_STOP,webRequestHook("GET","/xfer/test",&c,nullptr));
    TEST_ASSERT_TRUE(c.stopped && c.written.find(expected) != std::string::npos);
    TEST_ASSERT_FALSE(Xfer::busy() || SD.exists(IMPORT_DIR));
  };
  hostAdminResult = false;
  denied("", "400"); // request line only: immediate rejection, no parked socket
  denied("\r\n", "WWW-Authenticate: challenge");
  hostAdminResult = true;
  denied("Host: board\r\n\r\n", "428");
  denied("X-IotaWatt-Request: 0\r\n\r\n", "428");
  webGuard.heavy.shed = true;
  denied("X-IotaWatt-Request: 1\r\n\r\n", "503");
  webGuard = {};
  HostClient c;
  c.received = "X-IotaWatt-Request: 1\r\nContent-Length: 512\r\n\r\n";
  hostDecides = 0;
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_IS_GIVEN,webRequestHook("PUT","/xfer/test/0",&c,nullptr));
  Xfer::poll(micros()+4000,nullptr);
  TEST_ASSERT_EQUAL(1,hostDecides);
  TEST_ASSERT_TRUE(Xfer::busy());
  checkLanStatus(); // a stalled body does not own the web server
  auto editBody = editHead + "no\r\n--b--\r\n";
  startEdit(editHeaders(editBody.size()) + editBody); finishEdit();
  TEST_ASSERT_TRUE(Xfer::busy());
  hostMillis += 4999;
  Xfer::session->client.received = "x"; // one byte restarts the entire idle window
  Xfer::poll(micros()+4000,nullptr);
  hostMillis += 4999;
  Xfer::poll(micros()+4000,nullptr);
  TEST_ASSERT_TRUE(Xfer::busy());
  ++hostMillis; // the empty poll above must not count as progress
  Xfer::poll(micros()+4000,nullptr);
  TEST_ASSERT_FALSE(Xfer::busy());
  TEST_ASSERT_EQUAL(409,server.responses.at(0).code);
  TEST_ASSERT_FALSE(SD.exists("/keep.txt") || SD.exists("/keep.txt.part"));
  // A fresh Ready volume must not inherit the parked request body.
  c.received = "X-IotaWatt-Request: 1\r\nContent-Length: 512\r\n\r\n";
  TEST_ASSERT_EQUAL(ESP8266WebServer::CLIENT_IS_GIVEN,webRequestHook("PUT","/xfer/test/0",&c,nullptr));
  TEST_ASSERT_TRUE(Xfer::busy());
  SdMedia::advanceGeneration();
  Xfer::poll(micros()+4000,nullptr);
  TEST_ASSERT_FALSE(Xfer::busy());
  c.gone = true; // no more inbound bytes; a half-closed peer can still read
  std::string body(287,'x');
  Xfer::reply(c,200,body.c_str());
  TEST_ASSERT_TRUE(c.written.find("200 OK") != std::string::npos);
  TEST_ASSERT_TRUE(c.written.find("Content-Length: 287\r\n\r\n" + body) != std::string::npos);
  TEST_ASSERT_FALSE(c.aborted);
}
static void test_xfer_short_reply(){
  std::string body(287,'x');
  for(unsigned fail : {2,1}){
    HostClient shortReply;
    shortReply.shortAt = fail;
    Xfer::reply(shortReply,200,body.c_str());
    TEST_ASSERT_EQUAL(fail,shortReply.writes);
    TEST_ASSERT_TRUE(shortReply.aborted);
  }
}
static void test_xfer_voltage_returns(){
  startXfer();
  Xfer::Session s;
  s.method = "PUT"; s.url = "/xfer/test/0"; s.length = 4096;
  s.client.received.assign(s.length,'x');
  bool moved;
  TEST_ASSERT_EQUAL(0,s.step(true,moved)); // open
  TEST_ASSERT_EQUAL(0,s.step(true,moved)); // fill the whole quiet buffer
  TEST_ASSERT_EQUAL(0,s.client.available());
  TEST_ASSERT_EQUAL(0,s.step(false,moved)); // signal returned before write
  TEST_ASSERT_EQUAL(512,s.tx.file.fileSize());
  for(int i=1; i<8; ++i) TEST_ASSERT_EQUAL(0,s.step(false,moved));
  TEST_ASSERT_EQUAL(4096,s.tx.file.fileSize());
  TEST_ASSERT_EQUAL(200,s.tx.close(s.step(false,moved),0));
}
static void test_xfer_partial_progress(){
  startXfer();
  HostClient c;
  c.received = "X-IotaWatt-Request: 1\r\nContent-Length: 4096\r\n\r\n";
  TEST_ASSERT_EQUAL(0,Xfer::take("PUT","/xfer/test/0",c));
  for(auto* ch : chans) ch->_sampleFault = NoVoltage;
  for(unsigned i=0; i<8; ++i){
    TEST_ASSERT_TRUE(Xfer::probing());
    Xfer::session->client.received.assign(512,'\0');
    hostMillis += 1000;
    Xfer::poll(micros()+5000,nullptr);
  }
  for(auto* ch : chans) ch->_sampleFault = SampleOK;
  TEST_ASSERT_FALSE(Xfer::busy());
  TEST_ASSERT_EQUAL(4096,SD.data(Xfer::path(Xfer::Test))->size);
}
static void test_xfer_put_sync(){
  startXfer();
  Xfer::Transfer t;
  TEST_ASSERT_EQUAL(0,t.begin("PUT","/xfer/test/0",512));
  uint8_t buf[512]{};
  TEST_ASSERT_EQUAL(0,t.block(buf,sizeof buf));
  failSyncAt = 0; // fail just the commit sync, not close or an earlier open
  TEST_ASSERT_EQUAL(500,t.complete());
  TEST_ASSERT_TRUE(t.file.close());
}
static void test_xfer_live_resume(){
  startXfer();
  constexpr uint32_t end = 1536u * 1024 * 1024;
  SD.create(Xfer::path(Xfer::Test))->size = end;
  HostClient c;
  c.received = "X-IotaWatt-Request: 1\r\nContent-Length: 512\r\n\r\n" + std::string(512,'\0');
  TEST_ASSERT_EQUAL(0,Xfer::take("PUT","/xfer/test/1610612736",c));
  chans[1]->_sampleFault = SampleOK;
  TEST_ASSERT_FALSE(Xfer::probing());
  serviceBlock due;
  due.scheduleTime = monotonicMillis();
  hostMicros = UINT32_MAX-2000;
  Xfer::poll(micros()+4000,&due);
  Xfer::poll(micros()+1500,nullptr);
  Xfer::poll(micros()-1,nullptr);
  TEST_ASSERT_TRUE(Xfer::busy());
  TEST_ASSERT_FALSE(Xfer::session->tx.file);
  uint32_t before = millis();
  // 50 live visits/s. Model 4 ms left after acquisition, a 300 us step,
  // and a service due every fifth cycle. Each burst may walk multiple seeks.
  hostYieldUs = 300;
  for(unsigned visit=0; visit<9000 && Xfer::busy(); ++visit){
    uint32_t tick = micros();
    Xfer::poll(tick+4000,visit%5 ? nullptr : &due);
    TEST_ASSERT_LESS_OR_EQUAL(1200,micros()-tick);
    hostMillis += 20;
    hostMicros = tick+20000;
  }
  hostYieldUs = hostMicros = 0;
  TEST_ASSERT_FALSE(Xfer::busy());
  TEST_ASSERT_TRUE(millis()-before > 90000);
  TEST_ASSERT_EQUAL(end+512,SD.data(Xfer::path(Xfer::Test))->size);
  FatFile::links = 0;
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/test/1610612736/512",zeroSector));
  TEST_ASSERT_LESS_THAN(3,FatFile::links);
}
static void test_xfer_odd_tail(){
  startXfer();
  const char* len = "Content-Length: 256\r\n";
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/history/0",len));
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/history/256",len));
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/history/512",len));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/history/512/256",
    "X-IotaWatt-SHA256: 5341e6b2646979a70e57653007a1f310169421ec9bdd9f1a5648f75ade005af1\r\n"));
  TEST_ASSERT_EQUAL(400,transfer("PUT","/xfer/history/768","Content-Length: 255\r\n"));
  TEST_ASSERT_EQUAL(768,SD.data(IMPORT_HISTORY)->size);
  std::string headers = std::string("Content-Length: 512\r\n") + zeroSector;
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/current/0",headers.c_str()));
  TEST_ASSERT_EQUAL(0,Xfer::slots[Xfer::Current].checked); // a stream hash isn't SD readback
}
static void test_xfer_integrations(){
  Xfer::imported = true;
  for(auto name : {"sub/Net", "sub\\Net"}){
    String path;
    TEST_ASSERT_FALSE(integrationPath(path,name));
    TEST_ASSERT_EQUAL(0,path.length());
  }
  integrator in; startNet(in);
  auto original = SD.data(netLog);
  auto bytes = original->pages;
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1,sb->service(sb));
  finishNet(sb);
  auto derived = SD.data(IMPORT_DIR "/integrations/Net.log");
  TEST_ASSERT_TRUE(derived && derived->size);
  TEST_ASSERT_TRUE(rotateLogs(hostUTC));
  TEST_ASSERT_TRUE(SD.data((std::string(IMPORT_DIR "/integrations/Net.log.ahead-") + std::to_string(hostUTC)).c_str()) == derived);
  TEST_ASSERT_TRUE(SD.data(netLog) == original && original->pages == bytes);
  delete integrations; integrations = new ScriptSet();
  Xfer::imported = false;
}
static void test_xfer_receipts(){
  startXfer();
  IotaLog log;
  for(int round=0; round<3; ++round){ // original, then two distinct imported chains
    const char* path = round ? IMPORT_CURRENT : IOTA_CURRENT_LOG_PATH;
    auto data = SD.create(path);
    SHA256 hash;
    hash.reset();
    for(int i=0; i<800; ++i){
      IotaLogRecord r{};
      r.serial = 720+i;
      r.UNIXtime = T0+5*i;
      data->writeAt(i*256,(uint8_t*)&r,sizeof r);
      hash.update(&r,sizeof r);
    }
    data->size = 800*256;
    if(!round) log.upstreamUpgrade();
    else {
      uint8_t digest[32]; hash.finalize(digest,sizeof digest);
      String h = String("X-IotaWatt-SHA256: ") + bin2hex(digest,sizeof digest) + "\r\n";
      TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/history/0","Content-Length: 512\r\n"));
      TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/0/204800",h.c_str()));
      TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/history/0/512",zeroSector));
      TEST_ASSERT_EQUAL(200,transfer("POST","/xfer/activate"));
      TEST_ASSERT_TRUE(Xfer::boot() && Xfer::imported);
    }
    bool quarantined = false;
    TEST_ASSERT_EQUAL(0,log.begin(LIVE_CURRENT,&quarantined));
    TEST_ASSERT_FALSE(quarantined);
    TEST_ASSERT_EQUAL(720,log.firstSerial());
    log.end();
    if(round){
      TEST_ASSERT_TRUE(SD.exists(IMPORT_RECEIPT));
      if(round == 2){
        TEST_ASSERT_TRUE(SD.remove(IMPORT_CURRENT));
        TEST_ASSERT_TRUE(IotaLog::retireCurrent());
      }
      TEST_ASSERT_TRUE(SD.remove(Xfer::choice));
      TEST_ASSERT_TRUE(Xfer::boot() && !Xfer::imported);
      webGuard = {}; // fresh boot, fresh rate limit
      TEST_ASSERT_EQUAL(200,transfer("POST","/xfer/current/discard"));
      TEST_ASSERT_EQUAL(200,transfer("POST","/xfer/history/discard"));
    }
  }
  TEST_ASSERT_EQUAL(0,log.begin(LIVE_CURRENT)); // reverted, no inference
  TEST_ASSERT_EQUAL(720,log.firstSerial());
  log.end();
}
static void test_xfer_readonly_boot(){
  startXfer(); SD.failCreate = true;
  TEST_ASSERT_TRUE(Xfer::boot());
  TEST_ASSERT_FALSE(SD.exists(IMPORT_DIR));
  SD.failCreate = false;
  TEST_ASSERT_EQUAL(200,transfer("POST","/xfer/test/discard"));
  hostReadFail = true;
  TEST_ASSERT_FALSE(Xfer::boot()); // failed directory lookup is not absence
  hostReadFail = false;
  TEST_ASSERT_TRUE(Xfer::boot());
  hostLog.clear();
  SD.create(Xfer::choice)->size = 2;
  TEST_ASSERT_FALSE(Xfer::boot());
  TEST_ASSERT_FALSE(Xfer::boot());
  TEST_ASSERT_EQUAL(1,hostLog.size());
  TEST_ASSERT_TRUE(hostLog.front().find(Xfer::choice) != std::string::npos);
  hasSD = false;
  request({{"stats","1"}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["stats"]["xfer_selector_error"] == true);
  TEST_ASSERT_TRUE(SD.remove(Xfer::choice) && Xfer::boot());
  request({{"stats","1"}}); handleStatus();
  TEST_ASSERT_TRUE(lastJson()["stats"]["xfer_selector_error"] == false);
  hasSD = true;
}
static void test_xfer_boot_commit(){
  startXfer();
  const char* len = "Content-Length: 512\r\n";
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/current/0",len));
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/current/512",len));
  TEST_ASSERT_EQUAL(200,transfer("PUT","/xfer/history/0",len));
  TEST_ASSERT_EQUAL(409,transfer("POST","/xfer/activate"));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/history/0/512",zeroSector));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/512/512",zeroSector));
  TEST_ASSERT_EQUAL(409,transfer("POST","/xfer/activate"));
  TEST_ASSERT_FALSE(SD.exists(Xfer::choice));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/0/512",zeroSector));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/512/512",zeroSector));
  hostMillis += 5000; // replenish the heavy-request bucket
  FatFile::failLookup = "integrations";
  int rc = transfer("POST","/xfer/activate");
  FatFile::failLookup = nullptr;
  TEST_ASSERT_EQUAL(409,rc);
  TEST_ASSERT_FALSE(SD.exists(Xfer::choice));
  SD.mkdir(IMPORT_DIR "/integrations");
  TEST_ASSERT_EQUAL(409,transfer("POST","/xfer/activate"));
  TEST_ASSERT_TRUE(SD.rmdir(IMPORT_DIR "/integrations"));
  SD.create(IMPORT_RECEIPT)->size = 16;
  SD.renameAcrossSectors(IMPORT_RECEIPT,IMPORT_DIR "/alias",1); // shared receipt chain
  TEST_ASSERT_EQUAL(500,transfer("POST","/xfer/activate"));
  TEST_ASSERT_TRUE(SD.exists(IMPORT_RECEIPT));
  TEST_ASSERT_TRUE(SD.remove(IMPORT_DIR "/alias"));
  TEST_ASSERT_FALSE(SD.exists(Xfer::choice));
  hostMillis += 5000;
  SD.missOnce = IMPORT_RECEIPT; // sdRemove sees false absence, receipt is still there
  TEST_ASSERT_EQUAL(500,transfer("POST","/xfer/activate"));
  TEST_ASSERT_NULL(SD.missOnce);
  TEST_ASSERT_TRUE(SD.exists(IMPORT_RECEIPT));
  TEST_ASSERT_FALSE(SD.exists(Xfer::choice));
  cutBytes = 0; // lost power before the selector byte reached the card
  try { transfer("POST","/xfer/activate"); TEST_FAIL_MESSAGE("missed cut"); }
  catch(const PowerCut&) {}
  TEST_ASSERT_EQUAL(409,transfer("POST","/xfer/current/discard"));
  TEST_ASSERT_TRUE(Xfer::boot());
  TEST_ASSERT_EQUAL_STRING(IOTA_CURRENT_LOG_PATH,LIVE_CURRENT);
  TEST_ASSERT_EQUAL_STRING(IOTA_HISTORY_LOG_PATH,LIVE_HISTORY);
  webGuard = {};
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/0/512",zeroSector));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/current/512/512",zeroSector));
  TEST_ASSERT_EQUAL(200,transfer("GET","/xfer/history/0/512",zeroSector));
  cutBytes = 1; // byte persisted but acknowledgement lost
  try { transfer("POST","/xfer/activate"); TEST_FAIL_MESSAGE("missed cut"); }
  catch(const PowerCut&) {}
  TEST_ASSERT_TRUE(Xfer::boot());
  TEST_ASSERT_EQUAL_STRING(IMPORT_CURRENT,LIVE_CURRENT);
  TEST_ASSERT_EQUAL_STRING(IMPORT_HISTORY,LIVE_HISTORY);
  TEST_ASSERT_EQUAL(409,transfer("PUT","/xfer/current/1024",len));
  TEST_ASSERT_EQUAL(409,transfer("POST","/xfer/history/discard"));
  TEST_ASSERT_TRUE(protectedSettings(IMPORT_DIR));
  TEST_ASSERT_TRUE(protectedSettings(IMPORT_CURRENT));
}

#endif

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 23; T0 = (uint32_t)timegm(&t);
  hostLocalTime = hostUTC = T0 + 3 * 3600;
  for(int i = 0; i < 3; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[0]->_name = charstar("Volts");
  chans[1]->_type = channelTypePower;   chans[1]->_name = charstar("Main");
  chans[2]->_type = channelTypePower;   chans[2]->_name = charstar("Spare");
  inputChannel = chans; maxInputs = 3;
  JsonDocument od; deserializeJson(od, "[{\"name\":\"Total\",\"units\":\"Watts\",\"script\":\"@1+@2\"}]");
  delete outputs; outputs = new ScriptSet(od.as<JsonArray>());
  integrations = new ScriptSet();
  SD.reset(); Current_log.begin("/iotawatt/iotalog.log");
  IotaLogRecord r; double wh = 0, h = 0;
  for(uint32_t ts = T0; ts <= T0 + 3 * 3600; ts += 5){ if(ts > T0){ h += 5.0 / 3600; wh += 500 * 5.0 / 3600; }
    r.UNIXtime = ts; r.logHours = h; r.accum1[0] = 120 * h; r.accum1[1] = wh; r.accum2[1] = wh; Current_log.write(&r); }
  UNITY_BEGIN();
  RUN_TEST(test_metrics_slow_reader);
  RUN_TEST(test_log_operation_failures);
  RUN_TEST(test_metrics_stream_and_access);
  RUN_TEST(test_status_stream_matches_arduinojson);
  RUN_TEST(test_routed_peer_before_setup);
  RUN_TEST(test_ha_with_influx);
  RUN_TEST(test_graph_progress_and_continuation);
  RUN_TEST(test_query_oom_and_retry);
  RUN_TEST(test_query_total_budget);
  RUN_TEST(test_csv_hard_expiry);
  RUN_TEST(test_slow_query_setup);
  RUN_TEST(test_stream_low_heap_stack_fallback);
  RUN_TEST(test_stream_connection_scope);
  RUN_TEST(test_ha_poll_during_log_write);
  RUN_TEST(test_partial_groups_ending_after_device_clock);
  RUN_TEST(test_future_groups_complete);
  RUN_TEST(test_query_readiness_and_single_group);
  RUN_TEST(test_query_damaged_midnight);
  RUN_TEST(test_query_stream_fault_and_abort);
  RUN_TEST(test_status_stats_wifi_passwords_device);
  RUN_TEST(test_status_password_visibility);
  RUN_TEST(test_status_inputs_and_outputs);
  RUN_TEST(test_status_uploaders_and_datalogs);
  RUN_TEST(test_vcal);
  RUN_TEST(test_command);
  RUN_TEST(test_passwords);
  RUN_TEST(test_feed_list);
  RUN_TEST(test_spiffs_delete_answer);
  RUN_TEST(test_upload_login_refused_at_start);
  RUN_TEST(test_upload_without_file_challenges_first);
  RUN_TEST(test_config_upload_limits);
  RUN_TEST(test_config_upload_needs_the_hash);
  RUN_TEST(test_syslog_and_metrics_upload);
  RUN_TEST(test_invalid_startup_config_can_be_repaired);
  RUN_TEST(test_config_upload_from_another_device);
  RUN_TEST(test_edit_empty_poll);
  RUN_TEST(test_edit_busy_headers);
  RUN_TEST(test_edit_boundary_auth);
  RUN_TEST(test_edit_one_clock);
  RUN_TEST(test_edit_fragmented_config);
  RUN_TEST(test_edit_flash_stage);
  RUN_TEST(test_edit_request_budget);
  RUN_TEST(test_slow_file_streams);
  RUN_TEST(test_upload_publish_faults);
  RUN_TEST(test_upload_answers);
  RUN_TEST(test_no_403_in_the_sources);
  RUN_TEST(test_protected_file_one_answer);
  RUN_TEST(test_password_not_string);
  RUN_TEST(test_directory_listing);
  RUN_TEST(test_query_streaming_and_timeout_abort);
  RUN_TEST(test_dst_unsigned_range);
  RUN_TEST(test_influxdb_v1_reconfig_retention);
  RUN_TEST(test_user_login_gets_data_only);
  RUN_TEST(test_wifi_change_and_scan);
  RUN_TEST(test_buffered_ap_socket_when_station_reuses_address);
  RUN_TEST(test_lost_socket_binding_never_reaches_lan);
  RUN_TEST(test_routed_peer_during_setup);
  RUN_TEST(test_routed_peer_immediately_after_close);
  RUN_TEST(test_station_leased_setup_address);
  RUN_TEST(test_routed_peer_after_setup_drain);
  RUN_TEST(test_station_lan_overlaps_default_setup_subnet);
  RUN_TEST(test_fallback_setup_origin);
  RUN_TEST(test_setup_peer_on_station_address);
  RUN_TEST(test_buffered_setup_socket_after_close);
  RUN_TEST(test_ap_hook_preserves_lan_polling);
  RUN_TEST(test_setup_portal_is_only_for_local_admin_wifi_changes);
  RUN_TEST(test_guard_cost);
  RUN_TEST(test_guard_bucket);
  RUN_TEST(test_guard_per_client);
  RUN_TEST(test_guard_low_heap);
  RUN_TEST(test_fragmented_heap_sheds_queries_first);
  RUN_TEST(test_guard_recovery);
  RUN_TEST(test_stream_deadline);
  RUN_TEST(test_stream_short_write);
  RUN_TEST(test_guard_challenge_is_free);
  RUN_TEST(test_query_stops_when_client_gone);
  RUN_TEST(test_guard_home_assistant_poll);
  RUN_TEST(test_guard_in_handleRequest);
  RUN_TEST(test_webui_embedded_matches_sources);
  RUN_TEST(test_webui_find);
  RUN_TEST(test_theme_static_isolation);
  RUN_TEST(test_theme_passive_documents);
  RUN_TEST(test_theme_head);
  RUN_TEST(test_theme_preference);
  RUN_TEST(test_theme_head_does_not_set_cookie);
  RUN_TEST(test_theme_entry);
  RUN_TEST(test_recovery_from_flash);
  RUN_TEST(test_recovery_names_are_reserved);
  RUN_TEST(test_recovery_login);
  RUN_TEST(test_theme_bookmark);
  RUN_TEST(test_tables_spare);
  RUN_TEST(test_theme_fallback);
  RUN_TEST(test_theme_damaged_page);
  RUN_TEST(test_theme_info);
  RUN_TEST(test_theme_install_checks);
  RUN_TEST(test_theme_legacy_root);
  RUN_TEST(test_viewer_discovery);
  RUN_TEST(test_theme_read_boundary);
  RUN_TEST(test_theme_representation);
  RUN_TEST(test_theme_document_revalidation);
  RUN_TEST(test_theme_types_and_flash_validator);
  RUN_TEST(test_webui_served_embedded);
  RUN_TEST(test_webui_without_gzip);
  RUN_TEST(test_webui_sd_override);
  RUN_TEST(test_webui_leaves_other_files_alone);
  RUN_TEST(test_recovery_routes);
  RUN_TEST(test_previous_boot_stats);
  RUN_TEST(test_message_tail);
  RUN_TEST(test_message_scan_cache);
  RUN_TEST(test_torn_message_rename);
  RUN_TEST(test_message_tail_after_transient_failure);
  RUN_TEST(test_nested_message);
  RUN_TEST(test_delete_depth);
  RUN_TEST(test_delete_count);
  RUN_TEST(test_shared_chain_delete);
  RUN_TEST(test_current_replacement_does_not_inherit_origin);
  RUN_TEST(test_delete_both_with_one_log);
  RUN_TEST(test_time_status_and_rotation);
  RUN_TEST(test_admin_integration_reset);
  RUN_TEST(test_reset_missing_file);
  RUN_TEST(test_reset_close_failure);
  RUN_TEST(test_failed_backup_resumes_original);
  RUN_TEST(test_reset_stalled_integration);
  RUN_TEST(test_remote_messages);
  RUN_TEST(test_remote_burst);
  RUN_TEST(test_remote_low_heap);
  RUN_TEST(test_remote_boundaries);
  RUN_TEST(test_edit_flash_without_writable_sd);
  RUN_TEST(test_edit_cancel_before_publish); // fences the fixture log generation
  RUN_TEST(test_download_service_slot);
  RUN_TEST(test_download_visits);
#ifndef IOTAWATT_XFER
  RUN_TEST(test_release_import_paths);
#else
  RUN_TEST(test_xfer_no_password);
  RUN_TEST(test_xfer_headers);
  RUN_TEST(test_xfer_voltage_returns);
  RUN_TEST(test_xfer_resume);
  RUN_TEST(test_xfer_admission);
  RUN_TEST(test_xfer_partial_progress);
  RUN_TEST(test_xfer_short_reply);
  RUN_TEST(test_xfer_put_sync);
  RUN_TEST(test_xfer_live_resume);
  RUN_TEST(test_xfer_odd_tail);
  RUN_TEST(test_xfer_receipts);
  RUN_TEST(test_xfer_integrations);
  RUN_TEST(test_xfer_readonly_boot);
  RUN_TEST(test_xfer_boot_commit);
#endif
  return UNITY_END();
}
