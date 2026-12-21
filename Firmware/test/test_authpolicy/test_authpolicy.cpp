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
  {"short zero", Empty, 0, -1},                       // unfinished allocation (r5)
  {"short nonzero", Damaged, 0, -1},
  {"full zeroed", Damaged, 0, -1},
  {"staging", Staging, 0, -1},
  {"short staging", Empty, 0, -1},                    // allocation cut after its tag
  {"valid gen1", Valid, 1, 0},
  {"valid gen2", Valid, 2, 1},
  {"valid gen3 disabled", Valid, 3, 3},
  {"damaged CRC", Damaged, 0, -1},
  {"generation bitflip", Damaged, 0, -1},
  {"wrong size", Damaged, 0, -1},
  {"other magic", Damaged, 0, -1},
  {"oversized staging", Damaged, 0, -1},              // wrong size, whatever the tag (Neon r5)
  {"staging prefix 1 B", Empty, 0, -1},               // allocation cut inside the tag (Neon r5)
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
    case 14: f = record(2, payload(1), 0x324157b6) + std::string(1, '\0'); break;   // 1041 bytes
    case 15: f.assign(1, '\xb6'); break;
  }
  auto d = SD.create(path);
  if(!f.empty()) d->writeAt(0, (const uint8_t*)f.data(), f.size());
  d->size = f.size();
}

// Marker states in flash: erased, intact Set, Set then intact Clear, a last
// Set record with one bit flipped, and a flash read error.
enum MarkerCase { MErased, MSet, MClear, MDamaged, MReadError, NMARKERS };
static const char* markerNames[] = {"erased", "intact set", "intact clear", "damaged latest", "read error"};
static uint8_t* markerRecord(uint32_t r){ return hostFlash + AuthMarker::Offset + 8*r; }
static void putRecord(uint32_t r, uint32_t tag){
  uint32_t rec[2] = {tag, AuthMarker::check(tag, r)};
  for(int i=0; i<8; ++i) markerRecord(r)[i] &= ((uint8_t*)rec)[i];
}
static void putMarker(int m){
  if(m == MSet || m == MDamaged) putRecord(0, AuthMarker::SetTag);
  if(m == MClear){ putRecord(0, AuthMarker::SetTag); putRecord(1, AuthMarker::ClearTag); }
  if(m == MDamaged) markerRecord(0)[1] ^= 0x10;
  if(m == MReadError) hostFlashFailRead = AuthMarker::base();
}
// The last written record, read straight from flash: 'S' or 'C' if intact,
// 'x' if damaged, 0 if none.
static char lastRecord(){
  char last = 0;
  for(uint32_t r = 0; r < AuthMarker::Records; ++r){
    uint32_t w[2]; memcpy(w, markerRecord(r), 8);
    if(w[0] == ~0u && w[1] == ~0u) break;
    bool ok = w[1] == AuthMarker::check(w[0], r);
    last = !ok ? 'x' : w[0] == AuthMarker::SetTag ? 'S' : w[0] == AuthMarker::ClearTag ? 'C' : 'x';
  }
  return last;
}

