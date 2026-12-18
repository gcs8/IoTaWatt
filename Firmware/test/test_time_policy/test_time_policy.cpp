// Time policy v2.2: actual decision and inverse clock, without an RTC, SD or network.
#include <unity.h>
#include <initializer_list>
#include "timePolicy.h"
using namespace TimePolicy;
constexpr int64_t base = 1800000000000LL;
constexpr Window build{1797033600};
constexpr int64_t era1 = 2085978496000LL;
constexpr uint32_t wire(uint32_t utc){ return utc + 2208988800UL; }

static void calendar_and_wire_bounds(){
  uint32_t valid = wire(build.build);
  for(unsigned flags = 0; flags < 256; flags++){
    bool ok = flags >> 6 != 3 && (flags & 7) == 4;
    TEST_ASSERT_EQUAL(ok, build.usable(flags, 1, valid, 999, 1000));
  }
  TEST_ASSERT_TRUE(build.usable(0x24, 15, valid, 0, 1));
  for(int s : {0,16,255}) TEST_ASSERT_FALSE(build.usable(0x24, s, valid, 0, 1));
  TEST_ASSERT_FALSE(build.usable(0x24, 1, valid, 0, 1001));
  TEST_ASSERT_FALSE(build.usable(0x24, 1, 0, 0, 0));
  TEST_ASSERT_TRUE(build.usable(0x24, 1, valid - 86400, 0, 0));
  TEST_ASSERT_FALSE(build.usable(0x24, 1, valid - 86401, 999, 0));
  for(uint32_t stale : {0u, 946684800u, 1609459200u}){
    TEST_ASSERT_FALSE(build.contains(int64_t(stale) * 1000));
    TEST_ASSERT_FALSE(build.usable(0x24, 1, wire(stale), 0, 1));
  }
  TEST_ASSERT_FALSE(Window{0}.contains(946684800000LL));
}

static void era_and_fraction(){
  TEST_ASSERT_EQUAL_INT64(era1 - 1000, build.unfold(UINT32_MAX));
  TEST_ASSERT_EQUAL_INT64(era1, build.unfold(0));
  TEST_ASSERT_TRUE(build.usable(0x24, 2, 0, 1, 1)); // nonzero sub-ms fraction
  TEST_ASSERT_TRUE(build.usable(0x24, 2, 5, 0, 1));
  TEST_ASSERT_FALSE(Window{2147483648u}.usable(0x24, 2, 5, 0, 1)); // stale in 2038
  TEST_ASSERT_TRUE(build.usable(0x24, 2, wire(UINT32_MAX), 0, 1));
  TEST_ASSERT_TRUE(build.contains(4294967295999LL));
  TEST_ASSERT_FALSE(build.contains(4294967296000LL));
  Policy p;
  p.reply(0, 0, 0, 1, unixEnd - 1001);
  TEST_ASSERT_EQUAL(Hold, p.reply(1000, 0, 0, 2, unixEnd - 1001, false, 1).action);
  TEST_ASSERT_EQUAL(None, p.status.source);
}

static void cold_same_ip_and_frozen(){
  // A1/A2/A5: identical addresses are one witness, even with different names.
  Policy p;
  uint64_t at = 0xfffffff0;
  for(int i : {0, 54999, 55000, 109999}){
    TEST_ASSERT_EQUAL(Hold, p.reply(at+i, 0, 0, 7, base).action);
  }
  auto fix = p.reply(at+110000, 0, 0, 7, base + 1000);
  TEST_ASSERT_EQUAL(Step, fix.action);
  TEST_ASSERT_TRUE(!fix.writeRTC && p.status.source == Ntp1);
  Policy frozen;
  for(int i = 0; i < 50; i++){
    TEST_ASSERT_EQUAL(Hold, frozen.reply(i*minute, 0, 0, 1, base-i*60000).action);
  }
  // Sliding checks against only the immediately preceding reply would accept this ramp.
  Policy ramp;
  for(int i = 0; i < 5; i++) TEST_ASSERT_EQUAL(Hold, ramp.reply(i*minute,0,0,1,base+i*501).action);
}

