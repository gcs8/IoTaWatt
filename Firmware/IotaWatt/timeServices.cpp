#include "IotaWatt.h"
#include "monotonic.h"
#include "ntpCheck.h"
#ifndef IOTAWATT_HOST_TEST
#include <sntp.h>
#include <lwip/dns.h>
#include <lwip/udp.h>
#endif

// Legacy duration users (including auth) use uptime seconds before the
// first fix. Never publish or log that as a date. Once anchored, hold over
// on the MCU even if the external RTC or the network subsequently fails.
static uint64_t unixAtBootMs;
bool timeValid = false;
bool ntpSynced = false;

static void anchor(uint64_t unixMs, uint64_t now){
  // Wi-Fi may have connected while UTCtime() was still uptime.
  if(!timeValid && wifiConnectTime) wifiConnectTime += (unixMs - now) / 1000;
  unixAtBootMs = unixMs - now;
  programStartTime = unixAtBootMs / 1000;
  timeValid = true;
}

uint32_t UTCtime(){ return (unixAtBootMs + monotonicMillis()) / 1000; }
uint64_t millisAtUTCTime(uint32_t t){
  uint64_t target = uint64_t(t) * 1000;
  return target > unixAtBootMs ? target - unixAtBootMs : 0;
}

uint32_t UTCtime(uint32_t localtime){
  return local2UTC(localtime);
}

uint32_t localTime() {
  return UTC2Local(UTCtime());
}

uint32_t localTime(uint32_t utctime){
  return UTC2Local(utctime);
}

// Bus clear (UM10204): release the lines, at most nine clocks, then STOP.
// Never drive a high level or wait on a slave holding SCL low.
static bool beginBus(){
  const int sda = pin_I2C_SDA, scl = pin_I2C_SCL;
  pinMode(sda, INPUT_PULLUP);
  pinMode(scl, INPUT_PULLUP);
  delayMicroseconds(5);
  if(!digitalRead(sda)){
    digitalWrite(scl, LOW);
    pinMode(scl, OUTPUT_OPEN_DRAIN);
    for(int i = 0; i < 9 && !digitalRead(sda); i++){
      digitalWrite(scl, LOW);
      delayMicroseconds(5);
      digitalWrite(scl, HIGH);
      delayMicroseconds(5);
    }
    digitalWrite(scl, LOW);
    digitalWrite(sda, LOW);
    pinMode(sda, OUTPUT_OPEN_DRAIN);
    delayMicroseconds(5);
    digitalWrite(scl, HIGH);
    delayMicroseconds(5);
    digitalWrite(sda, HIGH);
    delayMicroseconds(5);
  }
  Wire.begin(sda, scl);
  Wire.setClockStretchLimit(20);
  return digitalRead(scl) && digitalRead(sda) && rtc.begin();
}

static uint32_t rtcSample, rtcSampleMs;
static bool rtcAlarm;

static void invalidRTC(){
  RTCrunning = false;
  rtcSample = 0;
  if(!rtcAlarm) log("RTC unavailable or invalid; check clock and battery.");
  rtcAlarm = true;
}

static bool nearTime(uint32_t a, uint32_t b, uint32_t tolerance){
  return (a > b ? a - b : b - a) <= tolerance;
}

// Compare independent snapshots, never delay setup or loop waiting for a tick.
// After adjustment the written value is the baseline, not proof of a good RTC.
bool checkRTC(){
  bool switched = false;
  uint32_t epoch;
  bool ok = (rtcSample || beginBus()) && rtc.readTime(epoch, RTClowBat, switched);
  if(switched) powerFailRestart = true;
  uint64_t now = monotonicMillis();
  uint32_t elapsed = uint32_t(now - rtcSampleMs) / 1000;
  if(!ok || (timeValid && !nearTime(epoch, UTCtime(), 900)) ||
     (rtcSample && (epoch <= rtcSample || !nearTime(epoch - rtcSample, elapsed, 1)))){
    invalidRTC();
    rtcSampleMs = now;
    return false;
  }
  if(rtcSample){
    RTCrunning = true;
    rtcAlarm = false;
    if(!timeValid) anchor(uint64_t(epoch) * 1000, now);
  }
  rtcSample = epoch;
  rtcSampleMs = now;
  return true;
}

