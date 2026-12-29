#include "IotaWatt.h"
#include "monotonic.h"
#include "ntpCheck.h"
#ifndef IOTAWATT_HOST_TEST
#include "buildId.h"
#include "logRotation.h"
#include <sntp.h>
#include <lwip/dns.h>
#include <lwip/udp.h>
#endif

namespace TP = TimePolicy;
static constexpr TP::Window calendar{IOTAWATT_BUILD_UTC};
// One bounded, boot-lifetime allocation; no per-candidate or per-poll heap churn.
struct ClockState {
  TP::Map map;
  TP::Policy policy;
  TP::LogWatch logs;
  uint64_t retryAt = 0;
  uint32_t lastSync = 0, lastNotice = 0, lastReply = 0, lastExtra = 0;
  uint8_t collecting = 0, disputeMinutes = 5;
  bool extra = false, probeDue = false;
};
static_assert(sizeof(ClockState) <= 304, "time service heap budget");
static ClockState& clocks = *new ClockState{};
const TP::Status& timeStatus(){ return clocks.policy.status; }

static constexpr uint32_t unsyncedBase = 1001; // reserve 0..1000 for scheduler codes
bool timeValid = false;
bool ntpSynced = false;

static void applyClock(uint64_t now, TP::Decision decision){
  clocks.map.apply(now, decision);
  programStartTime = clocks.map.offset / 1000;
  if(!timeValid && wifiConnectTime) wifiConnectTime += programStartTime - unsyncedBase;
  timeValid = true;
}

