// ntpReplyPlausible(): NTP reply validation in timeSync (Tracker B1).
// ntpServerName(): which time server timeSync asks (configured, then DHCP option 42, then defaults).
#include <unity.h>
#include <string>
#include <string.h>
#include <algorithm>
using std::min;
#define F(s) (s)
#define PROGMEM
#define pgm_read_byte(p) (*(const uint8_t*)(p))
#define memcpy_P memcpy
#define PSTR(x) x
#define snprintf_P snprintf
class __FlashStringHelper;
#include "RTC.cpp"
#include <arpa/inet.h>
#include "timeServices.h"
#define IotaWatt_h
#define trace(...) ((void)0)
static int alarms;
#define log(...) (++alarms)
constexpr int pin_I2C_SDA=4, pin_I2C_SCL=5, INPUT_PULLUP=2, OUTPUT_OPEN_DRAIN=3, LOW=0, HIGH=1;
static void pinMode(int,int){}
static void digitalWrite(int,int){}
static int digitalRead(int){ return 1; }
static void delayMicroseconds(unsigned){}
static RTC rtc;
static bool RTCrunning, RTClowBat, powerFailRestart;
static uint32_t programStartTime, wifiConnectTime, timeSynchInterval=3600;
static const char* ntpServers = nullptr;
struct serviceBlock;
static struct { bool isConnected(){ return true; } } WiFi;
static bool hasSD = true;
static struct Log {
  uint32_t key = 0;
  bool open = true;
  bool isOpen(){ return open; }
  uint32_t lastKey(){ return key; }
} Current_log, History_log;
namespace Boot { enum { Calendar }; void restart(int){ TEST_FAIL(); } }
uint32_t UTC2Local(uint32_t v){ return v; }
uint32_t local2UTC(uint32_t v){ return v; }

// Capture the real lwIP callback registrations. Nothing advances until the test drives it.
using ip_addr_t = uint32_t;
constexpr int SNTP_MAX_SERVERS=1, ERR_OK=0, ERR_INPROGRESS=-5, PBUF_RAM=0, PBUF_TRANSPORT=0;
static const ip_addr_t* sntp_getserver(int){ return nullptr; }
#define IP_IS_V4(p) true
#define ip4_addr_get_u32(p) (*(p))
#define ip_2_ip4(p) (p)
#define ip_addr_cmp(a,b) (*(a)==*(b))
static void (*dns)(const char*, const ip_addr_t*, void*);
static void* cookie;
static int dns_gethostbyname(const char*, ip_addr_t*, decltype(dns) cb, void* arg){
  dns = cb; cookie = arg; return ERR_INPROGRESS;
}
struct udp_pcb {} pcb;
struct pbuf { uint8_t data[48]; } packet;
static void (*onPacket)(void*, udp_pcb*, pbuf*, const ip_addr_t*, uint16_t);
static udp_pcb* udp_new(){ return &pcb; }
static int udp_connect(udp_pcb*, ip_addr_t*, int){ return 0; }
static pbuf* pbuf_alloc(int,int,int){ return &packet; }
static int pbuf_take(pbuf* p, void* data, int n){ memcpy(p->data,data,n); return 0; }
static int pbuf_copy_partial(pbuf* p, void* dst, int n, int){ memcpy(dst,p->data,n); return n; }
static void pbuf_free(pbuf*){}
static void udp_recv(udp_pcb*, decltype(onPacket) cb, void*){ onPacket=cb; }
static int udp_send(udp_pcb*, pbuf*){ return 0; }
static void udp_remove(udp_pcb*){ onPacket=nullptr; }
#include "timeServices.cpp"

static uint32_t ntpOf(uint64_t unixTime){ return (uint32_t)(unixTime + NTP_UNIX_OFFSET); }

