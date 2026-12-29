// Exercise the time service with fake lwIP and Wire. See test_time_policy for the decision matrix.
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
#include "host_ntp_io.h"
static RTC rtc;
static bool RTCrunning, RTClowBat, powerFailRestart;
static uint32_t programStartTime, wifiConnectTime, timeSynchInterval=3600;
static const char* ntpServers = nullptr;
struct serviceBlock;
static struct { bool connected = true; bool isConnected(){ return connected; } } WiFi;
static bool hasSD = true, sampling = true;
namespace SdMedia { static bool blocked; }
static struct Log {
  uint32_t key = 0;
  bool open = true;
  bool isOpen(){ return open; }
  uint32_t lastKey(){ return key; }
} Current_log, History_log;
namespace Boot { enum { Calendar, Admin }; int restarts; void restart(int tag){ TEST_ASSERT_EQUAL(Admin,tag); ++restarts; } }
uint32_t UTC2Local(uint32_t v){ return v; }
uint32_t local2UTC(uint32_t v){ return v; }

#define IOTAWATT_BUILD_UTC 1797033600UL
static int rotations;
static bool rotateLogs(uint32_t){ ++rotations; return true; }
namespace Boot { static bool low; bool rtcLow(){ return low; } void setRtcLow(bool v){ low = v; } }
#define IOTAWATT_LAB
static uint32_t RTC_USER_MEM[128];
#include "timeServices.cpp"

static uint32_t ntpOf(uint64_t unixTime){ return (uint32_t)(unixTime + TP::ntpUnixOffset); }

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
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_TRUE(timeValid); // even with future History and unavailable Current
  hostMillis += 60998; r[4] = 1; r[3] = 0x15; // 62 ticks near a phase boundary
  TEST_ASSERT_TRUE(checkRTC()); TEST_ASSERT_TRUE(RTCrunning && timeValid && !ntpSynced);
  Current_log.open = true; History_log.key = 0;
  uint64_t epochMs = clocks.map.utc(hostMillis);
  TEST_ASSERT_EQUAL_UINT(TP::Rtc, timeStatus().source);
  hostMillis += 2ULL << 32;
  TEST_ASSERT_EQUAL_UINT32((epochMs + (2ULL << 32)) / 1000, UTCtime());
  TEST_ASSERT_FALSE(checkRTC());
  TEST_ASSERT_TRUE(timeValid && !RTCrunning);
}

static void reply(ip_addr_t server, uint32_t epoch, uint32_t fraction = 0){
  dns(nullptr, &server, cookie); timeSync(nullptr);
  TEST_ASSERT_TRUE(onPacket != nullptr);
  packet.data[0] = 0x24; packet.data[1] = 1;
  memcpy(packet.data+24, packet.data+40, 8);
  uint32_t tx[] = {htonl(ntpOf(epoch)), htonl(fraction)};
  memcpy(packet.data+40, tx, sizeof tx);
  onPacket(nullptr, &pcb, &packet, &server, 123);
  timeSync(nullptr); TEST_ASSERT_TRUE(!onPacket);
}

static void test_dns_timeout_and_sync(){
  hostMillis = 2000; rtcSampleMs = millis(); rtcSample = 0;
  timeValid = false; clocks = ClockState{}; Wire.nack = true;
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
  reply(server, 2085978496u);                           // all-zero transmit timestamp
  TEST_ASSERT_FALSE(timeValid || clocks.collecting);
  Current_log.open = History_log.open = false;          // A6: failed logs never gate time
  hostMillis += 5000; timeSync(nullptr); reply(server, 2085978512u); // era 1, wire seconds 16
  TEST_ASSERT_FALSE(timeValid);                         // one observation isn't enough
  hostMillis += 5000; timeSync(nullptr); reply(2, 2085978517u);
  TEST_ASSERT_TRUE(timeValid && ntpSynced && !RTCrunning);
  TEST_ASSERT_EQUAL_UINT32(2085978517u, UTCtime());
  TEST_ASSERT_EQUAL_UINT(TP::Ntp2, timeStatus().source);
  Current_log.open = History_log.open = true;
  Current_log.key = UTCtime() + 500;
  timeSync(nullptr); TEST_ASSERT_TRUE(timeStatus().ahead);
  Current_log.key = 0;
  timeSync(nullptr); TEST_ASSERT_FALSE(timeStatus().ahead);
}

