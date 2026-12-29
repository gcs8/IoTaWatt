// Uploaders (influxDB v1/v2, Emoncms) driven through their real state machines: every HTTP request they
// make is recorded (method, URL, headers, body) and answered with a scripted reply.
#include <unity.h>
#include <atomic>
#include <memory>
#include <new>
#include "host_uploader_deps.h"
#include "host_recovery.h"
// Fake scheduler blocks and recorded requests are the harness's; firmware leaks are measured by
// test_restart_does_not_leak with an allocation count instead.
extern "C" const char* __asan_default_options() { return "detect_leaks=0"; }
static std::atomic<long> liveAllocs{0};
static int failNothrowAlloc = -1;
void* operator new(size_t n){ liveAllocs++; void* p = malloc(n ? n : 1); if(!p) throw std::bad_alloc(); return p; }
void* operator new[](size_t n){ liveAllocs++; void* p = malloc(n ? n : 1); if(!p) throw std::bad_alloc(); return p; }
void* operator new(size_t n, const std::nothrow_t&) noexcept { if(failNothrowAlloc >= 0 && failNothrowAlloc-- == 0) return nullptr; void* p = malloc(n ? n : 1); if(p) liveAllocs++; return p; }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { if(failNothrowAlloc >= 0 && failNothrowAlloc-- == 0) return nullptr; void* p = malloc(n ? n : 1); if(p) liveAllocs++; return p; }
void operator delete(void* p) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete[](void* p) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete(void* p, size_t) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete[](void* p, size_t) noexcept { if(p){ liveAllocs--; free(p); } }
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "uploaders/influxDB2_uploader.cpp"
#include "uploaders/Emoncms_uploader.cpp"

static uint32_t T0;                                          // 2026-11-23 00:00 UTC
static IotaInputChannel* chans[2];
static double wattsAt(uint32_t t){ return 100.0 * (1 + ((t - T0) / 600) % 6); }   // changes every 10 minutes

static void buildLog(uint32_t hours){
  SD.reset();
  Current_log.~IotaLog(); new (&Current_log) IotaLog(256, 5, 365, 24);
  Current_log.begin("/iotawatt/iotalog.log");
  IotaLogRecord r; double wh = 0, vh = 0, hzh = 0, h = 0;
  for(uint32_t t = T0; t <= T0 + hours * 3600; t += 5){
    if(t > T0){ double dh = 5.0 / 3600; h += dh; wh += wattsAt(t - 5) * dh; vh += 120.0 * dh; hzh += 60.0 * dh; }
    r.UNIXtime = t; r.logHours = h; r.accum1[0] = vh; r.accum2[0] = hzh; r.accum1[1] = wh; r.accum2[1] = wh / 0.8;
    Current_log.write(&r);
  }
}

void setUp(void){
  Boot::ledger.tier = Boot::Normal;
  hostHttpLog.clear(); hostHttpReplies.clear(); hostServices.clear(); hostLog.clear();
  hostMillis = 180000; ntpSynced = false; hostTime = {};
  HTTPSproxy = nullptr; hostUTC = T0 + 2 * 3600; WiFi.connected = true; hostRandomSeed = 1;
  ESP.randomCalls = 0; ESP.randomFill = hostFillRandom;
  failNothrowAlloc = -1;
}
void tearDown(void){ failNothrowAlloc = -1; }

// Run the uploader's service until n requests have been made (or a step limit).
static void runUntil(serviceBlock* sb, size_t requests, int maxSteps = 5000){
  for(int i = 0; i < maxSteps && hostHttpLog.size() < requests; i++) sb->service(sb);
}
static std::vector<std::string> lines(const std::string& s){
  std::vector<std::string> v; size_t a = 0, b;
  while((b = s.find('\n', a)) != std::string::npos){ v.push_back(s.substr(a, b - a)); a = b + 1; }
  if(a < s.size()) v.push_back(s.substr(a));
  return v;
}
#include "emoncms_golden.inc"
static const char* OUTPUTS = "[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"},{\"name\":\"Volts\",\"units\":\"Volts\",\"script\":\"@0\"}]";

static void test_influxdb_v1_query_and_write(void){
  std::string cfg = std::string("{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://influx.lan:8086\",\"database\":\"iotawatt\","
    "\"postInterval\":10,\"bulksend\":2,\"user\":\"u\",\"pwd\":\"p\",\"measurement\":\"$name\",\"fieldkey\":\"value\","
    "\"tagset\":[{\"key\":\"device\",\"value\":\"iotawatt\"}],\"outputs\":") + OUTPUTS + "}";
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  TEST_ASSERT_EQUAL_INT(1, hostServices.size());
  Boot::ledger.tier = Boot::QueryTrial;
  runUntil(hostServices.back(), 1, 10);
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  Boot::retry();                                             // resume the same instance without rebooting
  uint32_t resume = T0 + 3600;                               // last point already in Influx
  for(const char* m : {"Main", "Volts"}){
    char r[256]; snprintf(r, sizeof r, "{\"results\":[{\"statement_id\":0,\"series\":[{\"name\":\"%s\",\"columns\":[\"time\",\"last\"],\"values\":[[%u,1]]}]}]}", m, resume);
    hostHttpReplies.push_back({200, r});
  }
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 3);
  TEST_ASSERT_EQUAL_INT(3, hostHttpLog.size());
  const HostHttpRequest& q = hostHttpLog[0];
  TEST_ASSERT_EQUAL_STRING("POST", q.method.c_str());
  TEST_ASSERT_EQUAL_STRING("http://influx.lan:8086/query", q.url.c_str());
  TEST_ASSERT_EQUAL_STRING("db=iotawatt&epoch=s&q=SELECT+LAST%28%22value%22%29+FROM+%22Main%22+WHERE+%22device%22%3D%27iotawatt%27", q.body.c_str());
  TEST_ASSERT_EQUAL_STRING("Basic dTpw", q.headers.at("Authorization").c_str());          // base64("u:p")
  const HostHttpRequest& w = hostHttpLog[2];
  TEST_ASSERT_EQUAL_STRING("http://influx.lan:8086/write?precision=s&db=iotawatt", w.url.c_str());
  auto L = lines(w.body);
  TEST_ASSERT_TRUE(L.size() >= 4);
  for(size_t i = 0; i + 1 < L.size(); i += 2){
    uint32_t t = resume + 10 * (uint32_t)(i / 2);           // replay the possibly partial latest row
    char want[160];
    snprintf(want, sizeof want, "Main,device=iotawatt value=%.2f %u", wattsAt(t), t);
    TEST_ASSERT_EQUAL_STRING(want, L[i].c_str());
    snprintf(want, sizeof want, "Volts,device=iotawatt value=120.00 %u", t);
    TEST_ASSERT_EQUAL_STRING(want, L[i + 1].c_str());
  }
  delete u;
}

// B50: names with line-protocol and query syntax in them are escaped/quoted. Expected strings computed
// independently in Python (urllib.parse.quote_plus; InfluxQL/Flux/line-protocol escaping rules).
static const char* HOSTILE_OUT = "[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"}]";
static const char* HOSTILE_KEYS = "\"measurement\":\"Main Panel\",\"fieldkey\":\"kW,net\","
  "\"tagset\":[{\"key\":\"loc=x\",\"value\":\"O'Brien {a} \\\"q\\\"\"}]";

static void test_influx_escaping_v1(void){
  std::string cfg = std::string("{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://influx.lan:8086\",\"database\":\"iotawatt\","
    "\"postInterval\":10,\"bulksend\":1,") + HOSTILE_KEYS + ",\"outputs\":" + HOSTILE_OUT + "}";
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  char r[256]; snprintf(r, sizeof r, "{\"results\":[{\"statement_id\":0,\"series\":[{\"name\":\"Main Panel\",\"columns\":[\"time\",\"last\"],\"values\":[[%u,1]]}]}]}", T0 + 3600);
  hostHttpReplies.push_back({200, r});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING("db=iotawatt&epoch=s&q=SELECT+LAST%28%22kW%2Cnet%22%29+FROM+%22Main+Panel%22+WHERE+%22loc%3Dx%22%3D%27O%5C%27Brien+%7Ba%7D+%22q%22%27",
                           hostHttpLog[0].body.c_str());
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, hostHttpLog[1].body.rfind("Main\\ Panel,loc\\=x=O'Brien\\ {a}\\ \"q\" kW\\,net=", 0), hostHttpLog[1].body.c_str());
  delete u;
}

static void test_influx_escaping_v2(void){
  std::string cfg = std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086\",\"bucket\":\"energy\","
    "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + std::string(88, 'A') + "\",\"postInterval\":10,\"bulksend\":1,"
    + HOSTILE_KEYS + ",\"outputs\":" + HOSTILE_OUT + "}";
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  char csv[200]; snprintf(csv, sizeof csv, ",result,table,_measurement,_time\r\n,_result,0,Main Panel,%u\r\n", T0 + 3600);
  hostHttpReplies.push_back({200, csv});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  const std::string& q = hostHttpLog[0].body;
  TEST_ASSERT_TRUE_MESSAGE(q.find("from(bucket: \"energy\")") != std::string::npos, q.c_str());
  TEST_ASSERT_TRUE_MESSAGE(q.find("(r._measurement == \"Main Panel\" and r[\"loc=x\"] == \"O'Brien {a} \\\"q\\\"\" and r._field == \"kW,net\")") != std::string::npos, q.c_str());
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, hostHttpLog[1].body.rfind("Main\\ Panel,loc\\=x=O'Brien\\ {a}\\ \"q\" kW\\,net=", 0), hostHttpLog[1].body.c_str());
  delete u;
}

static void test_influx_escape_helpers(void){
  struct { const char *in, *flux, *ident, *str, *form, *key; } c[] = {
    {"${a}",      "\"\\${a}\"",  "\"${a}\"",   "'${a}'",   "%24%7Ba%7D",   "${a}"},
    {"a\\b",      "\"a\\\\b\"",  "\"a\\\\b\"", "'a\\\\b'", "a%5Cb",        "a\\b"},
    {"$x {y}",    "\"$x {y}\"",  "\"$x {y}\"", "'$x {y}'", "%24x+%7By%7D", "$x\\ {y}"},
    {"plain_1.2", "\"plain_1.2\"", "\"plain_1.2\"", "'plain_1.2'", "plain_1.2", "plain_1.2"},
    {"",          "\"\"",        "\"\"",       "''",       "",             ""},
  };
  TEST_ASSERT_EQUAL_STRING_MESSAGE("my%20db%26x%3D1", urlEncode("my db&x=1").c_str(), "a URL query value: space is %20");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("plain_1.2", urlEncode("plain_1.2").c_str(), "urlEncode");
  for(auto& k : c){
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k.flux,  fluxString(k.in).c_str(), k.in);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k.ident, iqlIdent(k.in).c_str(), k.in);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k.str,   iqlString(k.in).c_str(), k.in);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k.form,  formEncode(k.in).c_str(), k.in);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k.key,   lpKey(k.in).c_str(), k.in);
  }
  TEST_ASSERT_EQUAL_STRING("Main\\ Panel\\,x=y", lpMeasurement("Main Panel,x=y").c_str());   // '=' is literal in a measurement
  TEST_ASSERT_EQUAL_STRING("", lpKey(nullptr).c_str());
}

static std::string influxV1Config(int revision = 1, const char* extra = ""){
  return std::string("{\"type\":\"influxdb\",\"revision\":") + std::to_string(revision) + ",\"url\":\"http://influx.lan:8086\","
    "\"database\":\"iotawatt\",\"postInterval\":10,\"bulksend\":2,\"measurement\":\"$name\",\"fieldkey\":\"value\"" + extra + ",\"outputs\":" + OUTPUTS + "}";
}
static std::string influxSeries(const char* m, uint32_t t){
  char r[256]; snprintf(r, sizeof r, "{\"results\":[{\"statement_id\":0,\"series\":[{\"name\":\"%s\",\"columns\":[\"time\",\"last\"],\"values\":[[%u,1]]}]}]}", m, t);
  return r;
}
static bool logged(const char* text){ for(auto& l : hostLog) if(l.find(text) != std::string::npos) return true; return false; }

// B136: the database, retention policy, bucket and org names go into the write URL: unencoded, a space or
// an '&' in one of them made the device post to the wrong place.
static void test_influx_write_url_encoded(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(1, ",\"database\":\"my db&x=1\"").c_str()));
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  hostHttpReplies.push_back({200, influxSeries("Main", T0 + 3600)});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 4, 400);
  std::string writeUrl;
  for(auto& q : hostHttpLog) if(q.url.find("/write") != std::string::npos) writeUrl = q.url;
  TEST_ASSERT_TRUE_MESSAGE(!writeUrl.empty(), "no write request was made");
  TEST_ASSERT_TRUE_MESSAGE(writeUrl.find("db=my%20db%26x%3D1") != std::string::npos, writeUrl.c_str());
  delete u;
  for(auto* b : hostServices) delete b;
  hostServices.clear(); hostLog.clear();
}

// ... and for influxDB v2, the org (in the query and the write endpoint) and the bucket.
static void test_influx2_urls_encoded(void){
  std::string cfg = std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086\",\"bucket\":\"my bucket\","
    "\"orgid\":\"0123 456789abcde\",\"authtoken\":\"") + std::string(88, 'A') + "\",\"postInterval\":10,\"bulksend\":1,\"outputs\":" + OUTPUTS + "}";
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  char csv[200]; snprintf(csv, sizeof csv, ",result,table,_measurement,_time\r\n,_result,0,Main,%u\r\n", T0 + 3600);
  hostHttpReplies.push_back({200, csv});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING("http://influx2.lan:8086/api/v2/query?orgID=0123%20456789abcde", hostHttpLog[0].url.c_str());
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog[1].url.find("orgID=0123%20456789abcde") != std::string::npos, hostHttpLog[1].url.c_str());
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog[1].url.find("bucket=my%20bucket") != std::string::npos, hostHttpLog[1].url.c_str());
  delete u;
}

static void test_influxdb_v1_failures_and_retry(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  uint32_t resume = T0 + 3600;
  hostHttpReplies.push_back({500, "boom"});                 // query fails: retried after a delay
  runUntil(hostServices.back(), 1);
  for(int i = 0; i < 20; i++) hostServices.back()->service(hostServices.back());
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());               // still waiting out the delay
  hostUTC += 10;
  hostHttpReplies.push_back({200, influxSeries("Main", resume)});
  hostHttpReplies.push_back({200, influxSeries("Volts", resume)});
  hostHttpReplies.push_back({400, "bad line"});             // write rejected
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 5);
  TEST_ASSERT_TRUE(hostHttpLog.size() >= 5);
  TEST_ASSERT_TRUE(hostHttpLog[3].url.find("/write") != std::string::npos);            // rejected with 400
  TEST_ASSERT_EQUAL_STRING(hostHttpLog[3].body.c_str(), hostHttpLog[4].body.c_str());   // the same data is resent
  delete u;
}