// The policy, from DESIGN.md (amended: lost peers next to a committed
// record lock; a damaged or unreadable marker counts as set).
struct Expect { std::string outcome; bool marker; };
static Expect oracle(int a, int b, int markerCase, bool legacy){
  bool marker = markerCase == MSet || markerCase == MDamaged || markerCase == MReadError;
  const SlotCase &x = cases[a], &y = cases[b];
  if(x.kind == Damaged || y.kind == Damaged) return {"locked", marker};
  if(x.kind == Valid || y.kind == Valid){
    for(Kind k : {x.kind, y.kind}) if(k == Missing || k == Empty) return {"locked", marker};
    const SlotCase& use = y.kind == Valid && (x.kind != Valid || y.gen > x.gen) ? y : x;
    return {use.pw == 3 ? "open" : names[use.pw], true};   // self-heal sets it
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
// A reboot: RAM state, including the generation seen since boot, is gone.
static std::string boot(){ authUnavailable = false; authLogged = authLoaded; authSeen = 0; hostLog.clear(); authLoadPwds(); return outcome(); }
static void setPw(int i){
  delete[] adminH1; adminH1 = nullptr; delete[] userH1; userH1 = nullptr; authOptions = {};
  if(i >= 0 && i < 4){ adminH1 = new uint8_t[16]; hex2bin(adminH1, h1(i).c_str(), 16); }
}
static void legacyFile(){ File f = SD.open(IOTA_AUTH_PATH, FILE_WRITE); f.write(h1(3).c_str()); f.close(); }
static void fresh(){ SD.reset(); SD.mkdir("/iotawatt"); hostFlashReset(); setPw(-1); authUnavailable = false; authLogged = authLoaded; authSeen = 0; }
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
  for(int a=0; a<NCASES; ++a) for(int b=0; b<NCASES; ++b) for(int marker=0; marker<NMARKERS; ++marker) for(bool legacy : {false, true}){
    fresh();
    putSlot(A, a); putSlot(B, b);
    if(legacy) legacyFile();
    putMarker(marker);
    Settings::Slots slots(Settings::Auth);
    bool classes = slots.slot(0).state == classOf(cases[a].kind) && slots.slot(1).state == classOf(cases[b].kind);
    Expect want = oracle(a, b, marker, legacy);
    unsigned writes = File::writes;
    std::string got = boot();
    bool wrote = File::writes != writes;
    size_t lockLogs = std::count_if(hostLog.begin(), hostLog.end(), [](const std::string& m){ return m.find("access locked") != std::string::npos; });
    bool ok = classes && got == want.outcome && AuthMarker::isSet() == want.marker &&
              wrote == (want.outcome == "PL") && lockLogs == (want.outcome == "locked");
    // A committed record (or migration) leaves an intact Set last; nothing else writes flash.
    char last = lastRecord();
    if(marker != MReadError){
      bool healed = got != "locked" && want.marker;
      char before = marker == MSet ? 'S' : marker == MClear ? 'C' : marker == MDamaged ? 'x' : 0;
      ok = ok && last == (healed ? 'S' : before);
    }
    authLoadPwds();                                   // a second load while locked logs nothing new
    ok = ok && outcome() == want.outcome && std::count_if(hostLog.begin(), hostLog.end(),
              [](const std::string& m){ return m.find("access locked") != std::string::npos; }) == (long)lockLogs;
    if(want.outcome == "PL") ok = ok && boot() == "PL";   // migrated: now from the slots
    ++total;
    if(!ok && ++bad <= 10)
      printf("A=%s B=%s marker=%s legacy=%d: got %s marker=%d last=%c wrote=%d classes=%d, want %s marker=%d\n",
             cases[a].name, cases[b].name, markerNames[marker], legacy, got.c_str(), AuthMarker::isSet(), last ? last : '-',
             wrote, classes, want.outcome.c_str(), want.marker);
  }
  printf("auth decision table: %u cases (%d slot states x %d x %d marker states x legacy), mismatches: %u\n",
         total, NCASES, NCASES, (int)NMARKERS, bad);
  TEST_ASSERT_EQUAL_UINT(NCASES * NCASES * NMARKERS * 2, total);
  TEST_ASSERT_EQUAL_UINT(0, bad);
}

// Drive the actual queued callback and release its block just as Loop does.
static uint32_t dispatchRetry(){
  TEST_ASSERT_EQUAL_UINT(1, hostServices.size());
  auto service = hostServices.back();
  uint32_t delay = service->service(service);
  if(!delay){ delete service; hostServices.clear(); }
  return delay;
}

static void test_transient_decision_table(){
  for(int a=0; a<NCASES; ++a) for(int b=0; b<NCASES; ++b)
    for(int marker=0; marker<NMARKERS; ++marker) for(bool legacy : {false, true})
    for(bool slotFault : {false, true}){
      fresh(); putSlot(A, a); putSlot(B, b); putMarker(marker);
      if(legacy) legacyFile();
      auto want = oracle(a, b, marker, legacy).outcome;
      if(slotFault){
        // Zero-length and oversized files are classified without a read.
        // A known oversize is terminal damage even if its peer fails I/O.
        bool canRead = false, oversized = false;
        for(auto d : {SD.data(A), SD.data(B)}) if(d && d->size){
          d->badSectors.insert(0);
          if(d->size > 1040) oversized = true;
          else canRead = true;
        }
        if(!canRead) continue;
        if(oversized){
          TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
          TEST_ASSERT_TRUE(hostServices.empty());
          continue;
        }
        // A slot was seen. Never reopen or migrate legacy credentials.
        if(want == "open" || want == "PL") want = "locked";
      } else hostReadFail = true;                  // lookup failed before seeing a slot
      auto first = boot();
      hostReadFail = false;
      for(auto d : {SD.data(A), SD.data(B)}) if(d) d->badSectors.clear();
      TEST_ASSERT_EQUAL_STRING("locked", first.c_str());
      hostMillis += 5000;
      TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
      TEST_ASSERT_EQUAL_STRING(want.c_str(), outcome().c_str());
      TEST_ASSERT_FALSE(authRetrying());
    }
}

// With no flash marker, the failed slot read is the only evidence that
// auth.txt has been superseded. Losing that slot must not revive PL.
static void test_only_committed_slot_vanishes(){
  for(bool reread : {false, true}){
    fresh(); legacyFile(); putSlot(A, 8);
    if(reread){
      putSlot(B, 5);                              // staging peer permits selection of A
      SD.data(A)->failRead = 3;                   // header + payload pass, slots.read fails
    } else SD.data(A)->badSectors.insert(0);      // only slot, failed classification
    unsigned writes = File::writes;
    TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
    TEST_ASSERT_TRUE(authRetrying());
    if(reread) TEST_ASSERT_EQUAL_UINT(3, SD.data(A)->reads);
    TEST_ASSERT_FALSE(AuthMarker::isSet());
    SD.remove(A);
    hostMillis += 5000;
    TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
    TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
    TEST_ASSERT_EQUAL_UINT(writes, File::writes);
  }
}

static void test_retry_backoff_and_reboots(){
  putSlot(A, 7); putSlot(B, 8); legacyFile();
  hostMillis = UINT32_MAX - 2000;
  SD.data(B)->shortRead = true;
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  for(unsigned wait : {5000u, 30000u, 300000u, 300000u}){
    unsigned opens = SD.opens;
    for(unsigned elapsed = 0; elapsed < wait; elapsed += 1000){
      TEST_ASSERT_EQUAL_UINT(1000, dispatchRetry());
      TEST_ASSERT_EQUAL_UINT(opens, SD.opens);
      hostMillis += 1000;
    }
    TEST_ASSERT_EQUAL_UINT(1000, dispatchRetry());
    TEST_ASSERT_TRUE(SD.opens > opens);
    TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  }
  TEST_ASSERT_EQUAL_UINT(1, hostLog.size());
  SD.data(B)->shortRead = false;
  hasSD = false; authRetryAfterMount(); hasSD = true;
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  authRetryAfterMount();
  TEST_ASSERT_EQUAL_STRING("P2", outcome().c_str());
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  memset(hostMirror,0,sizeof hostMirror);          // no usable flash fallback
  SD.remove(B);                                  // stale callback must not reload
  TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2", outcome().c_str());
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  putSlot(B, 8); authRetryAfterMount();          // loss is terminal until reboot
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  TEST_ASSERT_EQUAL_STRING("P2", boot().c_str());
  TEST_ASSERT_TRUE(hostServices.empty());
}

static void test_unreadable_record_disappears(){
  for(bool legacy : {true, false}){
    fresh(); legacyFile();
    if(!legacy){ putSlot(A, 7); putSlot(B, 8); }
    SD.data(legacy ? IOTA_AUTH_PATH : A)->badSectors.insert(0);
    TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
    hostReadFail = true; hostMillis += 5000;
    TEST_ASSERT_EQUAL_UINT(1000, dispatchRetry());
    hostReadFail = false;
    if(legacy) SD.remove(IOTA_AUTH_PATH);
    else { SD.remove(A); SD.remove(B); }         // stale auth.txt, no marker yet
    hostMillis += 30000;
    TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
    TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  }
  // An opened legacy file is evidence even if its next lookup alone
  // fails. Both slots must still be provably absent (Choice::Migrate).
  fresh(); legacyFile();
  SD.data(IOTA_AUTH_PATH)->shortRead = true;
  TEST_ASSERT_EQUAL_STRING("locked",boot().c_str());
  SD.failLookup = IOTA_AUTH_PATH;
  Settings::Slots absent(Settings::Auth);
  TEST_ASSERT_FALSE(absent.ioError);
  TEST_ASSERT_FALSE(SD.open(IOTA_AUTH_PATH));
  TEST_ASSERT_FALSE(noLegacyPassword());
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(1000,dispatchRetry());
  SD.failLookup.clear(); SD.remove(IOTA_AUTH_PATH);
  hostMillis += 30000;
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());

  fresh(); legacyFile();
  SD.data(IOTA_AUTH_PATH)->shortRead = true;
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  SD.data(IOTA_AUTH_PATH)->shortRead = false;
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("PL", outcome().c_str());
  SD.remove(IOTA_AUTH_PATH);
  TEST_ASSERT_EQUAL_STRING("PL", boot().c_str());
  fresh(); SD.create(IOTA_AUTH_PATH)->size = 4;
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  TEST_ASSERT_TRUE(hostServices.empty());         // malformed, not a read failure
}

