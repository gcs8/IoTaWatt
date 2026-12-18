// Uploader transport (P0-6: F-H8, F-H9, F-H10). The real vendored ESPAsyncTCP, asyncHTTPrequest and xbuf
// (Firmware/lib, patched: lib/PATCHES.md) over a fake raw lwIP (fake/lwip/tcp.h), and the real uploaders
// (PVOutput, Emoncms, InfluxDB 1 and 2) on top of them. ASan and UBSan report any use of a freed request,
// client, PCB or pbuf.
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
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "uploaders/influxDB2_uploader.cpp"
#include "uploaders/Emoncms_uploader.cpp"
#include <algorithm>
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
  TEST_ASSERT_EQUAL_MESSAGE(0, hostHttpHeld, "an HTTP token was never released (or released twice)");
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

// The default limit covers the largest reply read whole (lib/PATCHES.md, Reply sizes): PVOutput's batch
// status for 100 entries (1,699 bytes in its API documentation) behind a proxy's headers.
static void test_default_limit_fits_largest_reply(){
  std::string batch;
  for(int i = 0; i < 100; ++i){
    char entry[24];
    snprintf(entry, sizeof entry, "%s20261123,%02d:%02d,1", i ? ";" : "", 6 + i / 12, i % 12 * 5);
    batch += entry;
  }
  batch.resize(1699, ' ');
  std::string proxy;
  for(int i = 0; proxy.size() < 1024; ++i) proxy += "X-Proxy-Header-" + std::to_string(i) + ": " + std::string(40, 'p') + "\r\n";
  asyncHTTPrequest r;
  start(r, "http://pvoutput.org/service/r2/addbatchstatus.jsp");
  net::resolve(true);
  net::establish();
  std::string wire = reply(200, (proxy + "X-Rate-Limit-Remaining: 299\r\nContent-Length: 1699\r\n").c_str(), batch);
  for(size_t at = 0; at < wire.size(); at += 1460) TEST_ASSERT_TRUE(net::receive(wire.substr(at, 1460)));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(200, r.responseHTTPcode());
  TEST_ASSERT_EQUAL(1699, r.available());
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

// No Content-Length and not chunked: the body runs until the server closes (RFC 9112 6.3). _contentLength
// defaulted to 0, so the reply was done on its header packet: an empty 200, and the rest refused.
static void test_close_delimited_body(){
  asyncHTTPrequest r;
  start(r);
  net::resolve(true);
  net::establish();
  net::receive(reply(200, "Content-Type: application/json\r\nConnection: close\r\n", "one"));
  TEST_ASSERT_NOT_EQUAL_MESSAGE(4, r.readyState(), "done before the server closed");
  TEST_ASSERT_TRUE(net::receive("two"));
  net::fin();
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(200, r.responseHTTPcode());
  TEST_ASSERT_EQUAL_STRING("onetwo", r.responseText().c_str());
  start(r);                                           // 204 has no body: done at once, connection kept
  net::resolve(true);
  net::establish();
  net::receive(reply(204, "", ""));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(204, r.responseHTTPcode());
  start(r);                                           // reset before the FIN: not a body
  net::receive(reply(200, "", "partial"));
  net::drop(ERR_RST);
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_TRUE(r.responseHTTPcode() < 0);
  start(r);                                           // and it is bounded like any other
  net::resolve(true);
  net::establish();
  net::receive(reply(200, "", ""));
  std::string kib(1024, 'x');
  int segments = 0;
  while(segments < 64 && net::receive(kib)) ++segments;
  TEST_ASSERT_TRUE(segments <= HTTP_DEFAULT_RX_LIMIT / 1024);
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(HTTPCODE_TOO_LESS_RAM, r.responseHTTPcode());
}

// A chunked body is complete only at the zero-size chunk and the blank line after it (and any trailer).
// The connection closing earlier is a lost connection, not a short 200; nor is a size that isn't hex.
static void test_chunked_framing(){
  const char* TE = "Transfer-Encoding: chunked\r\n";
  for(const char* cut : {"3\r\none\r\n", "3\r\none\r\n0\r\n", "3\r\none\r\n0\r\nX-Sum: 1\r\n"}){
    asyncHTTPrequest r;
    start(r);
    net::resolve(true);
    net::establish();
    net::receive(reply(200, TE, cut));
    TEST_ASSERT_NOT_EQUAL_MESSAGE(4, r.readyState(), cut);
    TEST_ASSERT_FALSE_MESSAGE(r.open("POST", "http://influx.example:8086/write?db=iota"), "reused mid-reply");
    net::fin();
    TEST_ASSERT_EQUAL(4, r.readyState());
    TEST_ASSERT_EQUAL_MESSAGE(HTTPCODE_CONNECTION_LOST, r.responseHTTPcode(), cut);
    net::reap();
  }
  asyncHTTPrequest r;                                 // a trailer, then the blank line: complete
  start(r);
  net::resolve(true);
  net::establish();
  net::receive(reply(200, TE, "3\r\none\r\n0\r\nX-Sum: 1\r\n"));
  net::receive("\r\n");
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(200, r.responseHTTPcode());
  TEST_ASSERT_EQUAL_STRING("one", r.responseText().c_str());
  int connections = net::news;
  start(r);                                           // the same connection, framing consumed
  TEST_ASSERT_EQUAL(connections, net::news);
  TEST_ASSERT_EQUAL(0, net::lookups.size());
  net::receive(reply(200, TE, "zz\r\none\r\n0\r\n\r\n"));
  TEST_ASSERT_EQUAL(4, r.readyState());
  TEST_ASSERT_EQUAL(HTTPCODE_ENCODING, r.responseHTTPcode());
}

// ---- Uploader-based services on the real transport ----
static uint32_t T0;                                   // 2026-11-23 00:00 UTC: the logs start here
static size_t sentMark = 0;                           // net::wire bytes nextRequest() has returned
static void advance(uint32_t t){
  if(t > hostUTC){ hostMillis += uint64_t(t - hostUTC) * 1000; hostUTC = t; }
  else hostMillis += t;
}
static bool wholeRequest(const std::string& r){
  size_t body = r.find("\r\n\r\n");
  if(body == std::string::npos) return false;
  size_t length = r.find("Content-Length:");
  return length > body || r.size() >= body + 4 + strtoul(r.c_str() + length + 15, nullptr, 10);
}
// Run the service, answering DNS, connecting and acknowledging, until it has sent a whole new request.
static std::string nextRequest(serviceBlock* sb, int n = 3000){
  if(net::wire.size() < sentMark) sentMark = 0;       // net::reset()
  for(int i = 0; i < n && !wholeRequest(net::wire.substr(sentMark)); ++i){
    if(!net::lookups.empty()) net::resolve(true);
    else if(net::pcb && net::pcb->state == SYN_SENT) net::establish();
    else if(net::unacked) net::ack();
    else advance(sb->service(sb));
  }
  std::string request = net::wire.substr(sentMark);
  sentMark = net::wire.size();
  return request;
}
static void sendReply(const std::string& wire, size_t mss = 1460){
  for(size_t at = 0; at < wire.size(); at += mss) TEST_ASSERT_TRUE(net::receive(wire.substr(at, mss)));
}
// Let the service see its last reply (releasing the token), then delete it.
static void finish(Uploader* u, serviceBlock* sb){
  for(int i = 0; i < 50 && hostHttpHeld; ++i) advance(sb->service(sb));
  delete u;
  hostServices.erase(std::find(hostServices.begin(), hostServices.end(), sb));
  delete sb;
}
static std::string withLength(const char* headers, const std::string& body){
  return std::string(headers) + "Content-Length: " + std::to_string(body.size()) + "\r\n";
}

// Emoncms' /input/get?node= reply lists every input on the node with its description and process list,
// not only the outputs IoTaWatt posts. Past 4 KiB the query failed with -8 and was asked again every 5 s
// for ever. It is now read as it arrives; the write that follows has its own reply.
static void test_emoncms_resumes_from_a_large_node(){
  hostUTC = T0 + 2 * 3600;
  const uint32_t newest = T0 + 3600;
  std::string node = "{";
  for(int i = 0; i < 200; ++i){
    char input[256];
    std::string time = i % 7 == 3 ? "null" : std::to_string(i == 120 ? newest : newest - 600 - i);
    snprintf(input, sizeof input, "%s\"input%d\":{\"id\":%d,\"nodeid\":\"house\",\"name\":\"input%d\",\"description\":"
             "\"Panel B circuit %d\",\"processList\":\"1:%d,4:%d\",\"time\":%s,\"value\":%d.5}",
             i ? "," : "", i, 1000 + i, i, i, 2000 + i, 3000 + i, time.c_str(), i);
    node += input;
  }
  node += "}";
  TEST_ASSERT_TRUE(node.size() > 4 * HTTP_DEFAULT_RX_LIMIT);
  Emoncms_uploader* u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config("{\"type\":\"emoncms\",\"revision\":1,\"url\":\"http://emoncms.lan\",\"node\":\"house\","
    "\"apikey\":\"0123456789abcdef0123456789abcdef\",\"userid\":\"\",\"postInterval\":10,\"bulksend\":1,"
    "\"outputs\":[{\"name\":\"1\",\"units\":\"Watts\",\"script\":\"@1\"},{\"name\":\"3\",\"units\":\"Volts\",\"script\":\"@0\"}]}"));
  serviceBlock* sb = hostServices.back();
  std::string q = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(q.rfind("GET /input/get?node=house HTTP/1.1\r\n", 0) == 0, q.c_str());
  sendReply(reply(200, withLength("Content-Type: application/json\r\n", node).c_str(), node));
  std::string w = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(w.rfind("POST /input/bulk", 0) == 0, w.substr(0, 80).c_str());
  const std::string first = "\r\n\r\ntime=" + std::to_string(newest) + "&data=[";
  TEST_ASSERT_TRUE_MESSAGE(w.find(first) != std::string::npos, w.substr(0, 400).c_str());
  net::receive(reply(200, "Content-Length: 2\r\n", "ok"));
  w = nextRequest(sb);                                // accepted: on to the next interval
  TEST_ASSERT_TRUE_MESSAGE(w.rfind("POST /input/bulk", 0) == 0, w.substr(0, 80).c_str());
  TEST_ASSERT_TRUE_MESSAGE(w.find(first) == std::string::npos, "the write's \"ok\" went to the query reader");
  net::receive(reply(200, "Content-Length: 2\r\n", "ok"));
  finish(u, sb);
}

