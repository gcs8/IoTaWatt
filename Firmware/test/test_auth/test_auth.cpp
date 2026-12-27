// PRIVATE (never on the public fork until the S* fixes are published): Digest login (auth.cpp) with a
// real MD5. S26: a login must use qop=auth (nc and cnonce in the hash) and be for this request's path
// and this device's realm. S21: logged-in sessions aren't evicted by a flood of new challenges.
// S1: no "user" login without a user password. B105: a right login with an old nonce gets stale=true. Home Assistant's client (httpx DigestAuth: qop=auth,
// uri with the query) keeps working.
#include <unity.h>
#include "host_auth_deps.h"
#include "IotaLog.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "xurl.cpp"
#include "splitstr.cpp"
#include "auth.cpp"
#include "jsonSplit.cpp"
#include "IotaScript.cpp"
#include "iotaInputChannel.cpp"
#define IOTAWATT_LAB  // omit unrelated uploaders (the web shim already defines them)
#include "setConfig.cpp"
#undef IOTAWATT_LAB

// Fail nothrow array allocations of exactly this many bytes.
static size_t hostFailNew = 0;
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  return n == hostFailNew ? nullptr : ::operator new[](n);
}

static String md5(const String& s){ MD5Builder m; m.begin(); m.add(s); m.calculate(); return m.toString(); }

static String challenge(){                                    // a 401 with a new nonce, as a client sees it
  server.reset();
  requestAuth();
  std::string h = server.sentHeaders["WWW-Authenticate"];
  size_t a = h.find("nonce=\"") + 7;
  return String(h.substr(a, 32).c_str());
}

struct Login { const char* user = "admin"; const char* pwd = "secret"; const char* method = "GET";
               const char* uri = "/status?wifi=yes"; const char* path = "/status"; const char* realm = nullptr;
               bool qop = true; int nc = 1; };

static String digestHeader(const String& nonce, const Login& l){   // the Authorization a client would send
  String realm = l.realm ? l.realm : deviceName;
  String h1 = md5(String(l.user) + ":" + realm + ":" + l.pwd);
  String h2 = md5(String(l.method) + ":" + l.uri);
  char nc[9]; snprintf(nc, sizeof nc, "%08x", l.nc);
  String cnonce = "0a4f113b";
  String response = l.qop ? md5(h1 + ":" + nonce + ":" + nc + ":" + cnonce + ":auth:" + h2) : md5(h1 + ":" + nonce + ":" + h2);
  String hdr = String("Digest username=\"") + l.user + "\", realm=\"" + realm + "\", nonce=\"" + nonce + "\", uri=\"" + l.uri +
               "\", response=\"" + response + "\", cnonce=\"" + cnonce + "\", nc=" + nc + (l.qop ? ", qop=auth" : "");
  return hdr;
}

static bool login(const String& nonce, const Login& l, authLevel level = authAdmin){
  String hdr = digestHeader(nonce, l);
  server.reset();
  server._method = strcmp(l.method, "POST") == 0 ? HTTP_POST : HTTP_GET;
  server._uri = l.path;
  server.reqHeaders["Authorization"] = hdr.c_str();
  return auth(level);
}

void setUp(void){
  SD.reset(); hostFlashReset(); authUnavailable = false; authLogged = authLoaded; authSeen = 0;
  while(authSessions){ authSession* s = authSessions; authSessions = s->next; delete s; }
  delete[] adminH1; adminH1 = new uint8_t[16];
  hex2bin(adminH1, calcH1("admin", deviceName, "secret").c_str(), 16);
  delete[] userH1; userH1 = nullptr; authOptions = {};
  delete[] authRealm; authRealm = nullptr;
  realmMissing = nameKnown = false;
}
void tearDown(void){}

// B144: the password file records the device name the hashes were made with (the Digest realm), so the
// boot can keep it when a configuration names another device. A file from an older firmware has no realm
// and still loads.
static void test_password_file_keeps_its_realm(void){
  char* saved = deviceName; deviceName = charstar("house");
  hex2bin(adminH1, calcH1("admin", "house", "secret").c_str(), 16);      // as Setup makes them: this realm
  delete[] userH1; userH1 = new uint8_t[16];
  hex2bin(userH1, calcH1("user", "house", "viewer").c_str(), 16);
  authOptions.mode = ReadMode::Lan;
  TEST_ASSERT_TRUE(authSavePwds());
  String file;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).read(0, file));
  String backup;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).read(1, backup));
  TEST_ASSERT_EQUAL_STRING(file.c_str(),backup.c_str());
  TEST_ASSERT_TRUE(file.startsWith("realm:house\n"));
  auto revision = authRevision;
  authLoadPwds();                                              // frees what it replaces
  TEST_ASSERT_NOT_EQUAL(revision,authRevision); // invalidate any parked /edit decision
  TEST_ASSERT_EQUAL_STRING("house", authRealm);
  TEST_ASSERT_NOT_NULL(adminH1);
  TEST_ASSERT_NOT_NULL(userH1);
  TEST_ASSERT_EQUAL(ReadMode::Lan,authOptions.mode);
  TEST_ASSERT_EQUAL_STRING(calcH1("admin", "house", "secret").c_str(), bin2hex(adminH1, 16).c_str());
  TEST_ASSERT_EQUAL_STRING(calcH1("user", "house", "viewer").c_str(), bin2hex(userH1, 16).c_str());
  delete[] deviceName; deviceName = saved;
}

static void test_password_file_without_realm_still_loads(void){
  std::string old = calcH1("admin", "house", "secret").c_str();          // 32 hex, as before 30Nov2026
  old += calcH1("user", "house", "viewer").c_str();
  old += (char)1;
  { File f = SD.open("/IoTaWatt/auth.txt", FILE_WRITE); f.write((const uint8_t*)old.data(), old.size()); }
  authRealm = charstar("stale");                               // as if a realm were remembered
  authLoadPwds();
  TEST_ASSERT_NULL(authRealm);
  TEST_ASSERT_EQUAL_STRING(calcH1("admin", "house", "secret").c_str(), bin2hex(adminH1, 16).c_str());
  TEST_ASSERT_EQUAL_STRING(calcH1("user", "house", "viewer").c_str(), bin2hex(userH1, 16).c_str());
  TEST_ASSERT_EQUAL(ReadMode::Lan,authOptions.mode);
  SD.remove("/IoTaWatt/auth.txt");
  authLoadPwds();
  TEST_ASSERT_FALSE(auth(authAdmin));
  TEST_ASSERT_NOT_NULL(adminH1);
  TEST_ASSERT_EQUAL_STRING(calcH1("admin", "house", "secret").c_str(), bin2hex(adminH1, 16).c_str());
}

