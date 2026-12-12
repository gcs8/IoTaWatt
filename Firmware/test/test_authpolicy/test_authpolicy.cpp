// Credential storage policy (DESIGN.md "Auth state policy"): slot classes, the flash
// "auth configured" marker, the decision over every slot x slot x marker x legacy state,
// power cuts at every SD byte and flash word, and the serial-console recovery command.
// Expected results come from an oracle written from the policy text and records built
// here with zlib's CRC-32, not from the firmware's own helpers.
#include <unity.h>
#include <zlib.h>
#include "host_auth_deps.h"
#include "IotaLog.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#include "auth.cpp"

using Settings::State;
using Settings::Choice;
static const char* A = "/iotawatt/auth.a";
static const char* B = "/iotawatt/auth.b";
static const char* names[] = {"P1", "P2", "P3", "PL"};
static String h1(int i){ return calcH1("admin", deviceName, names[i]); }
static std::string payload(int i){ return std::string("realm:") + deviceName + "\n" + h1(i).c_str(); }

// A slot file as the spec defines it: {magic, generation, length, crc32 over
// generation + length + payload}, then the payload, zero padded to 16 + 1024.
static std::string record(uint32_t gen, const std::string& body, uint32_t magic = 0x32415749){
  uint32_t h[4] = {magic, gen, (uint32_t)body.size(), 0};
  uLong crc = crc32(0, (const Bytef*)&h[1], 8);
  h[3] = crc32(crc, (const Bytef*)body.data(), body.size());
  std::string f((const char*)h, 16);
  f += body;
  f.resize(1040, '\0');
  return f;
}

enum Kind { Missing, Empty, Damaged, Staging, Valid };
struct SlotCase { const char* name; Kind kind; uint32_t gen; int pw; };   // pw: -1 none, 3 "disabled"
static const SlotCase cases[] = {
  {"missing", Missing, 0, -1},
  {"0 bytes", Empty, 0, -1},
  {"short zero", Damaged, 0, -1},
  {"short nonzero", Damaged, 0, -1},
  {"full zeroed", Damaged, 0, -1},
  {"staging", Staging, 0, -1},
  {"short staging", Staging, 0, -1},
  {"valid gen1", Valid, 1, 0},
  {"valid gen2", Valid, 2, 1},
  {"valid gen3 disabled", Valid, 3, 3},
  {"damaged CRC", Damaged, 0, -1},
  {"generation bitflip", Damaged, 0, -1},
  {"wrong size", Damaged, 0, -1},
  {"other magic", Damaged, 0, -1},
};
constexpr int NCASES = sizeof cases / sizeof cases[0];

static void putSlot(const char* path, int c){
  std::string f;
  switch(c){
    case 0: return;
    case 1: break;
    case 2: f.assign(8, '\0'); break;
    case 3: f = record(2, payload(1)).substr(0, 8); break;
    case 4: f.assign(1040, '\0'); break;
    case 5: f = record(2, payload(1), 0x324157b6); break;              // save interrupted after its staging header
    case 6: f = record(0, "", 0x324157b6).substr(0, 16); f.replace(4, 12, 12, '\0'); break;   // allocation cut
    case 7: f = record(1, payload(0)); break;
    case 8: f = record(2, payload(1)); break;
    case 9: f = record(3, "disabled\n"); break;
    case 10: f = record(2, payload(1)); f[20] ^= 0x40; break;
    case 11: f = record(3, payload(2)); f[4] = 1; break;                // generation 3 -> 1
    case 12: f = record(2, payload(1)) + '\0'; break;
    case 13: f = record(2, payload(1), 0x31415749); break;              // pre-policy IWA1
  }
  auto d = SD.create(path);
  if(!f.empty()) d->writeAt(0, (const uint8_t*)f.data(), f.size());
  d->size = f.size();
}