// Read in pieces, a key or a value can be split anywhere: it waits for the rest. A reply that ends inside
// a value is not a cursor; the uploader asks again instead of resuming from what it saw.
static void test_emoncms_reply_cut_short_is_asked_again(){
  hostUTC = T0 + 2 * 3600;
  const std::string newest = std::to_string(T0 + 3600);
  Emoncms_uploader* u = new Emoncms_uploader;
  TEST_ASSERT_TRUE(u->config("{\"type\":\"emoncms\",\"revision\":1,\"url\":\"http://emoncms.lan\",\"node\":\"house\","
    "\"apikey\":\"0123456789abcdef0123456789abcdef\",\"userid\":\"\",\"postInterval\":10,\"bulksend\":1,"
    "\"outputs\":[{\"name\":\"1\",\"units\":\"Watts\",\"script\":\"@1\"}]}"));
  serviceBlock* sb = hostServices.back();
  TEST_ASSERT_TRUE(nextRequest(sb).rfind("GET /input/get?node=house", 0) == 0);
  sendReply(reply(200, "Connection: close\r\n", "{\"1\":{\"time\" : " + newest + ",\"value\":1},\"2\":{\"time\":17"), 3);
  net::fin();
  std::string again = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(again.rfind("GET /input/get?node=house", 0) == 0, again.substr(0, 60).c_str());
  sendReply(reply(200, "Connection: close\r\n", "{\"1\":{\"time\" : " + newest + ",\"value\":1},\"2\":{\"time\":17}}"), 3);
  net::fin();
  std::string w = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(w.find("\r\n\r\ntime=" + newest + "&data=[") != std::string::npos, w.substr(0, 300).c_str());
  net::receive(reply(200, "Content-Length: 2\r\n", "ok"));
  finish(u, sb);
}

