// PVoutput uploader (not Uploader based): configuration, lifecycle and the PVoutput global, driven
// through its real state machine with the recording fake HTTP client.
#include <unity.h>
#include <functional>
#include <new>
#define IOTAWATT_HOST_INTEGRATOR
#include "host_uploader_deps.h"
#include "host_recovery.h"
extern "C" const char* __asan_default_options() { return "detect_leaks=0"; }
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#define IOTA_INTEGRATIONS_DIR "/iotawatt/integrations/"
#include "uploaders/PVoutput_uploader.cpp"
uint32_t logLastKey(){ return Current_log.lastKey(); }
#include "integrator.cpp"
static long hostArrayNews = 0;                 // live new[] allocations (B110: peek() leaked one per call)
void* operator new[](size_t n){ hostArrayNews++; void* p = malloc(n ? n : 1); if( ! p) throw std::bad_alloc(); return p; }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { void* p = malloc(n ? n : 1); if(p) hostArrayNews++; return p; }   // PVresponse
void  operator delete[](void* p) noexcept { if(p){ hostArrayNews--; free(p); } }
void  operator delete[](void* p, size_t) noexcept { if(p){ hostArrayNews--; free(p); } }
int hostDeleteUploaderCalls = 0;
bool delete_uploader(const char*){ hostDeleteUploaderCalls++; return false; }   // registry: PVoutput isn't in it

static uint32_t T0;
static IotaInputChannel* chans[2];
static const char* CFG = "{\"type\":\"pvoutput\",\"revision\":1,\"apikey\":\"0123456789abcdef0123456789abcdef01234567\","
                         "\"systemid\":\"12345\",\"interval\":5,\"reload\":false,"
                         "\"outputs\":[{\"name\":\"generation\",\"units\":\"Watts\",\"script\":\"@1\"}]}";

void setUp(void){ hostHttpLog.clear(); hostHttpReplies.clear(); hostServices.clear(); hostLog.clear(); hostUTC = T0 + 2 * 3600; WiFi.connected = true; }
void tearDown(void){ Boot::ledger.tier = Boot::Normal; }

// The batch endpoint echoes each submitted date and time with its status.
static const HostHttpReply accepted{200, "", {}, [](const HostHttpRequest& q){
  std::string ack;
  for(size_t i = 5; i < q.body.size(); ){
    if(!ack.empty()) ack += ';';
    ack += q.body.substr(i, 14) + ",1";
    auto end = q.body.find(';', i);
    if(end == std::string::npos) break;
    i = end + 1;
  }
  return ack;
}};

// B54: end() before the service ever ran deletes the instance at once; the global must not dangle.
static void test_end_unstarted_clears_global(void){
  PVoutput = new PVoutput_uploader();
  PVoutput->end();
  TEST_ASSERT_NULL(PVoutput);
}

// Run the service, letting scheduled times pass (the fake scheduler runs it back to back).
static void runSteps(serviceBlock* sb, int n){ for(int i = 0; i < n; i++){ uint32_t t = sb->service(sb); if(t > hostUTC) hostUTC = t; } }