// The pure function over abstract classes and generation orders.
static void test_decide_function(){
  struct S { State s; uint32_t g; } states[] = {{State::Missing,0},{State::Empty,0},{State::Staging,0},
    {State::Damaged,0},{State::LookupError,0},{State::Unreadable,0},{State::Valid,1},{State::Valid,2},{State::Valid,3}};
  unsigned n = 0, bad = 0;
  for(auto a : states) for(auto b : states) for(bool m : {false,true}) for(bool l : {false,true}){
    Choice want;
    bool va = a.s == State::Valid, vb = b.s == State::Valid;
    auto lost = [](State s){ return s == State::Missing || s == State::Empty; };
    auto failed = [](State s){ return s == State::Damaged || s == State::LookupError || s == State::Unreadable; };
    if(failed(a.s) || failed(b.s)) want = Choice::Locked;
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
       []{ Serial.input = "auth clear\n"; authConsole(); }, {"P1", "locked", "open"});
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
  // Foreign bytes in the log area count as set (fail closed); a clean
  // record can still be appended after them in either direction.
  factoryFlash();
  memset(hostFlash + AuthMarker::Offset, 0, 64);
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_STRING("locked", boot().c_str());
  TEST_ASSERT_TRUE(AuthMarker::write(false));
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_TRUE(AuthMarker::write(true));
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_MEMORY(calibration, hostFlash, sizeof calibration);
  TEST_ASSERT_EQUAL_UINT(0, hostFlashErases);
}

// Neon r5 #1: damage to the last record must never read as "not set".
// Every single-bit flip and a zeroed record, in the last Set of two logs,
// with a blank card: locked. "auth clear" then appends a clean Clear and
// the unit opens; with a committed record, a load appends a clean Set.
static void test_marker_damage_fails_closed(){
  unsigned cases = 0, opened = 0, unhealed = 0, unrecovered = 0;
  for(int layout = 0; layout < 2; ++layout) for(int bit = 0; bit <= 64; ++bit){
    for(bool slots : {false, true}){
      fresh(); factoryFlash();
      putRecord(0, AuthMarker::SetTag);
      uint32_t last = 0;
      if(layout){ putRecord(1, AuthMarker::ClearTag); putRecord(2, AuthMarker::SetTag); last = 2; }
      if(slots){ setPw(0); TEST_ASSERT_TRUE(authSavePwds()); setPw(-1); }
      if(bit < 64) markerRecord(last)[bit / 8] ^= 1 << (bit % 8);
      else memset(markerRecord(last), 0, 8);
      ++cases;
      if(!AuthMarker::isSet()) ++opened;
      std::string got = boot();
      if(slots){
        if(got != "P1" || lastRecord() != 'S') ++unhealed;       // self-heal: clean Set appended
        continue;
      }
      if(got != "locked") ++opened;
      legacyFile();                                     // a stale auth.txt must not revive either
      if(boot() != "locked") ++opened;
      SD.remove(IOTA_AUTH_PATH);
      Serial.input = "auth clear\n"; authConsole();
      if(outcome() != "open" || lastRecord() != 'C') ++unrecovered;
    }
  }
  printf("marker damage: %u cases, opened %u, not self-healed %u, not recoverable %u\n", cases, opened, unhealed, unrecovered);
  TEST_ASSERT_EQUAL_UINT(0, opened);
  TEST_ASSERT_EQUAL_UINT(0, unhealed);
  TEST_ASSERT_EQUAL_UINT(0, unrecovered);
}

// Torn appends at every programmed word, then compaction when the log is
// full, with a cut at every flash step. The marker only ever ends as it was
// or as requested; calibration bytes change only if the cut falls between
// the erase and their rewrite.
static void test_marker_torn_writes_and_compaction(){
  unsigned runs = 0, wrong = 0, lostAppend = 0, lostCompact = 0, compactRuns = 0, lostOutside = 0, tornOpen = 0;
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
      if(cut && !fill && !now) ++tornOpen;            // a torn append reads as set
      bool lost = memcmp(calibration, hostFlash, sizeof calibration);
      if(fill){ ++compactRuns; lostCompact += lost; } else lostAppend += lost;
      // window: cut 0 is before the erase; cuts 1..2 tear the new record,
      // 3..514 fall in the rewrite of bytes 0..2047
      if(lost && !(fill && cut && k >= 1 && k <= (int)AuthMarker::Offset / 4 + 2)) ++lostOutside;
      if(!cut) break;
      TEST_ASSERT_TRUE(AuthMarker::write(!from));     // the retry always completes
      TEST_ASSERT_EQUAL(!from, AuthMarker::isSet());
    }
  }
  printf("marker writes: %u runs, wrong state %u, torn appends read as unset %u; calibration changed by %u of %u "
         "append cuts, %u of %u compaction cuts (only between the erase and the rewrite)\n",
         runs, wrong, tornOpen, lostAppend, runs - compactRuns, lostCompact, compactRuns);
  TEST_ASSERT_EQUAL_UINT(0, wrong);
  TEST_ASSERT_EQUAL_UINT(0, tornOpen);
  TEST_ASSERT_EQUAL_UINT(0, lostAppend);
  TEST_ASSERT_EQUAL_UINT(0, lostOutside);
}

// Issue #15: compaction rewrites the calibration bytes from its RAM copy even
// when the marker record write fails (or the calibration write fails after a
// good record). Only the erase itself may fail without touching flash.
static void test_compaction_restores_calibration_on_write_failure(){
  for(int failing = 0; failing < 2; ++failing) for(bool from : {false, true}){
    factoryFlash();
    for(uint32_t r = 0; r < AuthMarker::Records; ++r)  // full log: the next write compacts
      putRecord(r, (r % 2 == 1) == from ? AuthMarker::SetTag : AuthMarker::ClearTag);
    TEST_ASSERT_EQUAL(from, AuthMarker::isSet());
    hostFlashFailWrite = failing == 0 ? 0x3fb000u + AuthMarker::Offset : 0x3fb000u;
    bool ok = AuthMarker::write(!from);
    hostFlashFailWrite = 0;
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_UINT(1, hostFlashErases);
    if(failing == 0) TEST_ASSERT_EQUAL_MEMORY(calibration, hostFlash, sizeof calibration);
    else TEST_ASSERT_EQUAL_CHAR(!from ? 'S' : 'C', lastRecord());   // the record was still written
    TEST_ASSERT_TRUE(AuthMarker::write(!from));         // a retry appends normally
    TEST_ASSERT_EQUAL(!from, AuthMarker::isSet());
    if(failing == 0) TEST_ASSERT_EQUAL_MEMORY(calibration, hostFlash, sizeof calibration);
  }
}