static std::string pick(uint32_t i, const char* cfg, const uint32_t* dhcp, int n, uint8_t expectSource, size_t outLen = 80){
  char out[256]; memset(out, 'X', sizeof out);
  uint8_t src = ntpServerName(i, cfg, dhcp, n, out, outLen);
  TEST_ASSERT_EQUAL_UINT8(expectSource, src);
  TEST_ASSERT_TRUE(strlen(out) < outLen);                    // always terminated inside out
  TEST_ASSERT_EQUAL_CHAR('X', out[outLen]);                  // never writes past outLen
  return out;
}
static const uint32_t ip(int a, int b, int c, int d){ return a | b << 8 | c << 16 | (uint32_t)d << 24; }   // lwIP order

static void test_default_servers_rotate(void){
  const uint32_t none[3] = {0, 0, 0};
  TEST_ASSERT_EQUAL_STRING("time1.google.com", pick(0, nullptr, none, 3, ntpDefault).c_str());
  TEST_ASSERT_EQUAL_STRING("time4.google.com", pick(3, nullptr, none, 3, ntpDefault).c_str());
  TEST_ASSERT_EQUAL_STRING("time2.google.com", pick(5, "", nullptr, 0, ntpDefault).c_str());
  TEST_ASSERT_EQUAL_STRING("time1.google.com", pick(4, " ,; ", none, 3, ntpDefault).c_str());   // separators only
}