static void test_retry_restores_digest_levels(void){
  userH1 = new uint8_t[16];
  hex2bin(userH1, calcH1("user", deviceName, "reader").c_str(), 16);
  TEST_ASSERT_TRUE(authSavePwds());
  memset(hostMirror,0,sizeof hostMirror); // neither copy readable on first attempt
  FatFile::failNextBoundaryRead = true;
  authLoadPwds();
  server.reset(); server._uri = "/status";
  TEST_ASSERT_FALSE(auth(authUser));
  TEST_ASSERT_FALSE(auth(authAdmin));
  TEST_ASSERT_FALSE(auth(authOpenMetrics));
  TEST_ASSERT_TRUE(auth(authNone));
  TEST_ASSERT_EQUAL_UINT(1, hostServices.size());
  requestAuth();
  TEST_ASSERT_EQUAL(401, server.responses.back().code);
  TEST_ASSERT_EQUAL_STRING("IoTaWatt-Login", server.responses.back().body.c_str());
  TEST_ASSERT_FALSE(server.sentHeaders["WWW-Authenticate"].empty());
  server.reset(); server._uri = "/command"; requestAuth();
  TEST_ASSERT_EQUAL_STRING("IoTaWatt-Login", server.responses.back().body.c_str());
  // Config loaded a different name while the password file was unreadable.
  char* saved = deviceName; deviceName = charstar("restored-config");
  hostMillis += 5000;
  auto service = hostServices.back();
  TEST_ASSERT_EQUAL_UINT(0, service->service(service));
  delete service; hostServices.clear();
  TEST_ASSERT_EQUAL_STRING(saved, deviceName);
  delete[] deviceName; deviceName = saved;
  server.reset();
  TEST_ASSERT_FALSE(auth(authUser));
  TEST_ASSERT_FALSE(auth(authAdmin));
  Login reader; reader.user = "user"; reader.pwd = "reader";
  TEST_ASSERT_TRUE(login(challenge(), reader, authUser));
  TEST_ASSERT_FALSE(auth(authAdmin));
  TEST_ASSERT_TRUE(login(challenge(), Login()));
}

// The way browsers and Home Assistant log in: qop=auth, the request target with its query.
static void test_login_works(void){
  String n = challenge();
  Login l; TEST_ASSERT_TRUE(login(n, l));
  l.nc = 2; l.uri = "/query?select=[time.iso,Oven.watts]&begin=s-30s&end=s&group=30s"; l.path = "/query";
  TEST_ASSERT_TRUE(login(n, l));
  l.nc = 3; l.pwd = "wrong"; TEST_ASSERT_FALSE(login(n, l));
  l.nc = 4; l.pwd = "secret"; l.method = "POST"; l.uri = "/auth"; l.path = "/auth";
  TEST_ASSERT_TRUE(login(n, l));
}

// S26: without qop the hash doesn't cover nc, so a captured response could be replayed with new nc
// values; a response for another path or realm must not be accepted for this one.
static void test_digest_checks(void){
  String n = challenge();
  Login l; l.qop = false;
  TEST_ASSERT_FALSE_MESSAGE(login(n, l), "no qop");
  l = Login(); l.nc = 2; l.uri = "/status?wifi=yes"; l.path = "/command";          // signed for /status
  TEST_ASSERT_FALSE_MESSAGE(login(n, l), "other path");
  l = Login(); l.nc = 3; l.realm = "other-device";
  TEST_ASSERT_FALSE_MESSAGE(login(n, l), "other realm");
  l = Login(); l.nc = 4; TEST_ASSERT_TRUE(login(n, l));
  TEST_ASSERT_FALSE_MESSAGE(login(n, l), "replayed nc");
}

// S27 / S1: with no user password set, a login as "user" is refused; with one, a user login works for
// user-level requests and not for admin ones.
static void test_user_login(void){
  String n = challenge();
  Login l; l.user = "user"; l.pwd = "";
  TEST_ASSERT_FALSE_MESSAGE(login(n, l, authUser), "user without a user password");
  delete[] userH1; userH1 = new uint8_t[16];
  hex2bin(userH1, calcH1("user", deviceName, "reader").c_str(), 16);
  l.pwd = "reader"; l.nc = 2;
  TEST_ASSERT_TRUE(login(n, l, authUser));
  l.nc = 3;
  TEST_ASSERT_FALSE_MESSAGE(login(n, l, authAdmin), "user login for an admin request");
}

// S21: a flood of new challenges (unauthenticated requests) doesn't evict a session in use.
static void test_sessions_survive_a_flood(void){
  String n = challenge();
  Login l; TEST_ASSERT_TRUE(login(n, l));
  hostUTC += 5;
  for(int i = 0; i < 40; i++) challenge();
  l.nc = 2; TEST_ASSERT_TRUE_MESSAGE(login(n, l), "the logged-in session was evicted");
  TEST_ASSERT_TRUE(authCount() <= 8);                             // still bounded (S8)
}

// B105: after a restart (sessions gone) or a request out of order, the browser's saved login has an
// unknown nonce or an old nc. Then the 401 says stale=true, and the browser retries with the new nonce
// without asking for the password again. A wrong password still gets a plain 401 (the browser asks).
static bool lastChallengeStale(){ return server.sentHeaders["WWW-Authenticate"].find("stale=true") != std::string::npos; }

static void test_stale_login_retried_silently(void){
  String n = challenge();
  Login l; TEST_ASSERT_TRUE(login(n, l));
  while(authSessions){ authSession* s = authSessions; authSessions = s->next; delete s; }   // a restart
  l.nc = 2; TEST_ASSERT_FALSE(login(n, l));
  requestAuth();
  TEST_ASSERT_TRUE_MESSAGE(lastChallengeStale(), "restart: a right password with an old nonce must get stale=true");

  n = challenge();
  l = Login();
  for(l.nc = 2; l.nc <= 6; l.nc++) TEST_ASSERT_TRUE(login(n, l));   // the device remembers the last 4 nc
  l.nc = 1; TEST_ASSERT_FALSE(login(n, l));                      // arrived after 5 later ones
  requestAuth();
  TEST_ASSERT_TRUE_MESSAGE(lastChallengeStale(), "an old nc with the right password must get stale=true");

  l = Login(); l.nc = 1; l.pwd = "wrong"; TEST_ASSERT_FALSE(login(challenge(), l));
  requestAuth();
  TEST_ASSERT_FALSE_MESSAGE(lastChallengeStale(), "a wrong password must not get stale=true");
  l = Login(); l.nc = 6; l.pwd = "wrong"; TEST_ASSERT_FALSE(login("0123456789abcdef0123456789abcdef", l));
  requestAuth();
  TEST_ASSERT_FALSE_MESSAGE(lastChallengeStale(), "a wrong password with an unknown nonce must not get stale=true");
  TEST_ASSERT_TRUE(authCount() <= 8);
}

// B105 review: a long device name (config.txt isn't length-checked) still gets a whole header; a stale
// flag from a request that sent no 401 doesn't reach the next one's; a wrong password doesn't use up the
// session's nc values; a user login for an admin page stays a plain 401.
static void test_stale_edge_cases(void){
  char* name = deviceName;
  deviceName = (char*)"a-device-name-of-thirty-chars";
  setUp();                                                       // H1 for the new realm
  String n = challenge();
  Login l; TEST_ASSERT_TRUE(login(n, l));
  l.nc = 1; TEST_ASSERT_FALSE(login(n, l));                      // replayed nc, right password: stale
  requestAuth();
  std::string h = server.sentHeaders["WWW-Authenticate"];
  TEST_ASSERT_TRUE_MESSAGE(h.size() > 11 && h.compare(h.size() - 11, 11, ",stale=true") == 0, h.c_str());
  deviceName = name;
  setUp();

  n = challenge();
  l = Login(); TEST_ASSERT_TRUE(login(n, l));
  l.nc = 1; TEST_ASSERT_FALSE(login(n, l));                      // stale, but the caller sends no 401
  server.reset(); server._uri = "/status";
  TEST_ASSERT_FALSE(auth(authAdmin));                            // the next request has no login at all
  requestAuth();
  TEST_ASSERT_FALSE_MESSAGE(lastChallengeStale(), "stale flag leaked into the next request");

  n = challenge();
  l = Login(); l.nc = 1; l.pwd = "wrong"; TEST_ASSERT_FALSE(login(n, l));
  l.pwd = "secret"; TEST_ASSERT_TRUE_MESSAGE(login(n, l), "a wrong password used up nc=1");

  delete[] userH1; userH1 = new uint8_t[16];
  hex2bin(userH1, calcH1("user", deviceName, "reader").c_str(), 16);
  l = Login(); l.user = "user"; l.pwd = "reader"; l.nc = 1;
  TEST_ASSERT_FALSE(login(challenge(), l, authAdmin));
  requestAuth();
  TEST_ASSERT_FALSE_MESSAGE(lastChallengeStale(), "a user login for an admin page must not get stale=true");
}