// InfluxDB 1 behind an HTTP/1.0 proxy: a query reply without a length. It came back an empty 200, so
// the uploader skipped the backlog and resumed at the newest log entry.
static void test_influx1_close_delimited_query(){
  hostUTC = T0 + 2 * 3600;
  const uint32_t newest = T0 + 3600;
  influxDB_uploader* u = new influxDB_uploader;
  TEST_ASSERT_TRUE(u->config("{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://influx.lan:8086\",\"database\":\"iotawatt\","
    "\"postInterval\":10,\"bulksend\":1,\"measurement\":\"$name\",\"fieldkey\":\"value\",\"outputs\":"
    "[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"},{\"name\":\"Volts\",\"units\":\"Volts\",\"script\":\"@0\"}]}"));
  serviceBlock* sb = hostServices.back();
  for(const char* m : {"Main", "Volts"}){
    std::string q = nextRequest(sb);
    TEST_ASSERT_TRUE_MESSAGE(q.rfind("POST /query HTTP/1.1\r\n", 0) == 0, q.c_str());
    char json[200];
    snprintf(json, sizeof json, "{\"results\":[{\"statement_id\":0,\"series\":[{\"name\":\"%s\",\"columns\":[\"time\",\"last\"],"
             "\"values\":[[%u,1]]}]}]}", m, *m == 'M' ? newest : newest - 60);
    std::string body = json;
    net::receive(reply(200, "Content-Type: application/json\r\nConnection: close\r\n", body.substr(0, 20)));
    TEST_ASSERT_TRUE(net::receive(body.substr(20)));
    net::fin();
  }
  std::string w = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(w.rfind("POST /write?precision=s&db=iotawatt", 0) == 0, w.substr(0, 80).c_str());
  TEST_ASSERT_TRUE_MESSAGE(w.find(" " + std::to_string(newest + 10) + "\n") != std::string::npos, w.c_str());
  net::receive(reply(204, "", ""));
  finish(u, sb);
}

