#pragma once
#include <ArduinoJson.h>
#include <memory>
#include <lwip/udp.h>

namespace RemoteLog {
struct Target {
  uint8_t ip[4]{};
  uint16_t port = 0; // disabled

  bool parse(const char* section){
    JsonDocument doc;
    if(!section || deserializeJson(doc,section)) return false;
    JsonString host = doc[F("host")].as<JsonString>();
    if(!host || host.size() > 15) return false;
    const char* p = host.c_str();
    for(unsigned i=0; i<4; ++i){
      if(i && *p++ != '.') return false;
      if(*p < '0' || *p > '9') return false;
      unsigned value = *p++ - '0';
      while(*p >= '0' && *p <= '9'){
        if(!value) return false; // no ambiguous leading zeroes
        value = value*10 + (*p++ - '0');
        if(value > 255) return false;
      }
      ip[i] = value;
    }
    if(size_t(p-host.c_str()) != host.size() || !ip[0] || ip[0] == 127 || ip[0] >= 224) return false;
    JsonVariantConst service = doc[F("port")];
    // Do not silently ignore future opt-out or transport settings.
    if(doc.size() != (service.isUnbound() ? 1u : 2u)) return false;
    if(!service.isUnbound() && !service.is<uint16_t>()) return false;
    port = service | 514;
    return port != 0;
  }
};

// One in-progress datagram, not a queue. No allocation while disabled.
constexpr size_t limit = 480;
struct Sender {
  Target target;
  struct RemovePCB { void operator()(udp_pcb* p) const { udp_remove(p); } };
  std::unique_ptr<udp_pcb,RemovePCB> pcb;
  std::unique_ptr<char[]> packet;
  uint32_t sent = 0, dropped = 0, pending = 0;
  uint32_t last = 0;
  static constexpr uint32_t cost = 100, burst = 20*cost;
  uint16_t credit = burst, header = 0, used = 0;
  bool discard = false;

  void configure(Target next){
    if(next.port == target.port && !memcmp(next.ip,target.ip,sizeof next.ip)) return;
    target = next;
    pending = 0;
    pcb.reset();
    if(!target.port) packet.reset();
  }
  void append(const uint8_t* data, size_t length, bool final);
private:
  bool beginLine();
  bool send();
};
inline Sender sender;
}
