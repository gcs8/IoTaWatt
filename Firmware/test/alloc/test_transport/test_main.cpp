// Uploader transport (P0-6: F-H8, F-H9, F-H10). The real vendored ESPAsyncTCP, asyncHTTPrequest and xbuf
// (Firmware/lib, patched: lib/PATCHES.md) over a fake raw lwIP (fake/lwip/tcp.h), and the real PVOutput
// uploader on top of them. ASan and UBSan report any use of a freed request, client, PCB or pbuf.
#include <unity.h>
#include "host_alloc.h"
#define IOTAWATT_HOST_REAL_UTILITIES
#include "trace.h"
#include "host_iotawatt.h"
#include "host_print.h"
#include <ESPAsyncTCP.cpp>
#include <xbuf.cpp>
#include <asyncHTTPrequest.cpp>
#define IOTA_REAL_HTTP
#include "host_uploader_deps.h"
#include "host_recovery.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#include "uploaders/PVoutput_uploader.cpp"
bool delete_uploader(const char*){ return false; }
// handle_initialize_s() replaces the constructor's _id without freeing it (upstream, 9 bytes once).
extern "C" const char* __lsan_default_suppressions(){ return "leak:PVoutput_uploader::PVoutput_uploader\n"; }

void setUp(){
  net::reset();
  hostMillis = 1000000;
  hostHttpHeld = 0;
}
void tearDown(){
  net::reap();
  TEST_ASSERT_EQUAL_MESSAGE(0, net::violations, "a callback aborted its PCB but didn't return ERR_ABRT");
  TEST_ASSERT_EQUAL_MESSAGE(0, net::live.size(), "a PCB was never released");
  TEST_ASSERT_EQUAL_MESSAGE(0, net::pbufs, "a pbuf was never freed");
  TEST_ASSERT_EQUAL_MESSAGE(0, net::lookups.size(), "test left a DNS query unanswered");
  TEST_ASSERT_EQUAL_MESSAGE(0, AsyncClient::dnsOrphans(), "a released client outlived its lookup");
}

static void start(asyncHTTPrequest& r, const char* url = "http://influx.example:8086/write?db=iota"){
  TEST_ASSERT_TRUE(r.open("POST", url));
  TEST_ASSERT_TRUE(r.send(String("power value=1 1700000000")));
}
static std::string reply(int code, const char* headers, const std::string& body){
  char status[64];
  snprintf(status, sizeof status, "HTTP/1.1 %d X\r\n", code);
  return status + std::string(headers) + "\r\n" + body;
}

// F-H9: a failed lookup finishes the request. Nothing else would: no PCB, so no poll and no timeout.
static void test_dns_failure_finishes_request(){
  asyncHTTPrequest r;
  start(r);
  TEST_ASSERT_EQUAL(1, net::lookups.size());
  TEST_ASSERT_TRUE(net::resolve(false));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(-55, r.responseHTTPcode());       // ESPAsyncTCP's lookup failure, kept by _onError
  TEST_ASSERT_EQUAL(0, r.available());                // no response buffer: was a null dereference
  TEST_ASSERT_EQUAL_STRING("", r.responseText().c_str());
  TEST_ASSERT_EQUAL(0, net::news);
  start(r);                                           // and the request can be used again
  TEST_ASSERT_TRUE(net::resolve(true));
  TEST_ASSERT_EQUAL(ERR_OK, net::establish());
  TEST_ASSERT_TRUE(net::wire.find("POST /write?db=iota HTTP/1.1\r\n") == 0);
  net::receive(reply(204, "Content-Length: 0\r\n", ""));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(204, r.responseHTTPcode());
}

// F-H9, the stall that does happen: the lookup succeeds but no PCB is free, or tcp_connect fails (no
// route while Wi-Fi reconnects). Nothing was reported, so the request waited for ever and held the
// uploaders' only HTTP token; the CLOSED PCB leaked from lwIP's small pool.
static void test_connect_failure_after_lookup_finishes_request(){
  for(int pass = 0; pass < 2; ++pass){
    net::reset();
    asyncHTTPrequest r;
    start(r);
    if(pass == 0) net::connectResult = ERR_RTE;
    else net::noPcbs = true;
    TEST_ASSERT_TRUE(net::resolve(true));
    TEST_ASSERT_EQUAL_MESSAGE(4, r.readyState(), pass ? "tcp_new failed" : "tcp_connect failed");
    TEST_ASSERT_TRUE(r.responseHTTPcode() < 0);
    TEST_ASSERT_EQUAL(0, net::live.size());
  }
}

