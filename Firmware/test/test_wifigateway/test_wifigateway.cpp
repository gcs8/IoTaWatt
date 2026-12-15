// Gateway reachability probe (wifiGateway.h) against a model of the core 3
// lwIP 2 glue: two netif families, an ARP table keyed by lwIP 2 netif
// (ETHARP_TABLE_MATCH_NETIF), and a transmit path that only the lwIP 2
// station interface frees. Requests through anything else are the 104 B per
// probe that ran a bench unit into Boot::Heap after about 90 minutes.
#include <unity.h>
#include <stdint.h>
#include <string.h>

enum { STATION_IF = 0, SOFTAP_IF = 1 };
struct ip4_addr_t { uint32_t addr; };
struct eth_addr { uint8_t addr[6]; };
struct netif {
  netif* next;
  ip4_addr_t gw;
  uint8_t num;
  bool up;
};

static netif staLwip2{nullptr, {0x0164A8C0}, STATION_IF, true};
static netif apLwip2{&staLwip2, {0}, SOFTAP_IF, true};
static netif* netif_list = &apLwip2;     // core order: AP first is allowed
static netif staSdk{nullptr, {0x0164A8C0}, STATION_IF, true}; // the blobs' lwIP 1.4 netif

static int sdkLookups;
extern "C" netif* eagle_lwip_getif(int){ sdkLookups++; return &staSdk; }

static bool netif_is_up(const netif* n){ return n->up; }
static const ip4_addr_t* netif_ip4_gw(const netif* n){ return &n->gw; }
static bool ip4_addr_isany(const ip4_addr_t* a){ return !a || !a->addr; }

// One ARP slot for the gateway: valid until ARP_MAXAGE (300 s) after a reply.
static struct { const netif* owner; uint32_t ip; long expires; } arp;
static long nowS;
static bool gatewayAnswers = true;
static int requests, leaked, pendingReply;
static eth_addr gwMac{{1,2,3,4,5,6}};
static ip4_addr_t gwIp;

static int etharp_find_addr(netif* n, const ip4_addr_t* ip, eth_addr** mac, const ip4_addr_t** out){
  if(arp.owner != n || arp.ip != ip->addr || nowS >= arp.expires) return -1;
  gwIp = *ip;
  *mac = &gwMac; *out = &gwIp;
  return 0;
}

static bool inList(const netif* n){
  for(netif* i = netif_list; i; i = i->next) if(i == n) return true;
  return false;
}

static void etharp_request(netif* n, const ip4_addr_t* ip){
  requests++;
  // Only the glue's linkoutput on an lwIP 2 netif returns the pbuf.
  if(!inList(n)){ leaked += 104; return; }
  if(gatewayAnswers && n->num == STATION_IF){ pendingReply = 1; arp.ip = ip->addr; }
}

static void deliverReplies(){
  if(pendingReply){ arp.owner = &staLwip2; arp.expires = nowS + 300; pendingReply = 0; }
}

#include "wifiGateway.h"

void setUp(){
  arp = {}; nowS = 0; gatewayAnswers = true; requests = leaked = pendingReply = sdkLookups = 0;
  staLwip2.up = apLwip2.up = staSdk.up = true;
  staLwip2.gw.addr = 0x0164A8C0;
}
void tearDown(){}

static void test_uses_lwip2_station_netif(){
  TEST_ASSERT_EQUAL_PTR(&staLwip2, stationNetif());
  gatewayReachable(true);
  TEST_ASSERT_EQUAL(0, sdkLookups);
  TEST_ASSERT_EQUAL(1, requests);
  TEST_ASSERT_EQUAL(0, leaked);
}

static void test_cached_gateway_needs_no_request(){
  arp = {&staLwip2, 0x0164A8C0, 300};
  TEST_ASSERT_TRUE(gatewayReachable(true));
  TEST_ASSERT_EQUAL(0, requests);
}

static void test_miss_then_reply_next_tick(){
  TEST_ASSERT_FALSE(gatewayReachable(true));
  TEST_ASSERT_EQUAL(1, requests);
  deliverReplies();
  nowS++;
  TEST_ASSERT_TRUE(gatewayReachable(false));
  TEST_ASSERT_EQUAL(1, requests);
}

static void test_down_or_missing_station(){
  staLwip2.up = false;
  TEST_ASSERT_FALSE(gatewayReachable(true));
  TEST_ASSERT_EQUAL(0, requests);
  staLwip2.up = true;
  staLwip2.gw.addr = 0;
  TEST_ASSERT_TRUE(gatewayReachable(true));   // no default route: nothing to probe
  TEST_ASSERT_EQUAL(0, requests);
  netif* saved = netif_list;
  apLwip2.next = nullptr;                      // station not registered with lwIP 2
  TEST_ASSERT_NULL(stationNetif());
  TEST_ASSERT_FALSE(gatewayReachable(true));
  apLwip2.next = &staLwip2;
  netif_list = saved;
  TEST_ASSERT_EQUAL(0, requests);
}

// WiFiService's cadence: a check every 30 s, the follow-up a second later.
// Two quiet hours with the cache expiring every five minutes: no leaked
// requests, no three-miss "gateway not responding" renewals.
static void test_two_quiet_hours(){
  int misses = 0, renewals = 0;
  for(nowS = 0; nowS < 7200; nowS += 30){
    if(gatewayReachable(true)){ misses = 0; continue; }
    deliverReplies();
    nowS += 1;
    bool ok = gatewayReachable(false);
    nowS -= 1;
    if(ok){ misses = 0; continue; }
    if(++misses == 3){ renewals++; misses = 0; }
  }
  TEST_ASSERT_EQUAL(0, leaked);
  TEST_ASSERT_EQUAL(0, renewals);
  TEST_ASSERT_LESS_OR_EQUAL(7200 / 300 + 1, requests);  // one per cache expiry
}

static void test_silent_gateway_still_frees(){
  gatewayAnswers = false;
  for(nowS = 0; nowS < 3600; nowS += 30) gatewayReachable(true);
  TEST_ASSERT_EQUAL(120, requests);
  TEST_ASSERT_EQUAL(0, leaked);
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_uses_lwip2_station_netif);
  RUN_TEST(test_cached_gateway_needs_no_request);
  RUN_TEST(test_miss_then_reply_next_tick);
  RUN_TEST(test_down_or_missing_station);
  RUN_TEST(test_two_quiet_hours);
  RUN_TEST(test_silent_gateway_still_frees);
  return UNITY_END();
}