static void restartClock(){
  hostMillis = 2000; clocks = {}; ntp = {}; rtcSample = rtcSampleMs = 0;
  timeValid = ntpSynced = RTCrunning = Boot::low = false;
}

static void test_ntp_boundary_pairs(){
  // Two IPs straddle the NTP wrap, signed Unix limit and end of RTC range.
  for(uint32_t edge : {2085978496u, 2147483648u, 4102444800u}){
    restartClock(); Wire = {};
    timeSync(nullptr); reply(1, edge - 5, 0x80000000u);
    TEST_ASSERT_FALSE(timeValid);
    hostMillis += 5000; timeSync(nullptr); reply(2, edge, 0x80000000u);
    TEST_ASSERT_TRUE(timeValid && ntpSynced && timeStatus().source == TP::Ntp2);
    TEST_ASSERT_EQUAL_UINT32(edge, UTCtime());
    TEST_ASSERT_EQUAL_UINT64(hostMillis + 500, millisAtUTCTime(edge + 1));
    TEST_ASSERT_EQUAL(edge < 4102444800u, Wire.stoppedWrite);
    TEST_ASSERT_FALSE(Boot::low);
  }
}

static void test_rtc_boundary_restart(){
  for(uint32_t edge : {2085978496u, 2147483648u, 4102444800u}){
    restartClock(); Wire = {};
    TEST_ASSERT_TRUE(rtc.begin());
    for(unsigned n = 2; n > 0; --n){
      TEST_ASSERT_TRUE(rtc.adjust(DateTime(edge - n)));
      TEST_ASSERT_TRUE(checkRTC()); hostMillis += 1000;
    }
    TEST_ASSERT_TRUE(timeValid && RTCrunning);
    TEST_ASSERT_EQUAL_UINT32(edge, UTCtime());
    if(edge == 4102444800u){
      TEST_ASSERT_EQUAL_HEX8(0x99, Wire.reg[9]);
      TEST_ASSERT_FALSE(rtc.adjust(DateTime(edge)));
      // PCF8523 rolls 99 -> 00 with no century bit. Simulate Jan 1.
      Wire.reg[3] = Wire.reg[4] = Wire.reg[5] = Wire.reg[9] = 0;
      Wire.reg[6] = Wire.reg[8] = 1;
      TEST_ASSERT_FALSE(checkRTC());
      TEST_ASSERT_TRUE(timeValid && !RTCrunning);
      restartClock();
      TEST_ASSERT_FALSE(checkRTC()); TEST_ASSERT_FALSE(timeValid);
      disciplineRTC(edge, hostMillis, true);
      TEST_ASSERT_FALSE(Boot::low); // do not mark a write the RTC can't store
      timeSync(nullptr); reply(1, edge + 1);
      hostMillis += 5000; timeSync(nullptr); reply(2, edge + 6);
      TEST_ASSERT_TRUE(timeValid && ntpSynced && !RTCrunning);
      TEST_ASSERT_EQUAL_UINT32(edge + 6, UTCtime());
      TEST_ASSERT_EQUAL_HEX8(0, Wire.reg[9]);
    } else {
      TEST_ASSERT_TRUE(rtc.adjust(DateTime(edge)));
      TEST_ASSERT_TRUE(checkRTC());
      restartClock(); // restart with no network
      TEST_ASSERT_TRUE(checkRTC()); hostMillis += 1000;
      TEST_ASSERT_TRUE(rtc.adjust(DateTime(edge + 1)));
      TEST_ASSERT_TRUE(checkRTC());
      TEST_ASSERT_TRUE(timeValid && RTCrunning && !ntpSynced);
      TEST_ASSERT_EQUAL_UINT32(edge + 1, UTCtime());
    }
  }
}