// Another system while a batch waits for Wi-Fi or its answer: ask that system where it stands, and
// send it nothing built for the old one.
static void test_new_system_while_waiting(){
  for(bool wifi : {false, true}){
    setUp(); hostHttpHeld = 0;
    PVoutput = new PVoutput_uploader();
    TEST_ASSERT_TRUE(PVoutput->config(CFG));
    auto* sb = hostServices.back();
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123,01:00,100,100"});
    for(int i = 0; i < 50 && hostHttpLog.size() < 2; ++i) sb->service(sb);
    WiFi.connected = wifi;
    hostHttpReplies.push_back({0, ""});
    for(int i = 0; i < 50; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL(wifi, hostHttpHeld);
    std::string cfg(CFG);
    cfg.replace(cfg.find("\"revision\":1"), 12, "\"revision\":2").replace(cfg.find("\"12345\"") + 1, 5, "67890");
    TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
    TEST_ASSERT_EQUAL(0, hostHttpHeld);
    WiFi.connected = true;
    hostHttpLog.clear(); hostHttpReplies.clear();
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123,00:30,100,100"});
    for(int i = 0; i < 50 && hostHttpLog.size() < 3; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL(3, hostHttpLog.size());
    TEST_ASSERT_TRUE(hostHttpLog[0].url.find("getsystem.jsp") != std::string::npos);
    TEST_ASSERT_EQUAL_STRING("67890", hostHttpLog[2].headers.at("X-Pvoutput-SystemId").c_str());
    TEST_ASSERT_TRUE(hostHttpLog[2].body.rfind("data=20261123,00:30,", 0) == 0);
    PVoutput->end();
    TEST_ASSERT_EQUAL(0, sb->service(sb));
    hostServices.pop_back(); delete sb;
  }
}

// Stopped and started again, or told to reload, while a batch is still being built: its rows must not
// go out in front of the getsystem request.
static void test_start_over_while_building(){
  for(bool reload : {false, true}){
    size_t built = 0;
    for(int steps = 0; steps < 12; ++steps){
      setUp();
      PVoutput = new PVoutput_uploader();
      TEST_ASSERT_TRUE(PVoutput->config(CFG));
      auto* sb = hostServices.back();
      hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
      hostHttpReplies.push_back({200, "20261123,01:00,100,100"});
      for(int i = 0; i < 50 && hostHttpLog.size() < 2; ++i) sb->service(sb);
      for(int i = 0; i < steps; ++i) sb->service(sb);
      built += hostHttpLog.size() == 2;
      const size_t before = hostHttpLog.size();
      if(reload){
        std::string cfg(CFG);
        cfg.replace(cfg.find("\"revision\":1"), 12, "\"revision\":2").replace(cfg.find("\"reload\":false"), 14, "\"reload\":true");
        TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
      } else {
        PVoutput->stop();
        for(int i = 0; i < 3; ++i) sb->service(sb);
        PVoutput->restart();
      }
      for(int i = 0; i < 50; ++i) sb->service(sb);
      for(size_t i = before; i < hostHttpLog.size(); ++i) if(hostHttpLog[i].url.find("getsystem") != std::string::npos)
        TEST_ASSERT_EQUAL_STRING("donations=1", hostHttpLog[i].body.c_str());
      PVoutput->end();
      TEST_ASSERT_EQUAL(0, sb->service(sb));
      hostServices.pop_back(); delete sb;
    }
    TEST_ASSERT_GREATER_THAN(2, built);
  }
}

// B54: end() while running deletes the instance when the state machine stops; the global must not dangle.
// The server answers getsystem and getstatus, so the service reaches its upload loop.
static void test_end_running_clears_global(void){
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  timeValid = false;
  for(int i=0; i<10; ++i) TEST_ASSERT_EQUAL_UINT32(1000, sb->service(sb));
  timeValid = true;
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
  runSteps(sb, 20);
  TEST_ASSERT_TRUE(hostHttpLog.size() >= 2);
  PVoutput->end();
  for(int i = 0; i < 200 && PVoutput; i++) runSteps(sb, 1);
  TEST_ASSERT_NULL(PVoutput);
  delete sb;
}

static void test_restricted_end_clears_global(){
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  auto* sb = hostServices.back();
  Boot::ledger.tier = Boot::QueryTrial;
  runSteps(sb, 10);
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  PVoutput->end();
  uint32_t next = 1;
  for(int i = 0; next && i < 5; i++) next = sb->service(sb);
  TEST_ASSERT_EQUAL_UINT32(0, next);
  TEST_ASSERT_NULL(PVoutput);
  TEST_ASSERT_TRUE(hostHttpLog.empty());
  hostServices.pop_back(); delete sb;
}

// The setup page could save a blank key. Without a key or system ID PVOutput is
// removed, as if it weren't configured, whatever it was doing at that moment.
static void test_blank_credentials(void){
  const std::string cfg(CFG), key = "\"apikey\":\"0123456789abcdef0123456789abcdef01234567\",", system = "\"systemid\":\"12345\",";
  auto swap = [&](const std::string& from, const char* to){
    std::string s(cfg); s.replace(s.find(from), from.size(), to); s.replace(s.find("\"revision\":1"), 12, "\"revision\":2"); return s;
  };
  auto start = [&]{
    hostHttpLog.clear(); hostHttpReplies.clear(); hostUTC = History_log.lastKey();
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
    for(int i = 0; i < 40; i++) hostHttpReplies.push_back(accepted);
    PVoutput = new PVoutput_uploader();
    TEST_ASSERT_TRUE(PVoutput->config(CFG));
    return hostServices.back();
  };
  const int live = hostHttpLive;
  size_t most = 0;
  bool waiting = false;
  for(auto& blank : {swap(key,"\"apikey\":\"\","), swap(key,""), swap(key,"\"apikey\":\"\\u0000\","), swap(system,"\"systemid\":\"\","), swap(system,"")}){
    const auto services = hostServices.size();
    PVoutput = new PVoutput_uploader();
    TEST_ASSERT_FALSE(PVoutput->config(blank.c_str()));
    TEST_ASSERT_NULL(PVoutput);
    TEST_ASSERT_EQUAL(services, hostServices.size());
    // One step further each time, so also with a request queued and one waiting.
    for(int step = 0; step < 40; ++step) for(bool corrected : {false,true}){
      auto* sb = start();
      runSteps(sb, step);
      waiting |= hostHttpHeld > 0;
      auto sent = hostHttpLog.size();
      most = std::max(most, sent);
      TEST_ASSERT_FALSE(PVoutput->config(blank.c_str()));
      if(corrected){ // the service runs again: it carries on
        TEST_ASSERT_TRUE(PVoutput->config(CFG));
        runSteps(sb, 60);
        TEST_ASSERT_NOT_NULL(PVoutput);
        TEST_ASSERT_GREATER_THAN(2, hostHttpLog.size());
        PVoutput->end();
        sent = hostHttpLog.size();
      }
      TEST_ASSERT_EQUAL_UINT32(0, sb->service(sb));
      TEST_ASSERT_NULL(PVoutput);
      TEST_ASSERT_EQUAL(sent, hostHttpLog.size());
      TEST_ASSERT_EQUAL(live, hostHttpLive);
      TEST_ASSERT_EQUAL(0, hostHttpHeld);
      hostServices.pop_back(); delete sb;
    }
  }
  TEST_ASSERT_TRUE(waiting);
  TEST_ASSERT_GREATER_THAN(2, most); // getsystem, getstatus and an upload
}

// B55: end() while the server can't be reached (bad key, no internet) must still stop the service.
static void test_end_while_server_unreachable(void){
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  runSteps(sb, 20);                                          // no replies: getsystem keeps failing
  PVoutput->end();
  for(int i = 0; i < 200 && PVoutput; i++) runSteps(sb, 1);
  TEST_ASSERT_NULL(PVoutput);
  delete sb;
}

// B55: removed then re-added before the old instance stopped: it must keep running, not end itself.
static void test_readd_before_stop_keeps_running(void){
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  runSteps(sb, 5);
  PVoutput->end();                                           // config saved without pvoutput
  PVoutput_uploader* same = PVoutput;
  TEST_ASSERT_TRUE(PVoutput->config(CFG));                   // ... and saved again with it
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
  for(int i = 0; i < 20; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 300);
  TEST_ASSERT_EQUAL_PTR(same, PVoutput);                     // still the configured instance
  delete PVoutput;
  delete sb;
}

// B64: "stop" set at boot (the Stop button, then a restart), then Start: the service must initialise and
// talk to PVOutput, not loop on the upload step with no interval. Before the fix it never sent a request
// and ran back to back.
static void test_start_after_stopped_at_boot(void){
  std::string stopped = std::string(CFG); stopped.insert(stopped.size() - 1, ",\"stop\":true");
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(stopped.c_str()));
  serviceBlock* sb = hostServices.back();
  runSteps(sb, 20);
  TEST_ASSERT_EQUAL_INT(0, (int)hostHttpLog.size());          // stopped: nothing sent
  std::string started = std::string(CFG); started.replace(started.find("\"revision\":1"), 12, "\"revision\":2");
  TEST_ASSERT_TRUE(PVoutput->config(started.c_str()));        // Start (the web UI saves a new revision)
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
  for(int i = 0; i < 20; i++) hostHttpReplies.push_back(accepted);
  uint32_t start = hostUTC;
  runSteps(sb, 300);
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog.size() >= 2, "Start must reach getsystem/getstatus");
  TEST_ASSERT_TRUE_MESSAGE(hostUTC > start + 60, "the service must wait between uploads, not run back to back");
  delete PVoutput;
  delete sb;
}