// F-H8: the request is deleted (uploader stop, reload, discardRequest) while its lookup is pending.
// The client used to stay registered with lwIP and call into the freed request when DNS answered.
static void test_lookup_answered_after_delete(){
  for(bool found : {true, false}){
    { asyncHTTPrequest r; start(r); }
    TEST_ASSERT_EQUAL(1, AsyncClient::dnsOrphans());
    TEST_ASSERT_TRUE(net::resolve(found));
    TEST_ASSERT_EQUAL(0, AsyncClient::dnsOrphans());
    TEST_ASSERT_EQUAL_MESSAGE(0, net::connects, "connected for a deleted request");
  }
  {                                                   // deleted while connecting, and once connected
    asyncHTTPrequest* r = new asyncHTTPrequest;
    start(*r);
    TEST_ASSERT_TRUE(net::resolve(true));
    TEST_ASSERT_EQUAL(SYN_SENT, net::pcb->state);
    delete r;
    TEST_ASSERT_EQUAL(0, net::live.size());
    r = new asyncHTTPrequest;
    start(*r);
    TEST_ASSERT_TRUE(net::resolve(true));
    TEST_ASSERT_EQUAL(ERR_OK, net::establish());
    delete r;
    TEST_ASSERT_FALSE(net::receive("HTTP/1.1 204 No Content\r\n\r\n"));
  }
}

// Reopening while the previous attempt is still resolving must not leave that lookup wired to the request.
static void test_reopen_during_lookup(){
  asyncHTTPrequest r;
  start(r);
  r.abort();                                          // the uploaders' deadline (Uploader::handle_HTTPwait_s)
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(HTTPCODE_TIMEOUT, r.responseHTTPcode());
  start(r);
  TEST_ASSERT_EQUAL(2, net::lookups.size());
  TEST_ASSERT_TRUE(net::resolve(true));               // the abandoned lookup: nothing happens
  TEST_ASSERT_EQUAL(0, net::connects);
  TEST_ASSERT_TRUE(net::resolve(true));
  TEST_ASSERT_EQUAL(ERR_OK, net::establish());
  net::receive(reply(204, "", ""));
  TEST_ASSERT_EQUAL(204, r.responseHTTPcode());
  TEST_ASSERT_EQUAL(1, net::connects);
}

// AsyncClient::abort() set members after tcp_abort(), whose error callback had already deleted the client.
static void test_abort_connected_request(){
  asyncHTTPrequest r;
  start(r);
  TEST_ASSERT_TRUE(net::resolve(true));
  TEST_ASSERT_EQUAL(ERR_OK, net::establish());
  r.abort();
  TEST_ASSERT_EQUAL(1, net::aborts);
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_TRUE(r.responseHTTPcode() < 0);
  TEST_ASSERT_EQUAL(0, net::live.size());
}

// F-H10: a captive portal or proxy error page was buffered whole inside the lwIP callback. With the
// ESP8266 allocator on a 30 KiB arena, a 64 KiB page used to end in the core's OOM panic.
static void test_error_body_is_capped(){
#ifdef IOTA_TEST_UMM
  Alloc::Arena heap;
#endif
  Alloc::Counter c;
  size_t delivered = 0, before = 0, low = SIZE_MAX;
  int code = 0, state = 0;
  std::string chunk(1024, 'x');
  {
#ifdef IOTA_TEST_UMM
    before = heap.freeBytes();
#endif
    asyncHTTPrequest* r = new asyncHTTPrequest;
    start(*r);
    net::resolve(true);
    net::establish();
    try {
      Alloc::Scope measure(c);
      net::receive(reply(502, "Content-Type: text/html\r\nContent-Length: 65536\r\n", ""));
      while(delivered < 65536 && net::receive(chunk)){
        delivered += chunk.size();
#ifdef IOTA_TEST_UMM
        low = std::min(low, heap.freeBytes());
#endif
      }
    } catch(const Alloc::Panic&) {}
    code = r->responseHTTPcode();
    state = r->readyState();
    TEST_ASSERT_TRUE(r->available() <= HTTP_DEFAULT_RX_LIMIT);
    delete r;
  }
  TEST_ASSERT_EQUAL_MESSAGE(0, c.panics, "OOM panic while buffering the error page");
  TEST_ASSERT_EQUAL(4, state);
  TEST_ASSERT_EQUAL(HTTPCODE_TOO_LESS_RAM, code);
  TEST_ASSERT_TRUE_MESSAGE(delivered <= HTTP_DEFAULT_RX_LIMIT + 1024, "kept reading after the limit");
  TEST_ASSERT_EQUAL(0, net::drops);
  TEST_ASSERT_EQUAL(1, net::closes);                  // closed by us: lwIP sends RST for the unread data
  (void)before; (void)low;
#ifdef IOTA_TEST_UMM
  // The request, its client and at most the limit of response (64-byte xbuf segments); not the page.
  printf("arena: %zu free before, %zu at the lowest\n", before, low);
  TEST_ASSERT_TRUE_MESSAGE(before - low < 2 * HTTP_DEFAULT_RX_LIMIT, "the response took more than twice its limit");
#endif
}