// P0-6 (F-H9): a request that is never answered (an unanswered lookup or SYN) held the uploaders' only
// HTTP token until WiFiService restarted the unit at 900 s. At the deadline it is abandoned (abort()),
// the token released, and the query retried after the usual backoff.
static void test_http_deadline_releases_token(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  serviceBlock* sb = hostServices.back();
  hostHttpHeld = hostHttpAborts = 0;
  hostMillis = 5000;
  hostHttpReplies.push_back({0, ""});
  runUntil(sb, 1);
  TEST_ASSERT_EQUAL(1, hostHttpHeld);
  uint64_t begin = hostMillis;
  while(hostHttpHeld && hostMillis - begin < 2 * HTTP_REQUEST_DEADLINE_MS){ hostMillis += 10; sb->service(sb); }
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  TEST_ASSERT_EQUAL(1, hostHttpAborts);
  TEST_ASSERT_UINT64_WITHIN(10, HTTP_REQUEST_DEADLINE_MS, hostMillis - begin);
  TEST_ASSERT_TRUE(std::any_of(hostLog.begin(), hostLog.end(), [](const std::string& l){
    return l.find("no HTTP reply in 60 s, abandoned") != std::string::npos; }));
  for(int i = 0; i < 20; i++) sb->service(sb);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());               // backing off
  hostUTC += 10;
  hostHttpReplies.push_back({200, influxSeries("Main", T0 + 3600)});
  runUntil(sb, 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING(hostHttpLog[0].body.c_str(), hostHttpLog[1].body.c_str());   // the same query again
  sb->service(sb);
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  hostMillis = 0;
  delete u;
}

static void test_influxdb_v1_auth_failure_stops(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  hostHttpReplies.push_back({401, ""});
  runUntil(hostServices.back(), 2, 200);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());               // no further requests
  TEST_ASSERT_TRUE(logged("Authentication failed"));
  delete u;
}

// B114: after a 401 stopped it, saving the corrected configuration rebuilt the output scripts while the
// uploader still pointed at the old (freed) one, and the next query read it. An empty outputs list
// crashed the first query (no script at all): it's refused now, like a missing one.
static void test_influxdb_v1_reconfigured_after_auth_failure(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  hostHttpReplies.push_back({401, ""});
  runUntil(hostServices.back(), 2, 200);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());
  TEST_ASSERT_TRUE(u->config(influxV1Config(2).c_str()));      // the password fixed: a new revision
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  runUntil(hostServices.back(), 2, 300);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  TEST_ASSERT_TRUE(hostHttpLog[1].body.find("Main") != std::string::npos);
  delete u;
  influxDB_uploader* e = new influxDB_uploader;
  std::string empty = influxV1Config(); empty.replace(empty.find("\"outputs\":"), std::string::npos, "\"outputs\":[]}");
  TEST_ASSERT_FALSE_MESSAGE(e->config(empty.c_str()), "an empty outputs list was accepted");
  delete e;
}

// S35: the "Starting" message logged the URL as configured, user:password@ included: the message log
// is readable from the web interface (and in support copies). The URL is logged without it.
static void test_credentials_not_logged(void){
  std::string cfg = influxV1Config();
  cfg.replace(cfg.find("http://influx.lan:8086"), 22, "http://alice:s3cretpw@influx.lan:8086");
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  runUntil(hostServices.back(), 1, 200);
  TEST_ASSERT_TRUE(logged("Starting"));
  TEST_ASSERT_TRUE(logged("influx.lan:8086"));
  TEST_ASSERT_FALSE_MESSAGE(logged("s3cretpw"), "the password was written to the message log");
  delete u;
}

static void test_influxdb_v1_empty_database_starts_at_log_end(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(1, ",\"begdate\":0").c_str()));
  // InfluxDB 1.x SELECT LAST on two missing measurements in an empty DB.
  const char* empty = R"({"results":[{"statement_id":0}]})" "\n";
  hostHttpReplies.push_back({200, empty});
  hostHttpReplies.push_back({200, empty});
  runUntil(hostServices.back(), 3, 300);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());               // nothing to write yet: starts at the log's end
  TEST_ASSERT_TRUE(logged("Start posting at"));
  TEST_ASSERT_EQUAL(Uploader::write_s, u->_state);
  delete u;
}

static void test_influxdb_v1_invalid_resume_retries(){
  const char* empty = R"({"results":[{"statement_id":0}]})" "\n";
  for(const char* bad : {R"({"results":[{"statement_id":0,"error":"query failed"}]})",
      "", "<html>", "not json", R"({"results":[{}])", R"({"results":[{}]}junk)",
      R"({results:[{}]})", R"({"results":[null]})", R"({"results":{}})", R"({})",
      R"({"results":[{"statement_id":01}]})", R"({"results":[/* comment */{}]})",
      R"({"results":[{"series":{}}]})", R"({"results":[{"series":[{}]}]})", R"({"results":[{},{}]})", R"({"error":"x","results":[]})",
      R"({"results":[{"series":[{"columns":["time","last"],"values":[[null,1]]}]}]})",
      R"({"results":[{"series":[{"columns":["time"],"values":[[-1]]}]}]})"}){
    hostHttpLog.clear(); hostHttpReplies.clear(); hostLog.clear();
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
    auto sb = hostServices.back();
    // Also discard a cursor obtained before the failed query on this pass.
    hostHttpReplies.push_back({200, *bad ? empty : influxSeries("Main", T0 + 7200)});
    hostHttpReplies.push_back({200, bad}); // second output must block the entire write
    runUntil(sb, 3, 30);
    TEST_ASSERT_EQUAL_INT_MESSAGE(Uploader::delay_s, u._state, bad);
    JsonDocument status;
    auto o = status.to<JsonObject>(); u.getStatusJson(o);
    TEST_ASSERT_TRUE(o["message"].is<const char*>());
    TEST_ASSERT_EQUAL_UINT32(0, o["lastpost"].as<uint32_t>());
    TEST_ASSERT_FALSE(logged("Start posting at"));
    hostUTC += 4;
    runUntil(sb, 3, 10);
    TEST_ASSERT_EQUAL(2, hostHttpLog.size());
    ++hostUTC;
    hostHttpReplies.push_back({200, empty});
    hostHttpReplies.push_back({200, influxSeries("Volts", T0 + 3600)});
    hostHttpReplies.push_back({204, ""});
    runUntil(sb, 5, 30);
    TEST_ASSERT_EQUAL(5, hostHttpLog.size());
    TEST_ASSERT_EQUAL_STRING(hostHttpLog[0].body.c_str(), hostHttpLog[2].body.c_str());
    TEST_ASSERT_EQUAL_STRING(hostHttpLog[1].body.c_str(), hostHttpLog[3].body.c_str());
    TEST_ASSERT_TRUE(hostHttpLog.back().body.find(std::to_string(T0 + 3600)) != std::string::npos);
  }
}

// Servers that take v1 writes but can't answer the query must still get data.
static void test_influxdb_v1_canned_replies_upload(){
  for(const char* canned : {R"({"results":[]})",                    // Telegraf influxdb_listener
      R"({"results":[{"statement_id":0,"series":[{"name":"databases","columns":["name"],"values":[["_internal"]]}]}]})",
      R"({"results":[{"statement_id":0,"series":[{"name":"databases","columns":["name"],"values":[["a"],["b"]]}]}]})", // VictoriaMetrics
      R"({"results":[{"series":null}]})", R"({"results":[{"series":[]}]})", R"({"results":[{"error":null}]})"}){
    hostHttpLog.clear(); hostHttpReplies.clear(); hostLog.clear();
    influxDB_uploader u;
    std::string begin = ",\"begdate\":" + std::to_string(T0 + 3600);
    TEST_ASSERT_TRUE(u.config(influxV1Config(1, begin.c_str()).c_str()));
    auto sb = hostServices.back();
    hostHttpReplies.push_back({200, canned});
    hostHttpReplies.push_back({200, canned});
    hostHttpReplies.push_back({204, ""});
    runUntil(sb, 3, 300);
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, hostHttpLog.size(), canned);
    TEST_ASSERT_TRUE_MESSAGE(hostHttpLog.back().url.find("/write") != std::string::npos, canned);
  }
}

// A reply that didn't fit in RAM is not an empty range. A long query is split:
// restarting the scan must also drop an earlier part's cursor, whether a later
// part got an HTTP error or was never sent.
static void test_influx2_scan_restarts_clean(){
  std::string cfg = std::string(R"({"revision":1,"url":"http://x:8086","bucket":"b","orgid":"0123456789abcdef","authtoken":")") +
      std::string(88,'A') + "\",\"postInterval\":10,\"measurement\":\"" + std::string(300,'m') + "\",\"outputs\":[";
  for(const char* name : {"A","B","C","D"})
    cfg += std::string(*name == 'A' ? "" : ",") + "{\"name\":\"" + name + "\",\"units\":\"Watts\",\"script\":\"@1\"}";
  cfg += "]}";
  std::string found = ",result,table,_time\r\n,_result,0," + std::to_string(T0 + 3600) + "\r\n";
  influxDB2_uploader u;
  hostUTC = T0 + 7200;
  TEST_ASSERT_TRUE(u.config(cfg.c_str()));
  auto sb = hostServices.back();
  auto lastPost = [&]{ JsonDocument d; auto o = d.to<JsonObject>(); u.getStatusJson(o); return o["lastpost"].as<uint32_t>(); };
  int live = hostHttpLive;
  hostResponseNoRAM = true;
  hostHttpReplies.push_back({200, found});
  runUntil(sb, 2, 20);
  TEST_ASSERT_FALSE(hostResponseNoRAM);
  TEST_ASSERT_EQUAL(Uploader::delay_s, u._state);
  TEST_ASSERT_EQUAL(live, hostHttpLive); // don't hold the reply that didn't fit through the wait
  for(bool sent : {true, false}){
    hostHttpLog.clear();
    hostUTC += 300;
    // Two parts per window: nothing in the last hour, then only the first part has data.
    for(auto reply : {std::string("\r\n"), std::string("\r\n"), found}) hostHttpReplies.push_back({200, reply});
    runUntil(sb, 3, 60);
    TEST_ASSERT_EQUAL(3, hostHttpLog.size());
    for(int i = 0; i < 5 && !lastPost(); ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_UINT32(T0 + 3600, lastPost());
    // Stop at the failure itself: another failed request would clear it too.
    if(sent){
      hostHttpReplies.push_back({500, "busy"});
      for(int i = 0; i < 10 && u._state != Uploader::delay_s; ++i) sb->service(sb);
      TEST_ASSERT_TRUE(hostHttpReplies.empty());
    } else {
      hostSendFails = true;
      for(int i = 0; i < 10 && hostSendFails; ++i) sb->service(sb);
      TEST_ASSERT_FALSE(hostSendFails);
    }
    TEST_ASSERT_EQUAL_UINT32(0, lastPost());
  }
}

static void test_influxdb_v2_query_and_write(void){
  std::string token(88, 'A');
  std::string cfg = std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086\",\"bucket\":\"energy\","
    "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token + "\",\"postInterval\":10,\"bulksend\":1,"
    "\"measurement\":\"$name\",\"fieldkey\":\"value\",\"tagset\":[{\"key\":\"device\",\"value\":\"$device\"}],\"outputs\":" + OUTPUTS + "}";
  // A healthy RTC still needs its second snapshot. Config and the existing
  // Current archive are available, but tagged uptime is not a resume date.
  uint32_t real = hostUTC;
  timeValid = false; hostUTC = 1002;
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  auto sb = hostServices.back();
  JsonDocument status;
  bool parked = true;
  for(int i = 0; i < 10; ++i){
    uint32_t next = sb->service(sb);
    JsonObject o = status.to<JsonObject>();
    u->getStatusJson(o); // lastpost reports _lastSent
    parked &= next == 1000 && u->_state == Uploader::initialize_s && o["lastpost"] == 0;
    ++hostUTC;
  }
  timeValid = true; hostUTC = real;
  hostMillis = 5000; // a slow RTC must not hide the last acknowledged point
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  TEST_ASSERT_TRUE(parked);
  uint32_t resume = T0 + 3600;
  char csv[200]; snprintf(csv, sizeof csv, ",result,table,_measurement,_time\r\n,_result,0,Main,%u\r\n", resume);
  hostHttpReplies.push_back({200, csv});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  const HostHttpRequest& q = hostHttpLog[0];
  TEST_ASSERT_EQUAL_STRING("http://influx2.lan:8086/api/v2/query?orgID=0123456789abcdef", q.url.c_str());
  auto range = "range(start: " + std::to_string(real-3600) + ", stop: 4294967295)";
  TEST_ASSERT_TRUE(q.body.find(range) != std::string::npos);
  TEST_ASSERT_TRUE(Current_log.firstKey() < resume);
  TEST_ASSERT_EQUAL_STRING(("Token " + token).c_str(), q.headers.at("Authorization").c_str());
  TEST_ASSERT_TRUE(q.body.find("from(bucket:\"energy\")") != std::string::npos || q.body.find("bucket: \"energy\"") != std::string::npos || q.body.find("energy") != std::string::npos);
  TEST_ASSERT_TRUE(q.body.find("r._measurement == \"Main\" and r[\"device\"] == \"IotaWatt\"") != std::string::npos);
  const HostHttpRequest& w = hostHttpLog[1];
  TEST_ASSERT_EQUAL_STRING("http://influx2.lan:8086/api/v2/write?precision=s&orgID=0123456789abcdef&bucket=energy", w.url.c_str());
  auto L = lines(w.body);
  char want[160]; uint32_t t = resume; // same replay guard for Flux discovery
  snprintf(want, sizeof want, "Main,device=IotaWatt value=%.2f %u", wattsAt(t), t);
  TEST_ASSERT_EQUAL_STRING(want, L[0].c_str());
  delete u;
}

// B109: InfluxDB v2 answering 429 (rate limit, InfluxDB Cloud) crashed the device: the retry used the
// request already freed. Now the same data is sent again after a wait.
static void test_influxdb_v2_rate_limited(void){
  std::string token(88, 'A');
  std::string cfg = std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086\",\"bucket\":\"energy\","
    "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token + "\",\"postInterval\":10,\"bulksend\":1,\"outputs\":" + OUTPUTS + "}";
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  char csv[200]; snprintf(csv, sizeof csv, ",result,table,_measurement,_time\r\n,_result,0,Main,%u\r\n", T0 + 3600);
  hostHttpReplies.push_back({200, csv});
  hostHttpReplies.push_back({429, "{\"code\":\"too many requests\"}"});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 3);
  TEST_ASSERT_EQUAL_INT(3, hostHttpLog.size());
  TEST_ASSERT_TRUE(hostHttpLog[2].url.find("/api/v2/write") != std::string::npos);
  TEST_ASSERT_FALSE(hostHttpLog[1].body.empty());
  TEST_ASSERT_EQUAL_STRING_MESSAGE(hostHttpLog[1].body.c_str(), hostHttpLog[2].body.c_str(), "the retry didn't resend the same data");
  delete u;
}

// The shared influxBase pieces through both uploaders: the optional "heap" line (with the tag set),
// and, for v2, a URL given with its /api/v2 path.
static void test_influx_heap_line_both_versions(void){
  std::string token(88, 'A');
  for(int v2 = 0; v2 < 2; v2++){
    hostHttpLog.clear(); hostHttpReplies.clear(); hostServices.clear();
    std::string cfg = v2
      ? std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086/api/v2\",\"bucket\":\"energy\","
        "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token + "\","
      : std::string("{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://influx.lan:8086\",\"database\":\"iotawatt\",");
    cfg += std::string("\"postInterval\":10,\"bulksend\":1,\"heap\":true,\"measurement\":\"$name\",\"fieldkey\":\"value\","
      "\"tagset\":[{\"key\":\"device\",\"value\":\"$device\"}],\"outputs\":") + OUTPUTS + "}";
    Uploader* u = v2 ? (Uploader*)new influxDB2_uploader : (Uploader*)new influxDB_uploader;
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    uint32_t resume = T0 + 3600;
    if(v2){
      char csv[200]; snprintf(csv, sizeof csv, ",result,table,_measurement,_time\r\n,_result,0,Main,%u\r\n", resume);
      hostHttpReplies.push_back({200, csv});
    } else {
      for(const char* m : {"Main", "Volts"}){
        char r[256]; snprintf(r, sizeof r, "{\"results\":[{\"statement_id\":0,\"series\":[{\"name\":\"%s\",\"columns\":[\"time\",\"last\"],\"values\":[[%u,1]]}]}]}", m, resume);
        hostHttpReplies.push_back({200, r});
      }
    }
    // Even a batch of older rows can carry a new heap timestamp.
    hostUTC = T0 + 7200;
    auto service = hostServices.back();
    runUntil(service, v2 ? 1 : 2);
    for(int i = 0; i < 8 && u->_state != Uploader::HTTPpost_s; ++i) service->service(service);
    TEST_ASSERT_EQUAL(Uploader::HTTPpost_s, u->_state);
    hostUTC -= 1200;
    service->service(service);
    TEST_ASSERT_EQUAL(Uploader::write_s, u->_state);
    hostHttpReplies.push_back({v2 ? 422 : 400, "field type conflict: heap"});
    runUntil(hostServices.back(), v2 ? 2 : 3);
    const HostHttpRequest& w = hostHttpLog.back();
    TEST_ASSERT_EQUAL_STRING(v2 ? "http://influx2.lan:8086/api/v2/write?precision=s&orgID=0123456789abcdef&bucket=energy"
                                : "http://influx.lan:8086/write?precision=s&db=iotawatt", w.url.c_str());
    auto L = lines(w.body);
    TEST_ASSERT_TRUE(L.size() >= 3);
    char want[64]; snprintf(want, sizeof want, "heap,device=IotaWatt value=%u ", ESP.getFreeHeap());
    TEST_ASSERT_EQUAL_STRING_LEN_MESSAGE(want, L.back().c_str(), strlen(want), L.back().c_str());
    runUntil(hostServices.back(), hostHttpLog.size()+1);
    TEST_ASSERT_TRUE(hostHttpLog.back().body.find("heap,") == std::string::npos);
    TEST_ASSERT_TRUE(lines(hostHttpLog.back().body).front() == L.front());
    auto sb = hostServices.back();
    sb->service(sb); sb->service(sb);
    for(int code : {422,204}){
      hostUTC += 86400;
      hostHttpReplies.push_back({code,"field type conflict"});
      runUntil(sb,hostHttpLog.size()+1);
      TEST_ASSERT_EQUAL(1,lines(hostHttpLog.back().body).size());
      TEST_ASSERT_TRUE(hostHttpLog.back().body.find("heap,") == 0);
      runUntil(sb,hostHttpLog.size()+1);
      TEST_ASSERT_EQUAL(code == 204,hostHttpLog.back().body.find("heap,") != std::string::npos);
      sb->service(sb); sb->service(sb);
    }
    delete u;
  }
}

static void test_influxdb_v2_config_validation(void){
  const char* bad[] = {
    "\"bucket\":\"\",\"orgid\":\"0123456789abcdef\",\"authtoken\":\"T88\"",
    "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"T88\"",
    "\"bucket\":\"b\",\"orgid\":\"short\",\"authtoken\":\"T88\"",
    "\"bucket\":\"b\",\"orgid\":\"0123456789abcdef\",\"authtoken\":\"tooshort\"",
  };
  std::string token(88, 'A');
  for(const char* b : bad){
    std::string fields = b; size_t at = fields.find("T88"); if(at != std::string::npos) fields.replace(at, 3, token);
    std::string cfg = "{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://x:8086\",\"postInterval\":10," + fields + ",\"outputs\":" + OUTPUTS + "}";
    influxDB2_uploader* u = new influxDB2_uploader;
    TEST_ASSERT_FALSE_MESSAGE(u->config(cfg.c_str()), b);
    delete u;
  }
}

static uint32_t lastPost(Uploader& u){ JsonDocument doc; JsonObject o = doc.to<JsonObject>(); u.getStatusJson(o); return o["lastpost"]; }
static std::string emoncmsConfig(const char* userid, int revision = 1){
  return "{\"type\":\"emoncms\",\"revision\":" + std::to_string(revision) + ",\"url\":\"http://emoncms.lan\",\"node\":\"house\","
    "\"apikey\":\"0123456789abcdef0123456789abcdef\",\"userid\":\"" + userid + "\",\"postInterval\":10,\"bulksend\":1,"
    "\"outputs\":[{\"name\":\"1\",\"units\":\"Watts\",\"script\":\"@1\"},{\"name\":\"3\",\"units\":\"Volts\",\"script\":\"@0\"}]}";
}

// B136: the apikey is decoded from 32 hex characters; a shorter one made hex2bin() read past the string
// and produced a garbage key, silently.
static void test_emoncms_apikey_length(void){
  for(const char* key : {"abc", "0123456789abcdef", "0123456789abcdef0123456789abcdef00", "0123456789abcdef0123456789abcdeg"}){
    Emoncms_uploader* u = new Emoncms_uploader;
    std::string cfg = emoncmsConfig("");
    size_t k = cfg.find("0123456789abcdef0123456789abcdef");
    cfg.replace(k, 32, key);
    TEST_ASSERT_FALSE_MESSAGE(u->config(cfg.c_str()), key);
    delete u;
  }
  Emoncms_uploader* u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config(emoncmsConfig("").c_str()));
  delete u;
}

