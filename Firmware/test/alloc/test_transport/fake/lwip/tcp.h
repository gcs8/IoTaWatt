// Fake raw lwIP: TCP PCBs, pbufs and DNS, driven by the test. See init.h.
//
// What it models, because the bugs live there:
//  - PCBs and pbufs are heap objects, so ASan reports any use after lwIP freed them;
//  - tcp_abort() frees the PCB and then calls its error callback with ERR_ABRT (tcp_abandon);
//  - tcp_close() frees a CLOSED or SYN_SENT PCB at once; an open one closes later (reap());
//  - inside a callback a freed PCB is kept until the callback returns (lwIP's tcp_input_pcb), and a
//    callback that aborted its PCB must return ERR_ABRT, or lwIP would go on using it (violations);
//  - DNS queries stay pending until the test answers them, in order, like dns_gethostbyname.
#pragma once
extern "C++" {                                   // ESPAsyncTCP includes lwIP inside extern "C"
#include "init.h"
#include <deque>
#include <set>
#include <string>
#include <cstdlib>

struct tcp_pcb;
typedef err_t (*tcp_connected_fn)(void*, tcp_pcb*, err_t);
typedef err_t (*tcp_recv_fn)(void*, tcp_pcb*, pbuf*, err_t);
typedef err_t (*tcp_sent_fn)(void*, tcp_pcb*, u16_t);
typedef err_t (*tcp_poll_fn)(void*, tcp_pcb*);
typedef void (*tcp_err_fn)(void*, err_t);
typedef err_t (*tcp_accept_fn)(void*, tcp_pcb*, err_t);
typedef void (*dns_found_callback)(const char*, const ip_addr*, void*);
enum { CLOSED = 0, SYN_SENT = 2, ESTABLISHED = 4, FIN_WAIT_1 = 5 };

struct tcp_pcb {
  u8_t state = CLOSED;
  ip_addr local_ip{0x3201a8c0u}, remote_ip{0};
  u16_t local_port = 0, remote_port = 0;
  void* callback_arg = nullptr;
  tcp_connected_fn connected = nullptr;
  tcp_recv_fn recv = nullptr;
  tcp_sent_fn sent = nullptr;
  tcp_poll_fn poll = nullptr;
  tcp_err_fn errf = nullptr;
  size_t recved = 0;
};

namespace net {
struct Lookup { std::string host; dns_found_callback found; void* arg; };
inline std::deque<Lookup> lookups;               // pending DNS queries, oldest first
inline err_t dnsResult = ERR_INPROGRESS;         // ERR_OK answers from the cache at once
inline err_t connectResult = ERR_OK;             // tcp_connect() (ERR_RTE: no route, as with Wi-Fi down)
inline err_t closeResult = ERR_OK;               // tcp_close() (ERR_MEM makes the library abort)
inline bool noPcbs = false;                      // tcp_new() fails (MEMP_NUM_TCP_PCB in use)
inline std::set<tcp_pcb*> live, closing;         // allocated; closed but not yet freed by lwIP
inline tcp_pcb* pcb = nullptr;                   // the latest connection
inline int news, connects, closes, aborts, violations;
inline int drops;                                // segments lwIP couldn't allocate (dropped)
inline long pbufs;                               // allocated and not yet freed
inline std::string wire;                         // request bytes written
inline u16_t unacked;                            // written, not yet acknowledged by the peer
inline tcp_pcb* input = nullptr;                 // PCB whose callback is running
inline bool inputFreed = false, inputAborted = false;

inline void free(tcp_pcb* p){
  live.erase(p);
  closing.erase(p);
  if(p == input) inputFreed = true;              // lwIP keeps it until tcp_input returns
  else delete p;
  if(p == pcb) pcb = nullptr;
}
inline void reset(){
  lookups.clear();
  dnsResult = ERR_INPROGRESS;
  connectResult = closeResult = ERR_OK;
  noPcbs = false;
  news = connects = closes = aborts = violations = drops = 0;
  wire.clear();
  unacked = 0;
}
// lwIP finishes the closes it accepted; their PCBs are freed.
inline void reap(){ while(!closing.empty()) free(*closing.begin()); }
// Answer the oldest pending lookup.
inline bool resolve(bool found, uint32_t ip = 0x0a00000au){
  if(lookups.empty()) return false;
  Lookup q = lookups.front();
  lookups.pop_front();
  ip_addr a{ip};
  q.found(q.host.c_str(), found ? &a : nullptr, q.arg);
  return true;
}
// Run one lwIP callback on p the way tcp_input does.
template<class Call> err_t callback(tcp_pcb* p, Call call){
  input = p;
  inputFreed = inputAborted = false;
  err_t result = call();
  input = nullptr;
  if(inputAborted && result != ERR_ABRT) violations++;
  if(inputFreed) delete p;
  return result;
}
inline err_t establish(){
  tcp_pcb* p = pcb;
  if(!p || p->state != SYN_SENT) return ERR_CONN;
  p->state = ESTABLISHED;
  return callback(p, [p]{ return p->connected(p->callback_arg, p, ERR_OK); });
}
// lwIP allocates pbufs from the same heap as the application (MEM_LIBC_MALLOC in the core's lwip2).
inline pbuf* segment(const std::string& bytes){
  auto* b = (pbuf*)malloc(sizeof(pbuf));
  void* payload = b ? malloc(bytes.size() ? bytes.size() : 1) : nullptr;
  if(!payload){ ::free(b); return nullptr; }
  *b = pbuf{nullptr, payload, u16_t(bytes.size()), u16_t(bytes.size()), PBUF_FLAG_PUSH};
  memcpy(b->payload, bytes.data(), bytes.size());
  pbufs++;
  return b;
}
inline void pbuf_release(pbuf* p){
  while(p){ pbuf* next = p->next; ::free(p->payload); ::free(p); pbufs--; p = next; }
}
// Deliver bytes in one segment (or a chain of two if split > 0). False once the connection is gone.
inline bool receive(const std::string& bytes, size_t split = 0){
  tcp_pcb* p = pcb;
  if(!p || p->state != ESTABLISHED || !p->recv) return false;
  pbuf* b = segment(split ? bytes.substr(0, split) : bytes);
  pbuf* tail = b && split ? segment(bytes.substr(split)) : nullptr;
  if(!b || (split && !tail)){ pbuf_release(b); drops++; return true; }
  if(unacked && p->sent){                        // the reply acknowledges the request first
    u16_t n = unacked;
    unacked = 0;
    callback(p, [p, n]{ return p->sent(p->callback_arg, p, n); });
    if(pcb != p || !p->recv){ pbuf_release(b); return false; }
  }
  if(tail){ b->next = tail; b->tot_len = u16_t(bytes.size()); }
  callback(p, [p, b]{ return p->recv(p->callback_arg, p, b, ERR_OK); });
  return true;
}
// The peer acknowledges everything written so far; the sender may then write more.
inline void ack(){
  tcp_pcb* p = pcb;
  if(!p || !unacked || !p->sent) return;
  u16_t n = unacked;
  unacked = 0;
  callback(p, [p, n]{ return p->sent(p->callback_arg, p, n); });
}
inline void fin(){
  tcp_pcb* p = pcb;
  if(p && p->recv) callback(p, [p]{ return p->recv(p->callback_arg, p, nullptr, ERR_OK); });
}
inline void poll(){
  tcp_pcb* p = pcb;
  if(p && p->poll) callback(p, [p]{ return p->poll(p->callback_arg, p); });
}
// The peer reset the connection, or the SYN retries ran out: lwIP frees the PCB, then reports it.
inline void drop(err_t why){
  tcp_pcb* p = pcb;
  if(!p) return;
  tcp_err_fn errf = p->errf;
  void* arg = p->callback_arg;
  free(p);
  if(errf) errf(arg, why);
}
}

inline err_t dns_gethostbyname(const char* host, IPAddress& addr, dns_found_callback found, void* arg){
  if(net::dnsResult == ERR_OK){ addr = IPAddress(0x0a00000au); return ERR_OK; }
  if(net::dnsResult == ERR_INPROGRESS) net::lookups.push_back({host, found, arg});
  return net::dnsResult;
}
inline tcp_pcb* tcp_new(){
  if(net::noPcbs) return nullptr;
  net::news++;
  auto* p = new tcp_pcb;
  net::live.insert(p);
  return net::pcb = p;
}
inline tcp_pcb* tcp_new_ip_type(int){ return tcp_new(); }
inline err_t tcp_connect(tcp_pcb* p, IPAddress ip, u16_t port, tcp_connected_fn connected){
  net::connects++;
  if(net::connectResult != ERR_OK) return net::connectResult;   // the PCB stays CLOSED and the caller's
  p->state = SYN_SENT;
  p->remote_ip.addr = uint32_t(ip);
  p->remote_port = port;
  p->connected = connected;
  return ERR_OK;
}
inline void tcp_arg(tcp_pcb* p, void* arg){ p->callback_arg = arg; }
inline void tcp_err(tcp_pcb* p, tcp_err_fn f){ p->errf = f; }
inline void tcp_recv(tcp_pcb* p, tcp_recv_fn f){ p->recv = f; }
inline void tcp_sent(tcp_pcb* p, tcp_sent_fn f){ p->sent = f; }
inline void tcp_poll(tcp_pcb* p, tcp_poll_fn f, u8_t){ p->poll = f; }
inline void tcp_setprio(tcp_pcb*, u8_t){}
inline void tcp_recved(tcp_pcb* p, u16_t len){ p->recved += len; }
inline err_t tcp_close(tcp_pcb* p){
  net::closes++;
  if(net::closeResult != ERR_OK) return net::closeResult;
  if(p->state == CLOSED || p->state == SYN_SENT){ net::free(p); return ERR_OK; }
  p->state = FIN_WAIT_1;
  p->recv = nullptr; p->sent = nullptr; p->poll = nullptr; p->errf = nullptr; p->callback_arg = nullptr;
  net::closing.insert(p);
  return ERR_OK;
}
inline void tcp_abort(tcp_pcb* p){
  net::aborts++;
  tcp_err_fn errf = p->errf;
  void* arg = p->callback_arg;
  if(p == net::input) net::inputAborted = true;
  net::free(p);
  if(errf) errf(arg, ERR_ABRT);
}
inline err_t tcp_write(tcp_pcb* p, const void* data, u16_t len, u8_t){
  if(p->state != ESTABLISHED) return ERR_CONN;
  net::wire.append((const char*)data, len);
  net::unacked += len;
  return ERR_OK;
}
inline err_t tcp_output(tcp_pcb*){ return ERR_OK; }
inline u16_t tcp_sndbuf(tcp_pcb*){ return 2920; }
inline u16_t tcp_mss(tcp_pcb*){ return 1460; }
inline void tcp_nagle_disable(tcp_pcb*){}
inline void tcp_nagle_enable(tcp_pcb*){}
inline bool tcp_nagle_disabled(tcp_pcb*){ return false; }
inline void pbuf_free(pbuf* p){ net::pbuf_release(p); }
inline void pbuf_chain(pbuf* head, pbuf* tail){ while(head->next) head = head->next; head->next = tail; }
// AsyncServer (not used by the uploaders) links against these.
inline err_t tcp_bind(tcp_pcb*, const IPAddress*, u16_t){ return ERR_USE; }
inline err_t tcp_bind(tcp_pcb*, IPAddress, u16_t){ return ERR_USE; }
inline tcp_pcb* tcp_listen(tcp_pcb*){ return nullptr; }
inline void tcp_accept(tcp_pcb*, tcp_accept_fn){}
}  // extern "C++"