static void mixed_sources_and_expiry(){
  // A4: no arbitrary winner on cold start. Stable dissent expires at 15 min.
  for(int first : {1,2}) for(int64_t bad : {base-10800000LL, base+7*365*86400000LL}){
    Policy p;
    for(int i = 0; i < 12; ++i){
      int ip = i%2 ? 3-first : first;
      TEST_ASSERT_EQUAL(Hold, p.reply(i*minute,0,0,ip,ip==1 ? base : bad).action);
    }
    TEST_ASSERT_TRUE(p.status.conflict);
    auto d = p.reply(12*minute,0,0,3,base);
    TEST_ASSERT_TRUE(d.action == Step && d.writeRTC && !p.status.conflict && p.status.source == Ntp2);
    TEST_ASSERT_EQUAL_INT64(base+12*minute, d.target);
  }
  Policy expiry;
  expiry.reply(0,0,0,1,base);
  TEST_ASSERT_EQUAL(Hold, expiry.reply(15*minute,0,0,2,base).action);
  TEST_ASSERT_EQUAL(Step, expiry.reply(16*minute,0,0,3,base+2000).action);
  Policy pool;
  pool.reply(0,0,0,1,base);
  pool.reply(minute,0,0,1,base);
  for(int i=2;i<12;++i) pool.reply(minute+i,0,0,i,base+3000*i);
  TEST_ASSERT_EQUAL(Step, pool.reply(2*minute,0,0,12,base+1).action); // pending witness survived churn
}