// A body at the limit still arrives; a protocol can raise it (setRxLimit).
static void test_rx_limit_boundary_and_override(){
  for(size_t limit : {size_t(0), size_t(8192)}){
    asyncHTTPrequest r;
    if(limit) r.setRxLimit(limit);
    size_t cap = limit ? limit : HTTP_DEFAULT_RX_LIMIT;
    start(r);
    net::resolve(true);
    net::establish();
    std::string head = reply(200, "Content-Length: 0000\r\n", "");
    std::string body(cap - head.size(), 'b');
    char len[5]; snprintf(len, sizeof len, "%04zu", body.size());
    head.replace(head.find("0000"), 4, len);
    net::receive(head);
    net::receive(body);
    TEST_ASSERT_EQUAL(4, r.readyState());
    TEST_ASSERT_EQUAL(200, r.responseHTTPcode());
    TEST_ASSERT_EQUAL(body.size(), r.available());
    TEST_ASSERT_TRUE(net::receive("y"));               // one byte more: over the limit, closed...
    TEST_ASSERT_EQUAL(200, r.responseHTTPcode());      // ...without touching the finished reply
    TEST_ASSERT_EQUAL(body.size(), r.available());
    TEST_ASSERT_FALSE(net::receive("z"));
    net::reset();
  }
}

// Chunked reply, one byte per segment, then "Connection: close": the body is reassembled and the client
// closes at once. It matched "disconnect" and kept a connection the server was closing; the next
// request could pick it up.
static void test_chunked_body_and_connection_close(){
  asyncHTTPrequest r;
  start(r);
  net::resolve(true);
  net::establish();
  const std::string wire = reply(200, "Transfer-Encoding: chunked\r\nConnection: Close\r\n", "3\r\none\r\n3\r\ntwo\r\n0\r\n\r\n");
  for(char ch : wire) if(!net::receive(std::string(1, ch))) break;
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(200, r.responseHTTPcode());
  TEST_ASSERT_EQUAL_STRING("onetwo", r.responseText().c_str());
  TEST_ASSERT_EQUAL(1, net::closes);
  start(r);                                           // a new connection, not the closing one
  TEST_ASSERT_TRUE(net::resolve(true));
  TEST_ASSERT_EQUAL(2, net::news);
  net::establish();
  // Content-Length reply in a two-segment chain: the close in the first segment's callback must leave
  // the second to the library (freed, not delivered).
  std::string whole = reply(200, "Content-Length: 2\r\nConnection: close\r\n", "ok");
  net::receive(whole + "trailing", whole.size());
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL_STRING("ok", r.responseText().c_str());
}

// Keep-alive replies keep the connection for the next request (InfluxDB's 204s).
static void test_keep_alive_is_reused(){
  asyncHTTPrequest r;
  start(r);
  net::resolve(true);
  net::establish();
  net::receive(reply(204, "Content-Length: 0\r\n", ""));
  TEST_ASSERT_EQUAL(204, r.responseHTTPcode());
  start(r);
  TEST_ASSERT_EQUAL(0, net::lookups.size());
  net::receive(reply(204, "Content-Length: 0\r\n", ""));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(1, net::news);
  TEST_ASSERT_TRUE(net::wire.rfind("POST /write") > 0);    // the second request on the same connection
}

// The peer resets mid-body: lwIP frees the PCB and reports it; the request finishes.
static void test_reset_mid_body(){
  asyncHTTPrequest r;
  start(r);
  net::resolve(true);
  net::establish();
  net::receive(reply(200, "Content-Length: 100\r\n", "partial"));
  net::drop(ERR_RST);
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_TRUE(r.responseHTTPcode() < 0);
}

// ---- PVOutput on the real transport ----
static uint32_t T0;
static IotaInputChannel* chans[2];
static const char* CFG = "{\"type\":\"pvoutput\",\"revision\":1,\"apikey\":\"0123456789abcdef0123456789abcdef01234567\","
                         "\"systemid\":\"12345\",\"interval\":5,\"reload\":false,"
                         "\"outputs\":[{\"name\":\"generation\",\"units\":\"Watts\",\"script\":\"@1\"}]}";
static String statusMessage(){
  JsonDocument doc;
  JsonObject o = doc.to<JsonObject>();
  PVoutput->getStatusJson(o);
  return o["message"].isNull() ? String("") : String(o["message"].as<const char*>());
}
// Run the service until it asks to wait for a later UTC time (or n steps), advancing the clocks.
static uint32_t step(serviceBlock* sb, int n = 50){
  uint32_t t = 0;
  for(int i = 0; i < n; ++i){
    t = sb->service(sb);
    if(t > hostUTC){ hostMillis += uint64_t(t - hostUTC) * 1000; hostUTC = t; return t; }
    hostMillis += t;
  }
  return t;
}

