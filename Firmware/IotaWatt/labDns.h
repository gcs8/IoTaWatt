#pragma once
#ifndef IOTAWATT_LAB
#error "labDns.h requires IOTAWATT_LAB"
#else
#ifndef IOTAWATT_HOST_TEST
#include <lwip/dns.h>
#endif
#include "lab.h"
#include "monotonic.h"
#include "unixSeconds.h"

// Included once by webServer.cpp. No WiFi.config(), flash or RTC state.
namespace Lab {
static_assert(DNS_MAX_SERVERS == 2, "cover every station resolver");
struct DnsLease {
  ip_addr_t original[2], target;
  uint64_t deadline;
  bool interrupted;
};
static DnsLease lease;

#ifdef IOTAWATT_LAB_INFLUX
// Separate from the saved uploader registry. Cancel even a pending lookup
// and release its HTTP token before letting the scheduler delete the service.
class DnsProbe;
static DnsProbe* probe;
class DnsProbe final : public influxDB_uploader {
public:
  ~DnsProbe() override { Lab::probe = nullptr; }
  void end() override {
    discardRequest();
    _state = stopped_s;
    Uploader::end();
  }
};
#endif

void dnsBoot(){ lease = {}; }

static void restoreDns(){
  if(!lease.deadline) return;
  for(unsigned i = 0; i < 2; ++i) dns_setserver(i, &lease.original[i]);
  lease.deadline = 0;
#ifdef IOTAWATT_LAB_INFLUX
  if(probe) probe->end();
#endif
}

// Called even when no HTTP clients or scheduled services are running.
uint32_t dnsPoll(){
  if(!lease.deadline) return 0;
  const uint64_t now = monotonicMillis();
  // DHCP can replace one or both between loop visits. Repair without
  // extending the deadline or losing the original pair. Invalidate the run:
  // a query could have escaped before the repair.
  for(unsigned i = 0; i < 2; ++i){
    if(!ip_addr_cmp(dns_getserver(i), &lease.target)){
      lease.interrupted = true;
      if(now < lease.deadline) dns_setserver(i, &lease.target);
    }
  }
  if(now >= lease.deadline){
    restoreDns();
    return 0;
  }
  return (lease.deadline - now + 999) / 1000;
}

static bool parseResolver(const String& ip, ip_addr_t& target){
  const char* text = ip.c_str();
  unsigned pos = 0;
  uint32_t part[4];
  for(unsigned i = 0; i < 4; ++i){
    unsigned start = pos;
    while(pos < ip.length() && text[pos] != '.') ++pos;
    if(pos == start || pos - start > 3 || (pos > start + 1 && text[start] == '0') ||
       !parseUnixSeconds(text + start, pos - start, part[i]) || part[i] > 255) return false;
    if(i < 3){
      if(pos == ip.length()) return false;
      ++pos;
    }
  }
  if(pos != ip.length() || !part[0] || part[0] == 127 || part[0] >= 224) return false;
  IP_ADDR4(&target, part[0], part[1], part[2], part[3]);
  return true;
}

static int startDns(const String& ip, uint32_t minutes){
  ip_addr_t target;
  if(!minutes || minutes > 60 || !parseResolver(ip, target)) return 400;
  if(dnsPoll() || !WiFi.isConnected() || ip_addr_isany(dns_getserver(0)) ||
     readOnly() || rtcInjected() || ip_addr_cmp(dns_getserver(0), &target) ||
     ip_addr_cmp(dns_getserver(1), &target)) return 409;
#ifdef IOTAWATT_LAB_INFLUX
  // Never use saved uploader settings, credentials or measurements. The
  // destructor clears probe when a previous service has drained.
  if(probe || !timeValid || !Boot::ledger.uploads()) return 409;
  char config[208];
  int n = snprintf_P(config, sizeof config, PSTR(
    R"({"url":"http://influx-%lu.invalid:8086","database":"lab","postInterval":10,)"
    R"("outputs":[{"name":"zero","units":"Watts","script":"#0"}]})"), (unsigned long)millis());
  if(n <= 0 || size_t(n) >= sizeof config) return 503;
  probe = new (std::nothrow) DnsProbe;
  if(!probe) return 503;
  if(!probe->config(config)){
    probe->end();
    return 503;
  }
#endif
  // The cooperative scheduler cannot dispatch the probe before we return.
  lease.original[0] = *dns_getserver(0);
  lease.original[1] = *dns_getserver(1);
  lease.target = target;
  lease.interrupted = false;
  lease.deadline = monotonicMillis() + minutes * 60000UL;
  for(unsigned i = 0; i < 2; ++i) dns_setserver(i, &lease.target);
  return 200;
}
}
#endif