// B110: PVresponse::peek() (used on every unrecognised reply, e.g. a 401 every minute for a wrong key)
// leaked its buffer. parseString() on a reply without the item read through a null pointer.
static void test_response_parsing(void){
  hostHttpReplies.push_back({401, "Unauthorized 401: Invalid API Key"});
  asyncHTTPrequest req; req.open("GET", "http://x"); req.send();
  PVresponse* r = new PVresponse(&req);
  long before = hostArrayNews;
  for(int i = 0; i < 10; i++) TEST_ASSERT_EQUAL_STRING("Unauthorized", r->peek(12).c_str());
  TEST_ASSERT_EQUAL_INT_MESSAGE(before, hostArrayNews, "peek() leaked");
  TEST_ASSERT_EQUAL_STRING("", r->parseString(0, 3).c_str());            // no such item
  TEST_ASSERT_EQUAL_UINT32(0, r->parseTime(0, 1));
  delete r;
}

// B110: replies too short or garbled (a captive portal, a proxy's error page) must not crash it: an
// interval of 0 from getsystem divided by zero, a getstatus without a comma read a null pointer.
static void test_garbled_replies(void){
  const char* system[] = {"x", "PVOutput System,1000,,,,,,,,,,,,,,0;;1", "PVOutput System", ""};
  for(const char* sys : system){
    setUp();
    PVoutput = new PVoutput_uploader();
    TEST_ASSERT_TRUE(PVoutput->config(CFG));
    serviceBlock* sb = hostServices.back();
    hostHttpReplies.push_back({200, sys});
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123"});                       // no time
    for(int i = 0; i < 10; i++) hostHttpReplies.push_back(accepted);
    runSteps(sb, 300);
    PVoutput->end();
    for(int i = 0; i < 400 && PVoutput; i++) runSteps(sb, 1);
    TEST_ASSERT_NULL_MESSAGE(PVoutput, sys);
    delete sb;
  }
}