// S37: a request's login is verified once and every check of that request reuses the result. A Digest
// login can't be verified twice (the second is a replay of its nc), so the router's check and a handler's
// later one (an upload's, the update page's) used to need their own plumbing to agree.
static void test_login_decided_once_per_request(void){
  String n = challenge();
  Login l; TEST_ASSERT_TRUE(login(n, l));
  TEST_ASSERT_TRUE_MESSAGE(auth(authAdmin), "a second check of the same request failed (verified twice: a replay)");
  TEST_ASSERT_TRUE(auth(authUser));
  server.reset(); server._uri = "/status";                               // the next request, no login
  TEST_ASSERT_FALSE_MESSAGE(auth(authUser), "a login carried over to the next request");
}

// S37: the request hook decides from the peeked header; the router then reuses that decision.
static void test_hook_decision_reused(void){
  String n = challenge();
  Login l;
  String header = digestHeader(n, l);
  server.reset(); server._uri = "/status";                                // the hook runs before the headers are parsed
  authDecide("GET", String("/status"), header, 0);
  TEST_ASSERT_TRUE(authDecided());
  TEST_ASSERT_TRUE_MESSAGE(auth(authAdmin), "the router didn't reuse the hook's decision");
}

// S37: "Unrestricted LAN access" lets callers on the IoTaWatt's own subnet read without a login (the user
// level), never change anything (the admin level). Off the subnet, or with the box unticked, a login is needed.
static void test_lan_access_reads_only(void){
  localIP = 0x0a00a8c0; subnetMask = 0x00ffffff;                          // 192.168.0.10/24 (little-endian)
  authOptions.mode = ReadMode::Lan;
  server.reset(); server._uri = "/status"; server._client.ip = IPAddress(192, 168, 0, 77);
  TEST_ASSERT_TRUE_MESSAGE(auth(authUser), "LAN access: a local read needed a login");
  TEST_ASSERT_FALSE_MESSAGE(auth(authAdmin), "LAN access opened the admin level");
  TEST_ASSERT_TRUE(authLocalRead());
  for(auto action : {"rtcset", "rtcrestore", "sdro", "dnsset", "dnsrestore"}){
    server.reset(); server._uri = "/command"; server.argv["lab"] = action;
    server.reqHeaders["X-IotaWatt-Request"] = "1";
    server._client.ip = IPAddress(192, 168, 0, 77);
    TEST_ASSERT_TRUE(auth(authUser));
    TEST_ASSERT_FALSE(auth(authAdmin));
  }
  Login lab;
  lab.path = "/command"; lab.uri = "/command?lab=sdro&on=1";
  TEST_ASSERT_TRUE(login(challenge(), lab));
  server.reset(); server._uri = "/status"; server._client.ip = IPAddress(192, 168, 5, 77);
  TEST_ASSERT_FALSE_MESSAGE(auth(authUser), "LAN access opened reads to another subnet");
  TEST_ASSERT_TRUE(auth(authOpenMetrics));
  authUnavailable = true;
  TEST_ASSERT_FALSE(auth(authOpenMetrics));
  authUnavailable = false;
  authOptions = {};
  server.reset(); server._uri = "/status"; server._client.ip = IPAddress(192, 168, 0, 77);
  TEST_ASSERT_FALSE(auth(authUser));
  localIP = subnetMask = 0;
}

// Reading without a login must not hide that the admin's nonce ran out: the browser would never be told
// and the admin would be shown as a viewer. Everybody else reads as before.
static void test_open_reading_renews_the_admin(void){
  hex2bin(userH1 = new uint8_t[16], calcH1("user", deviceName, "reader").c_str(), 16);
  localIP = 0x0a00a8c0; subnetMask = 0x00ffffff;
  const String gone("0123456789abcdef0123456789abcdef");
  for(auto mode : {ReadMode::Open, ReadMode::Lan}){
    auto reads = [&](const char* user, const char* pwd){
      Login l; l.user = user; l.pwd = pwd;
      const String header = *user ? digestHeader(gone, l) : String();
      server.reset();
      authDecide("GET", String("/status"), header, 0x4d00a8c0);
      return auth(authUser);
    };
    authOptions.mode = mode;
    TEST_ASSERT_FALSE(reads("admin", "secret"));
    requestAuth();
    TEST_ASSERT_TRUE(lastChallengeStale());
    TEST_ASSERT_TRUE(reads("admin", "wrong"));
    TEST_ASSERT_TRUE(reads("user", "reader"));
    TEST_ASSERT_TRUE(reads("", ""));
    Login l; TEST_ASSERT_TRUE(login(challenge(), l));
  }
  localIP = subnetMask = 0;
}

// S37: no admin password: everything is open, whatever is sent; the admin password is the master switch
// (a user password alone, from a hand-edited file, opens nothing extra and closes nothing).
static void test_no_admin_password_is_open(void){
  delete[] adminH1; adminH1 = nullptr;
  server.reset(); server._uri = "/auth"; server._method = HTTP_POST;
  TEST_ASSERT_TRUE(auth(authAdmin));
  server.reset(); server._uri = "/status"; server.reqHeaders["Authorization"] = "Digest garbage";
  TEST_ASSERT_TRUE(auth(authUser));
}

static void test_password_commit_cuts(){
  const String old = bin2hex(adminH1,16), next = calcH1("admin",deviceName,"changed");
  userH1 = new uint8_t[16]{};
  authOptions.mode = ReadMode::Lan;
  TEST_ASSERT_TRUE(authSavePwds());
  String saved;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).read(0, saved));
  for(int cut = -4; cut <= (int)(saved.length()+2*sizeof(Settings::Header)); ++cut){
    SD.reset();
    hex2bin(adminH1, old.c_str(), 16);
    TEST_ASSERT_TRUE(authSavePwds());
    hex2bin(adminH1, next.c_str(), 16);
    TEST_ASSERT_TRUE(interruptedSave(cut, []{ return authSavePwds(); }));
    server.reset(); authLoadPwds();
    TEST_ASSERT_FALSE(auth(authAdmin));
    TEST_ASSERT_NOT_NULL(adminH1);
    TEST_ASSERT_TRUE(bin2hex(adminH1,16) == old || bin2hex(adminH1,16) == next);
    TEST_ASSERT_NOT_NULL(userH1);
    TEST_ASSERT_EQUAL(ReadMode::Lan,authOptions.mode);
    TEST_ASSERT_FALSE(SD.exists("/iotawatt/auth.txt"));
  }
  hex2bin(adminH1, next.c_str(), 16);
  TEST_ASSERT_TRUE(authSavePwds());
  authLoadPwds();
  TEST_ASSERT_FALSE(auth(authAdmin));
  TEST_ASSERT_EQUAL_STRING(next.c_str(), bin2hex(adminH1,16).c_str());
  delete[] adminH1; adminH1 = nullptr;
  TEST_ASSERT_TRUE(authSavePwds()); // explicit clear, not a lost file
  authLoadPwds(); TEST_ASSERT_TRUE(auth(authAdmin));
}