// B136: an Emoncms output's name is its input number, and every frame writes ",null" for each number it
// skips: an output called 100000 put ~500 KB into each 10-second frame, far more heap than the device has.
static void test_emoncms_input_number_bounded(void){
  for(const char* n : {"100", "101", "100000", "4294967297"}){
    std::string cfg = emoncmsConfig("");
    cfg.replace(cfg.find("{\"name\":\"3\""), 11, std::string("{\"name\":\"") + n + "\"");
    Emoncms_uploader* u = new Emoncms_uploader;
    bool ok = u->config(cfg.c_str());
    delete u;
    if(strcmp(n, "100") == 0) TEST_ASSERT_TRUE_MESSAGE(ok, n);
    else TEST_ASSERT_FALSE_MESSAGE(ok, n);
  }
}

static void test_resume_before_retention(){
  uint32_t old = T0 - 3600;
  {
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, old)});
    hostHttpReplies.push_back({204, ""});
    runUntil(hostServices.back(), 3);
    TEST_ASSERT_EQUAL(3, hostHttpLog.size());
    TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("Main value=100.00 " + std::to_string(T0) + "\n", 0) == 0);
    hostServices.back()->service(hostServices.back());
  }
  hostHttpLog.clear();
  Emoncms_uploader u;
  TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
  hostHttpReplies.push_back({200, "{\"time\":" + std::to_string(old) + "}"});
  hostHttpReplies.push_back({200, "ok"});
  runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL(2, hostHttpLog.size());
  hostServices.back()->service(hostServices.back());
  TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("time=" + std::to_string(T0 - 10) + "&data=[[10,", 0) == 0);
}

static void confirmClock(){
  hostUTC = Current_log.lastKey();
  ntpSynced = true;
  hostTime.source = TimePolicy::Ntp2;
}

static std::string influx2Config(const char* outputs = HOSTILE_OUT){
  return std::string(R"({"revision":1,"url":"http://x:8086","bucket":"b","orgid":"0123456789abcdef","authtoken":")") +
    std::string(88,'A') + "\",\"postInterval\":10,\"measurement\":\"$name\",\"fieldkey\":\"value\",\"outputs\":" + outputs + "}";
}

static std::string fluxTime(uint32_t key){
  return ",result,table,_time\r\n,_result,0," + std::to_string(key) + "\r\n\r\n";
}

// Current can contain keys from before a backward clock correction. The
// wire timestamp is the start, but the reading needs the interval's end.
static void test_post_through_now(){
  for(int kind : {1, 2, 3}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    hostUTC = T0 + 19;
    influxDB_uploader v1;
    influxDB2_uploader v2;
    Emoncms_uploader emon;
    Uploader* u = kind == 1 ? static_cast<Uploader*>(&v1) : kind == 2 ? static_cast<Uploader*>(&v2) : &emon;
    auto cfg = kind == 1 ? influxV1Config() : kind == 2 ? influx2Config() : emoncmsConfig("");
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    if(kind == 1) for(auto name : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(name, T0)});
    else hostHttpReplies.push_back({200, kind == 2 ? fluxTime(T0) : "{\"time\":" + std::to_string(T0) + "}"});
    auto sb = hostServices.back();
    auto queries = hostHttpReplies.size();
    runUntil(sb, queries + 1, 20);
    TEST_ASSERT_EQUAL(queries, hostHttpLog.size());
    TEST_ASSERT_EQUAL_UINT32(hostUTC + 1, sb->service(sb));
    hostUTC = T0 + 3600;
    TEST_ASSERT_EQUAL(1, sb->service(sb));
    TEST_ASSERT_EQUAL(Uploader::HTTPpost_s, u->_state);
    hostUTC = T0 + 20; // correction: two frames due when the retry runs
    auto retry = sb->service(sb);
    TEST_ASSERT_EQUAL(queries, hostHttpLog.size());
    TEST_ASSERT_EQUAL(Uploader::write_s, u->_state);
    TEST_ASSERT_TRUE(retry > hostUTC && retry <= T0 + 30);
    for(auto end : {T0 + 30, T0 + 50}){
      hostUTC = end;
      hostHttpReplies.push_back({kind == 3 ? 200 : 204, kind == 3 ? "ok" : ""});
      runUntil(sb, ++queries, 5);
      TEST_ASSERT_EQUAL(queries, hostHttpLog.size());
      sb->service(sb); sb->service(sb);
      JsonDocument status;
      auto o = status.to<JsonObject>(); u->getStatusJson(o);
      TEST_ASSERT_EQUAL_UINT32(end - 10, o["lastpost"].as<uint32_t>());
    }
  }
}

static void test_influx2_slow_clock(){
  const uint32_t latest = Current_log.lastKey() - 60;
  for(uint32_t lag : {2u * 86400, 600u}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    hostMillis = 5000; ntpSynced = false; hostTime = {};
    hostUTC = latest - lag;
    influxDB2_uploader u;
    TEST_ASSERT_TRUE(u.config(influx2Config().c_str()));
    auto sb = hostServices.back();
    hostHttpReplies.push_back({200, fluxTime(latest)});
    hostHttpReplies.push_back({204, ""});
    runUntil(sb, 2, 30);
    TEST_ASSERT_EQUAL(1, hostHttpLog.size());
    TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
    TEST_ASSERT_TRUE(hostHttpLog.front().body.find("stop: 4294967295)") != std::string::npos);
    confirmClock();
    runUntil(sb, 2, 30);
    TEST_ASSERT_EQUAL(2, hostHttpLog.size());
    sb->service(sb);
    auto sent = lines(hostHttpLog.back().body);
    TEST_ASSERT_EQUAL(5, sent.size());
    for(unsigned i = 0; i < sent.size(); ++i)
      TEST_ASSERT_TRUE(sent[i].find(std::to_string(latest + 10 * (i+1))) != std::string::npos);
  }
}

static void test_influx2_future_hides_backlog(){
  confirmClock();
  influxDB2_uploader u;
  TEST_ASSERT_TRUE(u.config(influx2Config().c_str()));
  auto sb = hostServices.back();
  hostHttpReplies.push_back({200, fluxTime(hostUTC + 365 * 86400)});
  hostHttpReplies.push_back({200, fluxTime(hostUTC - 60)});
  hostHttpReplies.push_back({204, ""});
  runUntil(sb, 3, 50);
  TEST_ASSERT_EQUAL(3, hostHttpLog.size());
  sb->service(sb);
  TEST_ASSERT_TRUE(hostHttpLog[1].body.find("stop: " + std::to_string(hostUTC+1) + ")") != std::string::npos);
  TEST_ASSERT_TRUE(hostHttpLog[2].body.find(std::to_string(hostUTC-50)) != std::string::npos);
  TEST_ASSERT_FALSE(logged("Skipping backlog"));
}

static void test_influx2_lone_future_with_start(){
  confirmClock();
  influxDB2_uploader u;
  auto cfg = influx2Config();
  cfg.insert(1, "\"begdate\":" + std::to_string(T0 - 3600) + ",");
  TEST_ASSERT_TRUE(u.config(cfg.c_str()));
  hostHttpReplies.push_back({200, fluxTime(hostUTC + 86400)});
  for(int i = 0; i < 2; ++i) hostHttpReplies.push_back({200, "\r\n"});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 4, 40);
  TEST_ASSERT_EQUAL(4, hostHttpLog.size());
  hostServices.back()->service(hostServices.back());
  TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("Main value=100.00 " + std::to_string(T0) + "\n", 0) == 0);
  TEST_ASSERT_FALSE(logged("Skipping backlog"));
}

static void test_influx2_clock_step_between_windows(){
  for(unsigned empty : {1u, 6u}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    // Six empty windows also exercise subtraction of a million hours.
    hostUTC = Current_log.lastKey() + (empty == 1 ? 0 : 400000000);
    influxDB2_uploader u;
    TEST_ASSERT_TRUE(u.config(influx2Config().c_str()));
    for(unsigned i = 0; i < empty; ++i) hostHttpReplies.push_back({200, "\r\n"});
    hostHttpReplies.push_back({200, fluxTime(T0 + 600)});
    hostHttpReplies.push_back({204, ""});
    auto sb = hostServices.back();
    runUntil(sb, 1);
    hostUTC += 86400;
    runUntil(sb, empty + 2, 100);
    TEST_ASSERT_EQUAL(empty + 2, hostHttpLog.size());
    TEST_ASSERT_TRUE(hostHttpLog[empty].body.find("range(start: " + std::to_string(T0) + ",") != std::string::npos);
    TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("Main value=200.00 " + std::to_string(T0 + 610) + "\n", 0) == 0);
    sb->service(sb);
  }
}

static void test_influx2_empty_slow_clock(){
  hostUTC = T0 - 86400;
  influxDB2_uploader u;
  TEST_ASSERT_TRUE(u.config(influx2Config().c_str()));
  hostHttpReplies.push_back({200, "\r\n"});
  runUntil(hostServices.back(), 2, 30);
  TEST_ASSERT_EQUAL(1, hostHttpLog.size());
  TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
  JsonDocument status;
  auto o = status.to<JsonObject>(); u.getStatusJson(o);
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), o["lastpost"].as<uint32_t>());
}