// B110 (review): after a garbled getsystem the interval stays 0 (getsystem hasn't succeeded), so a stop
// and start asks getsystem again instead of resuming uploads with a made-up interval (B64's resume).
static void test_garbled_getsystem_then_restart(void){
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  hostHttpReplies.push_back({200, "x"});
  runSteps(sb, 20);
  TEST_ASSERT_TRUE(hostHttpLog.size() >= 1);
  std::string stopped = std::string(CFG); stopped.insert(stopped.size() - 1, ",\"stop\":true");
  stopped.replace(stopped.find("\"revision\":1"), 12, "\"revision\":2");
  TEST_ASSERT_TRUE(PVoutput->config(stopped.c_str()));
  hostUTC += 120; runSteps(sb, 50);
  std::string started = std::string(CFG); started.replace(started.find("\"revision\":1"), 12, "\"revision\":3");
  TEST_ASSERT_TRUE(PVoutput->config(started.c_str()));
  size_t n0 = hostHttpLog.size();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
  hostUTC += 120; runSteps(sb, 100);
  TEST_ASSERT_TRUE(hostHttpLog.size() > n0);
  TEST_ASSERT_TRUE_MESSAGE(hostHttpLog[n0].url.find("getsystem") != std::string::npos, hostHttpLog[n0].url.c_str());
  PVoutput->end();
  for(int i = 0; i < 400 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
}

// B119: with no status at PVOutput yet, posting starts at most 90 days back for donators (14 otherwise), PVOutput's
// limit. The lookback was "localTime() - UNIX_DAY * _donator ? 90 : 14" (14 or 90 seconds): it started
// at the beginning of the history log, years back, and spent days on "date too old" batches.
static void test_lookback_limit(void){
  hostLocalTime = T0 + 100 * 86400;                             // the history log (T0..T0+3h) is 100 days old
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({400, "Bad request 400: No status found"});
  for(int i = 0; i < 5; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 300);
  time_t limit = hostLocalTime - 90 * 86400;                   // the reply below makes it a donator: 90 days
  char want[9]; strftime(want, sizeof want, "%Y%m%d", gmtime(&limit));
  for(auto& q : hostHttpLog){
    size_t d = q.body.find("data=");
    if(q.url.find("addbatchstatus") == std::string::npos || d == std::string::npos) continue;
    std::string date = q.body.substr(d + 5, 8);
    TEST_ASSERT_TRUE_MESSAGE(date >= std::string(want), (date + " posted, before the 90-day limit " + want).c_str());
  }
  PVoutput->end();
  for(int i = 0; i < 400 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
  hostLocalTime = hostUTC;
}

// B128: a batch that failed for a transient reason (here the connection drops) is sent again from where
// it started. It used to be
// skipped: the upload loop carried on from the end of the refused batch, so those records were never posted.
static void failedBatchIsResent(int code, const char* reply){
  hostHttpLog.clear(); hostHttpReplies.clear();
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});      // getsystem
  hostHttpReplies.push_back({200, "20261123,02:00,100,100"});                     // getstatus: last posted
  hostHttpReplies.push_back({code, reply});                                       // the first batch is refused
  for(int i = 0; i < 10; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 400);
  std::vector<std::string> batches;
  for(auto& q : hostHttpLog){
    if(q.url.find("addbatchstatus") != std::string::npos && q.body.find("data=") != std::string::npos) batches.push_back(q.body);
  }
  TEST_ASSERT_TRUE_MESSAGE(batches.size() >= 2, reply);
  auto firstEntry = [](const std::string& b){
    size_t d = b.find("data=") + 5;
    size_t e = b.find(';', d);
    return b.substr(d, e == std::string::npos ? std::string::npos : e - d);
  };
  TEST_ASSERT_EQUAL_STRING_MESSAGE(firstEntry(batches[0]).c_str(), firstEntry(batches[1]).c_str(), reply);
  PVoutput->end();
  for(int i = 0; i < 400 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
}
static void test_no_future_status(){
  hostLocalTime = hostUTC = T0 + 7499;
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  auto sb = hostServices.back();
  hostHttpReplies = {{200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"}, {200, "20261123,02:00,100,100"}, accepted};
  for(int i = 0; i < 30; ++i) sb->service(sb);
  TEST_ASSERT_EQUAL(2, hostHttpLog.size());
  hostLocalTime = hostUTC = T0 + 8700;
  for(int i = 0; i < 6; ++i) sb->service(sb); // five rows queued, none sent
  hostLocalTime = hostUTC = T0 + 7500; // step back 20 minutes, first row still due
  runSteps(sb, 10);
  TEST_ASSERT_EQUAL(3, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING("20261123,02:00,1", accepted.respond(hostHttpLog.back()).c_str());
  PVoutput->end(); runSteps(sb, 1); delete sb;
}

static void test_clock_step_before_pv_restart(){
  for(bool reload : {false, true}){
    hostHttpLog.clear();
    hostLocalTime = hostUTC = T0 + 7499;
    PVoutput = new PVoutput_uploader();
    TEST_ASSERT_TRUE(PVoutput->config(CFG));
    auto sb = hostServices.back();
    hostHttpReplies = {{200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"}, {200, "20261123,02:00,100,100"}};
    for(int i = 0; i < 30; ++i) sb->service(sb);
    hostLocalTime = hostUTC = T0 + 8700;
    for(int i = 0; i < 6; ++i) sb->service(sb);
    hostLocalTime = hostUTC = T0 + 7500;
    if(reload){
      std::string cfg = CFG;
      cfg.replace(cfg.find("\"revision\":1"), 12, "\"revision\":2");
      cfg.replace(cfg.find("false"), 5, "true");
      TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
    } else {
      PVoutput->stop();
      runSteps(sb, 3);
      PVoutput->restart();
    }
    for(int i = 0; i < 10 && hostHttpLog.size() == 2; ++i) sb->service(sb);
    TEST_ASSERT_EQUAL(3, hostHttpLog.size());
    TEST_ASSERT_EQUAL_STRING("donations=1", hostHttpLog.back().body.c_str());
    PVoutput->end(); runSteps(sb, 1); delete sb;
  }
}

static void test_failed_batch_is_resent(void){
  failedBatchIsResent(-4, "connection lost");                                     // HTTP_FAILURE
  failedBatchIsResent(400, "Bad request 400: Load in progress");                  // LOAD_IN_PROGRESS
}

// #244: a 200 may not come from PVOutput. Only a complete, matching prefix counts.
static void test_batch_acknowledgement(){
  hostLocalTime = hostUTC = T0 + 10800;
  const HostHttpReply system{200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"};
  auto post = [&](const char* status, std::vector<HostHttpReply> replies){
    hostHttpLog.clear(); hostHttpReplies = {system, {200, status}};
    for(auto& reply : replies) hostHttpReplies.push_back(reply);
    PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(CFG));
    auto sb = hostServices.back(); hostServices.pop_back();
    for(int i = 0; i < 120 && !hostHttpReplies.empty(); ++i) runSteps(sb, 1);
    runSteps(sb, 2); // read and handle the last answer
    delete PVoutput; PVoutput = nullptr; delete sb;
    TEST_ASSERT_TRUE(hostHttpReplies.empty());
  };
  auto logs = [](const char* message){
    int n = 0; for(auto& line : hostLog) if(line.find(message) != std::string::npos) ++n;
    return n;
  };
  const char* last = "20261123,02:45,0,0";
  // An ordinary restart must resend the inverter's latest slot with our own readings.
  const auto before = hostUTC;
  post(last, {{200, "service unavailable"}, {200, "<html>OK</html>"}, system, {200, last}, accepted});
  TEST_ASSERT_EQUAL(7, hostHttpLog.size());
  TEST_ASSERT_EQUAL_STRING("20261123,02:45,1;20261123,02:50,1;20261123,02:55,1", accepted.respond(hostHttpLog[2]).c_str());
  TEST_ASSERT_EQUAL_STRING(hostHttpLog[2].body.c_str(), hostHttpLog[3].body.c_str());
  TEST_ASSERT_TRUE(hostHttpLog[4].url.find("getsystem") != std::string::npos);
  TEST_ASSERT_TRUE(hostHttpLog[5].url.find("getstatus") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("20261123,02:50,1;20261123,02:55,1", accepted.respond(hostHttpLog.back()).c_str());
  TEST_ASSERT_EQUAL(15 + 1800, hostUTC - before);
  TEST_ASSERT_EQUAL(1, logs("unconfirmed")); TEST_ASSERT_EQUAL(1, logs("resumed"));

  // Missing rows are retried. Neither order nor surrounding spaces change a field.
  post(last, {{200, " 20261123,02:50,0 ;\r\n 20261123 , 02:45 , 1 ;20261123,02:55,1 0"}, accepted});
  TEST_ASSERT_EQUAL_STRING("20261123,02:55,1", accepted.respond(hostHttpLog.back()).c_str());
  for(const char* bad : {"", "20261123,02:45,", "20261123,02:50,1", "20261123,02:45,10", "20261124,02:45,1"}){
    post(last, {{200, bad}, accepted});
    TEST_ASSERT_EQUAL_STRING(hostHttpLog[2].body.c_str(), hostHttpLog[3].body.c_str());
  }
}

// B134: a status reply dated in the future must not stall posting until the clock catches up (the
// up-to-date check compared the log against a point years ahead and returned, second after second).
static void test_future_status_date_is_clamped(void){
  hostLocalTime = hostUTC;
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "21000101,00:00,100,100"});         // the server says it is far ahead
  for(int i = 0; i < 10; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 400);
  bool posted = false;
  for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) posted = true;
  TEST_ASSERT_TRUE_MESSAGE(posted, "a future status date stalled posting");
  PVoutput->end();
  for(int i = 0; i < 400 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
}

// Bad configurations are rejected without crashing (each a fresh instance).
static void test_bad_configs(void){
  const char* bad[] = {"", "{", "[]", "{\"apikey\":5}", "{\"systemid\":\"1\"}",
    "{\"apikey\":\"k\",\"systemid\":\"1\",\"interval\":\"x\",\"outputs\":7}",
    "{\"apikey\":\"k\",\"systemid\":\"1\",\"outputs\":[{\"name\":\"voltage\",\"script\":\"@1+\"}]}", nullptr};
  for(int i = 0; bad[i]; i++){
    PVoutput_uploader* p = new PVoutput_uploader();
    p->config(bad[i]);
    for(auto* b : hostServices) delete b;
    hostServices.clear();
    delete p;
  }
}

// PVOutput has one slot per wall time. Check every five-minute label,
// cumulative Wh and midnight reset, both live and reloading the same History.
static void checkClockChange(uint32_t midnight, const char* date, int hours, bool reload){
  setUp();
  tzRule eastern; eastern.adjMinutes = 60;
  eastern.begPeriod.month = 3; eastern.begPeriod.instance = 2; eastern.endPeriod.month = 11;
  eastern.begPeriod.time = eastern.endPeriod.time = 120;
  timezoneRule = &eastern; localTimeDiff = -300;
  Current_log.end(); History_log.end(); SD.reset(); History_log.begin("/history.log");
  JsonDocument doc; deserializeJson(doc, CFG); doc["reload"] = reload;
  std::string cfg; serializeJson(doc, cfg);
  PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
  auto sb = hostServices.back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, std::string(date) + (reload ? ",23:55,0,0" : ",00:00,0,0")});
  for(int i = 0; i < 310; ++i) hostHttpReplies.push_back(accepted);
  for(int m = 0; m <= hours*60 + 5; ++m){
    IotaLogRecord r; hostUTC = r.UNIXtime = midnight + m*60; hostLocalTime = UTC2Local(hostUTC);
    r.logHours = m/60.0; r.accum1[1] = m*20; // 1200 W
    TEST_ASSERT_EQUAL(0, History_log.write(&r));
    if(!reload && m%5 == 0) runSteps(sb, 25);
  }
  runSteps(sb, 600);
  std::string sent;
  for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) sent += q.body.substr(5) + ";";
  PVoutput->end(); runSteps(sb, 1); delete sb;
  timezoneRule = nullptr; localTimeDiff = 0;
  for(auto& msg : hostLog) TEST_ASSERT_TRUE_MESSAGE(msg.find("unreadable") == std::string::npos, msg.c_str());
  size_t pos = 0;
  for(int m = 0; m <= 1440; m += 5){
    if(hours == 23 && m >= 120 && m < 180) continue;
    int end = m + 5;
    if(hours == 23 && m >= 180) end -= 60;
    if(hours == 25 && end >= 60) end += 60; // 00:55 ends at second 01:00
    char row[64];
    snprintf(row, sizeof row, "%08d,%02d:%02d,%d,1200,,,,;", atoi(date) + m/1440,
             m/60%24, m%60, m == 1440 ? 100 : end*20);
    TEST_ASSERT_EQUAL_STRING(row, sent.substr(pos, strlen(row)).c_str());
    pos += strlen(row);
  }
  TEST_ASSERT_EQUAL(pos, sent.size());
}
static void test_fall_back(){ for(bool reload : {false,true}) checkClockChange(1793505600,"20261101",25,reload); }
static void test_spring_forward(){ for(bool reload : {false,true}) checkClockChange(1772946000,"20260308",23,reload); }

// P0-6: a garbled PVOutput date with month 0 read kMonth2Date[-1]; day 0 gave the previous day.
static void test_unixtime_rejects_month_or_day_zero(void){
  TEST_ASSERT_EQUAL_UINT32(0, YYYYMMDD2Unixtime("20260015"));
  TEST_ASSERT_EQUAL_UINT32(0, YYYYMMDD2Unixtime("20261100"));
  TEST_ASSERT_EQUAL_UINT32(0, Unixtime(2026, 0, 15));
  TEST_ASSERT_EQUAL_UINT32(1767225600u, YYYYMMDD2Unixtime("20260101"));
  TEST_ASSERT_EQUAL_UINT32(1798675200u, YYYYMMDD2Unixtime("20261231"));
  TEST_ASSERT_EQUAL_UINT32(1835395200u, YYYYMMDD2Unixtime("20280229"));
}

// #142: replay across local midnight and the repeated hour, then rotate the
// integration without restarting PVOutput. The rebuilt log loses its oldest hour.
static void test_directional_day_totals(){
  tzRule eastern; eastern.adjMinutes = 60;
  eastern.begPeriod.month = 3; eastern.begPeriod.instance = 2; eastern.endPeriod.month = 11;
  eastern.begPeriod.time = eastern.endPeriod.time = 120;
  timezoneRule = &eastern; localTimeDiff = -300;
  const uint32_t midnight = 1793505600; // Nov 1 2026, Eastern
  Current_log.end(); History_log.end(); SD.reset();
  Current_log.begin("/current.log"); History_log.begin("/history.log");
  IotaLogRecord r; r.UNIXtime = midnight-86400; History_log.write(&r);
  r.UNIXtime = midnight-8*3600; Current_log.write(&r);
  JsonDocument doc;
  deserializeJson(doc, R"([{"name":"grid","script":"@1"}])");
  integrations = new ScriptSet(doc.as<JsonArray>());
  integrator grid; grid.config(integrations->first()); integrations->first()->setParm(&grid);
  auto sync = []{
    auto sb = hostServices.back(); sb->service(sb); TEST_ASSERT_EQUAL(0, sb->service(sb));
    delete sb; hostServices.pop_back();
  };
  sync();
  auto advance = [&](uint32_t end, double watts){
    while(r.UNIXtime < end){
      auto old = r; r.UNIXtime += 5; r.logHours += 1.0/720; r.accum1[1] += watts/720;
      Current_log.write(&r); grid.newLogEntry(&old, &r);
      if(r.UNIXtime % 60 == 0) History_log.write(&r);
    }
    hostUTC = end; hostLocalTime = UTC2Local(end);
  };
  advance(midnight, 1200);
  advance(midnight+11*3600, 2000);
  advance(midnight+17*3600, -1500);
  deserializeJson(doc, CFG); doc["reload"] = true; doc["begdate"] = UTC2Local(midnight)-300;
  doc["outputs"][0]["script"] = "!-grid|";
  doc["outputs"][1]["name"] = "consumption"; doc["outputs"][1]["script"] = "!+grid";
  std::string cfg; serializeJson(doc, cfg);
  PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
  auto sb = hostServices.back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
  hostHttpReplies.push_back({200, "20261101,16:00,100,100"});
  for(int i=0; i<30; ++i) hostHttpReplies.push_back(accepted);
  runSteps(sb, 500);
  TEST_ASSERT_EQUAL(integrator::resetStarted, grid.resetLog());
  advance(r.UNIXtime+300, 1200); runSteps(sb, 40); // still catching up
  advance(r.UNIXtime+300, 1200); sync();
  auto rebuilt = SD.data(IOTA_INTEGRATIONS_DIR "grid.log");
  rebuilt->failRead = rebuilt->reads + 1; // transient failure reading the new midnight
  runSteps(sb, 40);
  std::string sent;
  for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) sent += q.body;

  PVoutput->end(); runSteps(sb, 1); delete sb;
  delete integrations; integrations = nullptr; timezoneRule = nullptr; localTimeDiff = 0;
  TEST_ASSERT_TRUE(sent.find("20261101,15:55,9000,1500,22000,0,") != std::string::npos);
  TEST_ASSERT_TRUE(sent.find("20261031,23:55,,0,,1200,") != std::string::npos); // log starts after midnight
  TEST_ASSERT_TRUE(sent.find("20261101,00:00,0,0,167,2000,") != std::string::npos);
  TEST_ASSERT_TRUE(sent.find("20261101,16:00,,,,,,") != std::string::npos);
  TEST_ASSERT_TRUE(sent.find("20261101,16:05,9000,0,22200,1200,") != std::string::npos);
}

// Two days of 1.2 kW, then -600 W from 12:00 and nothing from 18:00 on the second.
// post() returns what PVOutput got. between() runs once the backlog is sent.
struct Days {
  IotaLogRecord r;
  uint32_t midnight = T0;
  void write(uint32_t from, uint32_t to){
    Current_log.end(); History_log.end(); SD.reset();
    Current_log.begin("/current.log"); History_log.begin("/history.log");
    r.UNIXtime = from; Current_log.write(&r); History_log.write(&r);
    until(to);
  }
  void until(uint32_t to){
    while(r.UNIXtime < to){
      const uint32_t at = r.UNIXtime;
      r.UNIXtime += 60; r.logHours += 1.0/60;
      r.accum1[1] += (at < midnight + 12*3600 ? 1200 : at < midnight + 18*3600 ? -600 : 0) / 60.0;
      IotaLogRecord c = r; Current_log.write(&c); History_log.write(&c);
    }
    hostUTC = to; hostLocalTime = UTC2Local(to);
  }
  std::string config(const char* script, int revision = 1){
    JsonDocument doc; deserializeJson(doc, CFG);
    doc["revision"] = revision; doc["reload"] = revision == 1; doc["begdate"] = midnight - 300;
    doc["outputs"][0]["name"] = "consumption"; doc["outputs"][0]["script"] = script;
    std::string text; serializeJson(doc, text); return text;
  }
  std::string post(const char* script, std::vector<int> codes = {}, std::function<void()> between = nullptr){
    PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(config(script).c_str()));
    auto sb = hostServices.back(); hostServices.pop_back();
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20200101,16:00,100,100"});
    for(int code : codes) hostHttpReplies.push_back(code == 200 ? accepted : HostHttpReply{code, "Bad request 400: Energy value too low"});
    for(int i = 0; i < 60; i++) hostHttpReplies.push_back(accepted);
    runSteps(sb, 900);
    if(between){ between(); runSteps(sb, 200); }
    std::string sent;
    for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) sent += "|" + q.body;
    PVoutput->end(); for(int i = 0; i < 50 && PVoutput; i++) runSteps(sb, 1);
    delete sb;
    return sent;
  }
};
static void sends(const std::string& sent, const char* row){ TEST_ASSERT_TRUE_MESSAGE(sent.find(row) != std::string::npos, row); }