static void test_missing_or_corrupt_password_denies_admin(){
  server.reset(); authLoadPwds(); TEST_ASSERT_TRUE(auth(authAdmin)); // fresh
  for(bool disabled : {false, true}){
    SD.reset();
    if(disabled) TEST_ASSERT_TRUE(authSavePwds());
    adminH1 = new uint8_t[16]{};
    hostSDSpace = 7; // first allocation or overwrite of the alternate slot
    TEST_ASSERT_FALSE(authSavePwds());
    hostSDSpace = -1;
    authLoadPwds(); TEST_ASSERT_TRUE(auth(authAdmin));
  }
  SD.reset();
  memset(hostMirror,0,sizeof hostMirror);
  hostReadFail = true;
  authLoadPwds(); TEST_ASSERT_FALSE(auth(authAdmin)); // directory unreadable
  hostReadFail = false;
  SD.mkdir("/iotawatt");
  // A record was committed but its flash mirror is damaged. A blank card
  // stays locked until the flash marker is cleared from the serial console.
  authLoadPwds(); TEST_ASSERT_FALSE(auth(authAdmin));
  Serial.input = "auth clear\r\n"; authConsole();
  TEST_ASSERT_FALSE(authUnavailable);
  TEST_ASSERT_TRUE(auth(authAdmin));
  adminH1 = new uint8_t[16]{};
  TEST_ASSERT_TRUE(authSavePwds());
  hostReadFail = true;
  authLoadPwds(); TEST_ASSERT_FALSE(auth(authAdmin));
  hostReadFail = false;
  authLoadPwds(); TEST_ASSERT_FALSE(auth(authAdmin));
  SD.reset(); SD.mkdir("/iotawatt");
  SD.create("/iotawatt/auth.txt")->size = 4;
  authLoadPwds(); TEST_ASSERT_FALSE(auth(authAdmin));
  SD.reset(); authLoadPwds();
  // Flash fallback rechecks a mounted card. A successful manual reload
  // from SD must retire the queued service without undoing that reload.
  TEST_ASSERT_TRUE(authRetrying());
  TEST_ASSERT_TRUE(authSavePwds());
  authLoadPwds();
  TEST_ASSERT_EQUAL(AuthSource::SDCard,authSource);
  TEST_ASSERT_EQUAL_UINT(1, hostServices.size());
  auto service = hostServices.back();
  TEST_ASSERT_EQUAL_UINT(0, service->service(service));
  delete service; hostServices.clear();
}

// The first save commits generation 2 and seeds its twin as generation 1.
// Policy: any damaged slot locks, whichever copy it is.
static void test_damage_to_either_initial_copy_locks(){
  for(const char* path : {"/iotawatt/auth.a", "/iotawatt/auth.b"}){
    SD.reset(); hostFlashReset(); authUnavailable = false;
    TEST_ASSERT_TRUE(authSavePwds());
    Settings::Slots slots(Settings::Auth);
    TEST_ASSERT_EQUAL_INT(0, slots.newest());
    TEST_ASSERT_EQUAL_UINT(1, slots.slot(1).generation);
    memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
    SD.data(path)->writeAt(sizeof(Settings::Header),(const uint8_t*)"!",1);
    server.reset(); authLoadPwds();
    TEST_ASSERT_TRUE(authUnavailable);
    TEST_ASSERT_FALSE(auth(authAdmin));
  }
}

static void test_lost_auth_slot_cannot_revive_password(){
  for(bool truncate : {false,true}){
    SD.reset(); hostFlashReset(); authUnavailable = false;
    if(!adminH1) adminH1 = new uint8_t[16]{};
    TEST_ASSERT_TRUE(authSavePwds());
    adminH1[0] ^= 1;
    TEST_ASSERT_TRUE(authSavePwds());
    memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
    if(truncate) SD.data("/iotawatt/auth.b")->size = 12;
    else TEST_ASSERT_TRUE(SD.remove("/iotawatt/auth.b"));
    authLoadPwds();
    TEST_ASSERT_TRUE(authUnavailable);
    TEST_ASSERT_FALSE(auth(authAdmin));
  }
}

// Neon PR #14 r4: header damage that zeroes, truncates or bit-flips a slot.
// Before the policy these opened admin access or revived an older record.
static void test_auth_header_damage(){
  unsigned cases = 0, failures = 0;
  const String older = calcH1("admin", deviceName, "older"), newest = calcH1("admin", deviceName, "newest");
  const char* A = "/iotawatt/auth.a"; const char* B = "/iotawatt/auth.b";
  uint8_t zeros[512] = {};
  auto zeroFile = [&](const char* path, size_t n){       // n zero bytes, as fsck or a bad card leaves it
    auto f = SD.data(path) ? SD.data(path) : SD.create(path);
    f->pages.clear(); f->size = n;
  };
  for(bool disabledPeer : {true, false}){
    for(int fault=0; fault<8+15*17; ++fault){
      for(bool legacy : {false, true}){
        SD.reset(); hostFlashReset(); authUnavailable = false;
        delete[] adminH1; adminH1 = nullptr;
        if(!disabledPeer){ adminH1 = new uint8_t[16]; hex2bin(adminH1, older.c_str(), 16); }
        TEST_ASSERT_TRUE(authSavePwds());                   // A: generation 2, older
        delete[] adminH1; adminH1 = new uint8_t[16]; hex2bin(adminH1, newest.c_str(), 16);
        TEST_ASSERT_TRUE(authSavePwds());                   // B: generation 3, newest
        memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
        if(legacy){ File f = SD.open(IOTA_AUTH_PATH, FILE_WRITE); f.write(older.c_str()); f.close(); }
        auto a = SD.data(A), b = SD.data(B);
        switch(fault){
          case 0: b->writeAt(0,zeros,16); break;               // #1 newest header zeroed
          case 1: b->writeAt(0,zeros,512); break;              // #1 newest first sector zeroed
          case 2: a->writeAt(0,zeros,16); b->writeAt(0,zeros,16); break;   // #1 both headers zeroed
          case 3: a->size = b->size = 0; break;                // #2b both truncated to 0
          case 4: SD.remove(A); b->size = 0; break;            // #2b A removed, B truncated to 0
          case 5: { uint8_t one = 1; b->writeAt(4,&one,1); break; }   // generation 3 -> 1 (CRC-bad)
          case 6: SD.remove(A); b->writeAt(0,zeros,8); b->size = 8; break;
          case 7: b->size = 0; break;                          // newest truncated to 0, older peer intact
          default: {                                           // #2a 1..15 zero bytes, no valid peer
            int k = fault - 8, n = 1 + k % 15, peer = k / 15;  // peer: 0 absent, 1..15 zero bytes, 16 zeroed full
            zeroFile(B, n);
            if(peer == 0) SD.remove(A);
            else if(peer <= 15) zeroFile(A, peer);
            else a->writeAt(0,zeros,16);
          }
        }
        server.reset(); authLoadPwds();
        bool open = auth(authAdmin);
        bool revived = adminH1 && bin2hex(adminH1,16) == older;
        ++cases;
        if(!authUnavailable || open || revived){
          ++failures;
          if(failures < 10) printf("fault %d disabledPeer=%d legacy=%d: locked=%d open=%d revived=%d\n",
                                   fault, disabledPeer, legacy, authUnavailable, open, revived);
        }
      }
    }
  }
  printf("header damage cases: %u, not locked: %u\n", cases, failures);
  TEST_ASSERT_EQUAL_UINT(0, failures);
}