static void test_influx2_slow_partial_row(){
  const auto latest = Current_log.lastKey() - 60;
  hostUTC = latest - 5;
  influxDB2_uploader u;
  TEST_ASSERT_TRUE(u.config(influx2Config(OUTPUTS).c_str()));
  hostHttpReplies.push_back({200, fluxTime(latest)});
  hostHttpReplies.push_back({204, ""});
  auto sb = hostServices.back();
  runUntil(sb, 2, 30);
  TEST_ASSERT_EQUAL(1, hostHttpLog.size());
  confirmClock();
  runUntil(sb, 2);
  TEST_ASSERT_EQUAL(2, hostHttpLog.size());
  sb->service(sb);
  auto sent = lines(hostHttpLog.back().body);
  TEST_ASSERT_TRUE(sent.size() >= 2);
  TEST_ASSERT_EQUAL_STRING(("Volts value=120.00 " + std::to_string(latest)).c_str(), sent[1].c_str());
}

static void test_saved_after_correction(){
  // One NTP address can confirm the clock without replacing its RTC label.
  TimePolicy::Policy clock;
  clock.status.source = TimePolicy::Rtc;
  hostUTC = Current_log.lastKey();
  int64_t offset = int64_t(hostUTC) * 1000 - 117000;
  for(unsigned ms : {2000u, 62000u, 117000u}){
    ntpSynced = clock.reply(ms, offset + ms, offset + ms, 1, offset).action != TimePolicy::Hold;
  }
  TEST_ASSERT_TRUE(ntpSynced);
  hostTime = clock.status;
  for(uint32_t start : {0u, T0 + 86400}){
    struct Probe : Emoncms_uploader { using Uploader::firstBoundary; } u;
    auto cfg = emoncmsConfig("42");
    cfg.insert(1, "\"begdate\":" + std::to_string(start) + ",");
    TEST_ASSERT_TRUE(u.config(cfg.c_str()));
    emoncmsSavePosition(hostUTC + 30 * 86400, u.positionTarget());
    runUntil(hostServices.back(), 1, 20);
    TEST_ASSERT_TRUE(hostHttpLog.empty());
    TEST_ASSERT_EQUAL_UINT32(start ? start + 10 : hostUTC, u.firstBoundary());
    TEST_ASSERT_TRUE(logged("Resume time"));
    hostLog.clear();
  }
}

static void test_resume_skew(){
  confirmClock();
  struct Probe : Emoncms_uploader { using Uploader::clampFuture; } u;
  TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
  for(uint32_t now : {hostUTC + 9, UINT32_MAX - 5}){
    hostUTC = now;
    uint32_t cursor = now + 1;
    TEST_ASSERT_FALSE(u.clampFuture(cursor));
  }
  hostUTC = Current_log.lastKey();
  uint32_t cursor = hostUTC + 600;
  TEST_ASSERT_FALSE(u.clampFuture(cursor));
  TEST_ASSERT_FALSE(logged("Skipping backlog"));
}

static void test_resume_without_confirmed_time(){
  for(int scenario = 0; scenario < 4; ++scenario){
    hostHttpLog.clear(); hostHttpReplies.clear();
    confirmClock();
    hostTime.conflict = scenario == 1;
    hostTime.ahead = scenario == 2;
    if(scenario == 0){ ntpSynced = false; hostTime.source = TimePolicy::Rtc; }
    if(scenario == 3) --hostUTC;
    hostMillis = 0;
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
    uint32_t future = T0 + 2 * 86400;
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, future)});
    auto sb = hostServices.back();
    runUntil(sb, 3, 30);
    TEST_ASSERT_EQUAL(2, hostHttpLog.size());
    TEST_ASSERT_TRUE(hostHttpLog.front().body.find("time+") == std::string::npos);
    JsonDocument status;
    auto o = status.to<JsonObject>(); u.getStatusJson(o);
    TEST_ASSERT_EQUAL_UINT32(future, o["lastpost"].as<uint32_t>());
    TEST_ASSERT_FALSE(logged("Skipping backlog"));
    TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
  }
}

static void test_late_clock_confirmation(){
  for(unsigned seconds : {600u, 21600u}) for(bool scheduled : {true, false}){
    hostHttpLog.clear(); hostHttpReplies.clear(); hostLog.clear();
    confirmClock();
    hostTime.conflict = seconds == 21600;
    ntpSynced = hostTime.conflict;
    hostMillis = 0;
    Emoncms_uploader u;
    auto cfg = emoncmsConfig("");
    if(scheduled) cfg.insert(1, "\"begdate\":" + std::to_string(T0 + 86400) + ",");
    TEST_ASSERT_TRUE(u.config(cfg.c_str()));
    auto sb = hostServices.back();
    // Still 601 seconds ahead at confirmation, but only 600 after alignment.
    uint32_t remote = scheduled ? T0 : hostUTC + seconds + 601;
    for(int i = 0; i < 2; ++i) hostHttpReplies.push_back({200, "{\"time\":" + std::to_string(remote) + "}"});
    runUntil(sb, 2, 30);
    TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
    TEST_ASSERT_EQUAL(1, hostHttpLog.size());
    hostMillis = seconds * 1000;
    hostUTC += seconds;
    ntpSynced = true;
    hostTime.conflict = false;
    runUntil(sb, 3, 100);
    TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
    TEST_ASSERT_EQUAL(scheduled ? 1 : 2, hostHttpLog.size());
    TEST_ASSERT_EQUAL(scheduled ? 0 : 1, std::count_if(hostLog.begin(), hostLog.end(), [](const std::string& l){
      return l.find("Resume time") != std::string::npos;
    }));
  }
}

static void test_influx_future_hides_backlog(){
  confirmClock();
  for(bool tagged : {false, true}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config(1, tagged ? R"(,"tagset":[{"key":"site","value":"east"}])" : "").c_str()));
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, hostUTC + 86400)});
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0 + 3600)});
    hostHttpReplies.push_back({204, ""});
    auto sb = hostServices.back();
    runUntil(sb, 5, 50);
    TEST_ASSERT_EQUAL(5, hostHttpLog.size());
    sb->service(sb);
    std::string bound = std::string(tagged ? "+AND" : "+WHERE") + "+time+%3C%3D+" + std::to_string(hostUTC) + "s";
    for(int i : {2,3}) TEST_ASSERT_TRUE(hostHttpLog[i].body.find(bound) != std::string::npos);
    TEST_ASSERT_TRUE(hostHttpLog.back().body.find(std::to_string(T0 + 3600)) != std::string::npos);
    TEST_ASSERT_FALSE(logged("Skipping backlog"));
  }
}

static void test_future_resume(){
  confirmClock();
  const uint32_t future = T0 + 365 * 86400;
  for(bool emon : {false, true}) for(uint32_t start : {0u, T0 + 86400}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    Emoncms_uploader e;
    influxDB_uploader i;
    auto cfg = emon ? emoncmsConfig("") : influxV1Config();
    cfg.insert(1, "\"begdate\":" + std::to_string(start) + ",");
    Uploader* u = emon ? static_cast<Uploader*>(&e) : &i;
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    if(emon) hostHttpReplies.push_back({200, "{\"time\":" + std::to_string(future) + "}"});
    else for(auto m : {"Main", "Volts", "Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, future)});
    runUntil(hostServices.back(), 5, 40);
    TEST_ASSERT_EQUAL(Uploader::write_s, u->_state);
    JsonDocument status;
    auto o = status.to<JsonObject>(); u->getStatusJson(o);
    TEST_ASSERT_EQUAL_UINT32(start ? start : Current_log.lastKey() - 10, o["lastpost"].as<uint32_t>());
  }
}

static void test_saved_before_retention(){
  struct Probe : Emoncms_uploader { using Uploader::firstBoundary; } u;
  TEST_ASSERT_TRUE(u.config(emoncmsConfig("42").c_str()));
  emoncmsSavePosition(T0 - 3600, u.positionTarget());
  runUntil(hostServices.back(), 1, 30);
  TEST_ASSERT_EQUAL(1, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING("aes128cbc", hostHttpLog.back().headers.at("content-type").c_str());
  hostServices.back()->service(hostServices.back());
  TEST_ASSERT_EQUAL_UINT32(T0, u.firstBoundary());
}

static void test_emoncms_replacement_log(){
  buildLog(1);
  for(uint32_t begin : {0u, T0 + 1800}){
    Current_log.detachMedia(true);
    Emoncms_uploader u;
    auto cfg = emoncmsConfig("42");
    cfg.insert(1, "\"begdate\":" + std::to_string(begin) + ",");
    TEST_ASSERT_TRUE(u.config(cfg.c_str()));
    auto sb = hostServices.back();
    runUntil(sb, 1, 5); // time is valid before the replacement log opens
    TEST_ASSERT_EQUAL(0, Current_log.begin("/iotawatt/iotalog.log"));
    runUntil(sb, 1, 10);
    JsonDocument status;
    auto o = status.to<JsonObject>(); u.getStatusJson(o);
    TEST_ASSERT_EQUAL_UINT32(begin ? begin : Current_log.lastKey(), o["lastpost"].as<uint32_t>());
    TEST_ASSERT_EQUAL(begin ? 1 : 0, hostHttpLog.size());
  }
}

static void test_influx_first_record(){
  Current_log.detachMedia(true);
  SD.reset();
  TEST_ASSERT_EQUAL(0, Current_log.begin("/iotawatt/iotalog.log"));
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  auto sb = hostServices.back();
  TEST_ASSERT_EQUAL(1000, sb->service(sb));
  TEST_ASSERT_TRUE(u.config(influxV1Config(2, ",\"stop\":true").c_str()));
  sb->service(sb);
  TEST_ASSERT_EQUAL(Uploader::stopped_s, u._state);
  TEST_ASSERT_TRUE(u.config(influxV1Config(3).c_str()));
  runUntil(sb, 1, 5); // restarting goes straight to query_s
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  IotaLogRecord first; first.UNIXtime = T0;
  TEST_ASSERT_EQUAL(0, Current_log.write(&first));
  runUntil(sb, 1, 5);
  TEST_ASSERT_EQUAL(1, hostHttpLog.size());
  sb->service(sb); // release the HTTP token
}

static void test_emoncms_unsigned_resume(void){
  for(uint32_t remote : {2147483647u, 2147483648u, 2208988817u}){
    uint32_t cursor = remote - remote % 10;
    T0 = cursor - 60; buildLog(1); hostUTC = Current_log.lastKey(); // run last: replaces the fixture log
    hostHttpLog.clear(); hostHttpReplies.clear();
    Emoncms_uploader u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
    hostHttpReplies.push_back({200, "{\"1\":{\"time\": " + std::to_string(remote) + "},\"2\":{\"time\":null},\"3\":{\"time\":2147483600}}"});
    hostHttpReplies.push_back({200, "ok"});
    runUntil(hostServices.back(), 2);
    TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
    auto& body = hostHttpLog[1].body;
    auto prefix = "time=" + std::to_string(cursor) + "&data=[[10,\"house\",100,null,120],[20,";
    TEST_ASSERT_TRUE_MESSAGE(body.rfind(prefix, 0) == 0, body.substr(0, 70).c_str());
  }
}

static void test_emoncms_cursor_recovers(){
  Emoncms_uploader u;
  TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
  auto sb = hostServices.back();
  for(int i = 0; i < 2; ++i){
    hostHttpReplies.push_back({200, R"({"time":-1})"});
    runUntil(sb, i+2, 20);
    JsonDocument status;
    auto o = status.to<JsonObject>(); u.getStatusJson(o);
    TEST_ASSERT_TRUE(o["message"].is<const char*>());
    TEST_ASSERT_EQUAL_UINT32(0, o["lastpost"].as<uint32_t>());
    hostUTC += (60u << i) - 1;
    runUntil(sb, i+2, 10);
    TEST_ASSERT_EQUAL(i+1, hostHttpLog.size());
    ++hostUTC;
  }
  TEST_ASSERT_EQUAL(1, std::count_if(hostLog.begin(), hostLog.end(), [](const std::string& line){
    return line.find("Invalid resume") != std::string::npos;
  }));
  hostHttpReplies.push_back({200, "{\"time\":" + std::to_string(T0) + "}"});
  hostHttpReplies.push_back({200, "ok"});
  runUntil(sb, 4, 20);
  TEST_ASSERT_EQUAL(4, hostHttpLog.size());
  TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("time=" + std::to_string(T0) + "&", 0) == 0);
}

static void test_influx2_cursor_retries(){
  T0 = 2208988800u; buildLog(2); // exercise a real post beyond 2038
  std::string cfg = std::string(R"({"revision":1,"url":"http://x:8086","bucket":"b","orgid":"0123456789abcdef","authtoken":")") +
      std::string(88,'A') + "\",\"postInterval\":10,\"outputs\":" + OUTPUTS + "}";
  std::string csv = ",result,table,_time\r\n,_result,0,";
  for(const char* bad : {" 2208992400", "-1", "6503959696", "2208992400x", "4294967295", "", "2208992400.5", "2208992400,1"}){
    hostHttpLog.clear(); hostHttpReplies.clear(); hostUTC = T0 + 7200;
    influxDB2_uploader u;
    TEST_ASSERT_TRUE(u.config(cfg.c_str()));
    auto sb = hostServices.back();
    hostHttpReplies.push_back({200, csv + bad + "\r\n"});
    runUntil(sb, 2, 20);
    TEST_ASSERT_EQUAL_INT_MESSAGE(Uploader::delay_s, u._state, bad);
    TEST_ASSERT_EQUAL(1, hostHttpLog.size());
    hostUTC += 60;
    hostHttpReplies.push_back({200, "\r\n"}); // no sample in the most recent hour
    hostHttpReplies.push_back({200, csv + std::to_string(T0 + 3600) + "\r\n"});
    hostHttpReplies.push_back({204, ""});
    runUntil(sb, 4, 20);
    TEST_ASSERT_EQUAL(4, hostHttpLog.size());
    TEST_ASSERT_TRUE(hostHttpLog.back().body.find(std::to_string(T0 + 3600)) != std::string::npos);
  }
}

// Enough for one final frame; after its ACK there is no representable next batch.
static void test_emoncms_final_batch(){
  SD.reset();
  Current_log.~IotaLog(); new (&Current_log) IotaLog(256,5,365,24);
  Current_log.begin("/iotawatt/iotalog.log");
  constexpr uint32_t cursor = 4294967270u;
  for(unsigned i = 0; i <= 4; ++i){
    IotaLogRecord r{}; r.UNIXtime = cursor + 5*i; r.logHours = i / 720.;
    TEST_ASSERT_EQUAL(IotaLog::OK, Current_log.write(&r));
  }
  hostUTC = Current_log.lastKey();
  for(bool encrypted : {false,true}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    struct Probe : Emoncms_uploader { using Uploader::dataForPost; } u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig(encrypted ? "42" : "").c_str()));
    if(encrypted) emoncmsSavePosition(cursor, u.positionTarget());
    else hostHttpReplies.push_back({200, R"({"time":4294967270})"});
    hostHttpReplies.push_back({200, "ok"});
    auto sb = hostServices.back();
    runUntil(sb, encrypted ? 1 : 2, 20);
    TEST_ASSERT_EQUAL(encrypted ? 1 : 2, hostHttpLog.size());
    TEST_ASSERT_EQUAL_STRING("http://emoncms.lan/input/bulk", hostHttpLog.back().url.c_str());
    if(!encrypted){
      TEST_ASSERT_TRUE(hostHttpLog.back().body.rfind("time=4294967270&data=[[10,",0) == 0);
      runUntil(sb,3,10);
      TEST_ASSERT_EQUAL(2, hostHttpLog.size());
      TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
      TEST_ASSERT_FALSE(u.dataForPost());
    }
  }
}

static void test_emoncms_bad_resume_retries(void){
  hostUTC = UINT32_MAX - 5; // delay must not expire immediately near the last key
  for(const char* bad : {"-1", "4294967296", "2147483648x", "4294967295"}){
    hostHttpLog.clear(); hostHttpReplies.clear();
    Emoncms_uploader u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
    hostHttpReplies.push_back({200, std::string("{\"1\":{\"time\":") + bad + "}}"});
    runUntil(hostServices.back(), 2, 40);
    TEST_ASSERT_EQUAL_INT_MESSAGE(Uploader::delay_s, u._state, bad);
    TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());
  }
}