// The policy, from DESIGN.md, plus the two lost-peer rules (Empty and
// Missing next to a committed record) the firmware documents.
struct Expect { std::string outcome; bool marker; };
static Expect oracle(int a, int b, bool marker, bool legacy){
  const SlotCase &x = cases[a], &y = cases[b];
  if(x.kind == Damaged || y.kind == Damaged) return {"locked", marker};
  if(x.kind == Valid || y.kind == Valid){
    for(Kind k : {x.kind, y.kind}) if(k == Missing || k == Empty) return {"locked", marker};
    const SlotCase& use = y.kind == Valid && (x.kind != Valid || y.gen > x.gen) ? y : x;
    return {use.pw == 3 ? "open" : names[use.pw], true};
  }
  if(marker) return {"locked", true};
  if(legacy) return {"PL", true};
  return {"open", false};
}

static std::string outcome(){
  server.reset(); server._uri = "/auth"; server._method = HTTP_POST;
  bool open = auth(authAdmin);
  if(authUnavailable) return open ? "LOCKED-BUT-OPEN" : "locked";
  if(!adminH1) return open ? "open" : "closed-without-password";
  for(int i=0; i<4; ++i) if(bin2hex(adminH1, 16) == h1(i)) return open ? std::string("OPEN-WITH-") + names[i] : names[i];
  return "unknown";
}
static std::string boot(){ authUnavailable = false; authLogged = authLoaded; hostLog.clear(); authLoadPwds(); return outcome(); }
static void setPw(int i){
  delete[] adminH1; adminH1 = nullptr; delete[] userH1; userH1 = nullptr; localAccess = false;
  if(i >= 0 && i < 4){ adminH1 = new uint8_t[16]; hex2bin(adminH1, h1(i).c_str(), 16); }
}
static void legacyFile(){ File f = SD.open(IOTA_AUTH_PATH, FILE_WRITE); f.write(h1(3).c_str()); f.close(); }
static void fresh(){ SD.reset(); SD.mkdir("/iotawatt"); hostFlashReset(); setPw(-1); authUnavailable = false; authLogged = authLoaded; }
static State classOf(Kind k){
  return k == Missing ? State::Missing : k == Empty ? State::Empty : k == Staging ? State::Staging :
         k == Valid ? State::Valid : State::Damaged;
}

void setUp(void){ fresh(); while(authSessions){ authSession* s = authSessions; authSessions = s->next; delete s; } }
void tearDown(void){}

// Every combination of the two slots, the marker and a legacy auth.txt,
// through real files, classification, authLoadPwds and an admin request.
static void test_decision_table(){
  unsigned total = 0, bad = 0;
  for(int a=0; a<NCASES; ++a) for(int b=0; b<NCASES; ++b) for(bool marker : {false, true}) for(bool legacy : {false, true}){
    fresh();
    putSlot(A, a); putSlot(B, b);
    if(legacy) legacyFile();
    if(marker) TEST_ASSERT_TRUE(AuthMarker::write(true));
    Settings::Slots slots(Settings::Auth);
    bool classes = slots.slot(0).state == classOf(cases[a].kind) && slots.slot(1).state == classOf(cases[b].kind);
    Expect want = oracle(a, b, marker, legacy);
    unsigned writes = File::writes;
    std::string got = boot();
    bool wrote = File::writes != writes;
    size_t lockLogs = std::count_if(hostLog.begin(), hostLog.end(), [](const std::string& m){ return m.find("access locked") != std::string::npos; });
    bool ok = classes && got == want.outcome && AuthMarker::isSet() == want.marker &&
              wrote == (want.outcome == "PL") && lockLogs == (want.outcome == "locked");
    authLoadPwds();                                   // a second load while locked logs nothing new
    ok = ok && outcome() == want.outcome && std::count_if(hostLog.begin(), hostLog.end(),
              [](const std::string& m){ return m.find("access locked") != std::string::npos; }) == (long)lockLogs;
    if(want.outcome == "PL") ok = ok && boot() == "PL";   // migrated: now from the slots
    ++total;
    if(!ok && ++bad <= 10)
      printf("A=%s B=%s marker=%d legacy=%d: got %s marker=%d wrote=%d classes=%d, want %s marker=%d\n",
             cases[a].name, cases[b].name, marker, legacy, got.c_str(), AuthMarker::isSet(), wrote, classes,
             want.outcome.c_str(), want.marker);
  }
  printf("auth decision table: %u cases (%d slot states x %d x marker x legacy), mismatches: %u\n",
         total, NCASES, NCASES, bad);
  TEST_ASSERT_EQUAL_UINT(NCASES * NCASES * 4, total);
  TEST_ASSERT_EQUAL_UINT(0, bad);
}