static void disciplineRTC(uint32_t epoch, uint32_t now){
  if(RTCrunning && nearTime(epoch, rtcSample + (now - rtcSampleMs) / 1000, 1)) return;
  if(!rtc.adjust(DateTime(epoch))){
    invalidRTC();
    return;
  }
  RTCrunning = false;
  rtcSample = epoch;
  rtcSampleMs = now;
}

// Require two advancing observations on cold start or a large step. Compare
// elapsed seconds, not exact offsets: successive samples can straddle a tick.
struct Confirmation {
  uint32_t sample, at;
  bool accept(uint32_t epoch, uint32_t now, uint32_t durable){
    uint32_t elapsed = now - at;
    bool small = timeValid && nearTime(epoch, UTCtime(), 900) &&
                 (epoch >= durable || durable - epoch <= 900);
    bool confirmed = sample && elapsed <= 180 && epoch > sample && nearTime(epoch - sample, elapsed, 2);
    if(small || confirmed){
      sample = 0;
      return true;
    }
    sample = epoch;
    at = now;
    return false;
  }
};

// lwIP owns DNS requests beyond our deadline. Pass a generation by value,
// never a stack address. The UDP PCB is connected to the selected IP:123.
namespace {
struct Packet {
  uint8_t flags, stratum, poll, precision;
  uint32_t root[5], origin[2], receive[2], transmit[2];
};
static_assert(sizeof(Packet) == 48, "NTP wire format");

enum Phase : uint8_t { Idle, Resolving, Ready, Waiting, Received, Failed };
struct Exchange {
  udp_pcb* socket;
  ip_addr_t server;
  uint32_t generation, started, seconds;
  uint16_t fractionMs, roundTripMs;
  Phase phase;
  uint8_t index, source, failures;
  uint8_t from = ntpConfigured;
};
Exchange ntp{};

void resolved(const char*, const ip_addr_t* address, void* token){
  if(ntp.phase != Resolving || uintptr_t(token) != ntp.generation) return;
  if(address && IP_IS_V4(address) && ip4_addr_get_u32(ip_2_ip4(address))){
    ntp.server = *address;
    ntp.phase = Ready;
  } else ntp.phase = Failed;
}

void resolve(){
  uint32_t dhcp[SNTP_MAX_SERVERS];
  for(int i = 0; i < SNTP_MAX_SERVERS; i++){
    const ip_addr_t* addr = sntp_getserver(i);
    dhcp[i] = (addr && IP_IS_V4(addr)) ? ip4_addr_get_u32(ip_2_ip4(addr)) : 0;
  }
  char name[80];
  ntp.source = ntpServerName(++ntp.index, ntpServers, dhcp, SNTP_MAX_SERVERS, name, sizeof name, ntp.from);
  ntp.phase = Resolving;
  ntp.started = millis();
  void* token = reinterpret_cast<void*>(uintptr_t(++ntp.generation));
  ip_addr_t ip;
  auto result = dns_gethostbyname(name, &ip, resolved, token);
  if(result != ERR_INPROGRESS) resolved(name, result == ERR_OK ? &ip : nullptr, token);
}

void receive(void*, udp_pcb*, pbuf* p, const ip_addr_t* addr, uint16_t port){
  Packet reply;
  if(ntp.phase == Waiting && port == 123 && ip_addr_cmp(addr, &ntp.server) &&
     pbuf_copy_partial(p, &reply, sizeof reply, 0) == sizeof reply &&
     reply.origin[0] == ntp.generation && reply.origin[1] == ntp.started){
    ntp.seconds = ntohl(reply.transmit[0]);
    ntp.fractionMs = uint64_t(ntohl(reply.transmit[1])) * 1000 >> 32;
    ntp.roundTripMs = millis() - ntp.started;
    ntp.phase = (reply.flags & 7) == 4 && reply.stratum > 0 && reply.stratum < 16 &&
                ntpReplyPlausible(reply.flags, ntp.seconds) ? Received : Failed;
  }
  pbuf_free(p);
}

bool sendRequest(){
  ntp.socket = udp_new();
  if(!ntp.socket || udp_connect(ntp.socket, &ntp.server, 123) != ERR_OK) return false;
  pbuf* p = pbuf_alloc(PBUF_TRANSPORT, sizeof(Packet), PBUF_RAM);
  if(!p) return false;
  Packet request{};
  request.flags = 0x23;  // NTPv4 client; server echoes the opaque transmit cookie
  request.transmit[0] = ntp.generation;
  request.transmit[1] = ntp.started = millis();
  udp_recv(ntp.socket, receive, nullptr);
  ntp.phase = Waiting;
  bool sent = pbuf_take(p, &request, sizeof request) == ERR_OK && udp_send(ntp.socket, p) == ERR_OK;
  pbuf_free(p);
  return sent;
}

void finish(){
  if(ntp.socket) udp_remove(ntp.socket);
  ntp.socket = nullptr;
  ntp.phase = Idle;
}
}