static void test_emoncms_plaintext(void){
  Emoncms_uploader* u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config(emoncmsConfig("").c_str()));
  uint32_t resume = T0 + 3600;
  char r[200]; snprintf(r, sizeof r, "{\"1\":{\"time\":%u,\"value\":100},\"3\":{\"time\":%u,\"value\":120}}", resume - 20, resume);
  hostHttpReplies.push_back({200, r});
  hostHttpReplies.push_back({200, "ok"});
  runUntil(hostServices.back(), 2);
  const HostHttpRequest& q = hostHttpLog[0];
  TEST_ASSERT_EQUAL_STRING("GET", q.method.c_str());
  TEST_ASSERT_EQUAL_STRING("http://emoncms.lan/input/get?node=house", q.url.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer 0123456789abcdef0123456789abcdef", q.headers.at("Authorization").c_str());
  const HostHttpRequest& w = hostHttpLog[1];
  TEST_ASSERT_EQUAL_STRING("http://emoncms.lan/input/bulk", w.url.c_str());
  // One post packs every pending interval up to the buffer limit: [dt,"node",output1,null,output3]
  // (output 2 isn't configured: null). Values trimmed of trailing zeros.
  char head[40]; snprintf(head, sizeof head, "time=%u&data=[", resume);
  TEST_ASSERT_TRUE(w.body.rfind(head, 0) == 0);
  size_t at = strlen(head); int frames = 0;
  while(at < w.body.size() && w.body[at] == '['){
    size_t end = w.body.find(']', at);
    uint32_t dt = 10 * (frames + 1);
    char want[64]; snprintf(want, sizeof want, "[%u,\"house\",%g,null,120]", dt, wattsAt(resume + dt));
    TEST_ASSERT_EQUAL_STRING(want, w.body.substr(at, end - at + 1).c_str());
    frames++; at = end + 1; if(w.body[at] == ',') at++;
  }
  TEST_ASSERT_TRUE(frames > 100);
  TEST_ASSERT_EQUAL_STRING("]", w.body.substr(at).c_str());
  delete u;
}

// The last accepted encrypted batch is younger than the periodic save.
// Save under the old target before reconfiguring or stopping the service.
static void test_emoncms_checkpoint(){
  struct Recent : Emoncms_uploader {
    void accepted(uint32_t key){ _lastSaved = key-10; _lastSent = key; }
  };
  enum { Reconfigure, End, Stop };
  for(auto action : {Reconfigure, End, Stop}){
    auto u = new Recent;
    TEST_ASSERT_TRUE(u->config(emoncmsConfig("42").c_str()));
    auto hash = u->positionTarget();
    uint32_t key = T0 + 10 * (action + 1);
    u->accepted(key);
    if(action == Stop){
      u->stop();
      TEST_ASSERT_EQUAL(key,emoncmsReadPosition(hash));
    } else if(action == Reconfigure){
      auto next = emoncmsConfig("43");
      next.replace(next.find("revision\":1")+10,1,"2");
      TEST_ASSERT_TRUE(u->config(next.c_str()));
      TEST_ASSERT_NOT_EQUAL(hash,u->positionTarget());
    }
    u->end();
    auto sb = hostServices.back();
    TEST_ASSERT_EQUAL(0,sb->service(sb));
    TEST_ASSERT_EQUAL(key,emoncmsReadPosition(hash));
  }
}

static void test_emoncms_encrypted(void){
  // Encrypted mode never sends the apikey: no resume query; the position comes from the SD card.
  uint32_t resume = T0 + 3600;
  { auto f = SD.create("/iotawatt/emoncms.pos"); std::string t = std::to_string(resume);
    f->writeAt(0, (const uint8_t*)t.data(), t.size()); f->size = t.size(); }
  Emoncms_uploader* u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config(emoncmsConfig("42").c_str()));
  hostHttpReplies.push_back({200, EMONCMS_REPLY});
  runUntil(hostServices.back(), 1);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, ESP.randomCalls, "Emoncms IV must be filled via ESP.random()");
  const HostHttpRequest& w = hostHttpLog[0];
  TEST_ASSERT_EQUAL_STRING("http://emoncms.lan/input/bulk", w.url.c_str());
  TEST_ASSERT_EQUAL_STRING("aes128cbc", w.headers.at("content-type").c_str());
  TEST_ASSERT_EQUAL_STRING(EMONCMS_BODY, w.body.c_str());                          // from Python (golden)
  TEST_ASSERT_EQUAL_STRING(EMONCMS_AUTH, w.headers.at("Authorization").c_str());
  // the matching reply is accepted: the next write follows
  hostHttpReplies.push_back({200, "ok"});
  hostUTC += 100; runUntil(hostServices.back(), 2);
  TEST_ASSERT_EQUAL_INT(2, hostHttpLog.size());
  for(auto& r : hostHttpLog)                                   // the apikey never goes out in the clear
    TEST_ASSERT_TRUE(r.headers.count("Authorization") == 0 || r.headers.at("Authorization").rfind("Bearer", 0) != 0);
  File pos = SD.open("/iotawatt/emoncms.pos");                 // the accepted post moved the saved position
  char buf[24] = {0}; pos.read((uint8_t*)buf, 23);
  char* end; TEST_ASSERT_TRUE(strtoul(buf, &end, 10) > resume);
  TEST_ASSERT_EQUAL_CHAR(' ', *end);                            // with its target's hash (S24)
  TEST_ASSERT_EQUAL_INT(8, (int)strlen(end + 1));
  delete u;
}

// S24: the saved position belongs to the Emoncms target it was posted to; another server's (or node's)
// position isn't used. The position file the accepted post wrote carries the target's hash.
static void test_emoncms_position_per_target(void){
  auto run = [&](const char* file) -> bool {                   // true if the saved position was used
    SD.reset(); hostLog.clear(); hostHttpLog.clear(); hostHttpReplies.clear();
    if(file){ auto f = SD.create("/iotawatt/emoncms.pos"); f->writeAt(0, (const uint8_t*)file, strlen(file)); f->size = strlen(file); }
    Current_log.begin("/iotawatt/iotalog.log");
    Emoncms_uploader* u = new Emoncms_uploader;
    TEST_ASSERT_TRUE(u->config(emoncmsConfig("42").c_str()));
    runUntil(hostServices.back(), 1);
    bool used = false; for(auto& l : hostLog) used |= l.find("(saved position)") != std::string::npos;
    delete u; delete hostServices.back(); hostServices.pop_back();
    return used;
  };
  std::string t = std::to_string(T0 + 3600);
  TEST_ASSERT_TRUE(run(t.c_str()));                                         // written before: accepted
  TEST_ASSERT_FALSE(run((t + " deadbeef").c_str()));                        // another target's
  TEST_ASSERT_FALSE(run("4294967295"));   // no room for the first frame
  TEST_ASSERT_FALSE(run("4294967296"));   // overflow is not a saved cursor
  TEST_ASSERT_FALSE(run((t + "x").c_str()));
  TEST_ASSERT_FALSE(run(nullptr));
}

static void test_base_config_validation(void){
  struct { const char* why; const char* json; } bad[] = {
    {"invalid url", "{\"revision\":1,\"url\":\"\",\"database\":\"d\",\"postInterval\":10,\"outputs\":[]}"},
    {"interval not a multiple of 5", "{\"revision\":1,\"url\":\"http://x\",\"database\":\"d\",\"postInterval\":7,\"outputs\":[]}"},
    {"no outputs", "{\"revision\":1,\"url\":\"http://x\",\"database\":\"d\",\"postInterval\":10}"},
    {"https without proxy", "{\"revision\":1,\"url\":\"https://x\",\"database\":\"d\",\"postInterval\":10,\"outputs\":[]}"},
    {"not json", "{\"revision\":1,"},
  };
  for(auto& b : bad){
    influxDB_uploader* u = new influxDB_uploader;
    TEST_ASSERT_FALSE_MESSAGE(u->config(b.json), b.why);
    delete u;
  }
}

// B113: setConfig ends an uploader whose configuration is invalid (through the registry's end()). One
// whose service never started was never freed: every save with the bad section leaked the object.
static void test_invalid_config_end_frees(void){
  const char* bad[] = {"{\"revision\":1,\"url\":\"http://x\",\"database\":\"d\",\"postInterval\":7,\"outputs\":[]}",
                       "{\"revision\":1,\"url\":\"https://x\",\"database\":\"d\",\"postInterval\":10,\"outputs\":[]}",
                       "{\"revision\":1,"};
  for(const char* json : bad){
    hostLog.clear(); hostLog.shrink_to_fit();                    // the message log's copies count too
    long before = liveAllocs.load();
    Uploader* u = new influxDB_uploader;
    TEST_ASSERT_FALSE(u->config(json));
    u->end();
    hostLog.clear(); hostLog.shrink_to_fit();
    TEST_ASSERT_EQUAL_INT_MESSAGE(before, liveAllocs.load(), json);
  }
}

static void test_revision_unchanged_is_a_no_op(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(7).c_str()));
  size_t services = hostServices.size();
  TEST_ASSERT_TRUE(u->config(influxV1Config(7, ",\"database\":\"other\"").c_str()));   // same revision: ignored
  TEST_ASSERT_EQUAL_INT(services, hostServices.size());
  delete u;
}

// B124: scripts refer to an integration by its place in the list. When the integrators change, an
// uploader whose own section is unchanged (same revision) must still rebuild its scripts.
static void test_integrations_changed_rebuilds(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(7).c_str()));
  integrationsGeneration++;                                     // setConfig: the integration list changed
  TEST_ASSERT_TRUE(u->config(influxV1Config(7, ",\"database\":\"other\"").c_str()));
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  runUntil(hostServices.back(), 1, 200);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog[0].body.find("db=other") != std::string::npos, "the uploader kept its old configuration");
  delete u;
}

// B124: the revision and the integration generation are remembered only when the configuration is
// taken. One that fails further down (here a bad URL) used to leave the new generation behind, so the
// next good configuration looked unchanged and the scripts stayed bound to the old list positions.
static void test_failed_config_remembers_nothing(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(7).c_str()));
  integrationsGeneration++;
  TEST_ASSERT_FALSE(u->config("{\"revision\":7,\"url\":\"\",\"database\":\"d\",\"postInterval\":10,\"outputs\":[]}"));
  TEST_ASSERT_TRUE(u->config(influxV1Config(7, ",\"database\":\"other\"").c_str()));
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  runUntil(hostServices.back(), 1, 200);
  TEST_ASSERT_EQUAL_INT(1, hostHttpLog.size());
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog[0].body.find("db=other") != std::string::npos, "the failed configuration kept the new generation");
  delete u;
}

static void test_no_wifi_no_requests(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  WiFi.connected = false;
  runUntil(hostServices.back(), 1, 200);
  TEST_ASSERT_EQUAL_INT(0, hostHttpLog.size());
  delete u;
}

static void test_status_json(void){
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  hostHttpReplies.push_back({500, "down"});
  runUntil(hostServices.back(), 1);
  for(int i = 0; i < 5; i++) hostServices.back()->service(hostServices.back());
  JsonDocument d; JsonObject o = d.to<JsonObject>();
  u->getStatusJson(o);
  TEST_ASSERT_EQUAL_STRING("influxDB", o["id"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("running", o["status"].as<const char*>());
  TEST_ASSERT_TRUE(String(o["message"].as<const char*>()).startsWith("Query failed, code 500"));
  delete u;
}

// B136: a server that keeps failing sets the status message on every attempt. influxDB v1 (query
// failed) and Emoncms (a reply that isn't "ok") replaced it without freeing the old one: one leak per try.
// After two warm-up failures, four more must not grow the heap.
static long allocsAfterFailures(serviceBlock* sb, int status, const char* body, int failures){
  for(int i = 0; i < failures; i++){
    hostHttpReplies.push_back({status, body});
    runUntil(sb, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, hostHttpLog.size(), "the uploader stopped retrying");
    for(int k = 0; k < 20; k++) sb->service(sb);               // it takes the reply in and sets the message
    hostHttpLog.clear(); hostLog.clear(); hostUTC += 300;      // the recorder's copies are the harness's memory
  }
  return liveAllocs.load();
}
static void test_failing_server_does_not_leak(void){
  hostHttpLog.reserve(16); hostLog.reserve(256);
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config().c_str()));
  serviceBlock* sb = hostServices.back();
  long before = allocsAfterFailures(sb, 500, "down", 2);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(0, (int32_t)(allocsAfterFailures(sb, 500, "down", 4) - before), "influxDB v1: a failed query leaked");
  delete u;

  Emoncms_uploader* e = new Emoncms_uploader;
  TEST_ASSERT_TRUE(e->config(emoncmsConfig("").c_str()));
  sb = hostServices.back();
  char r[120]; snprintf(r, sizeof r, "{\"1\":{\"time\":%u,\"value\":100}}", T0 + 3600);
  hostHttpReplies.push_back({200, r});                          // the query succeeds: then every write is refused
  runUntil(sb, 1);
  hostHttpLog.clear();
  before = allocsAfterFailures(sb, 200, "<html>wrong server</html>", 2);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(0, (int32_t)(allocsAfterFailures(sb, 200, "<html>wrong server</html>", 4) - before), "Emoncms: an invalid reply leaked");
  delete e;
  for(auto* b : hostServices) delete b;
  hostServices.clear(); hostLog.clear();
}