// An integrator that these outputs don't use changes nothing for them: not on the
// first day of History, and not when History lost its midnight record.
static void test_plain_outputs_beside_an_integrator(){
  JsonDocument doc; deserializeJson(doc, R"([{"name":"grid","script":"@1"}])");
  integrations = new ScriptSet(doc.as<JsonArray>());
  integrator grid; integrations->first()->setParm(&grid);
  Days first; first.write(T0 + 3600, T0 + 7200);
  grid.config(integrations->first());
  auto sb = hostServices.back(); hostServices.pop_back();
  for(int i = 0; i < 5000 && sb->service(sb); i++){}
  delete sb;
  TEST_ASSERT_EQUAL_UINT32(T0 + 7200, grid.get_log()->lastKey());
  sends(first.post("@1"), "20261123,01:50,,,1100,1200,");
  hostHttpLog.clear(); hostHttpReplies.clear();
  sends(first.post("!+grid"), "20261123,01:50,,,,1200,");   // power, but no total since midnight
  hostHttpLog.clear(); hostHttpReplies.clear();
  Days days; days.write(T0 - 86400, T0 + 7200);
  auto file = SD.data("/history.log");
  uint32_t at = 0, zero = 0;
  for(uint32_t p = 0, k; p < file->size; p += 256){ file->readAt(p, (uint8_t*)&k, 4); if(k == T0) at = p; }
  TEST_ASSERT_TRUE(at);
  file->writeAt(at, (uint8_t*)&zero, sizeof zero);
  History_log.end(); History_log.begin("/history.log");
  sends(days.post("@1"), "20261123,01:50,,,2320,1200,");     // 2300 Wh and the minute before
  delete integrations; integrations = nullptr;
}