// The pure function over abstract classes and generation orders.
static void test_decide_function(){
  struct S { State s; uint32_t g; } states[] = {{State::Missing,0},{State::Empty,0},{State::Staging,0},
    {State::Damaged,0},{State::Valid,1},{State::Valid,2},{State::Valid,3}};
  unsigned n = 0, bad = 0;
  for(auto a : states) for(auto b : states) for(bool m : {false,true}) for(bool l : {false,true}){
    Choice want;
    bool va = a.s == State::Valid, vb = b.s == State::Valid;
    auto lost = [](State s){ return s == State::Missing || s == State::Empty; };
    if(a.s == State::Damaged || b.s == State::Damaged) want = Choice::Locked;
    else if(va || vb) want = lost(a.s) || lost(b.s) ? Choice::Locked : (vb && (!va || b.g > a.g) ? Choice::B : Choice::A);
    else want = m ? Choice::Locked : l ? Choice::Migrate : Choice::Fresh;
    bad += Settings::decide({a.s,a.g}, {b.s,b.g}, m, l) != want;
    ++n;
  }
  printf("decide(): %u abstract cases, mismatches: %u\n", n, bad);
  TEST_ASSERT_EQUAL_UINT(0, bad);
}

// ---- power cuts --------------------------------------------------------------------------

// Run action() with a cut at SD byte k (or flash word k); then boot as the
// device would and check the outcome; then prove the unit still takes a new
// password. Returns false once k is past the last write.
static unsigned cutRuns, cutBad;
static std::map<std::string, unsigned> cutOutcomes;
static bool cutOnce(bool flash, int k, std::function<void()> prep, std::function<void()> action,
                    std::set<std::string> allowed, const char* title){
  prep();
  if(flash) hostFlashCut = k; else cutBytes = k;
  bool cut = false;
  try { action(); } catch(PowerCut&) { cut = true; }
  cutBytes = hostFlashCut = -1;
  Serial.input.clear();
  std::string got = boot();
  ++cutRuns; ++cutOutcomes[got];
  bool ok = allowed.count(got);
  if(ok && got != "locked"){                          // the next password save and boot work
    setPw(2);
    ok = authSavePwds() && boot() == "P3" && AuthMarker::isSet();
  }
  if(!ok && ++cutBad <= 10) printf("[%s] %s cut %d -> %s\n", title, flash ? "flash" : "SD", k, got.c_str());
  return cut;
}
static void cuts(const char* title, std::function<void()> prep, std::function<void()> action, std::set<std::string> allowed){
  unsigned before = cutRuns, badBefore = cutBad;
  std::map<std::string, unsigned> seen;
  auto saved = cutOutcomes; cutOutcomes.clear();
  int sd = 0, fl = 0;
  while(cutOnce(false, sd, prep, action, allowed, title)) ++sd;
  while(cutOnce(true, fl, prep, action, allowed, title)) ++fl;
  printf("[%s] SD byte cuts %d, flash word cuts %d, runs %u, bad %u:", title, sd, fl, cutRuns - before, cutBad - badBefore);
  for(auto& o : cutOutcomes) printf(" %s=%u", o.first.c_str(), o.second);
  printf("\n");
  for(auto& o : cutOutcomes) saved[o.first] += o.second;
  cutOutcomes = saved;
}