// B47: an uploader that ends deletes itself through Uploader*; everything it allocated must be freed.
static void uploaderLifecycle(int kind){
  Uploader* u = kind == 0 ? (Uploader*)new influxDB_uploader : kind == 1 ? (Uploader*)new influxDB2_uploader : (Uploader*)new Emoncms_uploader;
  std::string token(88, 'A');
  std::string cfg = kind == 0 ? influxV1Config(1, ",\"user\":\"u\",\"pwd\":\"p\",\"retp\":\"rp\",\"tagset\":[{\"key\":\"a\",\"value\":\"b\"}]") :
                    kind == 1 ? std::string("{\"revision\":1,\"url\":\"http://x:8086\",\"bucket\":\"b\",\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token +
                                "\",\"postInterval\":10,\"tagset\":[{\"key\":\"a\",\"value\":\"b\"}],\"outputs\":" + OUTPUTS + "}" :
                    emoncmsConfig("42");
  TEST_ASSERT_TRUE_MESSAGE(u->config(cfg.c_str()), cfg.c_str());
  serviceBlock* sb = hostServices.back();
  bool parked = !timeValid || !Boot::ledger.uploads();
  if(parked){
    TEST_ASSERT_EQUAL_UINT32(1000, sb->service(sb));
    TEST_ASSERT_TRUE(hostHttpLog.empty());
  }
  u->end();                         // delete_uploader() hands deletion to the scheduled instance
  uint32_t r = 1; for(int i = 0; i < 50 && r; i++) r = sb->service(sb);      // stopped_s with _end: delete this
  if(parked) TEST_ASSERT_TRUE(hostHttpLog.empty());
  TEST_ASSERT_EQUAL_UINT32(0, r);
  hostServices.pop_back(); delete sb;
  hostLog.clear(); hostHttpLog.clear(); hostHttpReplies.clear();   // the recorder's copies are the harness's memory
}

// B47/B51: an uploader that ends deletes itself through Uploader*; everything it allocated must be freed.
// One warm-up lifecycle per kind (one-time allocations), then five more must not grow the heap.
static void check_end_frees_everything(){
  hostServices.reserve(256); hostLog.reserve(256); hostHttpLog.reserve(256);   // harness storage: not the firmware's
  for(int kind = 0; kind < 3; kind++){
    uploaderLifecycle(kind);
    long before = liveAllocs.load();
    for(int i = 0; i < 5; i++) uploaderLifecycle(kind);
    char msg[48]; snprintf(msg, sizeof msg, "uploader kind %d leaked", kind);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(0, (int32_t)(liveAllocs.load() - before), msg);
  }
}

static void test_end_frees_everything(){ check_end_frees_everything(); }

static void test_end_before_anchor(){
  timeValid = false;
  for(int kind=0; kind<3; ++kind) uploaderLifecycle(kind);
  timeValid = true;
}

static void test_restricted_end_frees_everything(){
  Boot::ledger.tier = Boot::Restricted;
  check_end_frees_everything();      // includes the block and derived uploader in the allocation count
  TEST_ASSERT_EQUAL_UINT(Boot::Restricted, Boot::ledger.tier);
  Boot::ledger.tier = Boot::Normal;
}

// B65: a running uploader reconfigured without "outputs" frees them and stops; when it then ends, the
// destructor must not free them again (a double free since the destructors became virtual).
static void test_reconfig_without_outputs_then_end(void){
  for(int kind = 0; kind < 3; kind++){
    Uploader* u = kind == 0 ? (Uploader*)new influxDB_uploader : kind == 1 ? (Uploader*)new influxDB2_uploader : (Uploader*)new Emoncms_uploader;
    std::string token(88, 'A');
    std::string cfg = kind == 0 ? influxV1Config() :
                      kind == 1 ? std::string("{\"revision\":1,\"url\":\"http://x:8086\",\"bucket\":\"b\",\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token +
                                  "\",\"postInterval\":10,\"outputs\":" + OUTPUTS + "}" :
                      emoncmsConfig("42");
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    serviceBlock* sb = hostServices.back();
    std::string noOutputs = cfg;
    size_t at = noOutputs.find(",\"outputs\":");
    TEST_ASSERT_TRUE(at != std::string::npos);
    noOutputs.erase(at, noOutputs.find(']', at) + 1 - at);
    size_t rev = noOutputs.find("\"revision\":1");
    TEST_ASSERT_TRUE(rev != std::string::npos);
    noOutputs.replace(rev, 12, "\"revision\":2");
    TEST_ASSERT_FALSE_MESSAGE(u->config(noOutputs.c_str()), noOutputs.c_str());
    u->end();                                                   // what setConfig does next
    uint32_t r = 1; for(int i = 0; i < 50 && r; i++) r = sb->service(sb);
    TEST_ASSERT_EQUAL_UINT32(0, r);
    hostServices.pop_back(); delete sb;
    hostLog.clear(); hostHttpLog.clear(); hostHttpReplies.clear();
  }
}

// New settings while a batch waits for Wi-Fi or the HTTP slot, is on its way, or was just answered. The
// old batch and its answer are forgotten. Without its user ID a queued encrypted batch read a null hash.
static void test_emoncms_reconfigured_while_waiting(){
  enum { Wifi, Slot, Sent, Answered };
  for(int at : {Wifi, Slot, Sent, Answered}) for(std::string change : {"no user ID", "other server", "outputs"}){
    const std::string what = change + " at " + std::to_string(at);
    setUp(); hostHttpHeld = 0;
    Emoncms_uploader u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("42").c_str()));
    emoncmsSavePosition(T0 + 3600, u.positionTarget());
    auto sb = hostServices.back();
    WiFi.connected = at != Wifi; hostHttpBusy = at == Slot;
    hostHttpReplies.push_back({200, EMONCMS_REPLY});
    const int state = at < Sent ? Uploader::HTTPpost_s : at == Sent ? Uploader::HTTPwait_s : Uploader::checkWrite_s;
    for(int i = 0; i < 20 && u._state != state; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_MESSAGE(state, u._state, what.c_str());

    std::string cfg = emoncmsConfig(change == "no user ID" ? "" : "42", 2);
    cfg.insert(1, "\"begdate\":" + std::to_string(T0 + 1800) + ",");
    if(change == "other server") cfg.replace(cfg.find("emoncms.lan"), 11, "another.lan");
    if(change == "outputs") cfg.replace(cfg.find("@1"), 2, "@1*#2");
    TEST_ASSERT_TRUE(u.config(cfg.c_str()));
    TEST_ASSERT_EQUAL_MESSAGE(0, hostHttpHeld, what.c_str());
    sdRemove(EMONCMS_POSITION_FILE);                                        // the same server needs no file
    WiFi.connected = true; hostHttpBusy = false;
    hostHttpLog.clear(); hostHttpReplies.clear();
    ESP.randomCalls = 0;
    const bool plain = change == "no user ID";
    if(plain) hostHttpReplies.push_back({200, "{\"1\":{\"time\":" + std::to_string(T0 + 3000) + "}}"});
    runUntil(sb, plain ? 2 : 1, 50);
    TEST_ASSERT_EQUAL_MESSAGE(plain ? 2 : 1, hostHttpLog.size(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(plain ? 0 : 1, ESP.randomCalls, what.c_str());   // encrypted anew
    TEST_ASSERT_EQUAL_MESSAGE(T0 + (plain ? 3000 : change == "outputs" ? 3600 : 1800), lastPost(u), what.c_str());
    if(plain) TEST_ASSERT_EQUAL_STRING("GET", hostHttpLog[0].method.c_str());
  }
}

// A user ID added for the same server, node and key: go on from the same place, but the card gets no
// position before the server has taken something. Another user ID right after it starts fresh.
static void test_emoncms_user_id_added(){
  struct Peek : Emoncms_uploader { using Emoncms_uploader::checkpoint; std::string sha(){ return _base64Sha; } };
  static Peek* asked;
  for(bool another : {false, true}){
    setUp(); sdRemove(EMONCMS_POSITION_FILE);
    Peek u; asked = &u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
    hostHttpReplies.push_back({200, "{\"1\":{\"time\":" + std::to_string(T0 + 3600) + "}}"});
    auto sb = hostServices.back();
    runUntil(sb, 2);                                            // the second one, a batch, gets no answer
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("42", 2).c_str()));
    if(another) TEST_ASSERT_TRUE(u.config(emoncmsConfig("43", 3).insert(1, "\"begdate\":" + std::to_string(T0 + 1800) + ",").c_str()));
    u.checkpoint();
    TEST_ASSERT_FALSE(SD.exists(EMONCMS_POSITION_FILE));
    hostHttpReplies.push_back({200, "", {}, [](const HostHttpRequest&){ return asked->sha(); }});
    runUntil(sb, 3);
    const uint32_t from = T0 + (another ? 1800 : 3600);
    TEST_ASSERT_EQUAL(from, lastPost(u));
    sb->service(sb); sb->service(sb);
    TEST_ASSERT_GREATER_THAN(from, lastPost(u));
    if(!another) TEST_ASSERT_EQUAL(lastPost(u), emoncmsReadPosition(u.positionTarget()));
  }
}

// "stop" in the new settings: at once, without Wi-Fi and without asking the server first.
static void test_stop_while_waiting(){
  for(int kind = 0; kind < 3; ++kind){
    setUp();
    std::unique_ptr<Uploader> u(kind == 0 ? (Uploader*)new Emoncms_uploader : kind == 1 ? (Uploader*)new influxDB_uploader : (Uploader*)new influxDB2_uploader);
    std::string cfg = kind == 0 ? emoncmsConfig("") : kind == 1 ? influxV1Config() : influx2Config();
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    auto sb = hostServices.back();
    WiFi.connected = false;
    for(int i = 0; i < 5; ++i) sb->service(sb);
    cfg.replace(cfg.find("revision\":1") + 10, 1, "2").insert(1, "\"stop\":true,");
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    TEST_ASSERT_EQUAL(Uploader::stopped_s, u->_state);
    WiFi.connected = true;
    for(int i = 0; i < 20; ++i) sb->service(sb);
    TEST_ASSERT_TRUE(hostHttpLog.empty());
  }
}

// Rejected settings stop the uploader and must not leave the old server's position for the new one.
static void test_emoncms_rejected_settings(){
  sdRemove(EMONCMS_POSITION_FILE);
  auto u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config(emoncmsConfig("").c_str()));
  hostHttpReplies.push_back({200, "{\"1\":{\"time\":" + std::to_string(T0 + 3600) + "}}"});
  auto sb = hostServices.back();
  runUntil(sb, 2);
  std::string cfg = emoncmsConfig("42", 2);
  cfg.replace(cfg.find("emoncms.lan"), 11, "another.lan").replace(cfg.find("{\"name\":\"3\"") + 9, 1, "101");
  TEST_ASSERT_FALSE(u->config(cfg.c_str()));
  TEST_ASSERT_EQUAL(Uploader::stopped_s, u->_state);
  u->end();                                                     // what setConfig does next
  TEST_ASSERT_EQUAL(0, sb->service(sb));
  TEST_ASSERT_EQUAL(2, hostHttpLog.size());
  TEST_ASSERT_FALSE(SD.exists(EMONCMS_POSITION_FILE));
}

// B66: each new revision of an encrypted Emoncms config (with a userid) must not leak the hash buffer.
static void test_emoncms_reconfig_no_leak(void){
  Emoncms_uploader* u = new Emoncms_uploader;
  std::string cfg = emoncmsConfig("42");
  size_t rev = cfg.find("\"revision\":1");
  TEST_ASSERT_TRUE(rev != std::string::npos);
  auto withRevision = [&](int r){ std::string c = cfg; c.replace(rev, 12, "\"revision\":" + std::to_string(r)); return c; };
  TEST_ASSERT_TRUE(u->config(withRevision(1).c_str()));
  hostServices.back()->service(hostServices.back());            // running, as on the device (B100 otherwise)
  TEST_ASSERT_TRUE(u->config(withRevision(2).c_str()));
  long before = liveAllocs.load();
  for(int r = 3; r < 8; r++) TEST_ASSERT_TRUE(u->config(withRevision(r).c_str()));
  TEST_ASSERT_EQUAL_INT32(0, (int32_t)(liveAllocs.load() - before));
  delete u;
  for(auto* b : hostServices) delete b;
  hostServices.clear(); hostLog.clear();
}

// B136: the request URL was built in a 200-byte buffer, so a long server URL (or endpoint) was cut short
// and the request went to a truncated address. It is built whole now, and refuses to send an absurd one.
static void test_long_server_url_not_truncated(void){
  std::string longUrl = "http://influx.lan:8086/" + std::string(180, 'p') + "/marker";
  influxDB_uploader* u = new influxDB_uploader;
  std::string cfg = influxV1Config(1);
  size_t a = cfg.find("http://influx.lan:8086");
  cfg.replace(a, 22, longUrl);
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  hostHttpReplies.push_back({200, "{\"results\":[{\"statement_id\":0}]}"});
  hostHttpReplies.push_back({200, influxSeries("Main", T0 + 3600)});
  hostHttpReplies.push_back({204, ""});
  runUntil(hostServices.back(), 4, 400);
  std::string writeUrl;
  for(auto& q : hostHttpLog) if(q.url.find("/write") != std::string::npos) writeUrl = q.url;
  TEST_ASSERT_TRUE_MESSAGE(!writeUrl.empty(), "no write request was made");
  TEST_ASSERT_TRUE_MESSAGE(writeUrl.find("/marker/write") != std::string::npos, writeUrl.c_str());   // the tail survived
  TEST_ASSERT_TRUE_MESSAGE(writeUrl.find("db=iotawatt") != std::string::npos, writeUrl.c_str());
  delete u;
  for(auto* b : hostServices) delete b;
  hostServices.clear(); hostLog.clear();
}

// ... and an absurd one isn't sent: the uploader stops and says why, instead of retrying for ever.
static void test_absurd_server_url_stops(void){
  influxDB_uploader* u = new influxDB_uploader;
  std::string cfg = influxV1Config(1);
  cfg.replace(cfg.find("http://influx.lan:8086"), 22, "http://influx.lan:8086/" + std::string(600, 'p'));
  TEST_ASSERT_TRUE(u->config(cfg.c_str()));
  runUntil(hostServices.back(), 1, 200);
  hostUTC += 3600;
  runUntil(hostServices.back(), 1, 200);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, hostHttpLog.size(), "a URL over 500 characters was sent");
  JsonDocument d; JsonObject o = d.to<JsonObject>();
  u->getStatusJson(o);
  TEST_ASSERT_EQUAL_STRING("stopped", o["status"].as<const char*>());
  TEST_ASSERT_TRUE(String(o["message"].as<const char*>()).startsWith("URL too long"));
  TEST_ASSERT_TRUE(logged("URL longer than 500 characters"));
  delete u;
  for(auto* b : hostServices) delete b;
  hostServices.clear(); hostLog.clear();
}

// B100: configured twice before its service first ran: still one service, not two dispatchers.
static void test_one_service_per_uploader(void){
  size_t before = hostServices.size();
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config(influxV1Config(1).c_str()));
  TEST_ASSERT_TRUE(u->config(influxV1Config(2).c_str()));
  TEST_ASSERT_TRUE(u->config(influxV1Config(3).c_str()));
  TEST_ASSERT_EQUAL_INT(1, (int)(hostServices.size() - before));
  delete u;
  while(hostServices.size() > before){ delete hostServices.back(); hostServices.pop_back(); }
  hostLog.clear();
}