// PVOutput takes no energy below an earlier value. Such a batch was sent every
// half hour for ever. Now the same rows follow with the power only.
static void test_refused_energy_is_left_out(){
  Days days; days.write(T0 - 86400, T0 + 7200);
  const auto sent = days.post("@1", {200, 400});
  sends(sent, "|data=20261123,00:00,,,100,1200,");
  sends(sent, "|data=20261123,00:00,,,,1200,");
  TEST_ASSERT_TRUE(sent.find("20261123,00:00,,,,1200,") > sent.find("20261123,00:00,,,100,1200,"));
  hostHttpLog.clear(); hostHttpReplies.clear();
  // Refused for another reason too: as before, wait and start from its answer.
  const uint32_t before = hostUTC;
  days.post("@1", {200, 400, 400});
  TEST_ASSERT_TRUE(hostUTC - before >= 1800);
}

// The rows PVOutput got from this request on, one per line.
static std::string rowsFrom(size_t first){
  std::string rows;
  for(size_t i = first; i < hostHttpLog.size(); i++)
    if(hostHttpLog[i].url.find("addbatchstatus") != std::string::npos) rows += "|" + hostHttpLog[i].body.substr(5);
  return rows;
}
// One live row is refused. then() runs before the next request goes out.
static std::string refusedLive(int code, const char* text, std::function<void(Days&)> then, bool lost = false, bool early = false){
  hostHttpLog.clear(); hostHttpReplies.clear();
  Days days; days.write(T0 - 86400, T0 + 7200);
  PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(days.config("@1").c_str()));
  auto sb = hostServices.back(); hostServices.pop_back();
  auto ready = [&]{ hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"}); hostHttpReplies.push_back({200, "20261123,01:50,100,100"}); };
  ready(); for(int i = 0; i < 4; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 600);
  hostHttpReplies.clear();
  hostHttpReplies.push_back({code, text});
  if(lost) hostHttpReplies.push_back({-4, "connection lost"});
  days.until(T0 + 7500);
  const size_t first = hostHttpLog.size();
  auto until = [&](size_t requests){ for(int i = 0; i < 300 && hostHttpLog.size() < first + requests; i++) runSteps(sb, 1); };
  until(lost ? 2 : 1);
  for(uint32_t before = hostUTC; !early && hostUTC < before + 15; ){ before = hostUTC; runSteps(sb, 1); }   // its answer starts a pause
  then(days);
  if(std::string(text).find("Energy") == std::string::npos) ready();   // it asks for the last status again
  for(int i = 0; i < 40; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 300);
  const auto rows = rowsFrom(first);
  PVoutput->end(); for(int i = 0; i < 50 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
  return rows;
}

// Only the refused rows lose their energy, not what is measured until they are sent.
static void test_rows_after_a_refused_one_keep_energy(){
  for(bool lost : {false, true}){
    const auto sent = refusedLive(400, "Bad request 400: Energy value too low", [](Days& d){ d.until(T0 + 8400); }, lost);
    sends(sent, "|20261123,02:00,,,2500,1200,");
    sends(sent, "|20261123,02:00,,,,1200,,|");             // alone, as it was refused
    sends(sent, "20261123,02:05,,,2600,1200,");
    sends(sent, "20261123,02:10,,,2700,1200,");
  }
}

// A new configuration or a restart starts over with the energy.
static void test_a_new_configuration_forgets_the_refusal(){
  const char* low = "Bad request 400: Energy value too low";
  for(bool early : {false, true}){                         // also while the refused request is under way
    const auto sent = refusedLive(400, low, [](Days& d){
      TEST_ASSERT_TRUE(PVoutput->config(d.config("@1*#2", 2).c_str()));
      hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
      hostHttpReplies.push_back({200, "20261123,01:55,100,100"});
    }, false, early);
    sends(sent, "20261123,02:00,,,5000,2400,");
  }
  const auto sent = refusedLive(400, low, [](Days& d){    // Reload starts over
    std::string cfg = d.config("@1", 2); cfg.replace(cfg.find("\"reload\":false"), 14, "\"reload\":true");
    TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123,02:00,100,100"});
  });
  sends(sent.substr(1), "20261123,01:55,,,2400,1200,");
  sends(sent.substr(1), "20261123,02:00,,,2500,1200,");
}

// Without energy more rows fit in a request. They must not join the refused ones.
static void test_a_full_batch_is_repeated_as_it_was(){
  hostHttpLog.clear(); hostHttpReplies.clear();
  Days days; days.write(T0 - 86400, T0 + 8*3600);
  JsonDocument doc; deserializeJson(doc, days.config("@1"));
  for(int i = 1; i < 7; i++){ auto o = doc["outputs"].add<JsonObject>(); o["name"] = "extended_" + std::to_string(i); o["units"] = "Wh"; o["script"] = "@1*#1000"; }
  std::string cfg; serializeJson(doc, cfg);
  PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
  auto sb = hostServices.back(); hostServices.pop_back();
  hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"}); hostHttpReplies.push_back({200, "20200101,16:00,100,100"});
  hostHttpReplies.push_back(accepted); hostHttpReplies.push_back({400, "Bad request 400: Energy value too low"});
  for(int i = 0; i < 20; i++) hostHttpReplies.push_back(accepted);
  runSteps(sb, 900);
  std::vector<std::string> sent;
  for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) sent.push_back(q.body.substr(5));
  TEST_ASSERT_TRUE(sent.size() > 3);
  auto last = [](const std::string& b){ return b.substr(b.rfind(';') + 1, 14); };
  TEST_ASSERT_TRUE(sent[1].size() >= 2900 && sent[2].size() < sent[1].size() - 60);
  TEST_ASSERT_EQUAL_STRING(last(sent[1]).c_str(), last(sent[2]).c_str());
  TEST_ASSERT_TRUE_MESSAGE(sent[3].substr(14, 3) == ",,," && sent[3][17] != ',', sent[3].substr(0, 40).c_str());
  PVoutput->end(); for(int i = 0; i < 50 && PVoutput; i++) runSteps(sb, 1);
  delete sb;
}