static void test_dhcp_servers(void){
  const uint32_t one[3] = {0, ip(192,0,2,1), 0};
  TEST_ASSERT_EQUAL_STRING("192.0.2.1", pick(0, nullptr, one, 3, ntpDHCP).c_str());
  TEST_ASSERT_EQUAL_STRING("192.0.2.1", pick(7, "", one, 3, ntpDHCP).c_str());
  const uint32_t two[3] = {ip(10,0,0,1), ip(255,255,255,254), 0};
  TEST_ASSERT_EQUAL_STRING("10.0.0.1", pick(0, nullptr, two, 3, ntpDHCP).c_str());
  TEST_ASSERT_EQUAL_STRING("255.255.255.254", pick(1, nullptr, two, 3, ntpDHCP).c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.1", pick(2, nullptr, two, 3, ntpDHCP).c_str());
}

static void test_configured_servers_win(void){
  const uint32_t one[3] = {ip(192,0,2,1), 0, 0};
  TEST_ASSERT_EQUAL_STRING("ntp.lan", pick(0, "ntp.lan", one, 3, ntpConfigured).c_str());
  const char* list = " a.lan,b.lan ;\t10.1.2.3 ,";
  TEST_ASSERT_EQUAL_STRING("a.lan", pick(0, list, one, 3, ntpConfigured).c_str());
  TEST_ASSERT_EQUAL_STRING("b.lan", pick(1, list, one, 3, ntpConfigured).c_str());
  TEST_ASSERT_EQUAL_STRING("10.1.2.3", pick(2, list, one, 3, ntpConfigured).c_str());
  TEST_ASSERT_EQUAL_STRING("a.lan", pick(3, list, one, 3, ntpConfigured).c_str());
  TEST_ASSERT_EQUAL_STRING("a.lan", pick(0xFFFFFFFF, list, one, 3, ntpConfigured).c_str());   // 4294967295 % 3 == 0
}

// Names too long for the buffer are skipped; if none fit, fall back to the next source.
static void test_overlong_and_bad_names(void){
  const uint32_t one[3] = {ip(10,0,0,9), 0, 0};
  std::string longName(200, 'n');
  TEST_ASSERT_EQUAL_STRING("short.lan", pick(0, (longName + ",short.lan").c_str(), one, 3, ntpConfigured).c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.9", pick(0, longName.c_str(), one, 3, ntpDHCP).c_str());
  TEST_ASSERT_EQUAL_STRING("time1.google.com", pick(0, longName.c_str(), nullptr, 0, ntpDefault).c_str());
  TEST_ASSERT_EQUAL_STRING("abcdefg", pick(0, "abcdefg", nullptr, 0, ntpConfigured, 8).c_str());   // exactly fits
  TEST_ASSERT_EQUAL_STRING("time1.g", pick(0, "abcdefgh", nullptr, 0, ntpDefault, 8).c_str());     // doesn't fit: truncated default
  for(uint32_t seed = 1; seed < 3000; seed++){                // fuzz: random bytes as the setting
    char cfg[64]; uint32_t s = seed; for(auto& c : cfg){ s = s * 1103515245 + 12345; c = (char)(s >> 16); }
    cfg[63] = 0;
    char out[33]; memset(out, 'X', sizeof out);
    ntpServerName(seed, cfg, one, 3, out, 32);
    TEST_ASSERT_TRUE(strlen(out) < 32); TEST_ASSERT_EQUAL_CHAR('X', out[32]);
  }
}


static void test_accepts_2018_through_2106(void){
  const uint64_t ok[] = {1527811200ULL,   // 2018-06-01
                         1795561084ULL,   // 2026-11-24
                         1830384000ULL,   // 2028-01-02 (rejected before the fix)
                         2208988800ULL,   // 2040-01-01, NTP era 1
                         4102444800ULL};  // 2100-01-01
  for(uint64_t t : ok){
    TEST_ASSERT_TRUE(ntpReplyPlausible(0x24, ntpOf(t)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)t, ntpOf(t) - NTP_UNIX_OFFSET);   // uint32 math recovers UNIX time
  }
}
static void test_rejects_before_2018(void){
  TEST_ASSERT_FALSE(ntpReplyPlausible(0x24, ntpOf(1514678400ULL)));    // 2017-12-31
}
static void test_rejects_unsynchronized_server(void){
  TEST_ASSERT_FALSE(ntpReplyPlausible(0xE4, ntpOf(1795561084ULL)));    // leap indicator 3
}
static void test_rejects_zero_transmit_time(void){
  TEST_ASSERT_TRUE(ntpReplyPlausible(0x24, UINT32_MAX));
  TEST_ASSERT_TRUE(ntpReplyPlausible(0x24, 1));
  TEST_ASSERT_FALSE(ntpReplyPlausible(0x24, 0));
}

// Every flags value and a sweep of transmit times: only LI=3, zero and pre-2018 are rejected.
static void test_exhaustive_flags_and_sweep(void){
  for(int flags = 0; flags < 256; flags++){
    for(uint64_t t = 1400000000ULL; t < 4294967296ULL; t += 97000003ULL){
      bool expect = ((flags >> 6) != 3) && (t >= UNIX2018);
      TEST_ASSERT_EQUAL_INT(expect, ntpReplyPlausible((uint8_t)flags, ntpOf(t)));
    }
    TEST_ASSERT_FALSE(ntpReplyPlausible((uint8_t)flags, 0));
  }
}

// B72: a source whose servers never answer is left after NTP_FALLBACK_FAILURES failures in a row, in
// order configured -> DHCP -> defaults -> configured again; a success goes back to the preferred order.
// Simulates timeSync: each attempt asks ntpServerName(from), fails or not, then ntpFallback().
static void test_fallback_when_a_source_never_answers(void){
  const uint32_t dhcp[3] = {ip(192,168,1,1), 0, 0};                  // a router that hands itself out
  const char* cfg = "ntp.broken";
  uint8_t from = ntpConfigured, failures = 0;
  char out[80];
  auto attempt = [&](uint32_t i, bool ok){
    uint8_t used = ntpServerName(i, cfg, dhcp, 3, out, sizeof out, from);
    from = ntpFallback(from, used, failures, ok);
    return used;
  };
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++) TEST_ASSERT_EQUAL_UINT8(ntpConfigured, attempt(i, false));
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++){
    TEST_ASSERT_EQUAL_UINT8(ntpDHCP, attempt(10 + i, false));
    TEST_ASSERT_EQUAL_STRING("192.168.1.1", out);
  }
  TEST_ASSERT_EQUAL_UINT8(ntpDefault, attempt(20, false));             // the defaults: fail once, then succeed
  TEST_ASSERT_EQUAL_UINT8(ntpDefault, attempt(21, true));
  TEST_ASSERT_EQUAL_UINT8(ntpConfigured, from);                        // next sync prefers the configured again
  TEST_ASSERT_EQUAL_UINT8(0, failures);
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++) attempt(30 + i, false);   // everything failing: round and round
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++) attempt(40 + i, false);
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++) TEST_ASSERT_EQUAL_UINT8(ntpDefault, attempt(50 + i, false));
  TEST_ASSERT_EQUAL_UINT8(ntpConfigured, from);
}