// The USB console command: the exact line only; refused while a committed
// record is on the card; clears the marker and reloads otherwise.
static void test_console_clear(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  SD.reset(); SD.mkdir("/iotawatt");                  // card wiped
  TEST_ASSERT_EQUAL_STRING("P1", boot().c_str());
  for(const char* noise : {"auth clea\n", "auth  clear\n", "xauth clearx", "AUTH CLEAR\n", "noise auth clear\n",
                           "auth clear x\r\n", " auth clear\n"}){
    Serial.input = noise; authConsole();
    TEST_ASSERT_TRUE_MESSAGE(AuthMarker::isSet(), noise);
    TEST_ASSERT_EQUAL_STRING("P1", outcome().c_str());
  }
  Serial.input = "auth clear"; authConsole();         // a line is judged only when it ends
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  Serial.input = "\r\n"; authConsole();
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_STRING("open", outcome().c_str());
  // With a committed record the command is refused: no Clear/Set churn.
  setPw(1); TEST_ASSERT_TRUE(authSavePwds());
  unsigned writes = hostFlashWrites;
  hostLog.clear();
  Serial.input = "auth clear\n"; authConsole();
  TEST_ASSERT_TRUE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_UINT(writes, hostFlashWrites);
  TEST_ASSERT_EQUAL_UINT(1, hostLog.size());
  TEST_ASSERT_EQUAL_STRING("P2", outcome().c_str());
  // Damaged SD still uses the mirror until a physical clear.
  SD.data(A)->writeAt(20, (const uint8_t*)"!", 1);
  SD.data(B)->writeAt(20, (const uint8_t*)"!", 1);
  TEST_ASSERT_EQUAL_STRING("P2", boot().c_str());
  Serial.input = "auth clear\n"; authConsole();
  TEST_ASSERT_FALSE(AuthMarker::isSet());
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
}

static void test_console_clear_during_io_error(){
  for(bool lookup : {false, true}){
    fresh(); putMarker(MSet); putSlot(B, 8);
    if(lookup) hostReadFail = true;
    else SD.data(B)->badSectors.insert(0);        // no Valid peer to mask the failure
    auto first = boot();
    unsigned writes = hostFlashWrites;
    Serial.input = "auth clear\n"; authConsole();
    hostReadFail = false;
    TEST_ASSERT_EQUAL_STRING("locked", first.c_str());
    TEST_ASSERT_TRUE(AuthMarker::isSet());
    TEST_ASSERT_EQUAL_UINT(writes, hostFlashWrites);
    SD.remove(B);
    hostMillis += 5000;
    TEST_ASSERT_EQUAL_UINT(0, dispatchRetry());
    TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  }
}

// Neon r5 low: without a mounted card the command updates the cardless
// state and never reads the (unmounted, here unreadable) volume.
static void test_console_clear_without_card(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds()); setPw(-1);
  hasSD = false; hostReadFail = true;
  authUnavailable = false; authLogged = authLoaded; authSeen = 0;
  authNoCard();
  TEST_ASSERT_EQUAL_STRING("P1", outcome().c_str());
  Serial.input = "auth clear\n"; authConsole();
  bool open = outcome() == "open", cleared = !AuthMarker::isSet();
  hasSD = true; hostReadFail = false;
  TEST_ASSERT_TRUE(cleared);
  TEST_ASSERT_TRUE(open);
}

// The flash copy survives a lost card, but the marker alone cannot authenticate.
static void test_no_card_at_boot(){
  authUnavailable = false; authLogged = authLoaded; authSeen = 0; hostLog.clear();
  authNoCard();
  TEST_ASSERT_EQUAL_STRING("open", outcome().c_str());   // never configured: as main
  TEST_ASSERT_TRUE(hostLog.empty());
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  setPw(-1); authUnavailable = false; authLogged = authLoaded; authSeen = 0;   // reboot without the card
  authNoCard(); authNoCard();
  TEST_ASSERT_EQUAL_STRING("P1", outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  authLoadPwds();                                     // the card mounts (probeSD)
  TEST_ASSERT_EQUAL_STRING("P1", outcome().c_str());
  SD.data(A)->writeAt(20, (const uint8_t*)"!", 1);   // a later boot finds it damaged: its own log line
  authUnavailable = false; authLogged = authLoaded; authSeen = 0; hostLog.clear();
  memset(hostMirror,0,sizeof hostMirror);
  authNoCard(); authLoadPwds();
  TEST_ASSERT_EQUAL_STRING("locked", outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(2, hostLog.size());
}

static void test_private_legacy_auth(){
  legacyFile();
  SdMedia::stage = SdMedia::Credentials;
  authRetryAfterMount(true);
  SdMedia::stage = SdMedia::Idle;
  TEST_ASSERT_EQUAL_STRING("PL",outcome().c_str());
  TEST_ASSERT_FALSE(SD.exists(A) || SD.exists(B));
  authPublishLegacy();
  TEST_ASSERT_TRUE(SD.exists(A) || SD.exists(B));
}

static void test_live_auth_remount(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  uint8_t older[sizeof hostMirror];
  memcpy(older,hostMirror,sizeof older);
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));
  authChallenge();
  TEST_ASSERT_TRUE(authSessions);
  authRetryAfterMount(true); // healthy, not scheduled for retry
  TEST_ASSERT_NULL(authSessions);
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(3,AuthMirror::Pair().generation());
  SD.reset(); SD.mkdir("/iotawatt"); putSlot(A,7); putSlot(B,7);
  authRetryAfterMount(true);
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  memcpy(hostMirror,older,sizeof older); // both sources older than authSeen
  authNoCard();
  authRetryAfterMount(true);
  TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());
}

