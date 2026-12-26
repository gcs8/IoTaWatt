// A browser that leaves held the main loop for a second per piece of the answer (#184).
// The core's send() and sendContent(), as shipped and as patched by scripts/http_input.py, run over
// the core's real ClientContext.h and send loop on a small fake lwIP. The peer must get the same bytes.
#include <unity.h>
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <sys/types.h>
#include <vector>

void setUp(){}
void tearDown(){}

#ifdef IOTA_CORE_TEST
// ---- lwIP and SDK ----
typedef int8_t err_t;
enum { ERR_OK = 0, ERR_MEM = -1, ERR_ABRT = -13 };
enum tcp_state { CLOSED, LISTEN, SYN_SENT, SYN_RCVD, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT };
struct ip_addr_t { int a; };
struct pbuf { pbuf* next; void* payload; uint16_t tot_len, len; };
struct tcp_pcb {
  tcp_state state; uint16_t snd_buf; uint32_t so_options, keep_idle, keep_intvl, keep_cnt;
  ip_addr_t local_ip, remote_ip; uint16_t local_port, remote_port; std::string wire;
};
#define TCP_SND_BUF 2920
#define TCP_PRIO_MIN 1
#define TCP_WRITE_FLAG_COPY 1
#define TCP_WRITE_FLAG_MORE 2
#define SOF_KEEPALIVE 8
#define TCP_DEFAULT_KEEPALIVE_IDLE_SEC 7200
#define TCP_DEFAULT_KEEPALIVE_INTERVAL_SEC 75
#define TCP_DEFAULT_KEEPALIVE_COUNT 9
#define WIFICLIENT_MAX_FLUSH_WAIT_MS 300
#define LWIP_IPV6 0
#define DEBUGV(...)
#define DBGWS(...)
#define PSTR(s) s
#define os_memcpy memcpy
static uint32_t now = 0;
static tcp_pcb* net = nullptr;
static size_t finAfter = SIZE_MAX;                 // the peer closes its sending side after this much
static uint32_t millis(){ return now; }
static void tick(){                                // one millisecond: everything sent is acknowledged
  ++now;
  net->snd_buf = TCP_SND_BUF;
  if(net->state == ESTABLISHED && net->wire.size() >= finAfter) net->state = CLOSE_WAIT;
}
static void esp_schedule(){}
static void esp_yield(){ tick(); }
static void optimistic_yield(uint32_t){ tick(); }
template<class T, class F> void esp_delay(T n, F&& blocked){ if(n && blocked()) tick(); }
template<class T> void esp_delay(T n){ while(n--) tick(); }
static void tcp_setprio(tcp_pcb*, int){}
static void tcp_arg(tcp_pcb*, void*){}
template<class F> void tcp_recv(tcp_pcb*, F){}
template<class F> void tcp_sent(tcp_pcb*, F){}
template<class F> void tcp_err(tcp_pcb*, F){}
template<class F> void tcp_poll(tcp_pcb*, F, int){}
template<class F> err_t tcp_connect(tcp_pcb*, const ip_addr_t*, uint16_t, F){ return ERR_OK; }
static void tcp_abort(tcp_pcb* p){ p->state = CLOSED; }
static err_t tcp_close(tcp_pcb*){ return ERR_OK; }
static uint16_t tcp_sndbuf(tcp_pcb* p){ return p->snd_buf; }
static bool tcp_nagle_disabled(const tcp_pcb*){ return true; }
static void tcp_nagle_disable(tcp_pcb*){}
static void tcp_nagle_enable(tcp_pcb*){}
static err_t tcp_write(tcp_pcb* p, const void* data, uint16_t n, uint8_t){   // lwIP itself still sends in CLOSE_WAIT
  if(p->state != ESTABLISHED && p->state != CLOSE_WAIT) return ERR_MEM;
  p->wire.append((const char*)data, n);
  p->snd_buf -= n;
  return ERR_OK;
}
static err_t tcp_output(tcp_pcb*){ return ERR_OK; }
static void tcp_recved(tcp_pcb*, size_t){}
static void pbuf_free(pbuf*){}
static void pbuf_ref(pbuf*){}
static void pbuf_cat(pbuf*, pbuf*){}
bool getDefaultPrivateGlobalSyncValue(){ return false; }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "core_context.inc"
#pragma GCC diagnostic pop

// ---- the parts of Print, Stream and WiFiClient that sending uses ----
namespace esp8266 { namespace polledTimeout {
struct oneShotFastMs {
  using timeType = uint32_t;
  static constexpr timeType neverExpires = ~0u;
  timeType limit, start = now;
  oneShotFastMs(timeType n) : limit(n) {}
  operator bool() const { return now - start >= limit; }
  void reset(){ start = now; }
};
} }
struct Print {
  ClientContext* c;
  int availableForWrite(){ return c->availableForWrite(); }
  bool outputCanTimeout(){ return c->state() == ESTABLISHED; }
  size_t write(const char* data, size_t n){ return c->write(data, n); }
  uint8_t status(){ return c->state(); }             // as WiFiClient.cpp
  void printf(const char* format, ...){
    char s[32]; va_list a; va_start(a, format);
    int n = vsnprintf(s, sizeof s, format, a);
    va_end(a);
    write(s, n);
  }
  void printf_P(const char* s){ write(s, strlen(s)); }
};
struct String : std::string { using std::string::string; };
struct Stream {
  enum class Report { Success, TimedOut, ReadError, WriteError, ShortOperation } report = Report::Success;
  const char* data; size_t left;
  Stream(const char* d, size_t n) : data(d), left(n) {}
  void setReport(Report r){ report = r; }
  Report getLastSendReport(){ return report; }
  unsigned getTimeout(){ return 1000; }
  bool inputCanTimeout(){ return false; }
  ssize_t streamRemaining(){ return left; }
  size_t peekAvailable(){ return left; }
  const char* peekBuffer(){ return data; }
  void peekConsume(size_t n){ data += n; left -= n; }
  size_t SendGenericPeekBuffer(Print*, const ssize_t, const int, const esp8266::polledTimeout::oneShotFastMs::timeType);
  size_t sendSize(Print* to, ssize_t n){ return n ? SendGenericPeekBuffer(to, n, -1, ~0u) : 0; }
  size_t sendAll(Print* to){ return SendGenericPeekBuffer(to, -1, -1, ~0u); }
};
struct StreamConstPtr : Stream { StreamConstPtr(const String& s) : Stream(s.data(), s.size()) {} };
#include "core_stream.inc"