static void test_single_then_independent_probe(){
  // Exercise each reason independently: warm-boot label, sticky label
  // with a weak marker, and a future log with a daily configured interval.
  for(auto label : {TP::RtcLow, TP::Ntp2, TP::Rtc}){
    ntp = {}; clocks = ClockState{}; hostMillis = 2000;
    timeValid = RTCrunning = true; Boot::low = label == TP::Ntp2;
    auto source = label == TP::Rtc ? ntpDHCP : ntpConfigured;
    ntpServers = source == ntpConfigured ? "router.lan" : nullptr;
    dhcpServer = source == ntpDHCP ? 1 : 0;
    clocks.policy.status.source = label;
    clocks.map.offset = 1800000000000LL;
    timeSynchInterval = 86400;
    uint32_t start = label == TP::Rtc ? 3600 : 0;
    Current_log.key = start ? UTCtime()+start+900 : 0;
    clocks.lastExtra = start ? 1 : 0;
    auto answer = [&](ip_addr_t ip){
      dns(nullptr,&ip,cookie); timeSync(nullptr);
      TEST_ASSERT_NOT_NULL(onPacket);
      packet.data[0]=0x24; packet.data[1]=1;
      memcpy(packet.data+24,packet.data+40,8);
      uint32_t tx = htonl(ntpOf(UTCtime()));
      memcpy(packet.data+40,&tx,4); memset(packet.data+44,0,4);
      onPacket(nullptr,&pcb,&packet,&ip,123);
      timeSync(nullptr);
    };
    for(int seconds : {2,7,62,117,122}){
      hostMillis = (start+seconds)*1000;
      rtcSampleMs = millis(); rtcSample = UTCtime();
      TEST_ASSERT_EQUAL_UINT(10,timeSync(nullptr));
      TEST_ASSERT_EQUAL(seconds==122 ? ntpDefault : source, ntp.source);
      answer(seconds==122 ? 2 : 1);
      if(seconds==117) TEST_ASSERT_EQUAL(label,timeStatus().source);
    }
    TEST_ASSERT_TRUE(!Boot::low && timeStatus().source==TP::Ntp2 && RTCrunning);
    hostMillis += 5000;
    TEST_ASSERT_EQUAL_UINT(1000,timeSync(nullptr)); // no third probe
    TEST_ASSERT_EQUAL(Idle,ntp.phase);
  }
  ntpServers=nullptr; dhcpServer=0; Current_log.key=0; timeSynchInterval=3600;
}

// A slow rotation used to expire the six-hour vote between pool visits.
// Configured and DHCP can both be the same router. Only the pool adds IPs.
static void test_dispute_revisits_pool(){
  for(unsigned mode : {1,2,3}){
    ntp = {}; clocks = {}; hostMillis = 0;
    ntpServers = mode & 1 ? "router.lan" : nullptr;
    dhcpServer = mode & 2;
    timeValid = RTCrunning = true; Boot::low = false;
    clocks.policy.status.source = TP::Rtc;
    clocks.map.offset = 1800007200000LL; // trusted RTC two hours fast
    uint64_t last[4] = {}, maxGap = 0;
    unsigned queries = 0;
    while(timeStatus().source != TP::Ntp2 && hostMillis < 390*TP::minute){
      rtcSample = UTCtime(); rtcSampleMs = millis();
      uint32_t delayMs = timeSync(nullptr);
      if(ntp.phase == Resolving){
        ++queries;
        auto& at = last[ntp.source];
        maxGap = std::max(maxGap, hostMillis - at);
        at = hostMillis;
        ip_addr_t ip = ntp.source == ntpDefault ? 10 + ntp.index % 4 : 2;
        dns(nullptr,&ip,cookie);
      } else if(ntp.phase == Waiting){
        packet.data[0]=0x24; packet.data[1]=1;
        memcpy(packet.data+24,packet.data+40,8);
        uint32_t tx = htonl(ntpOf(1800000000 + hostMillis/1000));
        memcpy(packet.data+40,&tx,4); memset(packet.data+44,0,4);
        onPacket(nullptr,&pcb,&packet,&ntp.server,123);
      }
      hostMillis += delayMs;
    }
    TEST_ASSERT_EQUAL(TP::Ntp2,timeStatus().source);
    TEST_ASSERT_TRUE(hostMillis >= 6*TP::hour && hostMillis < 390*TP::minute);
    TEST_ASSERT_TRUE(last[ntpDefault] && maxGap <= 45*TP::minute && queries <= 130);
    TEST_ASSERT_EQUAL(5,clocks.disputeMinutes);
    TEST_ASSERT_UINT32_WITHIN(1,1800000000 + hostMillis/1000,UTCtime());
  }
  ntpServers = nullptr; dhcpServer = 0;
}

