#pragma once
#include <string>
#include <vector>

struct udp_pcb {};
struct pbuf { std::string bytes; };
struct ip_addr_t { unsigned a,b,c,d; };
inline void IP_ADDR4(ip_addr_t* ip,unsigned a,unsigned b,unsigned c,unsigned d){ *ip = {a,b,c,d}; }
constexpr int PBUF_TRANSPORT = 1, PBUF_RAM = 2, ERR_OK = 0;
inline struct HostUDP {
  unsigned opens = 0, closes = 0, allocations = 0, frees = 0, failure = 0;
  std::vector<std::string> packets;
} hostUDP;
inline udp_pcb* udp_new(){
  ++hostUDP.opens;
  return hostUDP.failure == 1 ? nullptr : new udp_pcb;
}
inline void udp_remove(udp_pcb* p){ ++hostUDP.closes; delete p; }
inline pbuf* pbuf_alloc(int layer, unsigned len, int type){
  if(hostUDP.failure == 2 || layer != PBUF_TRANSPORT || type != PBUF_RAM) return nullptr;
  ++hostUDP.allocations;
  return new pbuf{std::string(len,0)};
}
inline int pbuf_take(pbuf* p, const void* bytes, unsigned len){
  if(hostUDP.failure == 3 || len != p->bytes.size()) return -1;
  p->bytes.assign((const char*)bytes,len);
  return ERR_OK;
}
inline void pbuf_free(pbuf* p){ ++hostUDP.frees; delete p; }
inline int udp_sendto(udp_pcb*, pbuf* p, const ip_addr_t* ip, uint16_t port){
  if(hostUDP.failure == 4 || ip->a != 192 || ip->b || ip->c != 2 || ip->d != 4 || port != 5514) return -1;
  hostUDP.packets.push_back(p->bytes);
  return ERR_OK;
}