// The refused rows contain the clock change: the same labels again, then energy.
static void test_a_refused_batch_across_a_clock_change(){
  tzRule eastern; eastern.adjMinutes = 60;
  eastern.begPeriod.month = 3; eastern.begPeriod.instance = 2; eastern.endPeriod.month = 11;
  eastern.begPeriod.time = eastern.endPeriod.time = 120;
  for(uint32_t midnight : {1772946000u, 1793505600u}){     // March 8 and November 1, 2026
    setUp();
    timezoneRule = &eastern; localTimeDiff = -300;
    Days days; days.midnight = midnight; days.write(midnight - 86400, midnight + 12*3600);
    const uint32_t local = UTC2Local(midnight);
    JsonDocument doc; deserializeJson(doc, days.config("@1")); doc["begdate"] = local;
    std::string cfg; serializeJson(doc, cfg);
    PVoutput = new PVoutput_uploader(); TEST_ASSERT_TRUE(PVoutput->config(cfg.c_str()));
    auto sb = hostServices.back(); hostServices.pop_back();
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"}); hostHttpReplies.push_back({200, "20200101,16:00,100,100"});
    std::vector<std::string> sent;
    // The first request holds the change.
    hostHttpReplies.push_back({400, "Bad request 400: Energy value too low"});
    for(int i = 0; i < 20; i++) hostHttpReplies.push_back(accepted);
    runSteps(sb, 900);
    for(auto& q : hostHttpLog) if(q.url.find("addbatchstatus") != std::string::npos) sent.push_back(q.body.substr(5));
    PVoutput->end(); for(int i = 0; i < 50 && PVoutput; i++) runSteps(sb, 1);
    delete sb; timezoneRule = nullptr; localTimeDiff = 0;
    size_t at = 0; while(at + 1 < sent.size() && sent[at].substr(0, 14) != sent[at + 1].substr(0, 14)) at++;
    TEST_ASSERT_TRUE(at + 2 < sent.size());
    auto labels = [](const std::string& b){ std::string l; for(size_t p = 0; p != std::string::npos; p = b.find(';', p + 1)) l += b.substr(p + (p > 0), 14) + " "; return l; };
    TEST_ASSERT_EQUAL_STRING(labels(sent[at]).c_str(), labels(sent[at + 1]).c_str());
    TEST_ASSERT_TRUE(labels(sent[at]).find(",01:55") != std::string::npos && labels(sent[at]).find(",03:00") != std::string::npos);
    TEST_ASSERT_TRUE(sent[at + 1].find(",,,,1200,") != std::string::npos);
    for(size_t p = 0; p != std::string::npos; p = sent[at + 1].find(';', p + 1)) TEST_ASSERT_EQUAL_STRING(",,,,", sent[at + 1].substr(p + (p > 0) + 14, 4).c_str());
    TEST_ASSERT_TRUE(sent[at + 2].substr(14, 3) == ",,," && sent[at + 2][17] != ',');
  }
}