// Drive the real write-back path. Every successful trim resets the simulated
// crystal drift, not the independent provenance of a previously trusted RTC.
static void test_single_server_drift_keeps_veto(){
  for(int ppm : {-20,20}){
    clocks = {}; ntp = {}; Wire = {}; Boot::low = false;
    TEST_ASSERT_TRUE(rtc.begin());
    clocks.policy.status.source = TP::Rtc;
    clocks.map.offset = 1800000000000LL;
    timeValid = true;
    int drift = 0, writes = 0;
    for(unsigned i=0; i<=30*24*12; ++i){
      hostMillis = i*5*TP::minute;
      if(i) drift += ppm*300;
      rtcSample = (clocks.map.utc(hostMillis) + drift)/1000;
      rtcSampleMs = millis(); RTCrunning = true;
      ntp.server = 1; ntp.seconds = ntpOf(UTCtime());
      consume(hostMillis,0);
      if(!RTCrunning){ ++writes; drift = 0; }
      TEST_ASSERT_FALSE(Boot::rtcLow());
    }
    TEST_ASSERT_TRUE(writes > 0);
    hostMillis += TP::hour;
    rtcSampleMs = millis(); rtcSample = UTCtime(); RTCrunning = true;
    ntp.seconds = ntpOf(UTCtime()+7200);
    for(int ip : {2,3}){
      ntp.server = ip;
      TEST_ASSERT_FALSE(consume(hostMillis,0));
    }
    TEST_ASSERT_TRUE(timeStatus().conflict && timeStatus().source == TP::Rtc);
  }
}

static void test_auto_rotation(){
  clocks = ClockState{}; hostMillis = 0; Boot::low = false;
  timeValid = RTCrunning = true;
  clocks.map.offset = clocks.policy.pairOffset = 1800000000000LL;
  clocks.policy.status.source = TP::Ntp2;
  History_log.key = 1802000000; Current_log.key = 0;
  int notices = alarms;
  for(int i = 0; i <= 168; ++i){
    hostMillis = i * TP::hour;
    clocks.policy.lastPair = rtcSampleMs = hostMillis;
    rtcSample = UTCtime();
    checkLogs(hostMillis);
    TEST_ASSERT_EQUAL_INT(i == 168, rotations);
  }
  TEST_ASSERT_EQUAL_INT(notices + 1, alarms);
  TEST_ASSERT_EQUAL_INT(1, Boot::restarts);
  History_log.key = 0;
}

static void test_rotation_drift_and_outages(){
  for(int ppm : {-20,20}){
    clocks = ClockState{}; Boot::restarts = rotations = 0; Boot::low = false;
    timeValid = RTCrunning = true; History_log.key = 1802000000;
    clocks.map.offset = clocks.policy.pairOffset = 1800000000900LL;
    clocks.policy.status.source = TP::Ntp2;
    int drift = 0;
    for(int h=0;h<=169;++h){
      hostMillis = h*TP::hour;
      bool online = h%24 != 10 && h%24 != 11;
      WiFi.connected = online;
      if(online) clocks.policy.lastPair = hostMillis;
      if(h) drift += ppm*3600/1000;
      rtcSampleMs = hostMillis;
      rtcSample = (clocks.map.utc(hostMillis) + drift)/1000;
      if(online && TP::magnitude(int64_t(rtcSample)-UTCtime())>=3){
        rtcSample = UTCtime(); drift = 0;
      }
      checkLogs(hostMillis);
      TEST_ASSERT_EQUAL_INT(h>=168, rotations);
    }
    TEST_ASSERT_EQUAL_INT(1,Boot::restarts);
    History_log.key = 0;
  }
}