uint32_t timeSync(serviceBlock*){
  static Confirmation confirmation{};
  static uint32_t lastSync, lastNotice, retryAt;
  const uint64_t now = monotonicMillis();
  const uint32_t seconds = now / 1000;
  trace(T_timeSync, ntp.phase);
  // Retain the 42-day restart until a bench soak covers all wrap sites.
  if(now > 3628800000ULL){
    log("timeSync: Six week routine restart.");
    Boot::restart(Boot::Calendar);
  }

  if(ntp.phase == Idle){
    if(seconds - lastNotice >= 86400){
      log("timeSync: No time update in last 24 hours.");
      lastNotice = seconds;
    }
    if(rtcSample && !RTCrunning && uint32_t(now - rtcSampleMs) < 1100) return 100;
    if((rtcSample && !RTCrunning) || uint32_t(now - rtcSampleMs) >= 60000){
      checkRTC();
      return 1;
    }
    if(!WiFi.isConnected() || seconds < retryAt || !ntpSyncDue(seconds, lastSync, timeSynchInterval)) return 1000;
    resolve();
    return 10;
  }

  uint32_t elapsed = millis() - ntp.started;
  if(WiFi.isConnected() && elapsed < 3000){
    if(ntp.phase == Resolving || ntp.phase == Waiting) return 10;
    if(ntp.phase == Ready && sendRequest()) return 10;
    if(ntp.phase == Received){
      finish();
      uint32_t epoch = ntp.seconds - NTP_UNIX_OFFSET;  // modulo 2^32 across Feb 2036
      // Include all time since reception but only half the network round trip.
      uint32_t frac = ntp.fractionMs + elapsed - ntp.roundTripMs / 2;
      uint64_t unixMs = uint64_t(epoch) * 1000 + frac;
      epoch = unixMs / 1000;
      bool pending = confirmation.sample != 0;
      if(epoch >= UNIX2018 && confirmation.accept(epoch, seconds, Current_log.lastKey())){
        anchor(unixMs, now);
        ntpSynced = true;
        lastNotice = lastSync = seconds;
        ntp.from = ntpFallback(ntp.from, ntp.source, ntp.failures, true);
        disciplineRTC(epoch, now);
        return 1000;
      }
      // Ask promptly for corroboration once. Continued disagreement must
      // still back off and rotate sources like any other bad reply.
      if(!pending && confirmation.sample){
        retryAt = seconds + 5;
        return 1000;
      }
    }
  }
  finish();
  ntp.from = ntpFallback(ntp.from, ntp.source, ntp.failures, false);
  retryAt = seconds + (timeValid ? 60 : 5);
  return 1000;
}