// Bad server replies: random codes and bodies must not crash or wedge the uploaders.
static void test_fuzz_server_replies(void){
  uint32_t seed = 77;
  auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
  const char* bodies[] = {"", "ok", "{", "{\"results\":[]}", "{\"results\":[{\"series\":[{\"columns\":[\"time\"],\"values\":[[]]}]}]}",
    "{\"results\":[{\"series\":[{\"columns\":[1],\"values\":[[\"x\"]]}]}]}", "\"Node does not exist\"", "{\"1\":{\"time\":\"x\"}}",
    ",result\r\n", ",_time\r\n,abc\r\n", "\r\n\r\n", "null", "[1,2,3]"};
  const int codes[] = {-4, -1, 0, 200, 204, 301, 400, 401, 404, 429, 500};   // B109: 429
  std::string token(88, 'A');
  for(int round = 0; round < 60; round++){
    setUp();
    int kind = round % 3;
    Uploader* u = kind == 0 ? (Uploader*)new influxDB_uploader : kind == 1 ? (Uploader*)new influxDB2_uploader : (Uploader*)new Emoncms_uploader;
    std::string cfg = kind == 0 ? influxV1Config() :
                      kind == 1 ? std::string("{\"revision\":1,\"url\":\"http://x:8086\",\"bucket\":\"b\",\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + token +
                                  "\",\"postInterval\":10,\"outputs\":" + OUTPUTS + "}" : emoncmsConfig(round % 2 ? "42" : "");
    TEST_ASSERT_TRUE(u->config(cfg.c_str()));
    for(int i = 0; i < 40; i++) hostHttpReplies.push_back({codes[rnd() % 11], bodies[rnd() % 13]});
    serviceBlock* sb = hostServices.back();
    for(int i = 0; i < 3000; i++){ sb->service(sb); if(i % 50 == 0) hostUTC += 30; }
    delete u;
  }
}

static void test_influx_read_faults_retry_same_interval(){
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
  auto sb = hostServices.back();
  for(int i=0; i<100 && u._state != Uploader::write_s; ++i) sb->service(sb);
  TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
  auto file = SD.data("/iotawatt/iotalog.log");
  IotaLogRecord bad;
  for(int i=0; i<65; i++) file->writeAt(i*256, (uint8_t*)&bad, 256);
  bad.UNIXtime = T0 + 10;
  int rc = Current_log.readKey(&bad);
  uint32_t retryOpen = sb->service(sb);
  buildLog(3); file = SD.data("/iotawatt/iotalog.log");
  hostUTC += 60;
  file->badSectors.insert(3); // +30: a partial batch already exists
  uint32_t retryNext = sb->service(sb);
  for(int i=1; i<6; i++){
    auto retry = sb->service(sb);
    TEST_ASSERT_TRUE(retry > retryNext); // still the same pending interval, increasing backoff
    retryNext = retry;
  }
  file->badSectors.clear();
  file->writeAt(4*256, (uint8_t*)&bad, 256); // +20 hole, lower physical sample still usable
  double invalid[] = {INFINITY, NAN};
  file->writeAt(8*256 + offsetof(IotaLogRecord, accum1), (uint8_t*)invalid, sizeof invalid);
  hostUTC += 60; runUntil(sb, 3);
  buildLog(3);
  TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, rc);
  TEST_ASSERT_TRUE(retryOpen > hostUTC - 120 && retryNext > hostUTC - 60);
  TEST_ASSERT_EQUAL_INT(3, hostHttpLog.size());
  std::string prefix = "Main value=100.00 " + std::to_string(T0+10) + "\nVolts value=120.00 " + std::to_string(T0+10) + "\n";
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find(prefix) == 0);
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find(prefix, 1) == std::string::npos);
  // No fields means no line at all, not even a bare timestamp.
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find(std::to_string(T0+30)) == std::string::npos);
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find("inf") == std::string::npos);
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find("nan") == std::string::npos);
}

// Reject a mixed batch, then one field repeatedly. Accept its sibling
// and every later timestamp. A request-wide failure must not consume data.
static void test_influx_isolate_bad_point(){
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
  auto sb = hostServices.back();
  runUntil(sb, 2);
  auto send = [&](int code, const char* reason){
    hostHttpReplies.push_back({code, reason});
    runUntil(sb, hostHttpLog.size()+1);
    sb->service(sb);
    auto next = sb->service(sb);
    auto wait = next > hostUTC ? next - hostUTC : 0;
    hostUTC += wait;
    return wait;
  };
  for(unsigned delay : {10,20,40,80,160,300,300}){
    TEST_ASSERT_EQUAL_UINT(delay, send(503, "unavailable"));
    TEST_ASSERT_TRUE(hostHttpLog.back().body == hostHttpLog[2].body);
  }
  for(int i=0; i<4; ++i) send(400, "invalid database");
  TEST_ASSERT_TRUE(hostHttpLog.back().body == hostHttpLog[2].body);
  TEST_ASSERT_LESS_OR_EQUAL(768, hostHttpLog[2].body.size());
  auto batch = lines(hostHttpLog[2].body);
  TEST_ASSERT_TRUE(batch.size() > 2);
  for(int i=0; i<2; ++i) send(400, "partial write: field type conflict");
  for(int i=0; i<3; ++i){
    send(400, "partial write: field type conflict");
    TEST_ASSERT_TRUE(hostHttpLog.back().body == batch[0] + "\n");
  }
  TEST_ASSERT_TRUE(logged("skipping rejected field"));
  send(204, "");
  TEST_ASSERT_TRUE(hostHttpLog.back().body == batch[1] + "\n");
  TEST_ASSERT_EQUAL_UINT(10, send(500, "down"));
  TEST_ASSERT_TRUE(lines(hostHttpLog.back().body).front() == batch[3]);
  for(int code : {422,204}){
    hostUTC += 86400;
    send(code,"field type conflict");
    TEST_ASSERT_TRUE(hostHttpLog.back().body == batch[2] + "\n"); // probe alone, no cursor movement
    send(500,"down");
    TEST_ASSERT_TRUE(lines(hostHttpLog.back().body).front() == batch[code == 204 ? 2 : 3]);
  }
}

static void test_influx_empty_expansion(){
  influxDB_uploader u;
  auto cfg = influxV1Config();
  cfg.erase(cfg.find("\"name\":\"Main\","), strlen("\"name\":\"Main\","));
  TEST_ASSERT_FALSE(u.config(cfg.c_str()));
  TEST_ASSERT_TRUE(logged("empty"));
  TEST_ASSERT_TRUE(hostServices.empty());
}

static void test_influx_point_oom(){
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config(1, ",\"heap\":true,\"tagset\":[{\"key\":\"site\",\"value\":\"foo\"}]").c_str()));
  auto sb = hostServices.back();
  for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
  for(int i=0; i<20 && u._state != Uploader::write_s; ++i) sb->service(sb);
  // Refuse every successive reqData.write() call in the batch (including mid-batch rows and the trailing heap line).
  int refused = 0;
  for(int at=0; at<32; ++at){
    xbuf::failWrite = at;
    auto next = sb->service(sb);
    xbuf::failWrite = -1;
    if(u._state == Uploader::HTTPpost_s) break;
    TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
    TEST_ASSERT_TRUE(next > hostUTC);
    hostUTC = next;
    ++refused;
  }
  TEST_ASSERT_GREATER_OR_EQUAL_INT(8, refused);
  // Reset state back to write_s via a clean 503 retry, then verify zero String::concat
  // allocations during handle_write_s(): even with String::failConcat = 0, batch building succeeds.
  hostHttpReplies.push_back({503, "busy"});
  runUntil(sb, 3);
  sb->service(sb);
  auto retryAt = sb->service(sb);
  if(retryAt > hostUTC) hostUTC = retryAt;
  TEST_ASSERT_EQUAL(Uploader::write_s, u._state);
  String::failConcat = 0;
  auto next = sb->service(sb);
  String::failConcat = -1;
  TEST_ASSERT_EQUAL_UINT32(1, next);
  TEST_ASSERT_EQUAL(Uploader::HTTPpost_s, u._state);
  runUntil(sb, 4);
  TEST_ASSERT_EQUAL(4, hostHttpLog.size());
  auto data = lines(hostHttpLog.back().body);
  auto first = "Main,site=foo value=100.00 " + std::to_string(T0+10);
  TEST_ASSERT_TRUE(!data.empty() && data.front() == first);
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find("heap,site=foo value=") != std::string::npos);
  TEST_ASSERT_FALSE(logged("skipping rejected"));
}

static void test_influx_zero_alloc_line_protocol_parity(){
  struct Probe : influxDB_uploader {
    bool build(String& out, Script* s, double v, uint32_t k, bool heap){ return point(out, s, v, k, heap); }
    String refBuild(Script* s, double v, uint32_t k, bool heap){
      String line;
      line.concat(heap ? "heap" : lpMeasurement(varStr(_measurement, s).c_str()).c_str());
      for(auto tag = _tagSet; tag; tag = tag->next){
        line.concat(","); line.concat(lpKey(tag->key).c_str());
        line.concat("="); line.concat(lpKey(varStr(tag->value, s).c_str()).c_str());
      }
      char suffix[64];
      snprintf(suffix, sizeof suffix, "=%.*f %u\n", heap ? 0 : s->precision(), v, k);
      line.concat(" ");
      line.concat(heap ? "value" : lpKey(varStr(_fieldKey, s).c_str()).c_str());
      line.concat(suffix);
      return line;
    }
  } u;
  std::string cfg = "{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://influx.lan:8086\",\"database\":\"iotawatt\","
    "\"postInterval\":10,\"measurement\":\"$device panel,1=2\",\"fieldkey\":\"$units,a=b $x\","
    "\"tagset\":[{\"key\":\"k=1, 2\",\"value\":\"$name, $device=3\"},{\"key\":\"plain\",\"value\":\"ok\"}],"
    "\"outputs\":[{\"name\":\"Line 1,A=B\",\"units\":\"Watts\",\"script\":\"@1\"}]}";
  TEST_ASSERT_TRUE(u.config(cfg.c_str()));
  Script s("Line 1,A=B", "Watts", "@1");
  for(bool heap : {false, true}){
    String got;
    TEST_ASSERT_TRUE(u.build(got, &s, 628.75, 1700000000u, heap));
    String want = u.refBuild(&s, 628.75, 1700000000u, heap);
    TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
  }
  // point(String&) still propagates String::concat and nothrow buffer allocation failures cleanly.
  String failLine;
  String::failConcat = 0;
  TEST_ASSERT_FALSE(u.build(failLine, &s, 628.75, 1700000000u, false));
  String::failConcat = -1;
  failNothrowAlloc = 0;
  TEST_ASSERT_FALSE(u.build(failLine, &s, 628.75, 1700000000u, false));
  failNothrowAlloc = -1;
  delete hostServices.back(); hostServices.pop_back();
}

static void test_influx_rowbuf_oom_backoff_and_recovery(){
  auto countOomLogs = [](){
    unsigned n = 0;
    for(auto& msg : hostLog) if(msg.find("out of memory") != std::string::npos) ++n;
    return n;
  };

  // When dataForPost() is false (already caught up), handle_write_s() returns early
  // without attempting to allocate the per-call row buffer.
  {
    influxDB_uploader idle;
    TEST_ASSERT_TRUE(idle.config(influxV1Config().c_str()));
    auto sb = hostServices.back();
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, Current_log.lastKey())});
    for(int i = 0; i < 40 && idle._state != Uploader::write_s; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, idle._state);
    failNothrowAlloc = 0;
    uint32_t next = sb->service(sb);
    int untouched = failNothrowAlloc;
    failNothrowAlloc = -1;
    TEST_ASSERT_EQUAL_UINT32(hostUTC + 1, next);
    TEST_ASSERT_EQUAL_INT(0, untouched);
    TEST_ASSERT_EQUAL_UINT(0, countOomLogs());
    delete sb; hostServices.pop_back();
  }

  hostHttpLog.clear(); hostHttpReplies.clear(); hostLog.clear();
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config(1, ",\"heap\":true,\"tagset\":[{\"key\":\"site\",\"value\":\"foo\"}]").c_str()));
  auto sb = hostServices.back();
  for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
  for(int i = 0; i < 40 && u._state != Uploader::write_s; ++i) sb->service(sb);
  TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
  size_t postsBefore = hostHttpLog.size();

  // Episode 1: three consecutive null row-buffer allocations back off exponentially
  // (10s, 20s, 40s) and log at most once across the entire backoff episode.
  for(uint32_t expectedDelay : {10u, 20u, 40u}){
    failNothrowAlloc = 0;
    uint32_t next = sb->service(sb);
    failNothrowAlloc = -1;
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    TEST_ASSERT_EQUAL_UINT32(hostUTC + expectedDelay, next);
    TEST_ASSERT_EQUAL_UINT(postsBefore, hostHttpLog.size());
    TEST_ASSERT_EQUAL_UINT(1, countOomLogs());
    hostUTC = next;
  }

  // Recovery: complete two consecutive POSTs and verify every interval is delivered
  // in strict sequence with no lost or duplicated rows.
  uint32_t expectedTs = T0 + 10;
  auto verifyPostBody = [&](const std::string& body){
    auto L = lines(body);
    TEST_ASSERT_TRUE(L.size() >= 3);
    size_t dataLines = L.size();
    if(L.back().find("heap,site=foo value=") == 0) --dataLines;
    TEST_ASSERT_TRUE(dataLines >= 2 && (dataLines % 2) == 0);
    for(size_t i = 0; i < dataLines; i += 2){
      char wantMain[128], wantVolts[128];
      snprintf(wantMain, sizeof wantMain, "Main,site=foo value=%.2f %u", wattsAt(expectedTs), expectedTs);
      snprintf(wantVolts, sizeof wantVolts, "Volts,site=foo value=120.00 %u", expectedTs);
      TEST_ASSERT_EQUAL_STRING(wantMain, L[i].c_str());
      TEST_ASSERT_EQUAL_STRING(wantVolts, L[i + 1].c_str());
      expectedTs += 10;
    }
  };

  for(int batch = 0; batch < 2; ++batch){
    hostHttpReplies.push_back({204, ""});
    runUntil(sb, hostHttpLog.size() + 1);
    verifyPostBody(hostHttpLog.back().body);
    for(int i = 0; i < 10 && u._state != Uploader::write_s; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
  }
  uint32_t afterTwoPosts = expectedTs;
  TEST_ASSERT_TRUE(afterTwoPosts > T0 + 50);

  // Episode 2: yield mid-batch on bingoTime (with oldRecord open), then hit two
  // consecutive null row-buffer allocations on continuation ticks. retryBuild() must
  // flush any partial batch, log once for this new episode, back off cleanly, and
  // recover without losing or duplicating a single row.
  {
    struct Guard { ~Guard(){ hostMicros = 0; bingoTime = 0x7FFFFFFF; } } guard;
    hostMicros = 0x00000100u; bingoTime = 0xFFFFFF00u;
    TEST_ASSERT_EQUAL_UINT32(10, sb->service(sb));
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
  }
  for(uint32_t expectedDelay : {10u, 20u}){
    failNothrowAlloc = 0;
    uint32_t next = sb->service(sb);
    failNothrowAlloc = -1;
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    TEST_ASSERT_EQUAL_UINT32(hostUTC + expectedDelay, next);
    TEST_ASSERT_EQUAL_UINT(2, countOomLogs());
    hostUTC = next;
  }

  hostHttpReplies.push_back({204, ""});
  runUntil(sb, hostHttpLog.size() + 1);
  verifyPostBody(hostHttpLog.back().body);
  TEST_ASSERT_TRUE(expectedTs > afterTwoPosts);
  TEST_ASSERT_FALSE(logged("skipping rejected"));
}