// InfluxDB 2: last() returns a row per table, and each tag value the filter leaves open is another
// table; 150 rows were past the limit. The query now merges them and asks for the newest row only.
static void test_influx2_query_asks_for_one_row(){
  hostUTC = T0 + 2 * 3600;
  const uint32_t newest = T0 + 3600;
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config((std::string("{\"type\":\"influxdb2\",\"revision\":1,\"url\":\"http://influx2.lan:8086\",\"bucket\":\"energy\","
    "\"orgid\":\"0123456789abcdef\",\"authtoken\":\"") + std::string(88, 'A') + "\",\"postInterval\":10,\"bulksend\":1,"
    "\"measurement\":\"$name\",\"fieldkey\":\"value\",\"outputs\":"
    "[{\"name\":\"Main\",\"units\":\"Watts\",\"script\":\"@1\"},{\"name\":\"Volts\",\"units\":\"Volts\",\"script\":\"@0\"}]}").c_str()));
  serviceBlock* sb = hostServices.back();
  std::string q = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(q.rfind("POST /api/v2/query?orgID=0123456789abcdef HTTP/1.1\r\n", 0) == 0, q.c_str());
  const std::string tail = "  |> last()\n"
    "  |> map(fn: (r) => ({_time: (uint(v:r._time)) / uint(v:1000000000)}))\n"
    "  |> group()\n  |> keep(columns: [\"_time\"])\n  |> sort(columns: [\"_time\"], desc: true)\n  |> limit(n: 1)\n";
  TEST_ASSERT_TRUE_MESSAGE(q.size() > tail.size() && q.compare(q.size() - tail.size(), tail.size(), tail) == 0, q.c_str());
  char csv[200];
  snprintf(csv, sizeof csv, ",result,table,_time\r\n,_result,0,%u\r\n\r\n", newest);
  net::receive(reply(200, withLength("Content-Type: text/csv; charset=utf-8\r\n", csv).c_str(), csv));
  std::string w = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(w.rfind("POST /api/v2/write?precision=s&orgID=0123456789abcdef&bucket=energy", 0) == 0, w.substr(0, 90).c_str());
  TEST_ASSERT_TRUE_MESSAGE(w.find(" " + std::to_string(newest + 10) + "\n") != std::string::npos, w.c_str());
  net::receive(reply(204, "", ""));
  finish(u, sb);
}

