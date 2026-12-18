#pragma once
#include <stdint.h>

// Time policy v2.2. No I/O, wall-clock reads, or log keys in the estimator.
// All offsets, elapsed times and targets are milliseconds unless marked seconds.
namespace TimePolicy {
constexpr uint64_t minute = 60000, hour = 60 * minute, week = 168 * hour;
constexpr int64_t large = 900000;
constexpr uint32_t ntpUnixOffset = 2208988800u;
constexpr int64_t unixEnd = (int64_t(UINT32_MAX) + 1) * 1000;
inline int64_t magnitude(int64_t x){ return x < 0 ? -x : x; }

struct Window {
  uint32_t build;
  constexpr uint32_t earliest() const {
    // Also reject reset clocks on reproducible builds with a missing/old epoch.
    return build > 1514764800u + 86400 ? build - 86400 : 1514764800u; // 2018-01-01
  }
  bool contains(int64_t ms) const {
    return ms >= int64_t(earliest()) * 1000 && ms < unixEnd;
  }
  int64_t unfold(uint32_t seconds) const {
    // First occurrence on or after the build floor. The 32-bit difference
    // wraps at the NTP era boundary, but the addition must not wrap at 2106.
    // Only one era can fall between the floor and the last uint32 Unix key.
    uint32_t elapsed = seconds - (earliest() + ntpUnixOffset);
    return (int64_t(earliest()) + elapsed) * 1000;
  }
  bool usable(uint8_t flags, uint8_t stratum, uint32_t seconds, uint32_t fraction, uint32_t rtt) const {
    return (flags & 7) == 4 && (flags >> 6) != 3 && stratum >= 1 && stratum <= 15 &&
           (seconds || fraction) && rtt <= 1000 && contains(unfold(seconds));
  }
};

enum Source : uint8_t { None, Rtc, RtcLow, Ntp1, Ntp2 };
enum Action : uint8_t { Hold, Slew, Step };
struct Decision {
  Action action = Hold;
  int64_t target = 0;
  bool writeRTC = false, markLow = false;
  bool pair = false; // provenance of this correction, independent of the sticky label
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

  static constexpr uint64_t maxGap = 90 * minute;
  bool pending(uint64_t now) const { return votes && now - last <= maxGap; }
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
  struct { uint32_t when; Source source; int64_t delta; uint64_t expires; } step{};
};

struct Policy {
  Candidate table[4]{};
  Dispute dispute{};
  Status status;
  uint64_t uncontestedSince = 0, lastPair = 0;
  uint32_t loneIP = 0;
  int64_t pairOffset = 0;

  Candidate* slot(uint32_t ip, uint64_t now){
    Candidate *existing = nullptr, *replace = nullptr, *partial = nullptr;
    for(auto& c : table){
      if(!c.fresh(now)){
        if(c.ip == loneIP) loneIP = 0;
        c = {};
      }
      if(c.ip == ip) existing = &c; // still expire later slots
      if(c.ip && (c.ip == loneIP || (dispute.pending(now) && (c.ip == dispute.ip || c.ip == dispute.peer)))) continue;
      // Prefer to retain a second sample, but don't let four partial
      // streaks exclude a new agreeing pair. Pending disputes stay pinned.
      auto& oldest = c.count == 2 ? partial : replace;
      if(!oldest || !c.ip || (oldest->ip && c.seen < oldest->seen)) oldest = &c;
    }
    if(existing) return existing;
    if(!replace) replace = partial;
    if(replace){ *replace = {}; replace->ip = ip; }
    return replace;
  }

  // utc and rtc are projected to now, or zero if unavailable. The caller
  // supplies the offset at receipt, including half the measured round trip.
  Decision reply(uint64_t now, int64_t utc, int64_t rtc, uint32_t ip, int64_t offset,
                 bool rtcLow = false, uint32_t dispatchMs = 0){
    // Compare before replacement: even when just one slot is available,
    // the next new IP can corroborate (or dispute) its previous occupant.
    uint32_t peer = 0;
    uint64_t latest = 0;
    int64_t peerOffset = 0;
    bool dissent = false;
    for(auto& p : table){
      if(p.ip == ip || !p.fresh(now)) continue;
      if(magnitude(p.offset() - offset) <= 2000){
        if(!peer || p.seen > latest){ peer = p.ip; latest = p.seen; peerOffset = p.offset(); }
      } else dissent = true;
    }
    Candidate* c = slot(ip, now);
    if(c){
      if(loneIP == ip && magnitude(c->offset() - offset) > 1000) loneIP = 0;
      c->observe(now, offset);
    }
    if(dissent) loneIP = 0;
    if(!peer && dissent){ status.conflict = true; return {}; }
    if(peer) offset = (offset + peerOffset) / 2;
    int64_t target = offset + int64_t(now);
    // The packet fit, but projection or averaging may cross the last Unix
    // key. Don't publish a source or a wrapped time_step for that decision.
    if(target + dispatchMs >= unixEnd) return {};
    if(peer){
      // Retain the observation even during a veto: a disputed pair is
      // positive evidence against automatic rotation, not a missing poll.
      lastPair = now;
      pairOffset = offset;
    }
    int64_t delta = utc ? target - utc : 0;
    bool jump = magnitude(delta) > large;
    bool qualified = c && c->count >= 3;
    bool trusted = rtc && !rtcLow;
    bool rtcAgrees = trusted && magnitude(target - rtc) <= 2000;
    if(!peer){
      if(jump){
        status.conflict = true;
        if(trusted || (status.source != Ntp1 && status.source != RtcLow) ||
           (dispute.peer && dispute.pending(now))) return {};
        if(!dispute.confirm(now, offset, ip, 0) || !qualified) return {};
      } else if(!qualified) return {};
    } else if(jump && trusted && !rtcAgrees){
      status.conflict = true;
      if(!dispute.confirm(now, offset, ip, peer)) return {};
    }

    Source source = peer ? Ntp2 : Ntp1;
    if(peer || jump){
      status.conflict = false;
      dispute = {};
      loneIP = 0;
    }
    if(!peer && loneIP != ip){
      loneIP = ip;
      uncontestedSince = now;
    }
    if(!utc || peer || jump) status.source = source;
    if(jump) status.step = {uint32_t(target / 1000), source, delta / 1000, now + week};
    bool step = !utc || jump || (peer && delta >= 2000);
    // Write the projected network calendar, never a partly slewed system clock.
    int64_t diff = magnitude(target / 1000 - rtc / 1000);
    bool sustained = loneIP == ip && now - uncontestedSince >= 15 * minute;
    bool write = peer || (rtc && diff <= 900) || (!trusted && sustained);
    // A routine trim is not the origin of an independently trusted RTC.
    bool markLow = !peer && (!trusted || diff > 60);
    return {step ? Step : Slew, target, write && diff >= 3, markLow, bool(peer)};
  }
};

// This observer is deliberately downstream of the clock decision.
struct LogWatch {
  uint64_t since = 0;
  bool tracking = false, rotated = false;
  bool update(uint64_t now, uint32_t utc, uint32_t current, uint32_t history, bool agreed, Status& status,
              bool missing = false){
    uint32_t key = current > history ? current : history;
    status.ahead = utc && key > utc && key - utc > 60;
    if(!status.ahead){ tracking = rotated = false; return false; }
    if(missing || rotated) return false; // keep elapsed time; require evidence to act
    if(!agreed){ tracking = false; return false; }
    if(!tracking){ since = now; tracking = true; }
    rotated = now - since >= week;
    return rotated;
  }
};
}