static void test_mirror_reconcile(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  uint8_t saved[sizeof hostMirror];
  memcpy(saved,hostMirror,sizeof saved);
  setPw(1); TEST_ASSERT_TRUE(authSavePwds());
  memcpy(hostMirror,saved,sizeof saved); // newer SD
  TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
  TEST_ASSERT_FALSE(hostLog.empty());
  hostMirror[0][8] ^= 1; hostMirror[1][20] ^= 1; // damaged length and payload
  TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
  // Restoring an older card must not roll back the password or counter.
  SD.reset(); SD.mkdir("/iotawatt"); putSlot(A,7); putSlot(B,7);
  TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  TEST_ASSERT_FALSE(hostLog.empty());
  hasSD = false; setPw(2); TEST_ASSERT_FALSE(authSavePwds()); authNoCard();
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  hasSD = true; setPw(2); TEST_ASSERT_TRUE(authSavePwds());
  TEST_ASSERT_EQUAL_UINT(4,AuthMirror::Pair().generation());
  hostReadFail = true; // removed while running, before hasSD changes
  TEST_ASSERT_EQUAL_STRING("P3",outcome().c_str());
  TEST_ASSERT_FALSE(authSavePwds());
  authLoadPwds(); hostReadFail = false;
  TEST_ASSERT_EQUAL_STRING("P3",outcome().c_str());
  SD.data(B)->writeAt(20,(const uint8_t*)"!",1);
  hostMirror[0][16] ^= 1;
  TEST_ASSERT_EQUAL_STRING("P3",boot().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  TEST_ASSERT_FALSE(hostLog.empty());
  TEST_ASSERT_FALSE(authSavePwds()); // damaged pair: read-only until repaired
  hostMirror[1][16] ^= 1;
  TEST_ASSERT_EQUAL_STRING("locked",boot().c_str());
  TEST_ASSERT_FALSE(auth(authOpenMetrics));
}

static void test_flash_cuts_without_sd(){
  for(int k = 0; ; ++k){
    fresh(); setPw(0); TEST_ASSERT_TRUE(authSavePwds());
    setPw(1); hostFlashCut = k;
    bool cut = false;
    try { authSavePwds(); } catch(PowerCut&){ cut = true; }
    hostFlashCut = -1;
    authNoCard();
    // Compare the raw stage with an independently checksummed record.
    auto next = record(3,payload(1),AuthMirror::Magic);
    if(!memcmp(hostMirror[1]+4,next.data()+4,12+payload(1).size()) && memcmp(hostMirror[1],next.data(),4))
      TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());
    else TEST_ASSERT_TRUE(outcome() == "P2" || (cut && outcome() == "P1"));
    if(!cut) break;
  }
}

static void test_newer_card_oom(){
  TEST_ASSERT_TRUE(authSavePwds()); // generation 2: explicitly disabled
  // An older committed mirror with no pending stage isolates the SD
  // generation check from the separate late-commit safeguards.
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));
  TEST_ASSERT_EQUAL_UINT(2,AuthMirror::Pair().generation());
  String::failConcat = 0; // the SD payload cannot be materialized after CRC verification
  TEST_ASSERT_EQUAL_STRING("locked",boot().c_str());
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
}

// SD publishes generation 3, then the mirror commit word fails. Even if
// invalidation also failed, the complete stage must rule out the old copy.
static void interruptedSave(int previous, bool keepStale){
  setPw(previous); TEST_ASSERT_TRUE(authSavePwds());
  TEST_ASSERT_EQUAL_UINT(2,AuthMirror::Pair().generation());
  setPw(1);
  hostFlashFailWrite = AuthMirror::B;
  bool failed = false;
  TEST_ASSERT_TRUE(authSavePwds(&failed));
  hostFlashFailWrite = 0;
  TEST_ASSERT_TRUE(failed);
  if(keepStale) memcpy(hostMirror[0], &AuthMirror::Magic, 4);
}
// The retry service must stay observable without logging every poll. Start
// near wrap, keep using the current mirror, then recover through a new mount.
static void test_fallback_notices(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  hostMillis = UINT32_MAX - 10000;
  SD.data(A)->shortRead = true;
  TEST_ASSERT_EQUAL_STRING("P1",boot().c_str());
  hostLog.clear();
  unsigned early = 0, first = 0;
  for(unsigned i = 0; i < 26; ++i){
    hostMillis += i == 0 ? 5000 : i == 1 ? 30000 : 300000;
    TEST_ASSERT_EQUAL_UINT(1000,dispatchRetry());
    TEST_ASSERT_EQUAL_STRING("P1",outcome().c_str());
    if(i == 12) early = hostLog.size();
    if(i == 13) first = hostLog.size();
  }
  SD.data(A)->shortRead = false;
  authRetryAfterMount(true);
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_UINT(0,early);
  TEST_ASSERT_EQUAL_UINT(1,first);
  TEST_ASSERT_EQUAL_UINT(2,hostLog.size());
}

static void test_cardless_stage_recovery(){
  interruptedSave(0,true);
  hasSD = false;
  TEST_ASSERT_EQUAL_STRING("locked",boot().c_str());
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(1000,dispatchRetry());
  hasSD = true;
  authChallenge();
  SdMedia::stage = SdMedia::Credentials;
  authRetryAfterMount(true);
  SdMedia::stage = SdMedia::Idle;
  TEST_ASSERT_NULL(authSessions);
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
  TEST_ASSERT_EQUAL_UINT(3,AuthMirror::Pair().generation());
  TEST_ASSERT_EQUAL_UINT(1,std::count_if(hostLog.begin(),hostLog.end(),[](const std::string& line){
    return line.find("original card") != std::string::npos && line.find("USB auth clear") != std::string::npos;
  }));
}

static void test_mirror_sync_notice(){
  putSlot(A,7); putSlot(B,8);
  hostFlashFailWrite = AuthMirror::B;
  TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
  hostFlashFailWrite = 0;
  const std::string notice = "Auth: flash copy synced (gen 2).";
  TEST_ASSERT_EQUAL_UINT(0,std::count(hostLog.begin(),hostLog.end(),notice));
  authLoadPwds();
  TEST_ASSERT_EQUAL_UINT(1,std::count(hostLog.begin(),hostLog.end(),notice));
  unsigned writes = hostFlashWrites, erases = hostFlashErases;
  for(int i=0; i<5; ++i){
    TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
    TEST_ASSERT_TRUE(hostLog.empty());
  }
  TEST_ASSERT_EQUAL_UINT(writes,hostFlashWrites);
  TEST_ASSERT_EQUAL_UINT(erases,hostFlashErases);
}

