#pragma once
#include <stdint.h>

// Time policy v2.1. No I/O, wall-clock reads, or log keys in the estimator.
// All offsets, elapsed times and targets are milliseconds unless marked seconds.
namespace TimePolicy {
constexpr uint64_t minute = 60000, hour = 60 * minute, week = 168 * hour;
constexpr int64_t large = 900000, era1 = 2085978496000LL;
inline int64_t magnitude(int64_t x){ return x < 0 ? -x : x; }

struct Window {
  uint32_t build, until; // UTC seconds, including the 30th anniversary
  bool contains(int64_t ms) const {
    return ms >= (int64_t(build) - 86400) * 1000 && ms <= int64_t(until) * 1000 &&
           (ms < era1 || build >= 2051222400UL); // 2035-01-01
  }
  bool usable(uint8_t flags, uint8_t stratum, uint32_t seconds, uint16_t fractionMs, uint32_t rtt) const {
    return (flags & 7) == 4 && (flags >> 6) != 3 && stratum >= 1 && stratum <= 15 &&
           seconds && rtt <= 1000 && contains(int64_t(uint32_t(seconds - 2208988800UL)) * 1000 + fractionMs);
  }
};

enum Source : uint8_t { None, Rtc, RtcLow, Ntp1, Ntp2 };
enum Action : uint8_t { Hold, Slew, Step };
struct Decision {
  Action action = Hold;
  int64_t target = 0;
  bool writeRTC = false;
};

// Piecewise-linear clock. Invert the active segment with ceiling division:
// the result is the first monotonic millisecond at or beyond the UTC deadline.
struct Map {
  int64_t offset = 0;
  uint64_t start = 0;
  int32_t change = 0;

  int64_t utc(uint64_t now) const {
    int64_t elapsed = int64_t(now) - int64_t(start);
    if(!change || elapsed <= 0) return offset + int64_t(now);
    if(elapsed >= magnitude(change) * 100) return offset + int64_t(now) + change;
    return offset + int64_t(start) + elapsed * (change > 0 ? 101 : 99) / 100;
  }
  uint64_t deadline(int64_t target) const {
    int64_t base = target - offset;
    if(base <= 0) return 0;
    if(!change || base <= int64_t(start)) return base;
    int rate = change > 0 ? 101 : 99;
    int64_t distance = base - int64_t(start);
    if(distance >= magnitude(change) * rate) return base - change;
    return start + (distance * 100 + rate - 1) / rate;
  }
  void apply(uint64_t now, Decision d){
    if(d.action == Hold) return;
    int64_t origin = d.action == Step ? d.target : utc(now);
    offset = origin - int64_t(now);
    start = now;
    change = d.target - origin; // replace, never accumulate remaining corrections
  }
};

struct Candidate {
  int64_t last;
  uint64_t seen;
  uint32_t ip, counted;
  int16_t previous, recent; // signed deltas from last counted offset, each bounded by 1 s
  uint8_t count;

  int64_t offset() const { return last + recent; }

  bool fresh(uint64_t now) const { return ip && now - seen < 15 * minute; }
  void observe(uint64_t now, int64_t value){
    seen = now;
    // All three counted offsets must fit a 1 s band. An earlier response
    // can still corroborate a different address, but is not another vote.
    if(count && magnitude(value - last) > 1000) count = 0;
    if(count >= 2 && magnitude(value - last - previous) > 1000) count = 1;
    if(count && uint32_t(now - counted) < 55000){ recent = value - last; return; }
    previous = count ? last - value : 0;
    recent = 0;
    last = value;
    counted = now;
    if(count < 3) ++count;
  }
};

static_assert(sizeof(Candidate) <= 32, "bounded IP table");

struct Dispute {
  uint64_t first, last;
  int64_t offset;
  uint32_t ip, peer;
  uint8_t votes;

  bool pending(uint64_t now) const { return votes && now - last <= 90 * minute; }
  bool confirm(uint64_t now, int64_t value, uint32_t sender, uint32_t witness){
    // Pool addresses may change. A lone source, unlike a pair, must stay the same IP.
    if(!pending(now) || bool(peer) != bool(witness) || (!witness && sender != ip) ||
       magnitude(value - offset) > 2000){
      first = now;
      votes = 0;
    }
    if(votes < 6) ++votes;
    last = now;
    offset = value;
    ip = sender;
    peer = witness;
    return votes >= 6 && now - first >= 6 * hour;
  }
};

struct Status {
  Source source = None;
  bool conflict = false, ahead = false;
  struct { uint32_t when; int32_t delta; Source source; uint64_t expires; } step{};
};

struct Policy {
  Candidate table[4]{};
  Dispute dispute{};
  Status status;
  uint64_t uncontestedSince = 0, lastPair = 0;
  uint32_t loneIP = 0;
  int64_t pairOffset = 0;