// Feed both addresses. More confirmations cannot shorten the 6 h span.
static Decision pair(Policy& p, uint64_t now, int64_t difference, bool trusted = true){
  int64_t local = base + now, rtc = trusted ? local : 0;
  p.reply(now,local,rtc,1,base+difference);
  return p.reply(now,local,rtc,2,base+difference);
}
static void interception_and_recovery(){
  for(int64_t diff : {3600000LL,-3600000LL,900001LL,-900001LL,2200000000000LL}){
    Policy p; p.status.source = Rtc;
    for(unsigned i = 0; i < 6; ++i){
      auto d = pair(p,i*hour,diff);
      TEST_ASSERT_TRUE(d.action == Hold && !d.writeRTC && p.status.conflict);
    }
    TEST_ASSERT_EQUAL(Hold, pair(p,6*hour-1,diff).action);
    // One final fresh observation completes the current pair.
    auto d = p.reply(6*hour,base+6*hour,base+6*hour,1,base+diff);
    TEST_ASSERT_TRUE(d.action == Step && d.writeRTC && !p.status.conflict);
    TEST_ASSERT_EQUAL_INT64(diff/1000,p.status.step.delta);
    TEST_ASSERT_EQUAL_UINT64(6*hour+week,p.status.step.expires);
    TEST_ASSERT_EQUAL_UINT(Ntp2,p.status.step.source);
    Policy noRtc;
    TEST_ASSERT_EQUAL(Step, pair(noRtc,0,diff,false).action);
    Policy weak; weak.status.source = Ntp1;
    TEST_ASSERT_EQUAL(Hold, pair(weak,0,diff).action); // trust is not the displayed label
  }
}
static void dispute_lifecycle(){
  Policy p; p.status.source = RtcLow;
  for(unsigned i = 0; i < 5; ++i) TEST_ASSERT_EQUAL(Hold, pair(p,i*90*minute,3600000).action);
  TEST_ASSERT_EQUAL(Step, pair(p,7*hour,3600000).action); // sixth, no gap > 90 min
  Policy gap;
  pair(gap,0,3600000);
  for(unsigned i = 0; i <= 5; i++) TEST_ASSERT_EQUAL(Hold, pair(gap,2*hour+i*hour,3600000).action);
  auto reset = pair(gap,8*hour,0);
  TEST_ASSERT_TRUE(reset.action == Slew && !gap.status.conflict && gap.status.source == Ntp2);
  TEST_ASSERT_EQUAL(Hold, pair(gap,9*hour,3600000).action);
}
static void weak_rtc_cannot_veto_its_own_correction(){
  for(auto source : {Ntp1,RtcLow}){
    Policy p; p.status.source = source;
    for(unsigned i=0; i<=360; ++i){
      int64_t utc = base+i*minute;
      auto d = p.reply(i*minute,utc,utc,1,base-7200000,true);
      TEST_ASSERT_EQUAL(i==360 ? Step : Hold,d.action);
    }
    Policy pool; pool.status.source = source;
    pool.reply(0,base,base,1,base-7200000,true);
    TEST_ASSERT_EQUAL(Step,pool.reply(5000,base+5000,base+5000,2,base-7200000,true).action);
  }
}
static void single_takeover(){
  for(bool trusted : {false,true}){
    Policy p; p.status.source = Ntp1;
    for(unsigned i=0; i<=360; i++){
      int64_t utc = base+i*minute;
      auto d = p.reply(i*minute,utc,trusted ? utc : 0,1,base-7200000);
      if(i==360 && !trusted) TEST_ASSERT_TRUE(d.action == Step && !p.status.conflict);
      else TEST_ASSERT_TRUE(d.action == Hold && p.status.conflict && !d.writeRTC);
    }
  }
  Policy p; p.status.source = Ntp2;
  for(unsigned i=0; i<=420; i++)
    TEST_ASSERT_EQUAL(Hold,p.reply(i*minute,base+i*minute,0,1,base-10800000).action);
}
static void contested_single(){
  Policy p; p.status.source = Rtc;
  for(int i : {0,5,60,115,170,230}){
    bool bad = i == 0 || i == 60 || i == 170;
    int64_t now = i*1000;
    auto d = p.reply(now,base+now,base+now,bad ? 1 : 2,base+(bad ? 600000 : 0));
    TEST_ASSERT_TRUE(d.action == Hold && !d.writeRTC);
  }
  TEST_ASSERT_TRUE(p.status.conflict && p.status.source == Rtc);
}
static void lone_keeps_trust(){
  for(auto label : {Rtc,Ntp2}){
    Policy p; p.status.source = label;
    for(int day=0; day<3; ++day) for(int i=0;i<3;++i){
      uint64_t at = day*24*hour+i*minute;
      auto d = p.reply(at,base+at,base+at,7,base);
      if(i==2) TEST_ASSERT_EQUAL(Slew,d.action);
    }
    TEST_ASSERT_EQUAL(label,p.status.source);
    TEST_ASSERT_EQUAL(Hold,pair(p,3*24*hour,7200000).action);
    TEST_ASSERT_TRUE(p.status.conflict);
  }
}
static void crowded_pool(){
  Policy p;
  for(int i : {0,1}) for(int ip=1;ip<=4;++ip)
    p.reply(i*minute+ip,0,0,ip,base+ip*10000);
  p.reply(2*minute,0,0,5,base);
  TEST_ASSERT_EQUAL(Step,p.reply(2*minute+5000,0,0,6,base).action);
}
static void writeback_and_label(){
  Policy p; p.status.source = Rtc;
  for(unsigned i=0; i<3; i++){
    int64_t utc = base+i*minute;
    auto d = p.reply(i*minute,utc,utc,7,base-62000);
    if(i<2) TEST_ASSERT_EQUAL(Hold,d.action);
    else {
      TEST_ASSERT_TRUE(d.action == Slew && d.writeRTC && !d.pair && p.status.source == Rtc);
      TEST_ASSERT_EQUAL_INT64(utc-62000,d.target);
    }
  }
  for(int trim : {-61,-60,60,61}){
    Policy one;
    Decision d;
    for(int i=0;i<3;++i){
      int64_t utc = base+i*minute;
      d = one.reply(i*minute,utc,utc,7,base+trim*1000);
    }
    TEST_ASSERT_TRUE(d.writeRTC && d.markLow == (magnitude(trim)>60));
  }
  for(int sec : {2,3,900}){
    Policy real;
    auto d = pair(real,0,sec*1000);
    TEST_ASSERT_TRUE(d.action==Step && d.writeRTC==(sec>=3));
    TEST_ASSERT_EQUAL_UINT(Ntp2,real.status.source);
  }
  for(int64_t offset : {base,era1}){
    Policy dead;
    for(unsigned i=0; i<=17; i++){
      auto d = dead.reply(i*minute,i<3 ? 0 : offset+i*minute,0,7,offset);
      TEST_ASSERT_EQUAL(i==17,d.writeRTC);
    }
  }
}
static void fast_clocks_recover(){
  // R2-H1/A7/A8: no key (including a key following a fast device) can
  // enter the decision. Confirmed network time corrects the RTC immediately.
  for(int error : {8000,40000,62000}){
    for(bool rtc : {false,true}){
      Policy p; p.status.source = rtc ? Rtc : Ntp2;
      Map m; m.offset = base + error;
      uint64_t now = (error == 62000 ? 30 : 3)*24*hour;
      int64_t before = m.utc(now);
      int64_t external = rtc ? before : 0;
      TEST_ASSERT_EQUAL(Hold,p.reply(now,before,external,1,base).action);
      auto d = p.reply(now+5000,before+5000,rtc ? external+5000 : 0,2,base);
      TEST_ASSERT_TRUE(d.action==Slew && d.writeRTC && !p.status.conflict);
      TEST_ASSERT_EQUAL_INT64(base+now+5000,d.target);
      m.apply(now+5000,d);
      uint64_t end = now+5000+100*error;
      TEST_ASSERT_EQUAL_INT64(before+5000,m.utc(now+5000));
      TEST_ASSERT_EQUAL_INT64(base+end,m.utc(end));
      TEST_ASSERT_EQUAL_UINT64(end,m.deadline(base+end));
    }
  }
}