// Neon PR #14 r5: a wrong-sized slot is damaged whatever its tag, and a short
// unfinished allocation next to a committed record means a lost peer. Both lock.
// A short unfinished allocation without history is completed by the next save.
static void test_wrong_size_slots_lock(){
  const String older = calcH1("admin", deviceName, "older");
  const uint8_t tag[4] = {0xb6, 0x57, 0x41, 0x32};
  unsigned cases = 0, failures = 0;
  for(int peer = 0; peer < 3; ++peer) for(int fault = 0; fault < 4; ++fault){
    SD.reset(); hostFlashReset(); authUnavailable = false; authLogged = authLoaded; authSeen = 0;
    delete[] adminH1; adminH1 = nullptr;
    if(peer == 1){ adminH1 = new uint8_t[16]; hex2bin(adminH1, older.c_str(), 16); }
    if(peer < 2) TEST_ASSERT_TRUE(authSavePwds());       // A: generation 2 ("disabled" or older), B: its twin
    else SD.mkdir("/iotawatt");                          // no history, no marker
    memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
    auto b = SD.data("/iotawatt/auth.b") ? SD.data("/iotawatt/auth.b") : SD.create("/iotawatt/auth.b");
    b->pages.clear();
    b->writeAt(0, tag, 4);
    switch(fault){
      case 0: b->size = 1041; break;                     // oversized staging
      case 1: b->size = 2048; break;
      case 2: if(peer == 2) continue; b->size = 1; break;   // allocation cut inside the tag
      case 3: if(peer == 2) continue; b->writeAt(16, (const uint8_t*)"realm:x", 7); b->size = 512; break;   // truncated staging
    }
    server.reset(); authLoadPwds();
    bool open = auth(authAdmin), revived = adminH1 && bin2hex(adminH1,16) == older;
    ++cases;
    if(!authUnavailable || open || revived){
      ++failures;
      printf("wrong size: peer %d fault %d: locked=%d open=%d revived=%d\n", peer, fault, authUnavailable, open, revived);
    }
    if(fault < 2) TEST_ASSERT_FALSE(authSavePwds());     // damaged: recovery is the README procedure
  }
  printf("wrong-size slot cases: %u, not locked: %u\n", cases, failures);
  TEST_ASSERT_EQUAL_UINT(0, failures);
  for(unsigned n : {1u, 3u, 8u, 16u, 700u}) for(bool zero : {false, true}){
    SD.reset(); hostFlashReset(); authUnavailable = false; authLogged = authLoaded; authSeen = 0;
    SD.mkdir("/iotawatt");
    auto a = SD.create("/iotawatt/auth.a");
    if(!zero) a->writeAt(0, tag, MIN(n, 4u));
    a->size = n;
    server.reset(); authLoadPwds();
    TEST_ASSERT_TRUE(auth(authAdmin));                    // unfinished first allocation: still a new unit
    delete[] adminH1; adminH1 = new uint8_t[16]; hex2bin(adminH1, older.c_str(), 16);
    TEST_ASSERT_TRUE(authSavePwds());
    delete[] adminH1; adminH1 = nullptr;
    server.reset(); authLoadPwds();
    TEST_ASSERT_FALSE(authUnavailable);
    TEST_ASSERT_NOT_NULL(adminH1);
    TEST_ASSERT_EQUAL_STRING(older.c_str(), bin2hex(adminH1,16).c_str());
  }
}

static void test_short_auth_keeps_history(){
  delete[] adminH1; adminH1 = nullptr;
  TEST_ASSERT_TRUE(authSavePwds()); // older generation explicitly disabled
  adminH1 = new uint8_t[16]{};
  TEST_ASSERT_TRUE(authSavePwds());
  memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
  auto newest = SD.data("/iotawatt/auth.b");
  newest->size = sizeof(Settings::Header) + 1;
  authLoadPwds();
  TEST_ASSERT_TRUE(authUnavailable);
  TEST_ASSERT_FALSE(auth(authAdmin));
  // The peer guard alone is insufficient if neither file is full-sized.
  SD.remove("/iotawatt/auth.a");
  for(unsigned n : {17u, 16u, 4u, 1u}){
    newest->size = n;
    authLoadPwds();
    TEST_ASSERT_TRUE(authUnavailable);
    TEST_ASSERT_FALSE(auth(authAdmin));
  }
}

static void test_interrupted_first_allocation_is_not_history(){
  hostSDSpace = 256;
  TEST_ASSERT_FALSE(authSavePwds());
  hostSDSpace = -1;
  authLoadPwds();
  TEST_ASSERT_TRUE(auth(authAdmin));
  adminH1 = new uint8_t[16]{};
  TEST_ASSERT_TRUE(authSavePwds());
  authLoadPwds();
  TEST_ASSERT_FALSE(authUnavailable);
  TEST_ASSERT_FALSE(auth(authAdmin));
}

static void corruptPasswords(bool migrated, bool both){
  SD.mkdir("/iotawatt");
  if(migrated){
    String old = bin2hex(adminH1,16);
    File f = SD.open(IOTA_AUTH_PATH, FILE_WRITE);
    f.write(old.c_str()); f.close();
    authLoadPwds();
  }
  TEST_ASSERT_TRUE(authSavePwds());
  adminH1[0] ^= 1;
  TEST_ASSERT_TRUE(authSavePwds());
  memset(hostMirror,0,sizeof hostMirror); // exercise the last-resort lock
  int latest = Settings::Slots(Settings::Auth).newest();
  for(int i : {0,1}) if(both || i == latest){
    auto file = SD.data(i ? "/iotawatt/auth.b" : "/iotawatt/auth.a");
    file->writeAt(sizeof(Settings::Header), (const uint8_t*)"!", 1);
  }
  server.reset(); hostLog.clear(); authLoadPwds();
  TEST_ASSERT_TRUE(authUnavailable);
  TEST_ASSERT_NULL(adminH1);
  TEST_ASSERT_FALSE(auth(authAdmin));
  TEST_ASSERT_EQUAL_INT(1, hostLog.size());
}
static void test_corrupt_pair_locks(){ corruptPasswords(false,true); }
static void test_corrupt_pair_ignores_legacy(){ corruptPasswords(true,true); }
static void test_corrupt_newest_cannot_revive_password(){ corruptPasswords(false,false); }

static size_t authMallocCount = 0;
static bool authCountMalloc = false;
extern "C" void __sanitizer_malloc_hook(const volatile void*, size_t){
  if(authCountMalloc) ++authMallocCount;
}

static void test_bin2hex_hex2bin_stack(void){
  uint8_t src[48];
  for(size_t i = 0; i < sizeof src; ++i) src[i] = uint8_t(i * 5 + 3);
  for(size_t n : {size_t(0), size_t(1), size_t(16), size_t(32), size_t(48)}){
    char stackHex[97];
    bin2hex(src, n, stackHex);
    String wrapped = bin2hex(src, n);
    TEST_ASSERT_EQUAL_UINT32(n * 2, strlen(stackHex));
    TEST_ASSERT_EQUAL_STRING(stackHex, wrapped.c_str());
    uint8_t decoded[48] = {};
    hex2bin(decoded, stackHex, n);
    if(n) TEST_ASSERT_EQUAL_UINT8_ARRAY(src, decoded, n);
  }
  uint8_t upper[4] = {};
  hex2bin(upper, "DEADBEEF", 4);
  const uint8_t expect[4] = {0xde, 0xad, 0xbe, 0xef};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, upper, 4);
  // Non-hex characters must not trigger signed-shift UB.
  uint8_t bad[2] = {0xff, 0xff};
  hex2bin(bad, "zzG!", 2);
  const uint8_t expectBad[2] = {0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expectBad, bad, 2);
}