// These say nothing about the energy: no second try, wait as before.
static void test_other_refusals_get_no_second_try(){
  for(auto& [code, text] : {std::pair<int,const char*>{401, "Unauthorized 401: Invalid API Key"}, {400, "Bad request 400: Moon Powered"}}){
    const auto sent = refusedLive(code, text, [](Days&){
      TEST_ASSERT_TRUE(hostLog.size() && hostLog.back().find("upload") != std::string::npos);
      TEST_ASSERT_TRUE(hostUTC >= T0 + 7500 + 1800);
    });
    TEST_ASSERT_TRUE_MESSAGE(sent.find("20261123,02:00,,,,") == std::string::npos, sent.c_str());
  }
}

// Damaged records can hold values whose difference is no number.
static void test_infinite_energy_is_left_out(){
  hostHttpLog.clear(); hostHttpReplies.clear();
  Days days; days.write(T0 - 86400, T0 - 60);
  days.r.accum1[1] = -1.7e308;
  for(int m = 0; m <= 60; m++){
    days.r.UNIXtime = T0 + m*60; days.r.logHours += 1.0/60;
    if(m) days.r.accum1[1] = 1.7e308;
    IotaLogRecord c = days.r; Current_log.write(&c); History_log.write(&c);
  }
  hostUTC = T0 + 3600; hostLocalTime = hostUTC;
  const auto sent = days.post("@1");
  sends(sent, "20261123,00:30,,,,0,");
  TEST_ASSERT_TRUE(sent.find("inf") == std::string::npos);
}

static void test_negative_energy_is_left_out(){
  Days days; days.write(T0 - 86400, T0 + 86400 - 3600);
  days.midnight = T0;
  const auto sent = days.post("@1-#0");
  sends(sent, "20261123,11:50,,,14300,1200,");
  sends(sent, "20261123,20:00,,,10800,0,");
  Days more; more.midnight = T0 - 43200; more.write(T0 - 86400, T0 + 86400 - 3600);
  hostHttpLog.clear(); hostHttpReplies.clear();
  more.midnight = T0 - 43200;
  sends(more.post("@1"), "20261123,20:00,,,,0,");             // -3600 Wh since midnight
}

// The midnight total belongs to the script it was made with, integrators or not.
static void test_changed_script_gets_its_own_midnight(){
  Days days; days.write(T0 - 86400, T0 + 7200);
  const auto sent = days.post("@1", {}, [&]{
    TEST_ASSERT_TRUE(PVoutput->config(days.config("@1*#3", 2).c_str()));
    hostHttpReplies.clear();                                // new settings: it asks where the system stands
    hostHttpReplies.push_back({200, "PVOutput System,1000,,,,,,,,,,,,,,5;;1"});
    hostHttpReplies.push_back({200, "20261123,01:55,100,100"});
    for(int i = 0; i < 20; i++) hostHttpReplies.push_back(accepted);
    days.until(T0 + 10800);
  });
  sends(sent, "20261123,01:50,,,2300,1200,");
  sends(sent, "20261123,02:30,,,9300,3600,");
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 23; T0 = (uint32_t)timegm(&t);
  for(int i = 0; i < 2; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[1]->_type = channelTypePower;
  inputChannel = chans; maxInputs = 2;
  SD.reset(); Current_log.begin("/iotawatt/iotalog.log"); History_log.begin("/iotawatt/histlog.log");
  IotaLogRecord r; for(uint32_t ts = T0; ts <= T0 + 3 * 3600; ts += 5){ r.UNIXtime = ts; r.logHours = (ts - T0) / 3600.0; Current_log.write(&r);
    if(ts % 60 == 0) History_log.write(&r); }
  UNITY_BEGIN();
  RUN_TEST(test_end_unstarted_clears_global);
  RUN_TEST(test_end_running_clears_global);
  RUN_TEST(test_blank_credentials);
  RUN_TEST(test_new_system_while_waiting);
  RUN_TEST(test_start_over_while_building);
  RUN_TEST(test_end_while_server_unreachable);
  RUN_TEST(test_readd_before_stop_keeps_running);
  RUN_TEST(test_start_after_stopped_at_boot);
  RUN_TEST(test_bad_configs);
  RUN_TEST(test_restricted_end_clears_global);
  RUN_TEST(test_response_parsing);
  RUN_TEST(test_garbled_replies);
  RUN_TEST(test_garbled_getsystem_then_restart);
  RUN_TEST(test_lookback_limit);
  RUN_TEST(test_no_future_status);
  RUN_TEST(test_clock_step_before_pv_restart);
  RUN_TEST(test_failed_batch_is_resent);
  RUN_TEST(test_future_status_date_is_clamped);
  RUN_TEST(test_batch_acknowledgement);
  RUN_TEST(test_fall_back);
  RUN_TEST(test_spring_forward);
  RUN_TEST(test_unixtime_rejects_month_or_day_zero);
  RUN_TEST(test_changed_script_gets_its_own_midnight);
  RUN_TEST(test_directional_day_totals);
  RUN_TEST(test_plain_outputs_beside_an_integrator);
  RUN_TEST(test_refused_energy_is_left_out);
  RUN_TEST(test_rows_after_a_refused_one_keep_energy);
  RUN_TEST(test_a_new_configuration_forgets_the_refusal);
  RUN_TEST(test_a_full_batch_is_repeated_as_it_was);
  RUN_TEST(test_a_refused_batch_across_a_clock_change);
  RUN_TEST(test_other_refusals_get_no_second_try);
  RUN_TEST(test_infinite_energy_is_left_out);
  RUN_TEST(test_negative_energy_is_left_out);
  return UNITY_END();
}