// A model of InfluxDB 2's annotated-CSV reply to the resume query, enough to tell queries apart: the
// columns are the map() record's (narrowed by keep()), values are quoted as InfluxDB quotes them
// (RFC 4180: a value holding a comma, quote or line break), and without group() |> sort(desc)
// |> limit(n: 1) there is a row per series in table order.
struct FluxSeries { std::string measurement, field, site; uint32_t time; };
static std::string csvValue(const std::string& v){
  if(v.find_first_of(",\"\r\n") == std::string::npos) return v;
  std::string q = "\"";
  for(char c : v){ if(c == '"') q += '"'; q += c; }
  return q + "\"";
}
static std::string fluxReply(const std::string& query, const std::vector<FluxSeries>& series){
  std::vector<std::string> cols;
  size_t at = query.find("map(fn: (r) => ({");
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, query.c_str());
  std::string record = query.substr(at + 17, query.find("}))", at) - at - 17);
  for(size_t p = 0; p < record.size();){
    size_t colon = record.find(':', p);
    std::string name = record.substr(p, colon - p);
    name.erase(0, name.find_first_not_of(' '));
    cols.push_back(name);
    int depth = 0;                                    // skip the value expression to the next top-level comma
    for(p = colon + 1; p < record.size() && (depth || record[p] != ','); ++p) depth += record[p] == '(' ? 1 : record[p] == ')' ? -1 : 0;
    if(p < record.size()) ++p;
  }
  if((at = query.find("keep(columns: [")) != std::string::npos){
    std::string keep = query.substr(at, query.find(']', at) - at);
    cols.erase(std::remove_if(cols.begin(), cols.end(), [&](const std::string& c){ return keep.find("\"" + c + "\"") == std::string::npos; }), cols.end());
  }
  std::vector<FluxSeries> rows = series;
  if(query.find("|> group()") != std::string::npos && query.find("sort(columns: [\"_time\"], desc: true)") != std::string::npos
     && query.find("limit(n: 1)") != std::string::npos){
    rows = {*std::max_element(series.begin(), series.end(), [](const FluxSeries& a, const FluxSeries& b){ return a.time < b.time; })};
  }
  std::string csv = ",result,table";
  for(auto& c : cols) csv += "," + c;
  csv += "\r\n";
  for(size_t t = 0; t < rows.size(); ++t){
    csv += ",_result," + std::to_string(rows.size() == 1 ? 0 : t);
    for(auto& c : cols){
      std::string v = c == "_time" ? std::to_string(rows[t].time) : c == "_measurement" ? rows[t].measurement
                    : c == "_field" ? rows[t].field : c == "site" ? rows[t].site : "";
      csv += "," + csvValue(v);
    }
    csv += "\r\n";
  }
  return csv + "\r\n";
}