static void test_auth_decide_zero_alloc_and_rfc2617_edges(void){
  String n = challenge();
  Login l;
  l.uri = "/query?select=[time.iso,Main.watts]&begin=d&end=s&group=all";
  l.path = "/query";
  l.nc = 1;
  String realm(deviceName);
  String h1 = md5(String("admin:") + realm + ":secret");
  String h2 = md5(String("GET:") + l.uri);
  char nc[9]; snprintf(nc, sizeof nc, "%08x", l.nc);
  String cnonce = "0a4f113b";
  String resp = md5(h1 + ":" + n + ":" + nc + ":" + cnonce + ":auth:" + h2);

  // cnonce before nonce + quoted qop="auth" + commas/= inside uri
  String hdr = String("Digest cnonce=\"") + cnonce + "\", username=\"admin\", realm=\"" + realm +
               "\", uri=\"" + l.uri + "\", qop=\"auth\", nc=" + nc +
               ", nonce=\"" + n + "\", response=\"" + resp + "\"";
  String path(l.path);

  server.reset();
  authMallocCount = 0;
  authCountMalloc = true;
  authDecide("GET", path, hdr, 0);
  authCountMalloc = false;
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, authMallocCount, "authDecide allocated heap memory");
  TEST_ASSERT_TRUE(auth(authAdmin));

  // Unclosed quote must fail cleanly with zero allocations.
  String broken = String("Digest username=\"admin\", realm=\"") + realm + "\", nonce=\"" + n +
                  "\", uri=\"/query, response=\"" + resp + "\", cnonce=\"" + cnonce + "\", nc=00000002, qop=auth";
  server.reset();
  authMallocCount = 0;
  authCountMalloc = true;
  authDecide("GET", path, broken, 0);
  authCountMalloc = false;
  TEST_ASSERT_EQUAL_UINT32(0, authMallocCount);
  TEST_ASSERT_FALSE(auth(authAdmin));

  // Uppercase response hex rejected (matches legacy lowercase md5.toString() compare).
  String upperResp = md5(h1 + ":" + n + ":00000002:" + cnonce + ":auth:" + h2);
  upperResp.toUpperCase();
  String hdrUpper = String("Digest username=\"admin\", realm=\"") + realm + "\", nonce=\"" + n +
                    "\", uri=\"" + l.uri + "\", response=\"" + upperResp + "\", cnonce=\"" + cnonce +
                    "\", nc=00000002, qop=auth";
  server.reset();
  authDecide("GET", path, hdrUpper, 0);
  TEST_ASSERT_FALSE(auth(authAdmin));
}

static void test_modes_with_and_without_card(){
  char* saved = deviceName;
  deviceName = charstar("meter");
  localIP = IPAddress(192,168,0,10); subnetMask = 0x00ffffff;
  for(auto mode : {ReadMode::Login,ReadMode::Lan,ReadMode::Open}) for(int accounts : {0,1,2}){
    SD.reset(); hostFlashReset();
    delete[] adminH1; adminH1 = accounts ? new uint8_t[16] : nullptr;
    delete[] userH1; userH1 = accounts == 2 ? new uint8_t[16] : nullptr;
    if(adminH1) hex2bin(adminH1,calcH1("admin",deviceName,"secret").c_str(),16);
    if(userH1) hex2bin(userH1,calcH1("user",deviceName,"viewer").c_str(),16);
    authOptions.mode = mode;
    TEST_ASSERT_TRUE(authSavePwds());
    unsigned writes = hostFlashWrites, erases = hostFlashErases;
    for(bool card : {true,false}){
      hasSD = card;
      if(!card && accounts){ delete[] deviceName; deviceName = charstar("default"); }
      if(card) authLoadPwds(); else authNoCard();
      TEST_ASSERT_EQUAL(card ? AuthSource::SDCard : AuthSource::Flash,authSource);
      TEST_ASSERT_EQUAL(mode,authOptions.mode);
      for(int subnet : {0,5}){
        authDecide("GET","/status","",IPAddress(192,168,subnet,77));
        TEST_ASSERT_EQUAL(!accounts || mode == ReadMode::Open || (!subnet && mode == ReadMode::Lan),auth(authUser));
        TEST_ASSERT_EQUAL(!accounts,auth(authAdmin));
      }
      if(accounts){
        TEST_ASSERT_EQUAL_STRING("meter",deviceName);
        TEST_ASSERT_TRUE(login(challenge(),Login()));
        if(userH1){
          Login viewer; viewer.user = "user"; viewer.pwd = "viewer";
          TEST_ASSERT_TRUE(login(challenge(),viewer,authUser));
          TEST_ASSERT_FALSE(auth(authAdmin));
        }
      }
      if(!card) TEST_ASSERT_FALSE(authSavePwds());
    }
    TEST_ASSERT_EQUAL(writes,hostFlashWrites);
    TEST_ASSERT_EQUAL(erases,hostFlashErases);
    hasSD = true;
  }
  delete[] deviceName; deviceName = saved;
  localIP = subnetMask = 0;
}

// Boot the actual pair in Setup order. The browser uses the challenged realm,
// not the name from the fixture, to form its Digest response.
static void bootPasswords(bool card = true){
  delete[] deviceName; deviceName = charstar("IotaWatt");
  authSeen = 0; authLogged = authLoaded;
  hasSD = card;
  if(card) authLoadPwds(); else authNoCard();
  hasSD = true;
}

static void signIn(Login who = Login(), authLevel level = authAdmin){
  server.reset(); TEST_ASSERT_FALSE(auth(level));
  String nonce = challenge();
  const auto& h = server.sentHeaders["WWW-Authenticate"];
  size_t start = h.find("realm=\"") + 7;
  std::string realm = h.substr(start,h.find('"',start)-start);
  who.realm = realm.c_str();
  TEST_ASSERT_TRUE_MESSAGE(login(nonce,who,level),realm.c_str());
}

static void put(const char* path, const String& data){
  auto f = SD.create(path);
  f->writeAt(0,(const uint8_t*)data.c_str(),data.length()); f->size = data.length();
}

static void test_stock_digest_upgrade(){
  const char* name = "House #2, West";
  String hashes = calcH1("admin",name,"secret") + calcH1("user",name,"viewer");
  String config = R"({"device":{"name":"House #2, West"},"inputs":[]})";
  put(IOTA_AUTH_PATH,hashes); put(IOTA_CONFIG_PATH,config);
  bootPasswords(); TEST_ASSERT_TRUE(loadConfig(true));
  signIn(); signIn({"user","viewer"},authUser);
  TEST_ASSERT_EQUAL_STRING(hashes.c_str(),SD.open(IOTA_AUTH_PATH).readString().c_str());
  TEST_ASSERT_EQUAL_STRING(config.c_str(),SD.open(IOTA_CONFIG_PATH).readString().c_str());
  auto gen = AuthMirror::Pair().generation();
  bootPasswords(false); signIn(); signIn({"user","viewer"},authUser);
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(R"({"device":{"name":"restore"}})"));
  bootPasswords(); TEST_ASSERT_TRUE(loadConfig()); signIn();
  TEST_ASSERT_EQUAL_UINT(gen,AuthMirror::Pair().generation());
}