// No configured servers: a failing DHCP server falls back straight to the defaults.
static void test_fallback_skips_empty_sources(void){
  const uint32_t dhcp[3] = {ip(10,0,0,1), 0, 0};
  uint8_t from = ntpConfigured, failures = 0; char out[80];
  for(int i = 0; i < NTP_FALLBACK_FAILURES; i++){
    uint8_t used = ntpServerName(i, nullptr, dhcp, 3, out, sizeof out, from);
    TEST_ASSERT_EQUAL_UINT8(ntpDHCP, used);
    from = ntpFallback(from, used, failures, false);
  }
  TEST_ASSERT_EQUAL_UINT8(ntpDefault, ntpServerName(9, nullptr, dhcp, 3, out, sizeof out, from));
  TEST_ASSERT_EQUAL_UINT8(ntpDefault, from);
}

// B73: a sync is due once the interval has passed since the last one; a shorter interval set
// meanwhile applies at once (the service asks every minute).
static void test_sync_due(void){
  const uint32_t t = 1800000000;
  TEST_ASSERT_TRUE(ntpSyncDue(t, 0, 86400));                     // never synced
  TEST_ASSERT_FALSE(ntpSyncDue(t + 3599, t, 3600));
  TEST_ASSERT_TRUE(ntpSyncDue(t + 3600, t, 3600));
  TEST_ASSERT_FALSE(ntpSyncDue(t + 600, t, 86400));             // daily ...
  TEST_ASSERT_TRUE(ntpSyncDue(t + 600, t, 300));                 // ... changed to 5 minutes: due now
  TEST_ASSERT_TRUE(ntpSyncDue(5, 0xFFFFFF00u, 3600) == false);   // across the uint32 wrap: 261 s
}

static void test_unset_clock_deadlines(){
  hostMillis = 100000;
  uint32_t when = UTCtime() + 60;
  TEST_ASSERT_GREATER_THAN_UINT32(1000, when);
  TEST_ASSERT_EQUAL_UINT64(hostMillis + 60000, millisAtUTCTime(when));
  hostMillis = 0;
}

static void test_calendar_integrity(){
  Wire = {};
  RTC chip;
  TEST_ASSERT_TRUE(chip.begin());
  TEST_ASSERT_TRUE(chip.adjust(DateTime(2028,2,29,0,0,12)));
  TEST_ASSERT_TRUE(Wire.stoppedWrite && !(Wire.reg[0] & 0x20));
  Wire.reg[2] = 0x60; // restore standard power management, leave clock running
  bool low, switched; uint32_t epoch;
  TEST_ASSERT_TRUE(chip.readTime(epoch, low, switched));
  TEST_ASSERT_EQUAL_UINT8(0, Wire.reg[2]);
  RTC older;
  Wire.m41 = true;
  TEST_ASSERT_TRUE(older.begin());
  TEST_ASSERT_TRUE(older.adjust(DateTime(2028,2,29,0,0,12)));
  TEST_ASSERT_TRUE(older.readTime(epoch, low, switched));
  Wire.reg[15] = 4;
  TEST_ASSERT_FALSE(older.readTime(epoch, low, switched));
}