static void test_power_cuts(){
  cutRuns = cutBad = 0;
  auto save = [](int pw){ return [pw]{ setPw(pw); authSavePwds(); }; };
  // First password on a fresh card: before the marker the unit is still new.
  cuts("first password", []{ fresh(); boot(); }, save(0), {"open", "P1"});
  cuts("first record disabled", []{ fresh(); boot(); }, save(-1), {"open"});
  cuts("rotate P1 -> P2", []{ fresh(); setPw(0); authSavePwds(); boot(); }, save(1), {"P1", "P2"});
  cuts("rotate twice", []{ fresh(); setPw(0); authSavePwds(); setPw(1); authSavePwds(); boot(); }, save(0), {"P1", "P2"});
  cuts("disabled -> P1", []{ fresh(); setPw(-1); authSavePwds(); boot(); }, save(0), {"open", "P1"});
  cuts("P1 -> disabled", []{ fresh(); setPw(0); authSavePwds(); boot(); }, save(-1), {"P1", "open"});
  cuts("legacy migration boot", []{ fresh(); legacyFile(); }, []{ authLoadPwds(); }, {"PL"});
  cuts("save after migration", []{ fresh(); legacyFile(); boot(); }, save(1), {"PL", "P2"});
  // Recovery on a wiped card: torn clears keep the lock; a full clear opens.
  cuts("console clear", []{ fresh(); setPw(0); authSavePwds(); SD.reset(); SD.mkdir("/iotawatt"); boot(); },
       []{ Serial.input = "auth clear\n"; authConsole(); }, {"locked", "open"});
  printf("power cuts: %u runs, bad %u\n", cutRuns, cutBad);
  TEST_ASSERT_GREATER_THAN(1000, cutRuns);
  TEST_ASSERT_EQUAL_UINT(0, cutBad);
}

// ---- flash marker -------------------------------------------------------------------------