static void test_repair_realm_after_interruption(){
  put(IOTA_AUTH_PATH,calcH1("admin","house","secret"));
  put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
  bootPasswords(); // old Steadfast: both slots and flash, still without a realm
  SD.remove(IOTA_AUTH_PATH);
  auto gen = AuthMirror::Pair().generation();
  TEST_ASSERT_TRUE(gen);
  hostFlashCut = 0;
  bool cut = false;
  try { loadConfig(); } catch(const PowerCut&) { cut = true; }
  hostFlashCut = -1;
  bootPasswords();
  SdMedia::blocked = true;
  bool ok = loadConfig();
  SdMedia::blocked = false;
  TEST_ASSERT_TRUE(ok); signIn();
  TEST_ASSERT_EQUAL_UINT(gen,AuthMirror::Pair().generation());
  TEST_ASSERT_TRUE(cut);
  TEST_ASSERT_FALSE(hostServices.empty());
  auto retry = hostServices.back();
  hostFlashFailWrite = AuthMirror::B + sizeof(Settings::Header);
  hostMillis += 5000;
  auto delay = retry->service(retry);
  hostFlashFailWrite = 0;
  TEST_ASSERT_TRUE(delay); signIn();  // failed flash stage, login still works
  hostMillis += 30000;
  TEST_ASSERT_EQUAL_UINT(0,retry->service(retry));
  delete retry; hostServices.pop_back();
  TEST_ASSERT_GREATER_THAN_UINT(gen,AuthMirror::Pair().generation());
  bootPasswords(false); signIn();
}

static void test_missing_or_unsafe_realm_is_not_saved(){
  put(IOTA_AUTH_PATH,calcH1("admin","house","secret"));
  bootPasswords();
  auto gen = AuthMirror::Pair().generation();
  for(auto config : {"{", "{}", R"({"device":{"name":"bad\nname"}})", R"({"device":{"name":""}})",
                      R"({"device":{"name":"bad\u0000name"}})", R"({"device":{"name":"bad\"name"}})",
                      R"({"device":{"name":"fifty-bytes-would-cut-off-the-end-of-the-challenge"}})"}){
    put(IOTA_CONFIG_PATH,config);
    if(activate(Legacy,false,false)) authNameLoaded(configName.release(),true);
    TEST_ASSERT_EQUAL_STRING("IotaWatt",deviceName);
    TEST_ASSERT_EQUAL_UINT(gen,AuthMirror::Pair().generation());
  }
  put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
  TEST_ASSERT_TRUE(loadConfig()); signIn();
}

// The newest credential record on the card, to see whether a name was saved.
static String record(){
  Settings::Slots slots(Settings::Auth);
  String text;
  TEST_ASSERT_TRUE(slots.read(slots.newest(),text));
  return text;
}

static void runRetries(int visits = 3){
  while(visits-- && !hostServices.empty()){
    auto service = hostServices.back();
    hostMillis += 300000;
    if(service->service(service)) continue;
    hostServices.pop_back(); delete service;
  }
}

// An older config copy may name this session's login, never the record: a copy
// from before a rename would refuse the password for good. Restoring the right
// config must still work, also after a restart on the copy.
static void test_fallback_name_is_not_saved(){
  const String hash = calcH1("admin","house","secret");
  const String bad = R"({"device":{"name":"house"},"inputs":[{"cal":oops}]})";
  for(int source : {int(Older),int(Flash),1,0}) for(bool right : {true,false}){
    SD.reset(); hostFlashReset(); hostSpiffs.clear(); hostLog.clear();
    put(IOTA_AUTH_PATH,hash);
    String copy = String(R"({"device":{"name":")") + (right ? "house" : "older") + "\"}}";
    if(source < 0) put(IOTA_CONFIG_PATH,"{");
    if(source == Older) put(IOTA_CONFIG_OLD_PATH,copy);
    if(source == Flash) hostSpiffs[IOTA_CONFIG_PATH] = copy.c_str();
    if(source >= 0){             // 1: the newest slot isn't valid JSON, 0: it's damaged
      TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(copy));
      TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(bad));
      int newest = Settings::Slots(Settings::Config).newest();
      if(!source) SD.data(newest ? "/iotawatt/config.b" : "/iotawatt/config.a")
                    ->writeAt(sizeof(Settings::Header),(const uint8_t*)"!",1);
    }
    for(int boot : {0,1}){
      (void)boot;
      bootPasswords(); TEST_ASSERT_TRUE(loadConfig());
      publishConfigFallback(false);
      TEST_ASSERT_EQUAL_STRING(right ? "house" : "older",deviceName);
      if(right) signIn();
      runRetries();
      TEST_ASSERT_EQUAL_STRING(hash.c_str(),record().c_str());
    }
    bool noted = false;
    for(auto& line : hostLog) noted |= line.find("from a fallback config") != std::string::npos;
    TEST_ASSERT_TRUE(noted);
    String good = R"({"device":{"name":"house"}})";
    if(source < 0) put(IOTA_CONFIG_PATH,good);
    else if(source) TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(good));
    else continue;
    bootPasswords(); TEST_ASSERT_TRUE(loadConfig()); signIn();
    TEST_ASSERT_TRUE(record().startsWith("realm:house\n"));
  }
  hostSpiffs.clear();
}

// A live save while the record has no name keeps the name in use.
static void test_live_config_does_not_name_the_record(){
  const String hash = calcH1("admin","IotaWatt","secret");
  put(IOTA_AUTH_PATH,hash); put(IOTA_CONFIG_PATH,"{}");
  bootPasswords(); TEST_ASSERT_TRUE(loadConfig()); signIn();
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(R"({"device":{"name":"other"}})"));
  TEST_ASSERT_TRUE(updateConfig()); runRetries();
  signIn();
  TEST_ASSERT_EQUAL_STRING(hash.c_str(),record().c_str());
}

// The record can't be read at boot, or on a same-card remount before the name
// was saved. The retry that reads it must still save the name.
static void test_name_saved_after_a_read_error(){
  for(bool remount : {false,true}){
    SD.reset(); hostFlashReset(); hostServices.clear();
    TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(calcH1("admin","house","secret")));
    put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
    if(remount){
      bootPasswords();
      SdMedia::blocked = true; bool ok = loadConfig(); SdMedia::blocked = false;
      TEST_ASSERT_TRUE(ok); signIn();
      memset(hostMirror,0,sizeof hostMirror);
      SdMedia::attached = true; SdMedia::stage = SdMedia::Credentials;
      FatFile::failNextBoundaryRead = true;
      authRetryAfterMount(true);
      SdMedia::stage = SdMedia::Idle; SdMedia::attached = false;
      TEST_ASSERT_TRUE(authUnavailable);
    } else {
      FatFile::failNextBoundaryRead = true;
      bootPasswords();
      TEST_ASSERT_TRUE(authUnavailable);
      TEST_ASSERT_TRUE(loadConfig());
    }
    runRetries(); signIn();
    TEST_ASSERT_TRUE(hostServices.empty());
    TEST_ASSERT_TRUE(record().startsWith("realm:house\n"));
    bootPasswords(false); signIn();
  }
}