// The DNS server never answers (a blackhole). PVOutput held the only HTTP token until the 15-minute
// restart, and its wait state spun at 1 ms. Now it gives up at the deadline, releases the token and
// retries later; the abandoned lookup never connects.
static void test_pvoutput_deadline_releases_token(){
  hostUTC = T0 + 2 * 3600;
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  uint32_t t = 1;
  for(int i = 0; i < 5 && net::lookups.empty(); ++i) t = sb->service(sb);
  TEST_ASSERT_EQUAL(1, net::lookups.size());
  TEST_ASSERT_EQUAL(1, hostHttpHeld);
  t = sb->service(sb);
  TEST_ASSERT_TRUE_MESSAGE(t >= 10, "HTTPwait busy-polls");
  uint64_t begin = hostMillis;
  while(hostHttpHeld && hostMillis - begin < 5 * 60000){ hostMillis += t; t = sb->service(sb); }
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  TEST_ASSERT_TRUE(hostMillis - begin >= HTTP_REQUEST_DEADLINE_MS);
  TEST_ASSERT_TRUE(hostMillis - begin < HTTP_REQUEST_DEADLINE_MS + 1000);
  sb->service(sb);                                    // the completion state: a failed transaction
  TEST_ASSERT_TRUE(statusMessage().startsWith("getservice failed"));
  TEST_ASSERT_TRUE(net::resolve(true));               // late answer for the abandoned request
  TEST_ASSERT_EQUAL(0, net::connects);
  // It tries again later, this time the server answers.
  step(sb);
  TEST_ASSERT_EQUAL(1, net::lookups.size());
  TEST_ASSERT_TRUE(net::resolve(true));
  TEST_ASSERT_EQUAL(ERR_OK, net::establish());
  TEST_ASSERT_TRUE(net::wire.find("POST /service/r2/getsystem.jsp") == 0);
  const std::string system = "PVOutput System,1000,,,,,,,,,,,,,,5;;1";
  net::receive(reply(200, ("Content-Length: " + std::to_string(system.size()) + "\r\n").c_str(), system));
  sb->service(sb);                                    // the reply completes the wait
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  step(sb, 5);                                        // on to getstatus, on the same connection
  TEST_ASSERT_TRUE(net::wire.find("POST /service/r2/getstatus.jsp") != std::string::npos);
  delete PVoutput;                                    // stopped mid-request
  TEST_ASSERT_FALSE(net::receive("HTTP/1.1 200 OK\r\n"));
  delete PVoutput;
  hostServices.pop_back();
  delete sb;
}

// A reply the heap can't copy (PVresponse) was a throwing new[] (the core's OOM panic). It is now a
// failed transaction like a lost connection: token released, retried later.
static void test_pvoutput_response_oom_is_a_failure(){
  hostUTC = T0 + 2 * 3600;
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  for(int i = 0; i < 5 && net::lookups.empty(); ++i) sb->service(sb);
  net::resolve(true);
  net::establish();
  std::string body = "PVOutput System,1000,,,,,,,,,,,,,,5;;1" + std::string(400, ' ');
  net::receive(reply(200, ("Content-Length: " + std::to_string(body.size()) + "\r\n").c_str(), body));
  Alloc::Counter c;
  try {
    Alloc::Scope limit(c, 0, 256);                    // only the copy of the reply is that large
    sb->service(sb);
  } catch(const Alloc::Panic&) {}
  TEST_ASSERT_EQUAL_MESSAGE(0, c.panics, "OOM panic copying the reply");
  TEST_ASSERT_EQUAL(1, c.failures);
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  uint32_t next = step(sb, 5);
  TEST_ASSERT_TRUE(next > T0 + 2 * 3600);             // waits before it asks again
  TEST_ASSERT_TRUE(statusMessage().startsWith("getservice failed"));
  delete PVoutput;
  hostServices.pop_back();
  delete sb;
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
  timeValid = true;
  UNITY_BEGIN();
  RUN_TEST(test_dns_failure_finishes_request);
  RUN_TEST(test_connect_failure_after_lookup_finishes_request);
  RUN_TEST(test_lookup_answered_after_delete);
  RUN_TEST(test_reopen_during_lookup);
  RUN_TEST(test_abort_connected_request);
  RUN_TEST(test_error_body_is_capped);
  RUN_TEST(test_rx_limit_boundary_and_override);
  RUN_TEST(test_chunked_body_and_connection_close);
  RUN_TEST(test_keep_alive_is_reused);
  RUN_TEST(test_reset_mid_body);
  RUN_TEST(test_pvoutput_deadline_releases_token);
  RUN_TEST(test_pvoutput_response_oom_is_a_failure);
  return UNITY_END();
}