// A torn magic can be completed without erasing the verified body. A
// different or damaged stage must be replaced, even with the same generation.
static void test_repair_identical_stage(){
  for(int mode : {0,1,2,3}){
    fresh(); interruptedSave(0,true);
    if(mode == 1) hostMirror[1][0] &= uint8_t(AuthMirror::Magic);
    if(mode == 2) hostMirror[1][20] ^= 1;
    if(mode == 3){
      auto other = record(3,payload(2),UINT32_MAX);
      memcpy(hostMirror[1],other.data(),other.size());
    }
    unsigned erases = hostFlashErases;
    TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
    TEST_ASSERT_EQUAL_UINT(mode < 2 ? 1 : 2,hostFlashErases - erases);
    auto want = record(3,payload(1),AuthMirror::Magic);
    for(auto& slot : hostMirror) TEST_ASSERT_EQUAL_MEMORY(want.data(),slot,16+payload(1).size());
    authNoCard();
    TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  }
  // Change the last chunk *after* inspection. The header still matches,
  // but committing magic alone would leave a damaged slot. A failed read
  // of the same chunk must instead leave the stage intact for later.
  for(bool unreadable : {false,true}){
    fresh(); setPw(0); TEST_ASSERT_TRUE(authSavePwds());
    String next((payload(1) + h1(2).c_str()).c_str());
    TEST_ASSERT_TRUE(AuthMirror::Pair().prepare(next,3));
    AuthMirror::Pair repair;
    unsigned erases = hostFlashErases;
    if(unreadable) hostFlashFailRead = AuthMirror::B + 16 + 64;
    else hostMirror[1][16+64] ^= 1;
    bool ok = repair.sync(next,3);
    hostFlashFailRead = 0;
    TEST_ASSERT_EQUAL(!unreadable,ok);
    TEST_ASSERT_EQUAL_UINT(unreadable ? 0 : 2,hostFlashErases - erases);
    if(unreadable) TEST_ASSERT_TRUE(AuthMirror::Pair().pending());
  }
}

static void lateFailure(int previous, bool keepStale){
  interruptedSave(previous,keepStale);
  hostReadFail = true;
  auto first = boot();
  hostReadFail = false;
  TEST_ASSERT_EQUAL_STRING("locked",first.c_str());
  TEST_ASSERT_FALSE(auth(authAdmin));
  uint32_t tag; memcpy(&tag,hostMirror[0],sizeof tag);
  if(!keepStale) TEST_ASSERT_EQUAL_UINT32(0,tag);
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(3,AuthMirror::Pair().generation());
}
static void test_disabled_not_revived(){ lateFailure(-1,false); }
static void test_revoked_not_revived(){ lateFailure(0,true); }

// SD published P2 but power failed before the mirror commit. Interrupt
// each step of boot repair and then restart without the card.
static void test_cut_during_boot_resync(){
  unsigned total = 0, stale = 0;
  for(int k = 0; ; ++k){
    fresh(); interruptedSave(0,true);
    TEST_ASSERT_TRUE(AuthMirror::Pair().pending());
    hostFlashCut = k;
    bool cut = false;
    try { boot(); } catch(PowerCut&){ cut = true; }
    hostFlashCut = -1;
    authLogged = authLoaded; authSeen = 0;
    authNoCard();
    auto got = outcome();
    ++total;
    if(got != "P2" && !(cut && got == "locked")) ++stale;
    if(!cut) break;
  }
  printf("boot resync: %u cases, %u stale or unexpected\n",total,stale);
  TEST_ASSERT_GREATER_THAN(1,total);
  TEST_ASSERT_EQUAL_UINT(0,stale);
}

// Codex 4990780967: SD holds a CRC-valid generation 3 newer than flash
// generation 2, but its peer slot is damaged, missing or unreadable, so
// the pair cannot be used. The older flash policy (revoked P1 or
// "disabled") must not be installed in its place.
static void test_newer_card_with_lost_peer(){
  for(int older : {0,-1}) for(int peer = 0; peer < 3; ++peer){
    fresh(); setPw(older); TEST_ASSERT_TRUE(authSavePwds());
    TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));   // B: generation 3
    TEST_ASSERT_EQUAL_UINT(2,AuthMirror::Pair().generation());
    TEST_ASSERT_FALSE(AuthMirror::Pair().pending());
    std::string intact(SD.data(A)->size, '\0');
    SD.data(A)->readAt(0,(uint8_t*)&intact[0],intact.size());
    if(peer == 0) SD.data(A)->writeAt(20,(const uint8_t*)"!",1);
    else if(peer == 1) SD.remove(A);
    else SD.data(A)->badSectors.insert(0);
    auto got = boot();
    bool admin = auth(authAdmin), metrics = auth(authOpenMetrics);
    if(got != "locked") printf("older %s, peer %s: got %s\n", older < 0 ? "disabled" : "P1",
                               peer == 0 ? "damaged" : peer == 1 ? "missing" : "unreadable", got.c_str());
    TEST_ASSERT_EQUAL_STRING("locked",got.c_str());
    TEST_ASSERT_FALSE(admin);
    TEST_ASSERT_FALSE(metrics);
    // Repairing the pair recovers the newer policy.
    if(peer == 2) SD.data(A)->badSectors.clear();
    else { auto d = SD.create(A); d->writeAt(0,(const uint8_t*)intact.data(),intact.size()); d->size = intact.size(); }
    TEST_ASSERT_EQUAL_STRING("P2",boot().c_str());
    TEST_ASSERT_EQUAL_UINT(3,AuthMirror::Pair().generation());
  }
}

// ---- generation invariant: save cut x boot-resync cut x follow-up boot ----------------
// Never install a policy older than the newest generation verified on the media
// the boot can see. The oracle parses the raw SD and flash bytes with zlib's CRC.
static uint32_t rawGen(const uint8_t* rec, uint32_t& magic){
  uint32_t h[4]; memcpy(h, rec, 16);
  magic = h[0];
  if(!h[1] || !h[2] || h[2] > 1024) return 0;
  uLong crc = crc32(crc32(0, (const Bytef*)&h[1], 8), rec + 16, h[2]);
  return crc == h[3] ? h[1] : 0;
}
static uint32_t sdGen(const char* path){
  auto d = SD.data(path);
  if(!d || d->size != 1040 || !d->badSectors.empty()) return 0;
  uint8_t rec[1040]; d->readAt(0, rec, sizeof rec);
  uint32_t magic, gen = rawGen(rec, magic);
  return magic == Settings::AuthCommitted ? gen : 0;
}
// Committed and staged (complete but erased or torn magic) flash generations.
static void flashGens(uint32_t& committed, uint32_t& staged){
  committed = staged = 0;
  for(auto& slot : hostMirror){
    uint32_t magic, gen = rawGen(slot, magic);
    if((magic & AuthMirror::Magic) != AuthMirror::Magic) continue;
    uint32_t& to = magic == AuthMirror::Magic ? committed : staged;
    to = MAX(to, gen);
  }
}
struct SlotImage { bool present; std::string bytes; };
static SlotImage slotImage(const char* path){
  auto d = SD.data(path);
  if(!d) return {false, ""};
  std::string s(d->size, '\0'); d->readAt(0, (uint8_t*)&s[0], s.size());
  return {true, s};
}
static void putImage(const char* path, const SlotImage& img){
  SD.remove(path);
  if(!img.present) return;
  auto d = SD.create(path);
  d->writeAt(0, (const uint8_t*)img.bytes.data(), img.bytes.size());
  d->size = img.bytes.size();
}