// A password change reached the card but reported an error while the name was
// still waiting to be saved. The owner can try again at once. Without that, the
// repair takes over the newer record and never writes the old password over it.
// If the pair can't be used or read, the login that works stays.
static void test_newer_record_beats_the_repair(){
  enum { Again, Repair, Damaged };
  for(int then : {Again,Repair,Damaged}){
    SD.reset(); hostFlashReset();
    put(IOTA_AUTH_PATH,calcH1("admin","house","secret"));
    put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
    bootPasswords();
    SdMedia::blocked = true; bool ok = loadConfig(); SdMedia::blocked = false;
    TEST_ASSERT_TRUE(ok); signIn();
    const String old = bin2hex(adminH1,16), changed = calcH1("admin","house","changed");
    hex2bin(adminH1,changed.c_str(),16);
    failSyncAt = 3;                                  // the last sync, after the commit byte
    TEST_ASSERT_FALSE(authSavePwds());
    TEST_ASSERT_EQUAL_INT(-1,failSyncAt);
    TEST_ASSERT_TRUE(record().endsWith(changed));
    if(then == Again) TEST_ASSERT_TRUE(authSavePwds());
    else hex2bin(adminH1,old.c_str(),16);            // as the request handler does
    if(then == Damaged){
      int newest = Settings::Slots(Settings::Auth).newest();
      SD.data(newest ? "/iotawatt/auth.a" : "/iotawatt/auth.b")->writeAt(20,(const uint8_t*)"!",1);
      runRetries(); signIn();
      continue;
    }
    if(then == Repair){
      int newest = Settings::Slots(Settings::Auth).newest();
      auto file = SD.data(newest ? "/iotawatt/auth.b" : "/iotawatt/auth.a");
      file->reads = 0; file->failRead = 3;           // found, then unreadable
      runRetries(1);
      TEST_ASSERT_GREATER_OR_EQUAL(3,file->reads);
      file->failRead = 0;
      signIn();
    }
    runRetries();
    TEST_ASSERT_TRUE(hostServices.empty());
    Login l; l.pwd = "changed"; signIn(l);
    TEST_ASSERT_TRUE(record().endsWith(changed));
    bootPasswords(false); signIn(l);
  }
}

// Another meter's card brings its own record. The name waiting for the previous
// card must not be saved over it, even if the new card has no usable config.
static void test_replacement_card_is_not_given_the_old_name(){
  put(IOTA_AUTH_PATH,calcH1("admin","house","secret"));
  put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
  bootPasswords();
  SdMedia::blocked = true; bool ok = loadConfig(); SdMedia::blocked = false;
  TEST_ASSERT_TRUE(ok); signIn();
  SD.reset(); hostSpiffs.clear();
  const String barn = calcH1("admin","barn","secret");
  for(int i : {0,1}){ (void)i; TEST_ASSERT_TRUE(Settings::Slots(Settings::Auth).save(barn)); }
  SdMedia::attached = false; SdMedia::stage = SdMedia::Credentials;
  authRetryAfterMount(true);
  SdMedia::stage = SdMedia::Configure; ok = loadConfig();
  SdMedia::stage = SdMedia::Idle;
  TEST_ASSERT_FALSE(ok);
  runRetries();
  TEST_ASSERT_EQUAL_STRING(barn.c_str(),record().c_str());
  put(IOTA_CONFIG_PATH,R"({"device":{"name":"barn"}})");
  bootPasswords(); TEST_ASSERT_TRUE(loadConfig()); signIn();
  TEST_ASSERT_TRUE(record().startsWith("realm:barn\n"));
}

// Another meter's stock card: the flash passwords win over its auth.txt, so its
// name must not be saved with them. The meter's own card still signs in.
static void test_stock_card_does_not_name_the_flash_record(){
  auto stock = [](const char* name){
    SD.reset();
    put(IOTA_AUTH_PATH,calcH1("admin",name,"secret"));
    put(IOTA_CONFIG_PATH,String(R"({"device":{"name":")") + name + "\"}}");
  };
  stock("house"); bootPasswords();                   // flash copy without a name
  auto own = SD.data("/iotawatt/auth.a"), twin = SD.data("/iotawatt/auth.b");
  auto gen = AuthMirror::Pair().generation();
  stock("barn"); bootPasswords(); TEST_ASSERT_TRUE(loadConfig());
  runRetries();
  TEST_ASSERT_EQUAL_UINT(gen,AuthMirror::Pair().generation());
  stock("house");
  *SD.create("/iotawatt/auth.a") = *own; *SD.create("/iotawatt/auth.b") = *twin;
  bootPasswords(); TEST_ASSERT_TRUE(loadConfig()); signIn();
  TEST_ASSERT_TRUE(record().startsWith("realm:house\n"));
  runRetries();
}

// No memory for the name is a failed load, not a login under the default name.
static void test_no_memory_for_the_name(){
  put(IOTA_AUTH_PATH,calcH1("admin","house","secret"));
  put(IOTA_CONFIG_PATH,R"({"device":{"name":"house"}})");
  bootPasswords();
  hostFailNew = sizeof "house";
  bool ok = loadConfig();
  hostFailNew = 0;
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_TRUE(loadConfig()); signIn();
}

int main(int, char**){
  deviceName = charstar("IotaWatt");
  integrations = new ScriptSet();
  hostUTC = 1795600000;
  UNITY_BEGIN();
  RUN_TEST(test_bin2hex_hex2bin_stack);
  RUN_TEST(test_auth_decide_zero_alloc_and_rfc2617_edges);
  RUN_TEST(test_password_file_keeps_its_realm);
  RUN_TEST(test_password_file_without_realm_still_loads);
  RUN_TEST(test_login_works);
  RUN_TEST(test_retry_restores_digest_levels);
  RUN_TEST(test_digest_checks);
  RUN_TEST(test_user_login);
  RUN_TEST(test_sessions_survive_a_flood);
  RUN_TEST(test_stale_login_retried_silently);
  RUN_TEST(test_stale_edge_cases);
  RUN_TEST(test_login_decided_once_per_request);
  RUN_TEST(test_hook_decision_reused);
  RUN_TEST(test_lan_access_reads_only);
  RUN_TEST(test_modes_with_and_without_card);
  RUN_TEST(test_open_reading_renews_the_admin);
  RUN_TEST(test_no_admin_password_is_open);
  RUN_TEST(test_password_commit_cuts);
  RUN_TEST(test_damage_to_either_initial_copy_locks);
  RUN_TEST(test_lost_auth_slot_cannot_revive_password);
  RUN_TEST(test_auth_header_damage);
  RUN_TEST(test_wrong_size_slots_lock);
  RUN_TEST(test_short_auth_keeps_history);
  RUN_TEST(test_interrupted_first_allocation_is_not_history);
  RUN_TEST(test_corrupt_pair_locks);
  RUN_TEST(test_corrupt_pair_ignores_legacy);
  RUN_TEST(test_corrupt_newest_cannot_revive_password);
  RUN_TEST(test_missing_or_corrupt_password_denies_admin);
  RUN_TEST(test_stock_digest_upgrade);
  RUN_TEST(test_repair_realm_after_interruption);
  RUN_TEST(test_missing_or_unsafe_realm_is_not_saved);
  RUN_TEST(test_fallback_name_is_not_saved);
  RUN_TEST(test_live_config_does_not_name_the_record);
  RUN_TEST(test_name_saved_after_a_read_error);
  RUN_TEST(test_newer_record_beats_the_repair);
  RUN_TEST(test_replacement_card_is_not_given_the_old_name);
  RUN_TEST(test_stock_card_does_not_name_the_flash_record);
  RUN_TEST(test_no_memory_for_the_name);
  return UNITY_END();
}