static void test_low_provenance_and_offline_slew(){
  clocks = ClockState{}; Wire = {}; hostMillis = 0;
  timeValid = ntpSynced = RTCrunning = false; rtcSample = 0;
  disciplineRTC(1800000000, 0, true);
  TEST_ASSERT_TRUE(Boot::rtcLow());
  rtcSample = 0;                                 // warm restart
  TEST_ASSERT_TRUE(checkRTC());
  hostMillis = 1200; Wire.reg[3]++;
  TEST_ASSERT_TRUE(checkRTC());
  TEST_ASSERT_EQUAL_UINT(TP::RtcLow, timeStatus().source);
  TEST_ASSERT_EQUAL_UINT32(1800000001, UTCtime());
  disciplineRTC(1800000010, hostMillis, false);
  TEST_ASSERT_FALSE(Boot::rtcLow());
  WiFi.connected = false;
  hostMillis += 1200;
  Wire.reg[3]++;
  auto before = clocks.map.utc(hostMillis);
  TEST_ASSERT_TRUE(checkRTC());
  TEST_ASSERT_EQUAL_INT64(before,clocks.map.utc(hostMillis)); // no offline step
  TEST_ASSERT_TRUE(clocks.map.change > 0);
  WiFi.connected = true;
}

static void test_lab_restore_disputed_rtc(){
  restartClock(); Wire = {};
  TEST_ASSERT_EQUAL(400,Lab::writeRTC(false,4102444800u));
  TEST_ASSERT_EQUAL(400,Lab::writeRTC(false,1));
  rtc = RTC{}; Wire.m41 = true;
  TEST_ASSERT_EQUAL(503,Lab::writeRTC(false,2087942400));
  rtc = RTC{}; Wire = {};
  Lab::setRtcInjected(false);
  TEST_ASSERT_EQUAL(200,Lab::writeRTC(false,2087942400));
  TEST_ASSERT_TRUE(Lab::rtcInjected());
  restartClock();
  TEST_ASSERT_TRUE(checkRTC()); hostMillis += 1000; ++Wire.reg[3];
  TEST_ASSERT_TRUE(checkRTC());
  TEST_ASSERT_EQUAL_UINT32(2087942401,UTCtime());
  TEST_ASSERT_EQUAL(409,Lab::writeRTC(true,0)); // never restore from injected UTC
  timeSync(nullptr); reply(1,1800000000);
  hostMillis += 5000; timeSync(nullptr); reply(2,1800000005);
  TEST_ASSERT_TRUE(timeStatus().conflict && UTCtime() > 2087942400);
  hostMillis += 2000;
  TEST_ASSERT_TRUE(Lab::rtcInjected());
  TEST_ASSERT_EQUAL(200,Lab::writeRTC(true,0));
  TEST_ASSERT_TRUE(Lab::rtcInjected());
  bool low, switched; uint32_t epoch;
  TEST_ASSERT_TRUE(rtc.readTime(epoch,low,switched));
  TEST_ASSERT_EQUAL_UINT32(1800000007,epoch);
  hostMillis += 15 * TP::minute;
  TEST_ASSERT_EQUAL(409,Lab::writeRTC(true,0));
  // A successful restore, a single IP, and even two agreeing IPs more
  // than 2 s off the RTC must all leave the interlock in place.
  for(unsigned skew : {2500u, 2000u}){
    restartClock();
    TEST_ASSERT_TRUE(checkRTC()); hostMillis += 1000; ++Wire.reg[3];
    TEST_ASSERT_TRUE(checkRTC());
    uint32_t start = UTCtime() + skew / 1000;
    uint32_t fraction = skew % 1000 ? 0x80000000u : 0;
    timeSync(nullptr); reply(1,start,fraction);
    TEST_ASSERT_TRUE(Lab::rtcInjected());
    hostMillis += 5000; timeSync(nullptr); reply(2,start+5,fraction);
    TEST_ASSERT_EQUAL(TP::Ntp2,timeStatus().source);
    TEST_ASSERT_EQUAL(skew > 2000,Lab::rtcInjected());
  }
}

int main(int, char**){
  UNITY_BEGIN();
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
  RUN_TEST(test_single_server_drift_keeps_veto);
  RUN_TEST(test_single_then_independent_probe);
  RUN_TEST(test_auto_rotation);
  RUN_TEST(test_rotation_drift_and_outages);
  RUN_TEST(test_low_provenance_and_offline_slew);
  RUN_TEST(test_dispute_revisits_pool);
  RUN_TEST(test_ntp_boundary_pairs);
  RUN_TEST(test_rtc_boundary_restart);
  RUN_TEST(test_lab_restore_disputed_rtc);
  return UNITY_END();
}