static unsigned invPairs, invBoots, invLocks, invBad;
// Save P2 (generation 3) over generation 2 with a flash cut at cutAt or a
// write failure at failAt, then cut each flash step of the next card boot,
// then boot without the card, with an SD I/O error, with each SD slot
// damaged, missing or unreadable, and normally. Returns false once cutAt
// is past the last flash step of the save. sdOnly writes P2 to the card
// alone, as firmware without the mirror would (a downgrade and upgrade),
// so flash holds no evidence of it.
static bool invariantCase(int older, int cutAt, uint32_t failAt, const char* label, bool sdOnly = false){
  enum Follow { Cardless, IOError, Damaged, Missing, Unreadable, Normal };
  static const char* followNames[] = {"cardless", "SD I/O error", "damaged", "missing", "unreadable", "normal"};
  const std::string olderName = older < 0 ? "open" : "P1";
  fresh(); setPw(older); TEST_ASSERT_TRUE(authSavePwds());
  setPw(1);
  hostFlashCut = cutAt; hostFlashFailWrite = failAt;
  bool cut = false;
  try {
    if(sdOnly) TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));
    else authSavePwds();
  } catch(PowerCut&){ cut = true; }
  hostFlashCut = -1; hostFlashFailWrite = 0;
  if(cutAt >= 0 && !cut) return false;
  const uint32_t truth = MAX(sdGen(A), sdGen(B));   // the newest record the save made durable
  const SlotImage savedA = slotImage(A), savedB = slotImage(B);
  static uint8_t savedMirror[sizeof hostMirror], savedMarker[4096], mirror[sizeof hostMirror], marker[4096];
  memcpy(savedMirror, hostMirror, sizeof hostMirror); memcpy(savedMarker, hostFlash, 4096);
  std::vector<std::pair<Follow,const char*>> follows = {{Cardless,nullptr}, {IOError,nullptr}};
  for(const char* slot : {A, B}) for(Follow f : {Damaged, Missing, Unreadable}) follows.push_back({f, slot});
  follows.push_back({Normal, nullptr});
  for(int k = 0; ; ++k){
    SD.reset(); SD.mkdir("/iotawatt"); putImage(A, savedA); putImage(B, savedB);
    memcpy(hostMirror, savedMirror, sizeof hostMirror); memcpy(hostFlash, savedMarker, 4096);
    hostFlashCut = k;
    bool bootCut = false;
    try { boot(); } catch(PowerCut&){ bootCut = true; }
    hostFlashCut = -1;
    ++invPairs;
    memcpy(mirror, hostMirror, sizeof hostMirror); memcpy(marker, hostFlash, 4096);
    for(auto& fu : follows){
      memcpy(hostMirror, mirror, sizeof hostMirror); memcpy(hostFlash, marker, 4096);
      SlotImage img = fu.second ? slotImage(fu.second) : SlotImage{};
      if(fu.first == Damaged) SD.data(fu.second)->writeAt(20, (const uint8_t*)"!", 1);
      if(fu.first == Missing) SD.remove(fu.second);
      if(fu.first == Unreadable) SD.data(fu.second)->badSectors.insert(0);
      // What this boot can verify. Only a clean, readable pair at or above
      // the committed flash copy shows that a staged record never published.
      uint32_t committed, staged; flashGens(committed, staged);
      const uint32_t sd = fu.first == Cardless || fu.first == IOError ? 0 : MAX(sdGen(A), sdGen(B));
      const bool settled = fu.first == Normal && sd >= committed;
      const uint32_t maxSeen = MAX(MAX(sd, committed), settled ? 0 : staged);
      std::string got;
      if(fu.first == Cardless){
        hasSD = false; authUnavailable = false; authLogged = authLoaded; authSeen = 0;
        authNoCard(); got = outcome(); hasSD = true;
      } else {
        hostReadFail = fu.first == IOError;
        got = boot();
        hostReadFail = false;
      }
      if(fu.second) putImage(fu.second, img);
      ++invBoots;
      const uint32_t gen = got == "P2" ? 3 : got == olderName ? 2 : got == "locked" ? 0 : UINT32_MAX;
      // A mirror-aware save also leaves flash evidence of what SD made durable.
      // A card written without the mirror cannot: the documented trade-off.
      bool ok = gen != UINT32_MAX && (!gen || (gen == maxSeen && (sdOnly || gen >= truth)));
      if(!gen) ++invLocks;
      if(fu.first == Normal){          // liveness: a healthy card loads and resynchronizes flash
        AuthMirror::Pair after;
        ok = ok && gen == truth && after.generation() == truth && !after.pending();
      }
      else if(maxSeen && maxSeen == committed) ok = ok && gen == committed;   // nothing newer: flash loads
      if(!ok && ++invBad <= 10)
        printf("older %s, save %s, boot cut %d%s, %s%s: got %s, maxSeen %u (sd %u, flash %u, staged %u), truth %u\n",
               olderName.c_str(), label, k, bootCut ? "" : " (completed)", followNames[fu.first],
               fu.second ? (fu.second == A ? " A" : " B") : "", got.c_str(), (unsigned)maxSeen,
               (unsigned)sd, (unsigned)committed, (unsigned)staged, (unsigned)truth);
    }
    if(!bootCut) return true;
  }
}

static void test_generation_invariant_matrix(){
  invPairs = invBoots = invLocks = invBad = 0;
  unsigned saves = 0;
  for(int older : {0,-1}){              // generation 2: P1, or explicitly disabled
    char label[32];
    for(int k = 0; ; ++k, ++saves){
      snprintf(label, sizeof label, "cut %d", k);
      if(!invariantCase(older, k, 0, label)) break;
    }
    const std::pair<uint32_t,const char*> failures[] = {{0,"ok"}, {AuthMirror::B,"fail B"},
      {AuthMirror::A,"fail A"}, {AuthMirror::A+16,"fail A+16"}, {AuthMirror::A+4,"fail A+4"}};
    for(auto& f : failures){ invariantCase(older, -1, f.first, f.second); ++saves; }
    invariantCase(older, -1, 0, "SD only", true); ++saves;
  }
  authLogged = authLoaded;              // release any queued retry
  while(!hostServices.empty()) dispatchRetry();
  printf("generation invariant: %u saves, %u save x boot-cut pairs, %u follow-up boots (%u locked), bad %u\n",
         saves, invPairs, invBoots, invLocks, invBad);
  TEST_ASSERT_GREATER_THAN(1000, invPairs);
  TEST_ASSERT_EQUAL_UINT(invPairs * 9, invBoots);
  TEST_ASSERT_EQUAL_UINT(0, invBad);
}

static void test_cardless_oom_retry(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  hasSD = false;
  String::failConcat = 0;
  authNoCard();
  TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());
  hostMillis += 5000;
  auto delay = dispatchRetry();
  hasSD = true;
  TEST_ASSERT_EQUAL_STRING("P1",outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(0,delay);
}