static uint8_t calibration[2048];
static void factoryFlash(){
  hostFlashReset();
  static const uint8_t ee[24] = {'I','o','T','a','W','a','t','t', 0, 5, 0, 20, 0xc4, 0x09, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  memset(calibration, 0xff, sizeof calibration);
  memcpy(calibration, ee, sizeof ee);                 // struct EEprom, as manufacturing writes it
  memcpy(calibration + 100, "other bytes outside the marker log", 34);
  memcpy(hostFlash, calibration, sizeof calibration);
}

static void test_marker_records(){
  factoryFlash();
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_TRUE(AuthMarker::write(true));
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  unsigned writes = hostFlashWrites;
  TEST_ASSERT_TRUE(AuthMarker::write(true));          // written once
  TEST_ASSERT_EQUAL_UINT(writes, hostFlashWrites);
  TEST_ASSERT_TRUE(AuthMarker::write(false));
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_MEMORY(calibration, hostFlash, sizeof calibration);
  TEST_ASSERT_EQUAL_UINT(0, hostFlashErases);
  // Unreadable flash counts as set: a blank card then stays locked.
  hostFlashReadFail = true;
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_FALSE(AuthMarker::write(true));
  boot(); TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  hostFlashReadFail = false;
  TEST_ASSERT_EQUAL_STRING("open", boot().c_str());
  // Foreign bytes in the log area (never erased by this firmware) are not a marker.
  factoryFlash();
  memset(hostFlash + AuthMarker::Offset, 0, 64);
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_TRUE(AuthMarker::write(true));
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_MEMORY(calibration, hostFlash, sizeof calibration);
}

// Torn appends at every programmed word, then compaction when the log is
// full, with a cut at every flash step. The marker only ever ends as it was
// or as requested; calibration bytes change only if the cut falls between
// the erase and their rewrite.
static void test_marker_torn_writes_and_compaction(){
  unsigned runs = 0, wrong = 0, lostAppend = 0, lostCompact = 0, compactRuns = 0, lostOutside = 0;
  for(bool fill : {false, true}) for(bool from : {false, true}){
    for(int k=0;; ++k){
      factoryFlash();
      if(fill){                                       // leave no erased record
        for(uint32_t r = 0; r < AuthMarker::Records; ++r){
          uint32_t tag = (r % 2 == 1) == from ? AuthMarker::SetTag : AuthMarker::ClearTag;
          uint32_t rec[2] = {tag, AuthMarker::check(tag, r)};
          memcpy(hostFlash + AuthMarker::Offset + 8*r, rec, 8);
        }
      } else if(from) TEST_ASSERT_TRUE(AuthMarker::write(true));
      TEST_ASSERT_EQUAL(from, AuthMarker::isSet());
      hostFlashCut = k;
      bool cut = false;
      try { AuthMarker::write(!from); } catch(PowerCut&) { cut = true; }
      hostFlashCut = -1;
      ++runs;
      bool now = AuthMarker::isSet();
      if(!cut && now != !from) ++wrong;
      bool lost = memcmp(calibration, hostFlash, sizeof calibration);
      if(fill){ ++compactRuns; lostCompact += lost; } else lostAppend += lost;
      // window: cut 0 is before the erase; cuts 1..512 fall in the rewrite of bytes 0..2047
      if(lost && !(fill && cut && k >= 1 && k <= (int)AuthMarker::Offset / 4)) ++lostOutside;
      if(!cut) break;
      TEST_ASSERT_TRUE(AuthMarker::write(!from));     // the retry always completes
      TEST_ASSERT_EQUAL(!from, AuthMarker::isSet());
    }
  }
  printf("marker writes: %u runs, wrong state %u; calibration changed by %u of %u append cuts, "
         "%u of %u compaction cuts (only between the erase and the rewrite)\n",
         runs, wrong, lostAppend, runs - compactRuns, lostCompact, compactRuns);
  TEST_ASSERT_EQUAL_UINT(0, wrong);
  TEST_ASSERT_EQUAL_UINT(0, lostAppend);
  TEST_ASSERT_EQUAL_UINT(0, lostOutside);
}

// The USB console command: exact line only; clears the marker and reloads.
static void test_console_clear(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  SD.reset(); SD.mkdir("/iotawatt");                  // card wiped
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  for(const char* noise : {"auth clea\n", "auth  clear\n", "xauth clearx", "AUTH CLEAR\n", "auth clear"}){
    Serial.input = noise; authConsole();
    TEST_ASSERT_TRUE_MESSAGE(AuthMarker::isSet(), noise);
    TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  }
  Serial.input = "\n"; authConsole();                 // completes the "auth clear" typed above
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_STRING("open", outcome().c_str());
  // With a committed record the marker comes straight back (self-heal).
  setPw(1); TEST_ASSERT_TRUE(authSavePwds());
  Serial.input = "noise auth clear\r\n"; authConsole();
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_STRING("P2", outcome().c_str());
  // Damaged slots stay locked whatever the marker says.
  SD.data(B)->writeAt(20, (const uint8_t*)"!", 1);
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  Serial.input = "auth clear\n"; authConsole();
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
}

// A card that does not mount at boot: locked if a password was ever set here.
static void test_no_card_at_boot(){
  authUnavailable = false; authLogged = authLoaded; hostLog.clear();
  authNoCard();
  TEST_ASSERT_EQUAL_STRING("open", outcome().c_str());   // never configured: as main
  TEST_ASSERT_TRUE(hostLog.empty());
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  setPw(-1); authUnavailable = false; authLogged = authLoaded;   // reboot without the card
  authNoCard(); authNoCard();
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(1, hostLog.size());
  authLoadPwds();                                     // the card mounts (probeSD)
  TEST_ASSERT_EQUAL_STRING("P1", outcome().c_str());
  SD.data(A)->writeAt(20, (const uint8_t*)"!", 1);   // a later boot finds it damaged: its own log line
  authUnavailable = false; authLogged = authLoaded; hostLog.clear();
  authNoCard(); authLoadPwds();
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(2, hostLog.size());
}

int main(int, char**){
  hostUTC = 1795600000;
  UNITY_BEGIN();
  RUN_TEST(test_decide_function);
  RUN_TEST(test_decision_table);
  RUN_TEST(test_marker_records);
  RUN_TEST(test_marker_torn_writes_and_compaction);
  RUN_TEST(test_console_clear);
  RUN_TEST(test_no_card_at_boot);
  RUN_TEST(test_power_cuts);
  return UNITY_END();
}