static void test_influx_bad_revision_stays_stopped(){
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  auto sb = hostServices.back();
  sb->service(sb);
  TEST_ASSERT_FALSE(u.config(influxV1Config(2, ",\"tagset\":[{\"key\":\"oops\"}]").c_str()));
  TEST_ASSERT_EQUAL(Uploader::stopped_s, u._state);
  runUntil(sb,1,10);
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  runUntil(sb,1,10);
  TEST_ASSERT_EQUAL(1,hostHttpLog.size());
}

static void test_influx_422_backlog(){
  hostUTC = Current_log.lastKey(); // the entire backlog is due
  influxDB2_uploader u;
  std::string cfg = std::string(R"({"revision":1,"url":"http://x:8086","bucket":"b","orgid":"0123456789abcdef","authtoken":")") +
      std::string(88,'A') + "\",\"postInterval\":10,\"outputs\":" + OUTPUTS + "}";
  TEST_ASSERT_TRUE(u.config(cfg.c_str()));
  hostHttpReplies.push_back({200, ",result,table,_measurement,_time\r\n,_result,0,Main," + std::to_string(T0) + "\r\n"});
  auto sb = hostServices.back();
  runUntil(sb,1);
  uint32_t expected = T0+10;
  for(int i=0; i<100 && expected < Current_log.lastKey(); ++i){
    for(int j=0; j<10 && u._state != Uploader::HTTPpost_s; ++j) sb->service(sb);
    TEST_ASSERT_EQUAL(Uploader::HTTPpost_s, u._state);
    // First two mixed, then three isolated Main rejections. No later
    // request may include Main, even on the next timestamp.
    if(i<5) hostHttpReplies.push_back({422, "partial write: field type conflict"});
    else hostHttpReplies.push_back({204,""});
    sb->service(sb); sb->service(sb);
    auto next = sb->service(sb); if(next > hostUTC) hostUTC = next;
    auto& body = hostHttpLog.back().body;
    if(i == 2) TEST_ASSERT_EQUAL(1, lines(body).size());
    if(i >= 5) for(auto& line : lines(body)){
      TEST_ASSERT_TRUE(line.find("Volts ") == 0);
      TEST_ASSERT_EQUAL_UINT32(expected, std::stoul(line.substr(line.rfind(' ')+1)));
      expected += 10;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), expected);
  printf("422 backlog: %zu POSTs, %u good points\n",hostHttpLog.size()-1,(expected-T0)/10-1);
  unsigned notes = 0;
  for(auto& msg : hostLog) if(msg.find("HTTP 422") != std::string::npos) ++notes;
  TEST_ASSERT_EQUAL(1, notes);
}

// A daily probe is a real write, even when the two outputs fit in one POST.
static void test_influx_restart_after_probe(){
  std::string probe, sibling;
  {
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
    auto sb = hostServices.back();
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
    for(int i=0; i<5; ++i) hostHttpReplies.push_back({422,"field type conflict"});
    hostHttpReplies.push_back({204,""}); // Volts at +10 after Main is quarantined
    runUntil(sb,8);
    TEST_ASSERT_EQUAL(8,hostHttpLog.size());
    auto batch = lines(hostHttpLog[2].body);
    TEST_ASSERT_TRUE(batch.size() >= 4);
    TEST_ASSERT_TRUE(hostHttpLog.back().body == batch[1]+"\n");
    sb->service(sb); sb->service(sb);
    hostUTC += 86400;
    hostHttpReplies.push_back({204,""});
    runUntil(sb,9);
    probe = hostHttpLog.back().body;
    TEST_ASSERT_TRUE(probe == batch[2]+"\n"); // only Main at +20
    sibling = batch[3]+"\n";
    sb->service(sb); sb->service(sb);
    delete sb; hostServices.pop_back();
  }
  // Restart before the production row. Discovery reports the accepted probe.
  influxDB_uploader restarted;
  TEST_ASSERT_TRUE(restarted.config(influxV1Config().c_str()));
  hostHttpReplies.push_back({200,influxSeries("Main",std::stoul(probe.substr(probe.rfind(' ')+1)))});
  hostHttpReplies.push_back({200,influxSeries("Volts",T0+10)});
  hostHttpReplies.push_back({204,""});
  runUntil(hostServices.back(),hostHttpLog.size()+3);
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog.back().body.find(sibling) == probe.size(), hostHttpLog.back().body.c_str());
  TEST_ASSERT_TRUE(hostHttpLog.back().body.find(probe) == 0);
}

static void test_influx_wide_record_retry(){
  influxDB_uploader u;
  auto cfg = influxV1Config();
  cfg.erase(cfg.find(OUTPUTS));
  cfg += "[";
  for(int i=0; i<40; ++i){
    if(i) cfg += ",";
    cfg += "{\"name\":\"meter-" + std::to_string(100+i) + "\",\"script\":\"@1\"}";
    // Boot after only the first chunk at +10 made it into Influx.
    hostHttpReplies.push_back({200, influxSeries("meter", i < 10 ? T0+10 : T0)});
  }
  TEST_ASSERT_TRUE(u.config((cfg+"]}").c_str()));
  for(int code : {204,503,204}) hostHttpReplies.push_back({code,""});
  runUntil(hostServices.back(), 43);
  TEST_ASSERT_EQUAL(43, hostHttpLog.size());
  TEST_ASSERT_TRUE(hostHttpLog[41].body == hostHttpLog[42].body);
  for(int i=40; i<=42; ++i) TEST_ASSERT_LESS_OR_EQUAL(768, hostHttpLog[i].body.size());
  auto points = lines(hostHttpLog[40].body + hostHttpLog[42].body);
  TEST_ASSERT_EQUAL(40, points.size());
  for(int i=0; i<40; ++i){
    auto expected = "meter-" + std::to_string(100+i) + " value=100.00 " + std::to_string(T0+10);
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), points[i].c_str());
  }
}

static void influxBacklog(bool outage){
  influxDB_uploader u;
  TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
  for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
  for(int i=0; i<120; i++) hostHttpReplies.push_back({204, ""});
  auto sb = hostServices.back();
  auto file = SD.data("/iotawatt/iotalog.log");
  uint32_t start = hostUTC = T0 + 4*3600;
  if(!outage) for(int i=3; i<=22; i++) file->badSectors.insert(i); // +30 through +225
  for(int i=0; i<800; i++){
    hostReadFail = outage && hostUTC - start < 180;
    auto next = sb->service(sb); if(next > hostUTC) hostUTC = next;
  }
  hostReadFail = false; file->badSectors.clear();
  TEST_ASSERT_TRUE(hostHttpLog.size() > 3);
  if(!outage) TEST_ASSERT_EQUAL_INT(2, lines(hostHttpLog[2].body).size()); // good prefix
  uint32_t expected = T0 + 10;
  for(size_t i=2; i<hostHttpLog.size(); i++){
    for(auto& line : lines(hostHttpLog[i].body)){
      if(line.find("Main ") != 0) continue;
      if(!outage && expected == T0+20) expected = T0+230; // both endpoints must be readable
      TEST_ASSERT_EQUAL_UINT32(expected, std::stoul(line.substr(line.rfind(' ')+1)));
      expected += 10;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(Current_log.lastKey(), expected);
  unsigned gaps = 0;
  for(auto& line : hostLog) if(line.find("log gap [") != std::string::npos) gaps++;
  TEST_ASSERT_EQUAL_UINT(outage ? 0 : 1, gaps);
}
static void test_influx_permanent_read_fault_posts_prefix_then_resumes(){ influxBacklog(false); }
static void test_influx_whole_log_outage_preserves_backlog(){ influxBacklog(true); }

static void test_bingo_wrap_influx_and_emoncms(void){
  // 71.58-min micros() wrap: before wrap (bingoTime wrapped into future), must NOT yield;
  // after wrap (micros wrapped past bingoTime in the past), MUST yield.
  struct Guard {
    ~Guard(){ hostMicros = 0; bingoTime = 0x7FFFFFFF; }
  } guard;
  {
    influxDB_uploader u;
    TEST_ASSERT_TRUE(u.config(influxV1Config().c_str()));
    for(auto m : {"Main", "Volts"}) hostHttpReplies.push_back({200, influxSeries(m, T0)});
    auto sb = hostServices.back();
    for(int i = 0; i < 40 && u._state != Uploader::write_s; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    // Past wrap: micros wrapped to 100, bingoTime is 256 us in the past -> must yield (10), not post.
    hostMicros = 0x00000100u; bingoTime = 0xFFFFFF00u;
    TEST_ASSERT_EQUAL_UINT32(10, sb->service(sb));
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    // Before wrap: micros near UINT32_MAX, bingoTime wrapped 4352 us ahead -> must NOT yield, builds POST.
    hostMicros = 0xFFFFFF00u; bingoTime = 0x00001000u;
    TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
    TEST_ASSERT_EQUAL_INT(Uploader::HTTPpost_s, u._state);
    delete sb; hostServices.pop_back();
  }
  {
    hostHttpLog.clear(); hostHttpReplies.clear();
    Emoncms_uploader u;
    TEST_ASSERT_TRUE(u.config(emoncmsConfig("").c_str()));
    char r[200]; snprintf(r, sizeof r, "{\"1\":{\"time\":%u,\"value\":100},\"3\":{\"time\":%u,\"value\":120}}", T0, T0);
    hostHttpReplies.push_back({200, r});
    auto sb = hostServices.back();
    for(int i = 0; i < 40 && u._state != Uploader::write_s; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    // Past wrap -> must yield (15), not build a post.
    hostMicros = 0x00000100u; bingoTime = 0xFFFFFF00u;
    TEST_ASSERT_EQUAL_UINT32(15, sb->service(sb));
    TEST_ASSERT_EQUAL_INT(Uploader::write_s, u._state);
    // Before wrap -> must NOT yield, builds POST.
    hostMicros = 0xFFFFFF00u; bingoTime = 0x00001000u;
    TEST_ASSERT_EQUAL_UINT32(1, sb->service(sb));
    TEST_ASSERT_EQUAL_INT(Uploader::HTTPpost_s, u._state);
    delete sb; hostServices.pop_back();
  }
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 23; T0 = (uint32_t)timegm(&t);
  for(int i = 0; i < 2; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[0]->_name = charstar("Volts");
  chans[1]->_type = channelTypePower;   chans[1]->_name = charstar("Main");
  inputChannel = chans; maxInputs = 2;
  buildLog(3);
  UNITY_BEGIN();
  RUN_TEST(test_influx_permanent_read_fault_posts_prefix_then_resumes);
  RUN_TEST(test_influx_whole_log_outage_preserves_backlog);
  RUN_TEST(test_influx_read_faults_retry_same_interval);
  RUN_TEST(test_influx_isolate_bad_point);
  RUN_TEST(test_influx_wide_record_retry);
  RUN_TEST(test_influx_restart_after_probe);
  RUN_TEST(test_influx_point_oom);
  RUN_TEST(test_influx_zero_alloc_line_protocol_parity);
  RUN_TEST(test_influx_rowbuf_oom_backoff_and_recovery);
  RUN_TEST(test_influx_empty_expansion);
  RUN_TEST(test_influx_bad_revision_stays_stopped);
  RUN_TEST(test_influx_422_backlog);
  RUN_TEST(test_influxdb_v1_query_and_write);
  RUN_TEST(test_influx_escaping_v1);
  RUN_TEST(test_influx_escaping_v2);
  RUN_TEST(test_influx_write_url_encoded);
  RUN_TEST(test_influx2_urls_encoded);
  RUN_TEST(test_influx_escape_helpers);
  RUN_TEST(test_influxdb_v1_failures_and_retry);
  RUN_TEST(test_http_deadline_releases_token);
  RUN_TEST(test_influxdb_v1_auth_failure_stops);
  RUN_TEST(test_credentials_not_logged);
  RUN_TEST(test_influxdb_v1_reconfigured_after_auth_failure);
  RUN_TEST(test_influxdb_v1_empty_database_starts_at_log_end);
  RUN_TEST(test_influxdb_v1_invalid_resume_retries);
  RUN_TEST(test_influxdb_v1_canned_replies_upload);
  RUN_TEST(test_influxdb_v2_query_and_write);
  RUN_TEST(test_influxdb_v2_rate_limited);
  RUN_TEST(test_influx_heap_line_both_versions);
  RUN_TEST(test_influxdb_v2_config_validation);
  RUN_TEST(test_emoncms_apikey_length);
  RUN_TEST(test_emoncms_input_number_bounded);
  RUN_TEST(test_emoncms_cursor_recovers);
  RUN_TEST(test_emoncms_bad_resume_retries);
  RUN_TEST(test_emoncms_plaintext);
  RUN_TEST(test_resume_before_retention);
  RUN_TEST(test_post_through_now);
  RUN_TEST(test_influx2_slow_clock);
  RUN_TEST(test_influx2_future_hides_backlog);
  RUN_TEST(test_influx2_lone_future_with_start);
  RUN_TEST(test_influx2_clock_step_between_windows);
  RUN_TEST(test_influx2_empty_slow_clock);
  RUN_TEST(test_influx2_slow_partial_row);
  RUN_TEST(test_saved_after_correction);
  RUN_TEST(test_resume_skew);
  RUN_TEST(test_resume_without_confirmed_time);
  RUN_TEST(test_late_clock_confirmation);
  RUN_TEST(test_influx_future_hides_backlog);
  RUN_TEST(test_future_resume);
  RUN_TEST(test_saved_before_retention);
  RUN_TEST(test_emoncms_encrypted);
  RUN_TEST(test_emoncms_checkpoint);
  RUN_TEST(test_emoncms_position_per_target);
  RUN_TEST(test_base_config_validation);
  RUN_TEST(test_invalid_config_end_frees);
  RUN_TEST(test_revision_unchanged_is_a_no_op);
  RUN_TEST(test_integrations_changed_rebuilds);
  RUN_TEST(test_failed_config_remembers_nothing);
  RUN_TEST(test_no_wifi_no_requests);
  RUN_TEST(test_status_json);
  RUN_TEST(test_failing_server_does_not_leak);
  RUN_TEST(test_end_frees_everything);
  RUN_TEST(test_end_before_anchor);
  RUN_TEST(test_restricted_end_frees_everything);
  RUN_TEST(test_reconfig_without_outputs_then_end);
  RUN_TEST(test_emoncms_reconfig_no_leak);
  RUN_TEST(test_emoncms_reconfigured_while_waiting);
  RUN_TEST(test_emoncms_user_id_added);
  RUN_TEST(test_stop_while_waiting);
  RUN_TEST(test_emoncms_rejected_settings);
  RUN_TEST(test_long_server_url_not_truncated);
  RUN_TEST(test_absurd_server_url_stops);
  RUN_TEST(test_one_service_per_uploader);
  RUN_TEST(test_bingo_wrap_influx_and_emoncms);
  RUN_TEST(test_fuzz_server_replies);
  RUN_TEST(test_emoncms_replacement_log);
  RUN_TEST(test_influx_first_record);
  RUN_TEST(test_emoncms_unsigned_resume);
  RUN_TEST(test_influx2_cursor_retries);
  RUN_TEST(test_influx2_scan_restarts_clean);
  RUN_TEST(test_emoncms_final_batch);
  return UNITY_END();
}