static void test_newer_unparseable_flash(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  TEST_ASSERT_TRUE(AuthMirror::Pair().sync(String("unknown-format"),3));
  TEST_ASSERT_EQUAL_STRING("locked",boot().c_str());
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));
  TEST_ASSERT_TRUE(AuthMirror::Pair().sync(payload(1).c_str(),3));
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
}

static void test_unreadable_mirror_slot(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  auto newer = record(10,payload(1),AuthMirror::Magic);
  memcpy(hostMirror[1],newer.data(),newer.size());
  hostFlashFailRead = AuthMirror::B;
  auto first = boot();
  hostFlashFailRead = 0;
  TEST_ASSERT_EQUAL_STRING("locked",first.c_str());
  hostMillis += 5000;
  TEST_ASSERT_EQUAL_UINT(1000,dispatchRetry()); // older card still present
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  authNoCard();
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
}

// Astra review of 2ce16a29: a verified slot still sets the floor when its
// peer read fails, so a later attempt can never install anything older.
static void test_partial_mirror_read_keeps_floor(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  uint32_t g; int keep;
  { AuthMirror::Pair p; g = p.generation(); keep = p.newest(); }
  TEST_ASSERT_TRUE(g > 0);
  hostFlashFailRead = keep == 0 ? AuthMirror::B : AuthMirror::A;
  auto first = boot();
  hostFlashFailRead = 0;
  TEST_ASSERT_EQUAL_STRING("locked",first.c_str());
  TEST_ASSERT_EQUAL_UINT(g,authSeen);
  hostMillis += 5000;                           // the read recovers: the retry self-heals
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P1",outcome().c_str());
}

// Only a completed physical recovery forgets earlier generations.
static void test_failed_console_clear_keeps_floor(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds()); setPw(-1);
  auto newer = record(10,payload(1),AuthMirror::Magic);
  memcpy(hostMirror[0],newer.data(),newer.size()); // B still holds generation 2
  hasSD = false; authNoCard();
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  hostFlashFailRead = AuthMirror::A;            // clear() cannot read slot A
  Serial.input = "auth clear\n"; authConsole();
  bool marker = AuthMarker::isSet();
  uint32_t seen = authSeen;
  hostFlashFailRead = 0;
  memset(hostMirror[0],0,sizeof hostMirror[0]); // only the older peer is readable
  hostMillis += 5000;
  unsigned next = dispatchRetry();
  std::string after = outcome();
  memcpy(hostMirror[0],newer.data(),newer.size());
  hostMillis += 30000;
  unsigned recovered = next ? dispatchRetry() : 0;
  hasSD = true;
  TEST_ASSERT_TRUE(marker);
  TEST_ASSERT_EQUAL_UINT(10,seen);
  TEST_ASSERT_EQUAL_UINT(1000,next);
  TEST_ASSERT_EQUAL_STRING("locked",after.c_str());
  TEST_ASSERT_EQUAL_UINT(0,recovered);
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
}

static void test_flash_fallback_rechecks_sd(){
  setPw(0); TEST_ASSERT_TRUE(authSavePwds());
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(payload(1).c_str()));
  hostReadFail = true;
  auto first = boot();
  hostReadFail = false;
  TEST_ASSERT_EQUAL_STRING("P1",first.c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  // An unreadable card verifies nothing newer: keep the working flash copy.
  hostReadFail = true; String::failConcat = 0;
  hostMillis += 5000;
  auto delay = dispatchRetry();
  hostReadFail = false; String::failConcat = -1;
  TEST_ASSERT_EQUAL_STRING("P1",outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::Flash,authSource);
  TEST_ASSERT_EQUAL_UINT(1000,delay);
  // Generation 3 now passes its CRC but cannot be allocated. P1 is older
  // than a verified record: lock and keep retrying rather than keep it.
  String::failConcat = 0;
  hostMillis += 30000;
  delay = dispatchRetry();
  String::failConcat = -1;
  TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());
  TEST_ASSERT_NULL(adminH1);
  TEST_ASSERT_EQUAL_UINT(1000,delay);
  // Even if the card then fails, the generation seen this boot still rules.
  hostReadFail = true;
  hostMillis += 300000;
  delay = dispatchRetry();
  hostReadFail = false;
  TEST_ASSERT_EQUAL_STRING("locked",outcome().c_str());
  TEST_ASSERT_EQUAL_UINT(1000,delay);
  hostMillis += 300000;
  TEST_ASSERT_EQUAL_UINT(0,dispatchRetry());
  TEST_ASSERT_EQUAL_STRING("P2",outcome().c_str());
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
}

int main(int, char**){
  hostUTC = 1795600000;
  UNITY_BEGIN();
  RUN_TEST(test_decide_function);
  RUN_TEST(test_decision_table);
  RUN_TEST(test_transient_decision_table);
  RUN_TEST(test_retry_backoff_and_reboots);
  RUN_TEST(test_only_committed_slot_vanishes);
  RUN_TEST(test_unreadable_record_disappears);
  RUN_TEST(test_marker_records);
  RUN_TEST(test_marker_torn_writes_and_compaction);
  RUN_TEST(test_marker_damage_fails_closed);
  RUN_TEST(test_compaction_restores_calibration_on_write_failure);
  RUN_TEST(test_console_clear);
  RUN_TEST(test_console_clear_during_io_error);
  RUN_TEST(test_console_clear_without_card);
  RUN_TEST(test_no_card_at_boot);
  RUN_TEST(test_power_cuts);
  RUN_TEST(test_private_legacy_auth);
  RUN_TEST(test_live_auth_remount);
  RUN_TEST(test_mirror_reconcile);
  RUN_TEST(test_flash_cuts_without_sd);
  RUN_TEST(test_newer_card_oom);
  RUN_TEST(test_disabled_not_revived);
  RUN_TEST(test_revoked_not_revived);
  RUN_TEST(test_cut_during_boot_resync);
  RUN_TEST(test_newer_card_with_lost_peer);
  RUN_TEST(test_generation_invariant_matrix);
  RUN_TEST(test_cardless_oom_retry);
  RUN_TEST(test_newer_unparseable_flash);
  RUN_TEST(test_unreadable_mirror_slot);
  RUN_TEST(test_flash_fallback_rechecks_sd);
  RUN_TEST(test_partial_mirror_read_keeps_floor);
  RUN_TEST(test_failed_console_clear_keeps_floor);
  RUN_TEST(test_cardless_stage_recovery);
  RUN_TEST(test_mirror_sync_notice);
  RUN_TEST(test_repair_identical_stage);
  RUN_TEST(test_fallback_notices);
  return UNITY_END();
}