static void test_pcf_holdover(){
  Wire = {};
  TEST_ASSERT_TRUE(rtc.begin());
  TEST_ASSERT_TRUE(rtc.adjust(DateTime(2028,2,29,0,0,12)));
  auto r = Wire.reg;
  r[3] = 0x92;                            // OS with otherwise valid seconds
  TEST_ASSERT_FALSE(checkRTC());
  r[3] = 0x1a;                            // used to decode as 20 seconds
  TEST_ASSERT_FALSE(checkRTC());
  r[3] = 0x12; r[2] = 4;
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_TRUE(RTClowBat);
  r[2] = 0; Wire.shortRead = true;
  TEST_ASSERT_FALSE(checkRTC()); Wire.shortRead = false;
  TEST_ASSERT_EQUAL_INT(1, alarms);
  r[2] = 8;                               // switchover, not oscillator stop
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_TRUE(powerFailRestart);
  TEST_ASSERT_FALSE(RTCrunning || timeValid || RTClowBat);
  hostMillis += 1200;
  TEST_ASSERT_FALSE(checkRTC());          // stuck
  TEST_ASSERT_TRUE(checkRTC());
  Current_log.open = false;
  History_log.key = DateTime(2028,2,29,0,1,14).unixtime();
  hostMillis += 1200; r[3]++;
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_FALSE(timeValid);
  hostMillis += 60998; r[4] = 1; r[3] = 0x15; // 62 ticks near a phase boundary
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_TRUE(RTCrunning && timeValid && !ntpSynced);
  Current_log.open = true; History_log.key = 0;
  uint32_t epoch = UTCtime();
  hostMillis += 2ULL << 32;
  TEST_ASSERT_EQUAL_UINT32(epoch + (2ULL << 32) / 1000, UTCtime());
  TEST_ASSERT_FALSE(checkRTC());
  TEST_ASSERT_TRUE(timeValid && !RTCrunning);
}

static void test_dns_timeout_and_sync(){
  hostMillis = 2000; rtcSampleMs = millis(); rtcSample = 0;
  timeValid = false; unixAtBootMs = 0; Wire.nack = true;
  ip_addr_t server = 1;
  TEST_ASSERT_EQUAL_UINT(10, timeSync(nullptr));
  auto stale = cookie;
  hostMillis += 2999; TEST_ASSERT_EQUAL_UINT(10, timeSync(nullptr));
  hostMillis++; TEST_ASSERT_EQUAL_UINT(1000, timeSync(nullptr));
  hostMillis += 5000; timeSync(nullptr);
  dns(nullptr, &server, stale);
  timeSync(nullptr); TEST_ASSERT_TRUE(!onPacket);
  dns(nullptr, &server, cookie); timeSync(nullptr);
  TEST_ASSERT_TRUE(onPacket != nullptr);
  hostMillis += 3000; timeSync(nullptr);
  TEST_ASSERT_TRUE(!onPacket && !timeValid);
  hostMillis += 5000; timeSync(nullptr);
  auto reply = [&](uint32_t epoch, uint8_t flags = 0x24, uint8_t stratum = 1){
    dns(nullptr, &server, cookie); timeSync(nullptr);
    TEST_ASSERT_TRUE(onPacket != nullptr);
    packet.data[0] = flags; packet.data[1] = stratum;
    memcpy(packet.data+24, packet.data+40, 8);
    uint32_t tx = htonl(ntpOf(epoch));
    memcpy(packet.data+40, &tx, 4); memset(packet.data+44, 0, 4);
    onPacket(nullptr, &pcb, &packet, &server, 123);
    timeSync(nullptr); TEST_ASSERT_TRUE(!onPacket);
  };
  const uint32_t rollover = uint32_t(0 - NTP_UNIX_OFFSET);
  reply(rollover); TEST_ASSERT_FALSE(timeValid);        // zero transmit time
  hostMillis += 5000; timeSync(nullptr); reply(rollover - 2);
  TEST_ASSERT_FALSE(timeValid);
  server = 2;
  hostMillis += 5000; timeSync(nullptr); reply(rollover + 3);
  TEST_ASSERT_TRUE(timeValid && ntpSynced && !RTCrunning);
  TEST_ASSERT_EQUAL_UINT32(rollover + 3, UTCtime());
  timeSynchInterval = 5;
  hostMillis += 5000; timeSync(nullptr); reply(rollover + 108);
  TEST_ASSERT_EQUAL_UINT32(rollover + 108, UTCtime());  // one +100s correction
  hostMillis += 5000; timeSync(nullptr); reply(rollover + 5000);
  TEST_ASSERT_EQUAL_UINT32(rollover + 113, UTCtime());  // hold through the outlier
  server = 1;
  hostMillis += 5000; timeSync(nullptr); reply(rollover + 5006);
  TEST_ASSERT_EQUAL_UINT32(rollover + 5006, UTCtime());
  // A single source cannot displace a healthy RTC. Report the dispute
  // once, then clear it only when a usable correction arrives.
  RTCrunning = true; rtcSample = UTCtime(); rtcSampleMs = millis();
  int notices = alarms;
  hostMillis += 5000; timeSync(nullptr); reply(UTCtime() + 3600);
  hostMillis += 5000; timeSync(nullptr); reply(UTCtime() + 3600);
  TEST_ASSERT_TRUE(timeConflict);
  TEST_ASSERT_EQUAL_INT(notices + 1, alarms);
  TEST_ASSERT_EQUAL_UINT32(rollover + 5016, UTCtime());
  Wire.nack = false;
  // Make yesterday a small correction so only the build floor can reject it.
  rtcSample = buildDay(); rtcSampleMs = millis();
  anchor(uint64_t(rtcSample) * 1000, monotonicMillis());
  for(int fault = 0; fault <= 4; ++fault){
    hostMillis += 60000;
    uint32_t now = UTCtime();
    TEST_ASSERT_TRUE(rtc.adjust(DateTime(now)));
    timeSync(nullptr); timeSync(nullptr); // RTC check then DNS
    if(fault == 0) reply(now, 0xe4);
    if(fault == 1) reply(now, 0x24, 0);
    if(fault == 2) reply(now, 0x24, 16);
    if(fault == 3) reply(buildDay() - 1);
    if(fault == 4) reply(now);
    TEST_ASSERT_EQUAL(fault != 4, timeConflict);
    TEST_ASSERT_EQUAL_UINT32(now, UTCtime());
  }
}