// A measurement, field or tag value with a comma or quote comes back quoted. The reply was split on
// every comma, so a quoted name in it misaligned the columns: the newest output's name ("Volts,\"AC\"")
// sent the uploader to the older range, which was empty, and it skipped the backlog. The reply now holds
// only _time. The filter carries each name as a Flux string.
static void test_influx2_resume_with_quoted_names(){
  hostUTC = T0 + 2 * 3600;
  const uint32_t newest = T0 + 3600;
  influxDB2_uploader* u = new influxDB2_uploader;
  TEST_ASSERT_TRUE(u->config((std::string(R"({"type":"influxdb2","revision":1,"url":"http://influx2.lan:8086","bucket":"energy",)"
    R"("orgid":"0123456789abcdef","authtoken":")") + std::string(88, 'A') + R"(","postInterval":10,"bulksend":1,)"
    R"("measurement":"$name","fieldkey":"va,l\"ue","tagset":[{"key":"site","value":"Lab, \"A\""}],"outputs":)"
    R"([{"name":"Main","units":"Watts","script":"@1"},{"name":"Volts,\"AC\"","units":"Volts","script":"@0"}]})").c_str()));
  serviceBlock* sb = hostServices.back();
  std::string q = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(q.rfind("POST /api/v2/query?orgID=0123456789abcdef HTTP/1.1\r\n", 0) == 0, q.c_str());
  TEST_ASSERT_TRUE_MESSAGE(q.find(R"((r._measurement == "Volts,\"AC\"" and r["site"] == "Lab, \"A\"" and r._field == "va,l\"ue"))")
                           != std::string::npos, q.c_str());
  // Volts,"AC" was written last; Main's newest point is a minute older and comes first in table order.
  std::string csv = fluxReply(q, {{"Main", "va,l\"ue", "Lab, \"A\"", newest - 60},
                                  {"Volts,\"AC\"", "va,l\"ue", "Lab, \"A\"", newest}});
  net::receive(reply(200, withLength("Content-Type: text/csv; charset=utf-8\r\n", csv).c_str(), csv));
  std::string w = nextRequest(sb);
  TEST_ASSERT_TRUE_MESSAGE(w.rfind("POST /api/v2/write?precision=s&orgID=0123456789abcdef&bucket=energy", 0) == 0, w.substr(0, 400).c_str());
  // Resumed from Volts,"AC": with two outputs the newest interval is sent again (replayPartial), so the
  // body starts there. Skipping the backlog would start near now; resuming from Main, a minute earlier.
  const std::string body = w.substr(w.find("\r\n\r\n") + 4);
  const std::string line = body.substr(0, body.find('\n') + 1);
  TEST_ASSERT_EQUAL_STRING(("Main,site=Lab\\,\\ \"A\" va\\,l\"ue=0.00 " + std::to_string(newest) + "\n").c_str(), line.c_str());
  TEST_ASSERT_TRUE_MESSAGE(body.find(R"(Volts\,"AC",site=Lab\,\ "A" va\,l"ue=0.00 )" + std::to_string(newest + 10) + "\n")
                           != std::string::npos, body.c_str());
  net::receive(reply(204, "", ""));
  finish(u, sb);
}

// ---- PVOutput on the real transport ----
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
  TEST_ASSERT_EQUAL(1, hostHttpHeld);
  PVoutput->end();                                    // stopped mid-request, the way setConfig() does it
  net::drop(ERR_RST);                                 // and the reply never comes
  uint32_t next = 1;
  for(int i = 0; i < 20 && next; ++i){ next = sb->service(sb); hostMillis += 10; }
  TEST_ASSERT_EQUAL_MESSAGE(0, next, "end() didn't finish");
  TEST_ASSERT_NULL(PVoutput);
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  hostServices.pop_back();
  delete sb;
}

// Deleted directly while it waits (end() is the production path): it gives back the token it holds,
// and only that one; a token already released isn't released again (tearDown counts them).
static void test_pvoutput_deleted_while_waiting(){
  hostUTC = T0 + 2 * 3600;
  PVoutput = new PVoutput_uploader();
  TEST_ASSERT_TRUE(PVoutput->config(CFG));
  serviceBlock* sb = hostServices.back();
  for(int i = 0; i < 5 && net::lookups.empty(); ++i) sb->service(sb);
  TEST_ASSERT_EQUAL(1, net::lookups.size());
  TEST_ASSERT_EQUAL(1, hostHttpHeld);
  delete PVoutput;
  TEST_ASSERT_EQUAL(0, hostHttpHeld);
  TEST_ASSERT_TRUE(net::resolve(true));               // the lookup answers a released client
  TEST_ASSERT_EQUAL(0, net::connects);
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
  RUN_TEST(test_default_limit_fits_largest_reply);
  RUN_TEST(test_chunked_body_and_connection_close);
  RUN_TEST(test_keep_alive_is_reused);
  RUN_TEST(test_reset_mid_body);
  RUN_TEST(test_close_delimited_body);
  RUN_TEST(test_chunked_framing);
  RUN_TEST(test_emoncms_resumes_from_a_large_node);
  RUN_TEST(test_emoncms_reply_cut_short_is_asked_again);
  RUN_TEST(test_influx1_close_delimited_query);
  RUN_TEST(test_influx2_resume_with_quoted_names);
  RUN_TEST(test_influx2_query_asks_for_one_row);
  RUN_TEST(test_pvoutput_deadline_releases_token);
  RUN_TEST(test_pvoutput_deleted_while_waiting);
  RUN_TEST(test_pvoutput_response_oom_is_a_failure);
  return UNITY_END();
}