uint32_t UTCtime(){
  uint64_t now = monotonicMillis();
  return timeValid ? clocks.map.utc(now) / 1000 : unsyncedBase + now / 1000;
}
uint64_t millisAtUTCTime(uint32_t t){
  if(!timeValid) return t >= unsyncedBase ? uint64_t(t - unsyncedBase) * 1000 : 0;
  return clocks.map.deadline(int64_t(t) * 1000);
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
  Wire.setClockStretchLimit(1000); // microseconds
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

static int64_t rtcAt(uint64_t now){
  return RTCrunning ? int64_t(rtcSample) * 1000 + uint32_t(now - rtcSampleMs) : 0;
}

bool checkRTC(){
  bool switched = false;
  uint32_t epoch = 0;
  bool ok = (rtcSample || beginBus()) && rtc.readTime(epoch, RTClowBat, switched);
  if(switched) powerFailRestart = true;
  uint64_t now = monotonicMillis();
  uint32_t elapsed = (uint32_t(now - rtcSampleMs) + 500) / 1000;
  int64_t target = int64_t(epoch) * 1000;
  if(!ok || !calendar.contains(target) || (rtcSample && (epoch <= rtcSample ||
     TP::magnitude(int64_t(epoch) - rtcSample - elapsed) > 1))){
    invalidRTC();
    rtcSampleMs = now;
    return false;
  }
  if(rtcSample){
    RTCrunning = true;
    rtcAlarm = false;
    if(!timeValid){
      clocks.policy.status.source = Boot::rtcLow() ? TP::RtcLow : TP::Rtc;
      applyClock(now, {TP::Step, target});
    } else if(!WiFi.isConnected() || now / 1000 - clocks.lastReply > timeSynchInterval + 180){
      // A disputed but responding NTP source is not an outage.
      int64_t drift = TP::magnitude(target - clocks.map.utc(now));
      if(drift > 1000 && drift <= TP::large) applyClock(now, {TP::Slew, target});
    }
  }
  rtcSample = epoch;
  rtcSampleMs = now;
  return true;
}

static void disciplineRTC(uint32_t epoch, uint64_t now, bool low){
  // PCF8523 has two BCD digits and no century bit. Never write 2100 as
  // 00, or change the trust marker for a date the RTC cannot represent.
  if(epoch >= 4102444800u) return invalidRTC();
  if(!rtcSample && !beginBus()) return invalidRTC();
  // Mark the weaker provenance before the write, clear only after a good one.
  if(low) Boot::setRtcLow(true);
  if(!rtc.adjust(DateTime(epoch))) return invalidRTC();
  if(!low) Boot::setRtcLow(false);
  RTCrunning = false;
  rtcSample = epoch;
  rtcSampleMs = now;
}

#ifdef IOTAWATT_LAB
#include "lab.h"
int Lab::writeRTC(bool restore, uint32_t epoch){
  if(restore){
    // UTCtime() may itself be the injected date. Use the policy's recent
    // two-address observation even while the boot RTC vetoes a large step.
    const auto& p = clocks.policy;
    const uint64_t now = monotonicMillis();
    if(!p.pairOffset || now - p.lastPair >= 15 * TP::minute) return 409;
    const int64_t target = p.pairOffset + int64_t(now);
    if(!calendar.contains(target)) return 409;
    epoch = target / 1000;
  }
  if(epoch >= 4102444800u || !calendar.contains(int64_t(epoch) * 1000)) return 400;
  if(!beginBus() || !rtc.isPCF8525()) return 503;
  // Even a failed adjust can change the battery-backed date. Invalidate
  // the old sample before I/O so a later pair cannot clear against it.
  Lab::setRtcInjected(true);
  RTCrunning = false;
  rtcSample = 0;
  if(!rtc.adjust(DateTime(epoch))) return 503;
  bool low = false, switched = false;
  uint32_t check;
  if(!rtc.readTime(check, low, switched) || check < epoch || check - epoch > 1) return 503;
  Boot::setRtcLow(false);
  return 200; // handler restarts before another timeSync can trim the RTC
}
#endif

static void checkLogs(uint64_t now){
  auto& p = clocks.policy;
  bool wasAhead = p.status.ahead;
  if(!hasSD || (!Current_log.isOpen() && !History_log.isOpen())) return;
  uint32_t current = Current_log.isOpen() ? Current_log.lastKey() : 0;
  uint32_t history = History_log.isOpen() ? History_log.lastKey() : 0;
  uint32_t utc = timeValid ? UTCtime() : 0;
  int64_t confirmed = p.pairOffset + int64_t(now);
  // A stale pair, a missing RTC or an outage can't authorize a rotation,
  // but neither is evidence against the agreement we have already seen.
  bool missing = !WiFi.isConnected() || !RTCrunning || Boot::rtcLow() || !p.pairOffset ||
                 now - p.lastPair > 90 * TP::minute;
  bool agreed = TP::magnitude(confirmed - rtcAt(now)) <= 5000 &&
                TP::magnitude(confirmed - clocks.map.utc(now)) <= 5000;
  // A conflict alone can't erase a week of evidence, or authorize a
  // rotation while the new observation is still being resolved.
  if(clocks.logs.update(now, utc, current, history, agreed, p.status, missing || (agreed && p.status.conflict))){
    if(!rotateLogs(utc)) log("Clock recovery: automatic log rotation failed");
    Boot::restart(Boot::Admin);
  }
  if(!wasAhead && p.status.ahead && (!sampling || SdMedia::blocked || current <= utc || current - utc <= 10))
    log("Clock recovery: log ahead of UTC; waiting for clock");
}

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
  uint16_t fractionMs;
  uint32_t roundTripMs;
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
  ntp.started = monotonicMillis();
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
    uint32_t fraction = ntohl(reply.transmit[1]);
    ntp.fractionMs = uint64_t(fraction) * 1000 >> 32;
    ntp.roundTripMs = monotonicMillis() - ntp.started;
    ntp.phase = calendar.usable(reply.flags, reply.stratum, ntp.seconds, fraction,
                                ntp.roundTripMs) ? Received : Failed;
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
  request.transmit[1] = ntp.started = monotonicMillis();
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

static uint32_t syncInterval(){
  return timeStatus().ahead && timeSynchInterval > 3600 ? 3600 : timeSynchInterval;
}

// Consume the timestamp at receipt. A late dispatch changes its projection,
// not its offset, RTT, or the interval between independent observations.
static bool consume(uint64_t now, uint32_t elapsed){
  uint64_t received = now - (elapsed - ntp.roundTripMs);
  clocks.lastReply = received / 1000;
  int64_t stamp = calendar.unfold(ntp.seconds) + ntp.fractionMs;
  int64_t offset = stamp + ntp.roundTripMs / 2 - int64_t(received);
  auto& p = clocks.policy;
  bool conflict = p.status.conflict;
  auto d = p.reply(received, timeValid ? clocks.map.utc(received) : 0, rtcAt(received),
                   ip4_addr_get_u32(ip_2_ip4(&ntp.server)), offset, Boot::rtcLow(), now - received);
  if(!conflict && p.status.conflict) log("timeSync: conflicting time sources");
  if(d.action == TP::Hold) return false;
  d.target += now - received;
  if(d.action == TP::Step && p.status.step.expires == received + TP::week){
    // A correction can span more than INT32_MAX seconds. Avoid %lld on nano printf.
    log("time_step when=%u delta=%s%u source=ntp%u", unsigned(p.status.step.when),
        p.status.step.delta < 0 ? "-" : "", unsigned(TP::magnitude(p.status.step.delta)),
        p.status.source == TP::Ntp1 ? 1u : 2u);
  }
  applyClock(now, d);
  ntpSynced = true;
  clocks.lastNotice = clocks.lastSync = now / 1000;
  if(!p.status.conflict) clocks.disputeMinutes = 5;
  if(d.writeRTC) disciplineRTC(d.target / 1000, now, d.markLow);
  else if(d.pair && RTCrunning) Boot::setRtcLow(false); // confirmed without a write
#ifdef IOTAWATT_LAB
  // Only this accepted two-IP decision counts, never a cached pair or
  // a trim just performed (disciplineRTC requires a new running sample).
  if(d.pair && !p.status.conflict && RTCrunning && TP::magnitude(d.target - rtcAt(now)) <= 2000)
    Lab::setRtcInjected(false);
#endif
  bool weak = p.status.source == TP::Ntp1 || p.status.source == TP::RtcLow || Boot::rtcLow();
  clocks.probeDue = !d.pair && !clocks.extra && (weak || p.status.ahead) &&
                    ntpSyncDue(clocks.lastSync, clocks.lastExtra, syncInterval());
  return true;
}

uint32_t timeSync(serviceBlock*){
  const uint64_t now = monotonicMillis();
  const uint32_t seconds = now / 1000;
  trace(T_timeSync, ntp.phase);
  // Retain the 42-day restart until a bench soak covers all wrap sites.
  if(now > 3628800000ULL){
    log("timeSync: Six week routine restart.");
    Boot::restart(Boot::Calendar);
  }
  if(ntp.phase == Idle){
    if(seconds - clocks.lastNotice >= 86400){
      log("timeSync: No time update in last 24 hours.");
      clocks.lastNotice = seconds;
    }
    if(rtcSample && !RTCrunning && uint32_t(now - rtcSampleMs) < 1100) return 100;
    if((rtcSample && !RTCrunning) || uint32_t(now - rtcSampleMs) >= 60000){
      checkRTC();
      return 1;
    }
    checkLogs(now);
    uint32_t interval = syncInterval();
    // Revisit the single-IP write-back once it is eligible; don't poll
    // a permanently failed RTC every minute after the 15-minute window.
    if(clocks.policy.loneIP && !RTCrunning && interval > 60 &&
       now - clocks.policy.uncontestedSince < 16 * TP::minute) interval = 60;
    if(!WiFi.isConnected() || now < clocks.retryAt) return 1000;
    clocks.extra = clocks.probeDue;
    if(clocks.extra){
      clocks.probeDue = false;
      clocks.lastExtra = seconds;
      ntp.from = ntpDefault; // bypass a configured/DHCP server, even if both name the router
    } else if(!ntpSyncDue(seconds, clocks.lastSync, interval)) return 1000;
    resolve();
    return 10;
  }
  if(!WiFi.isConnected()){
    finish(); // link loss isn't a failure of the selected server
    if(clocks.extra) ntp.from = ntpConfigured;
    return 1000;
  }
  uint32_t elapsed = uint32_t(now - ntp.started);
  if(elapsed < 3000){
    if(ntp.phase == Resolving || ntp.phase == Waiting) return 10;
    if(ntp.phase == Ready && sendRequest()) return 10;
    if(ntp.phase == Received){
      finish();
      if(consume(now, elapsed)){
        ntp.from = ntpFallback(ntp.from, ntp.source, ntp.failures, true);
        clocks.collecting = 0;
        if(clocks.probeDue) clocks.retryAt = now + 5000;
        return 1000;
      }
      if(clocks.extra){ ntp.from = ntpConfigured; return 1000; }
      // Try another address promptly, then leave enough time for a lone
      // source's next observation. A pending vote is not a socket failure.
      ntp.failures = 0;
      clocks.retryAt = now + (++clocks.collecting == 1 ? 5000 : 55000);
      // After a full single-IP window without consensus, also seek an
      // independent witness from DHCP/defaults. Keep the per-IP evidence.
      if(clocks.collecting == 4){
        ntp.from = ntp.source < ntpDefault ? ntp.source + 1 : ntpConfigured;
        clocks.collecting = 0;
        if(timeStatus().conflict){
          clocks.retryAt = now + clocks.disputeMinutes * TP::minute;
          // Fit two full source rotations inside a vote gap. Reserve four
          // minutes per source for 5+55+55 s, DNS/UDP and dispatch jitter.
          constexpr unsigned cap = TP::Dispute::maxGap / (2 * ntpDefault * TP::minute) - 4;
          static_assert(cap >= 5 && 2 * ntpDefault * (cap + 4ULL) * TP::minute <= TP::Dispute::maxGap,
                        "revisit each source before dispute votes expire");
          clocks.disputeMinutes = min(2u * clocks.disputeMinutes, cap);
        }
      }
      return 1000;
    }
  }
  finish();
  if(clocks.extra){ ntp.from = ntpConfigured; return 1000; }
  ntp.from = ntpFallback(ntp.from, ntp.source, ntp.failures, false);
  if(!ntp.failures) clocks.collecting = 0;
  clocks.retryAt = now + (timeValid ? 55000 : 5000);
  return 1000;
}