static void test_no_self_corroboration(){
  Confirmation gate{};
  uint32_t base = buildDay() + 86400;
  RTCrunning = true; rtcSample = base; rtcSampleMs = 0;
  anchor(uint64_t(base) * 1000, monotonicMillis());
  TEST_ASSERT_FALSE(gate.accept(base + 3600, 0, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3605, 5000, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3665, 65000, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3725, 125000, 0, 1));
  TEST_ASSERT_TRUE(gate.accept(base + 3730, 130000, 0, 2));
  RTCrunning = false;
  gate = {};
  TEST_ASSERT_FALSE(gate.accept(base + 3600, 0, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3660, 59999, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3660, 60000, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 3720, 119999, 0, 1));
  TEST_ASSERT_TRUE(gate.accept(base + 3720, 120000, 0, 1));
}

static void test_clock_steps(){
  RTCrunning = false;
  Confirmation gate{};
  uint32_t base = buildDay() + 86400;
  anchor(uint64_t(base) * 1000, monotonicMillis());
  TEST_ASSERT_TRUE(gate.accept(base + 900, 1000, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base + 901, 2000, 0, 1));
  TEST_ASSERT_FALSE(gate.accept(base - 10000, 7000, base, 1));
  TEST_ASSERT_FALSE(gate.accept(base - 9995, 12000, base, 2));
  TEST_ASSERT_FALSE(gate.accept(base - 1, 18000, base, 1));
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_accepts_2018_through_2106);
  RUN_TEST(test_rejects_before_2018);
  RUN_TEST(test_rejects_unsynchronized_server);
  RUN_TEST(test_rejects_zero_transmit_time);
  RUN_TEST(test_exhaustive_flags_and_sweep);
  RUN_TEST(test_default_servers_rotate);
  RUN_TEST(test_dhcp_servers);
  RUN_TEST(test_configured_servers_win);
  RUN_TEST(test_overlong_and_bad_names);
  RUN_TEST(test_fallback_when_a_source_never_answers);
  RUN_TEST(test_fallback_skips_empty_sources);
  RUN_TEST(test_sync_due);
  RUN_TEST(test_unset_clock_deadlines);
  RUN_TEST(test_calendar_integrity);
  RUN_TEST(test_pcf_holdover);
  RUN_TEST(test_dns_timeout_and_sync);
  RUN_TEST(test_clock_steps);
  RUN_TEST(test_no_self_corroboration);
  return UNITY_END();
}