static void no_forward_ratchet(){
  Policy p; p.status.source = Rtc;
  Map m; m.offset = base;
  for(int i = 0; i<60; i++){
    uint64_t at = minute*i;
    int64_t utc = m.utc(at);
    auto d = p.reply(at,utc,base+at,1,utc-at+840000);
    TEST_ASSERT_TRUE(d.action != Step);
    m.apply(at,d);
    TEST_ASSERT_TRUE(m.utc(at+minute) <= utc+60600);
  }
  Policy glitch;
  TEST_ASSERT_EQUAL(Hold,glitch.reply(0,base,base,1,base+600000).action);
}
static void slew_and_inverse(){
  constexpr uint64_t start = 0xfffffff0;
  for(int delta : {-900000,-62000,-40000,-8000,-1,1,40000,900000}){
    Map m; m.offset = base;
    int64_t before = m.utc(start);
    m.apply(start,{Slew,before+delta});
    uint64_t duration = magnitude(delta)*100;
    TEST_ASSERT_EQUAL_INT64(before,m.utc(start));
    for(uint64_t i=0;i<duration+15000;i+=4999){
      int64_t wall = m.utc(start+i);
      TEST_ASSERT_TRUE(wall >= m.utc(start+i-1));
      auto due = m.deadline(wall);
      TEST_ASSERT_TRUE(m.utc(due)>=wall && m.utc(due-1)<wall);
    }
    TEST_ASSERT_EQUAL_INT64(before+duration+delta,m.utc(start+duration));
    uint64_t mid = start+duration/2;
    int64_t at = m.utc(mid);
    m.apply(mid,{Slew,at-1000});
    TEST_ASSERT_EQUAL_INT64(at,m.utc(mid));
    TEST_ASSERT_EQUAL_INT64(at+99000,m.utc(mid+100000));
  }
}
static void log_ahead_requires_seven_days(){
  LogWatch watch; Status s;
  TEST_ASSERT_FALSE(watch.update(0,100,160,0,true,s)); TEST_ASSERT_FALSE(s.ahead);
  TEST_ASSERT_FALSE(watch.update(0,100,0,161,true,s)); TEST_ASSERT_TRUE(s.ahead);
  TEST_ASSERT_FALSE(watch.update(week-1,100,0,161,true,s));
  TEST_ASSERT_FALSE(watch.update(week,100,0,161,false,s));
  TEST_ASSERT_FALSE(watch.update(week+1,100,161,0,true,s));
  TEST_ASSERT_TRUE(watch.update(week*2+1,100,161,0,true,s));
  TEST_ASSERT_FALSE(watch.update(week*2+2,0,161,0,true,s)); TEST_ASSERT_FALSE(s.ahead);
}
int main(){
  UNITY_BEGIN();
  RUN_TEST(calendar_and_wire_bounds);
  RUN_TEST(era_and_fraction);
  RUN_TEST(cold_same_ip_and_frozen);
  RUN_TEST(mixed_sources_and_expiry);
  RUN_TEST(interception_and_recovery);
  RUN_TEST(dispute_lifecycle);
  RUN_TEST(single_takeover);
  RUN_TEST(weak_rtc_cannot_veto_its_own_correction);
  RUN_TEST(contested_single);
  RUN_TEST(lone_keeps_trust);
  RUN_TEST(crowded_pool);
  RUN_TEST(writeback_and_label);
  RUN_TEST(fast_clocks_recover);
  RUN_TEST(no_forward_ratchet);
  RUN_TEST(slew_and_inverse);
  RUN_TEST(log_ahead_requires_seven_days);
  return UNITY_END();
}