  Candidate* slot(uint32_t ip, uint64_t now){
    Candidate* replace = nullptr;
    for(auto& c : table){
      if(!c.fresh(now)){
        if(c.ip == loneIP) loneIP = 0;
        c = {};
      }
      if(c.ip == ip) return &c;
      if(dispute.pending(now) && (c.ip == dispute.ip || (dispute.peer && c.ip == dispute.peer))) continue;
      if(c.count == 2 || (loneIP && c.ip == loneIP)) continue;
      if(!replace || !c.ip || (replace->ip && c.seen < replace->seen)) replace = &c;
    }
    if(replace){ *replace = {}; replace->ip = ip; }
    return replace;
  }

  // utc and rtc are projected to now, or zero if unavailable. The caller
  // supplies the offset at receipt, including half the measured round trip.
  Decision reply(uint64_t now, int64_t utc, int64_t rtc, uint32_t ip, int64_t offset){
    Candidate* c = slot(ip, now);
    if(c){
      if(loneIP == ip && magnitude(c->offset() - offset) > 1000) loneIP = 0;
      c->observe(now, offset);
    }
    const Candidate* peer = nullptr;
    bool dissent = false, otherPair = false;
    for(auto& p : table){
      if(p.ip == ip || !p.fresh(now)) continue;
      if(magnitude(p.offset() - offset) <= 2000){
        if(!peer || p.seen > peer->seen) peer = &p;
      } else dissent = true;
      for(auto& q : table){
        if(q.ip != ip && q.ip != p.ip && q.fresh(now) && magnitude(q.offset() - p.offset()) <= 2000) otherPair = true;
      }
    }
    if(dissent) loneIP = 0;
    if(!peer && otherPair){
      if(utc && magnitude(offset + int64_t(now) - utc) > large) status.conflict = true;
      return {}; // don't count the same older pair again for this outlier
    }
    if(!peer && !utc && dissent){ status.conflict = true; return {}; }
    if(peer) offset = (offset + peer->offset()) / 2;
    int64_t target = offset + int64_t(now);
    int64_t delta = utc ? target - utc : 0;
    bool jump = magnitude(delta) > large;
    bool qualified = c && c->count >= 3;
    bool rtcAgrees = rtc && magnitude(target - rtc) <= 2000;
    if(!peer){
      if(jump){
        status.conflict = true;
        if(rtc || status.source != Ntp1 || dissent || (dispute.peer && dispute.pending(now))) return {};
        if(!dispute.confirm(now, offset, ip, 0) || !qualified) return {};
      } else if(!qualified) return {};
    } else if(jump && rtc && !rtcAgrees && status.source != Ntp1){
      status.conflict = true;
      if(!dispute.confirm(now, offset, ip, peer->ip)) return {};
    }

    Source source = peer ? Ntp2 : Ntp1;
    if(peer || jump){
      status.conflict = false;
      dispute = {};
      loneIP = 0;
    }
    if(peer){
      lastPair = now;
      pairOffset = offset;
    } else if(!dissent && loneIP != ip){
      loneIP = ip;
      uncontestedSince = now;
    }
    status.source = source;
    if(jump) status.step = {uint32_t(target / 1000), int32_t(delta / 1000), source, now + week};
    bool step = !utc || jump || (peer && delta >= 2000);
    // Write the projected network calendar, never a partly slewed system clock.
    int64_t diff = magnitude(target / 1000 - rtc / 1000);
    bool sustained = loneIP == ip && now - uncontestedSince >= 15 * minute;
    bool write = peer || (target < era1 && (rtc ? diff <= 900 : sustained));
    return {step ? Step : Slew, target, write && diff >= 3};
  }
};

// This observer is deliberately downstream of the clock decision.
struct LogWatch {
  uint64_t since = 0;
  bool tracking = false;
  bool update(uint64_t now, uint32_t utc, uint32_t current, uint32_t history, bool agreed, Status& status){
    uint32_t key = current > history ? current : history;
    status.ahead = utc && key > utc && key - utc > 60;
    if(!status.ahead || !agreed){ tracking = false; return false; }
    if(!tracking){ since = now; tracking = true; }
    return now - since >= week;
  }
};
}