enum HTTPMethod { HTTP_GET, HTTP_HEAD };
struct Base {
  Print _currentClient;
  bool _chunked = false, chunkedAnswer = false;
  int _currentMethod = HTTP_GET;
  unsigned prepared = 0;
  void _prepareHeader(String& s, int, const char*, size_t){ s.assign(150, 'h'); _chunked = chunkedAnswer; ++prepared; }
};
namespace stock {
template<class T> struct ESP8266WebServerTemplate : Base { void send(int, const char*, Stream*, size_t = 0); void sendContent(Stream*, ssize_t = 0); };
#include "core_send_stock.inc"
}
namespace patched {
template<class T> struct ESP8266WebServerTemplate : Base { void send(int, const char*, Stream*, size_t = 0); void sendContent(Stream*, ssize_t = 0); };
#include "core_send.inc"
}

struct Result { std::string wire; uint32_t ms; bool chunked; unsigned prepared; };
template<class Server> static Result answer(tcp_state state, size_t fin, bool chunked, bool head){
  tcp_pcb pcb{};
  pcb.state = state; pcb.snd_buf = TCP_SND_BUF;
  net = &pcb; finAfter = fin; now = 0;
  auto context = std::make_unique<ClientContext>(&pcb, nullptr, nullptr);
  context->setTimeout(1000);
  Server server;
  server._currentClient.c = context.get();
  server.chunkedAnswer = chunked;
  server._currentMethod = head ? HTTP_HEAD : HTTP_GET;
  const String piece(3000, 'b');
  StreamConstPtr first(piece), second(piece);
  server.send(200, "text/plain", &first);
  server.sendContent(&second);
  if(server._chunked){ StreamConstPtr end{String()}; server.sendContent(&end); }   // _finalizeResponse()
  return {pcb.wire, now, server._chunked, server.prepared};
}
using Stock = stock::ESP8266WebServerTemplate<int>;
using Patched = patched::ESP8266WebServerTemplate<int>;

static void test_same_bytes_less_waiting(){
  for(bool chunked : {false, true}) for(bool head : {false, true}) for(tcp_state state : {ESTABLISHED, CLOSE_WAIT, CLOSED})
    for(size_t fin = 0; fin <= 6500; fin += 50){
      const auto before = answer<Stock>(state, fin, chunked, head), after = answer<Patched>(state, fin, chunked, head);
      char where[80];
      snprintf(where, sizeof where, "chunked %d, HEAD %d, state %d, closes after %u", chunked, head, state, unsigned(fin));
      TEST_ASSERT_TRUE_MESSAGE(before.wire == after.wire, where);
      TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(before.ms, after.ms, where);
      TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(1100, after.ms, where);      // at most the piece it left in
      TEST_ASSERT_EQUAL_MESSAGE(before.chunked, after.chunked, where);  // nothing stays behind for the next answer
      TEST_ASSERT_EQUAL_MESSAGE(before.prepared, after.prepared, where);
    }
}

static void test_the_measured_cases(){
  struct { const char* name; tcp_state state; size_t fin, bytes; uint32_t before, after; } cases[] = {
    {"stays", ESTABLISHED, SIZE_MAX, 6150, 100, 100},
    {"gone before the answer", CLOSE_WAIT, SIZE_MAX, 0, 3000, 0},
    {"gone after the header", ESTABLISHED, 150, 150, 2000, 0},
    {"gone in the first piece", ESTABLISHED, 1000, 0, 2000, 1000},   // this one second stays
  };
  for(auto& c : cases){
    const auto before = answer<Stock>(c.state, c.fin, false, false), after = answer<Patched>(c.state, c.fin, false, false);
    printf("%-24s %4u bytes, before %4u ms, now %4u ms\n", c.name, unsigned(after.wire.size()), unsigned(before.ms), unsigned(after.ms));
    if(c.bytes || c.state != ESTABLISHED) TEST_ASSERT_EQUAL_MESSAGE(c.bytes, after.wire.size(), c.name);
    TEST_ASSERT_UINT32_WITHIN_MESSAGE(20, c.before > 100 ? c.before : before.ms, before.ms, c.name);
    TEST_ASSERT_UINT32_WITHIN_MESSAGE(20, c.after > 100 ? c.after : 5, after.ms, c.name);
  }
}
#else
static void test_same_bytes_less_waiting(){ TEST_IGNORE_MESSAGE("needs IOTA_CORE_TEST=1"); }
static void test_the_measured_cases(){ TEST_IGNORE_MESSAGE("needs IOTA_CORE_TEST=1"); }
#endif

int main(){
  UNITY_BEGIN();
  RUN_TEST(test_same_bytes_less_waiting);
  RUN_TEST(test_the_measured_cases);
  return UNITY_END();
}
