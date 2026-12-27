// Real OTA handlers; only the board, transport and crypto primitives are shimmed.
#include <unity.h>
#define IOTAWATT_HOST_WEB
#include "host_web_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "jsonSplit.cpp"                       // JsonSummary: the config+1 upload reads the device name
#include "xurl.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "CSVquery.cpp"
#include "webGuard.cpp"
#include "webServer.cpp"
#include "webui.cpp"

        // auth() as auth.cpp decides it (S37): "Unrestricted LAN access" opens reads only; the admin level
        // needs the admin login. (auth.cpp decides once per request; test_auth covers that.)
static bool hostLoggedIn = true;
bool auth(authLevel level){
  if(localAccess && level == authUser) return true;
  return hostLoggedIn;
}

static uint8_t adminHash[16];

void setUp(void){
  server.reset(); hostLog.clear(); SD.reset(); ESP.restarts = 0;
  Boot::begin(Boot::PowerOn,"before"); webGuard = {};
  webUpdateBegin(); hostCopy.clear(); hostBegins = flashDelay = 0; corruptFlash = false;
  adminH1 = adminHash; hostLoggedIn = true; localAccess = false;
}
void tearDown(void){ adminH1 = nullptr; }

static std::string release(const char* version){                // legacy bytes for transport-only tests
  return std::string("IotaWatt") + version + std::string(200, 'x');
}

        // One POST /update/upload as the core runs it: START, WRITE chunks, END (or ABORTED), then the
        // done handler. file = nullptr: a request without a file part (only the done handler runs).

static int hostRequestNumber = 0;                // each request gets its own Authorization
static void upload(const std::string* file, bool header = true, const char* older = nullptr, bool abort = false){
  server.reset();
  server.reqHeaders["Authorization"] = "Digest nc=" + std::to_string(++hostRequestNumber);   // each request its own
  server._uri = "/update/upload"; server._method = HTTP_POST;
  if(header) server.reqHeaders["X-IotaWatt-Update"] = "1";
  if(older) server.argv["older"] = older;
  if(file){
    HTTPUpload& u = server.upload();
    u.status = UPLOAD_FILE_START; handleUpdateUpload();
    if(server.client().stopped){                   // refused and closed: the library's next read usually
      u.status = UPLOAD_FILE_ABORTED; handleUpdateUpload();   // fails and it reports the abort (a fully
                                                   // buffered small one may reach the done handler: harmless)
      return;
    }
    for(size_t at = 0; at < file->size(); at += sizeof u.buf){
      u.currentSize = std::min(sizeof u.buf, file->size() - at);
      memcpy(u.buf, file->data() + at, u.currentSize);
      u.status = UPLOAD_FILE_WRITE; handleUpdateUpload();
      if(server.client().stopped){ u.status = UPLOAD_FILE_ABORTED; handleUpdateUpload(); return; }
    }
    u.status = abort ? UPLOAD_FILE_ABORTED : UPLOAD_FILE_END; handleUpdateUpload();
  }
  handleUpdateUploadDone();
}
static int lastCode(){ TEST_ASSERT_FALSE(server.responses.empty()); return server.responses.back().code; }

static void test_policy_routes(){
  server.reset(); server._uri = "/update/mode"; server._method = HTTP_POST;
  server.argv["mode"] = "unsigned";
  server.reqHeaders["X-IotaWatt-Update"] = "1";
  handleRequest();
  TEST_ASSERT_EQUAL_INT(200, lastCode());
}
static void test_signed_default(){
  handleStatus();
  TEST_ASSERT_NOT_NULL(strstr(server.content.c_str(), "\"update_mode\":\"signed\""));
}
static void test_legacy_removed(){
  server.reset(); server._uri = "/update/key"; server._method = HTTP_POST;
  server.reqHeaders["X-IotaWatt-Update"] = "1";
  handleRequest();
  TEST_ASSERT_NOT_EQUAL(200, lastCode());
}
// B143: the message log says when logging paused and for how long, so a gap in the data is explained.
static void test_upload_logs_the_pause(void){
  std::string r = release("02_09_d9");
  server.reset();
  server.reqHeaders["Authorization"] = "Digest nc=" + std::to_string(++hostRequestNumber);
  server.reqHeaders["X-IotaWatt-Update"] = "1";
  HTTPUpload& u = server.upload();
  u.status = UPLOAD_FILE_START; handleUpdateUpload();
  hostMillis += 42000;                                     // 42 s of transfer
  u.currentSize = r.size(); memcpy(u.buf, r.data(), r.size());
  u.status = UPLOAD_FILE_WRITE; handleUpdateUpload();
  u.status = UPLOAD_FILE_END; handleUpdateUpload();
  bool paused = false, received = false;
  for(auto& l : hostLog){
    if(l.find("logging pauses until it is installed") != std::string::npos) paused = true;
    if(l.find("upload received in 42 seconds") != std::string::npos) received = true;
  }
  TEST_ASSERT_TRUE_MESSAGE(paused, "the upload's start was not logged");
  TEST_ASSERT_TRUE_MESSAGE(received, "the upload's duration was not logged");
}

// B147: logging is paused while a release arrives, so the datalog watchdog (300 s since the last entry)
// restarted the device in the middle of a slow one (268 s on 1 Dec 2026). An authorized upload holds it off
// with every chunk it receives; one whose login was refused doesn't.
static void test_upload_holds_off_the_watchdog(void){
  std::string r = release("02_09_d9") + std::string(3 * 2048, 'y');   // several chunks
  hostWDTFeeds.clear();
  upload(&r);
  TEST_ASSERT_TRUE_MESSAGE(hostWDTFeeds.size() >= 4, "an authorized upload didn't hold the watchdog off per chunk");
  hostWDTFeeds.clear();
  hostLoggedIn = false;
  upload(&r);
  hostLoggedIn = true;
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)hostWDTFeeds.size(), "an upload with a refused login held the watchdog off");
}

// S11: no admin password means any page a browser on the network opens could post here.
static void test_upload_needs_admin_password(void){
  adminH1 = nullptr;
  std::string r = release("02_09_d9");
  upload(&r);
  TEST_ASSERT_EQUAL_INT(423, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
}

// S11: "local access without a password" doesn't count for updates; a real login is needed.
static void test_upload_ignores_local_access(void){
  hostLoggedIn = false; localAccess = true;
  std::string r = release("02_09_d9");
  upload(&r);
  TEST_ASSERT_EQUAL_INT(401, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
}

// S37: a refused upload is answered once, at its start, and its connection closed so the body isn't read
// (no sampling or logging meanwhile). Nothing is stored.
static void test_refused_upload_closed_at_start(void){
  hostLoggedIn = false;
  std::string r = release("02_09_d9") + std::string(4 * 2048, 'z');
  upload(&r);
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_EQUAL_INT(401, lastCode());
  TEST_ASSERT_TRUE_MESSAGE(server.client().stopped, "the connection stayed open: the body would still be read");
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  hostLoggedIn = true;
}

// S11: a cross-site form can't add the header; without it nothing is installed.
static void test_upload_needs_header(void){
  std::string r = release("02_09_d9");
  upload(&r, false);
  TEST_ASSERT_EQUAL_INT(428, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
}

// S13: an authorised upload that never reached the done handler must not authorise the next request.
static void test_stale_authorisation_not_reused(void){
  std::string r = release("02_09_d9");
  server.reset(); server.reqHeaders["X-IotaWatt-Update"] = "1";
  server.reqHeaders["Authorization"] = "Digest nc=" + std::to_string(++hostRequestNumber);
  HTTPUpload& u = server.upload();
  u.status = UPLOAD_FILE_START; handleUpdateUpload();
  u.currentSize = r.size(); memcpy(u.buf, r.data(), r.size());
  u.status = UPLOAD_FILE_WRITE; handleUpdateUpload();
  u.status = UPLOAD_FILE_END; handleUpdateUpload();             // the core then skipped the done handler
  hostLoggedIn = false;
  upload(nullptr);                                               // someone else, no file part, no login
  TEST_ASSERT_EQUAL_INT(401, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  hostLoggedIn = true;
  upload(nullptr);                                               // logged in, but no file in this request
  TEST_ASSERT_EQUAL_INT(400, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
}

static void test_aborted_upload_not_installed(void){
  std::string r = release("02_09_d9");
  upload(&r, true, nullptr, true);
  TEST_ASSERT_EQUAL_INT(400, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
}

// S16: an upload larger than a release can be, or one the card can't hold, isn't stored or installed.
static void test_upload_limits(void){
  std::string big = release("02_09_d9") + std::string(2000000, 'y');
  upload(&big);
  TEST_ASSERT_EQUAL_INT(413, lastCode());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
  std::string r = release("02_09_d9");
        // No room: it was received to the end all the same, with logging paused and the watchdog held off.
  hostSDSpace = 100;
  hostWDTFeeds.clear();
  upload(&r);
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_EQUAL_INT(413, lastCode());
  TEST_ASSERT_TRUE_MESSAGE(server.client().stopped, "the rest of the image would still be received");
  TEST_ASSERT_EQUAL_INT(0, (int)hostWDTFeeds.size());
  TEST_ASSERT_EQUAL_INT(0, hostBegins);
  upload(&r);                                                    // and the next upload is fine
  TEST_ASSERT_EQUAL_INT(400, lastCode());
}

// Synthesize only the board image. OpenSSL generates fresh keys and real
// PKCS#1 v1.5/SHA-256 signatures in a private scratch directory per run.
static std::string readFixture(const char* file){
  std::ifstream input(file,std::ios::binary);
  return {std::istreambuf_iterator<char>(input),{}};
}
static std::string image(uint32_t epoch=IOTAWATT_BUILD_UTC){
  std::string raw(8192,0);
  raw[0] = raw[4096] = (char)0xe9;
  raw[2] = 2;
  if(epoch) raw.replace(4216,8,"IWT1BID!"); // straddle a flash read boundary
  memcpy(&raw[4224],&epoch,4);
  raw.replace(4228,8,"abc123de");
  uint32_t crc = ~0u, length = raw.size();
  for(unsigned char c: raw){
    for(unsigned bit=128; bit; bit>>=1){
      bool high = crc >> 31;
      crc <<= 1;
      if(high != bool(c&bit)) crc ^= 0x04c11db7u;
    }
  }
  memcpy(&raw[0x1010],&length,4);
  memcpy(&raw[0x1014],&crc,4);
  return raw;
}
static std::string sign(const std::string& raw,bool owner=false){
  std::ofstream("payload",std::ios::binary) << raw;
  if(system(owner ? "openssl dgst -sha256 -sign owner -out signature payload" :
                    "openssl dgst -sha256 -sign release -out signature payload")) abort();
  return raw + readFixture("signature") + std::string("\0\1\0\0",4);
}
static int post(std::string route,std::map<std::string,std::string> args,bool header=true){
  server.reset(); webGuard = {};
  server._uri = "/update/"+route; server._method = HTTP_POST; server.argv = args;
  if(header) server.reqHeaders["X-IotaWatt-Update"] = "1";
  handleRequest();
  return server.responses.empty() ? -1 : server.responses.back().code;
}
static std::string statusBody(){
  server.reset(); handleStatus(); return server.content;
}
static void noCopy(){
  TEST_ASSERT_TRUE(hostCopy.empty());
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  TEST_ASSERT_EQUAL(Boot::None,Boot::ledger.intent);
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
}
static void test_signed_install_receipt(){
  auto raw = image(), signedImage = sign(raw);
  upload(&signedImage);
  TEST_ASSERT_EQUAL_INT(200,lastCode());
  TEST_ASSERT_TRUE(hostCopy == raw);
  Boot::begin(Boot::Software,"abc123de");
  OTA::Intent record;
  TEST_ASSERT_TRUE(Boot::updateIntent(Boot::previous,record));
  TEST_ASSERT_EQUAL(OTA::Intent::Signed,record.mode);
  TEST_ASSERT_EQUAL(OTA::Intent::Upload,record.source);
  TEST_ASSERT_EQUAL_STRING("abc123de",record.build);
  auto fp = bin2hex(record.fingerprint,32).str();
  TEST_ASSERT_TRUE(readFixture("fp").find(fp)!=std::string::npos);
  TEST_ASSERT_NOT_NULL(strstr(hostLog.back().c_str(),("source=upload mode=signed key="+fp+" build=1700000000:abc123de").c_str()));
  RTC_USER_MEM[64] ^= 1;
  TEST_ASSERT_FALSE(Boot::updateIntent(Boot::previous,record));
}
static void test_status_never_reads_trust_slots(){
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","pinned"},{"pem",readFixture("owner.pem")},{"also_release","yes"}}));
  SD.opens = 0;
  server.reset(); server.argv = {{"inputs","yes"},{"outputs","yes"}};
  handleStatus();
  TEST_ASSERT_EQUAL(0,SD.opens);
  TEST_ASSERT_NULL(strstr(server.content.c_str(),"update_"));
  for(auto arg : {"","update","stats"}){
    server.reset(); if(*arg) server.argv[arg] = "yes";
    handleStatus();
    auto& body = server.content;
    TEST_ASSERT_NOT_NULL(strstr(body.c_str(),"\"update_mode\":\"pinned\""));
    TEST_ASSERT_NOT_NULL(strstr(body.c_str(),"\"update_also_release\":true"));
    TEST_ASSERT_NOT_NULL(strstr(body.c_str(),"update_pin"));
  }
  TEST_ASSERT_EQUAL(0,SD.opens);
}
static void test_mount_cleans_only_unique_staging(){
  SD.mkdir("download");
  auto f = SD.open("/download/upload.tmp",FILE_WRITE); f.write("partial"); f.close();
  SD.renameAcrossSectors("/download/upload.tmp","/download/other.bin",1);
  webUpdateBegin();
  TEST_ASSERT_TRUE(SD.exists("/download/upload.tmp"));
  TEST_ASSERT_TRUE(SD.exists("/download/other.bin"));
  SD.remove("/download/other.bin"); // fixture: clear the simulated alias
  webUpdateBegin();
  TEST_ASSERT_FALSE(SD.exists("/download/upload.tmp"));
}
static void test_flash_mode_preflight(){
  auto bad = image(); bad[0] = bad[2] = 0;
  for(auto data : {sign(bad),std::string(32,'x')}){
    upload(&data);
    TEST_ASSERT_EQUAL(400,lastCode()); noCopy();
    TEST_ASSERT_NULL(strstr(server.responses.back().body.c_str(),"flash mode"));
  }
  auto wrong = image(); wrong[2] = 0;
  auto data = sign(wrong);
  upload(&data);
  TEST_ASSERT_EQUAL(400,lastCode()); noCopy();
  TEST_ASSERT_EQUAL(0,hostBegins);
  TEST_ASSERT_NOT_NULL(strstr(server.responses.back().body.c_str(),"image flash mode 0, device 2; build with dio"));
}
static void test_untrusted_never_queues_copy(){
  auto raw=image(), good=sign(raw), damaged=good, badSig=good;
  damaged[5000] ^= 1;
  badSig[raw.size()+3] ^= 1;
  for(auto& bad : {raw, sign(raw,true), good.substr(0,good.size()-1), raw.substr(0,4500), damaged, badSig}){
    upload(&bad);
    TEST_ASSERT_EQUAL(400,lastCode()); noCopy();
  }
  ESP.freeHeap = 6000;
  upload(&good);
  ESP.freeHeap = 40000;
  TEST_ASSERT_EQUAL(503,lastCode()); noCopy();
  corruptFlash = true;
  upload(&good); noCopy();
}
static void test_pinned_trust_and_fallback(){
  auto pem = readFixture("owner.pem"), rel=sign(image()), own=sign(image(),true);
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","pinned"},{"pem",pem}}));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/trust.a") && SD.exists("/iotawatt/trust.b"));
  TEST_ASSERT_NOT_NULL(strstr(statusBody().c_str(),"update_pin"));
  TEST_ASSERT_EQUAL(400,post("mode",{{"mode","pinned"},{"pem","invalid"}}));
  upload(&rel); noCopy();
  upload(&own); TEST_ASSERT_EQUAL(200,lastCode());
  Boot::begin(Boot::Software,"abc123de"); hostCopy.clear();
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","pinned"},{"pem",pem},{"also_release","yes"}}));
  upload(&rel); TEST_ASSERT_EQUAL(200,lastCode());
  TEST_ASSERT_NOT_NULL(strstr(hostLog.back().c_str(),"mode=pinned"));
}
static void test_policy_admission(){
  for(auto route : {"mode","sd"}){
    adminH1 = nullptr;
    TEST_ASSERT_EQUAL(423,post(route,{{"mode","unsigned"}}));
    adminH1 = adminHash; hostLoggedIn = false; localAccess = true;
    TEST_ASSERT_EQUAL(401,post(route,{{"mode","unsigned"}}));
    hostLoggedIn = true;
    TEST_ASSERT_EQUAL(428,post(route,{{"mode","unsigned"}},false));
  }
  TEST_ASSERT_EQUAL_UINT64(0,OTA::summary.unsignedUntil);
}
static void test_window_and_confirmation(){
  auto raw=image();
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","pinned"},{"pem",readFixture("owner.pem")}}));
  hostMillis = UINT32_MAX-123;
  TEST_ASSERT_EQUAL(409,post("mode",{{"mode","unsigned"},{"persistent","yes"},{"confirm","unsigned"}}));
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"}}));
  hostMillis += 899999;
  TEST_ASSERT_NOT_NULL(strstr(statusBody().c_str(),"update_window"));
  flashDelay = 1; upload(&raw); noCopy(); // expired during flash
  TEST_ASSERT_NOT_NULL(strstr(statusBody().c_str(),"pinned"));
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"}}));
  TEST_ASSERT_EQUAL(409,post("mode",{{"mode","unsigned"},{"persistent","yes"}}));
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"},{"persistent","yes"},{"confirm","unsigned"}}));
  hostMillis += 900000;
  TEST_ASSERT_NOT_NULL(strstr(statusBody().c_str(),"\"update_persistent_unsigned\":true"));
  upload(&raw); TEST_ASSERT_EQUAL(200,lastCode());
  TEST_ASSERT_NOT_NULL(strstr(hostLog.back().c_str(),"mode=unsigned key=unsigned"));
}
static void test_lost_peer_locks_instead_of_restoring_unsigned(){
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"}}));
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"},{"persistent","yes"},{"confirm","unsigned"}}));
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","signed"}}));
  TEST_ASSERT_TRUE(SD.remove("/iotawatt/trust.b"));
  auto raw=image(); upload(&raw); noCopy();
  TEST_ASSERT_EQUAL(503,lastCode()); // fresh read invalidates the cached status immediately
  TEST_ASSERT_NOT_NULL(strstr(statusBody().c_str(),"locked"));
}
static void test_unsigned_unstamped_needs_override(){
  auto raw = image(0);
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"}}));
  upload(&raw); TEST_ASSERT_EQUAL(409,lastCode()); noCopy();
  upload(&raw,true,"yes"); TEST_ASSERT_EQUAL(200,lastCode());
  TEST_ASSERT_TRUE(hostCopy == raw);
}
static void test_sd_downgrade(){
  auto old=sign(image(IOTAWATT_BUILD_UTC-1));
  File f=SD.open("/old.bin",FILE_WRITE); f.write(old.data(),old.size()); f.close();
  TEST_ASSERT_EQUAL(409,post("sd",{{"path","/old.BIN"}})); noCopy();
  TEST_ASSERT_EQUAL(200,post("sd",{{"path","/old.bin"},{"older","yes"}}));
  TEST_ASSERT_TRUE(SD.exists("/old.bin"));
  TEST_ASSERT_NOT_NULL(strstr(hostLog.back().c_str(),"source=sd"));
}
#ifdef IOTA_CORE_TEST
// The pinned core method reads staged flash and issues the only copy
// command. Use the actual elf2bin image, including its non-trailer tail.
static void test_core_end_bare_window(){
  auto raw = readFixture(CORE_IMAGE);
  TEST_ASSERT_TRUE(raw.size()>4096);
  TEST_ASSERT_EQUAL(200,post("mode",{{"mode","unsigned"}}));
  upload(&raw,true,"yes"); // SOURCE_DATE_EPOCH can predate the host's test clock
  TEST_ASSERT_EQUAL(200,lastCode());
  TEST_ASSERT_TRUE(hostCopy == raw);
  TEST_ASSERT_EQUAL(1,ESP.restarts);
}
static void test_core_end_signed_sources(){
  namespace fs = std::filesystem;
  fs::copy_file(CORE_IMAGE,"firmware.bin");
  fs::copy_file(CORE_SIGNER,"sign_release.py");
  TEST_ASSERT_EQUAL(0,system("python3 -B sign_release.py --bin firmware.bin --key release"));
  auto raw=readFixture("firmware.bin"), good=readFixture("firmware.signed.bin");
  TEST_ASSERT_EQUAL(raw.size()+260,good.size());
  auto altered=good, badSig=good, wrongMode=good;
  altered[raw.size()/2] ^= 1;
  badSig[raw.size()+1] ^= 1;
  wrongMode[2] = 0;
  for(bool sd : {false,true}){
    for(const auto* data : {&wrongMode,&altered,&badSig,&good}){
      setUp();
      if(sd){
        auto file=SD.open("/image.bin",FILE_WRITE);
        TEST_ASSERT_EQUAL(data->size(),file.write(data->data(),data->size()));
        file.close();
        post("sd",{{"path","/image.BIN"},{"older","yes"}});
        TEST_ASSERT_TRUE(SD.exists("/image.bin"));
      } else upload(data,true,"yes");
      if(data!=&good){
        TEST_ASSERT_EQUAL(400,lastCode()); noCopy();
        if(data==&wrongMode){
          TEST_ASSERT_EQUAL(0,hostBegins);
          TEST_ASSERT_NOT_NULL(strstr(server.responses.back().body.c_str(),"image flash mode 0, device 2; build with dio"));
        }
      } else {
        TEST_ASSERT_EQUAL(200,lastCode());
        TEST_ASSERT_TRUE(hostCopy==raw);
        TEST_ASSERT_EQUAL(1,ESP.restarts);
      }
    }
  }
}
#endif
int main(int, char**){
  namespace fs = std::filesystem;
#ifndef IOTA_CORE_TEST
  const char* required = getenv("IOTA_CORE_TEST");
  if(required && !strcmp(required,"1")) abort(); // never report a modeled run as CI coverage
#endif
  auto cwd = fs::current_path();
  auto temp = (fs::temp_directory_path()/"iotatest.XXXXXX").string();
  if(!mkdtemp(temp.data())) return 1;
  fs::current_path(temp);
  if(system("openssl genrsa -out release 2048 && openssl genrsa -out owner 2048 && "
            "openssl pkey -in release -pubout -out release.pem && openssl pkey -in owner -pubout -out owner.pem && "
            "openssl pkey -in release -pubout -outform DER | openssl dgst -sha256 >fp")) return 1;
  auto pem = readFixture("release.pem");
  if(pem.size() >= sizeof releasePublicKey) return 1;
  memcpy(releasePublicKey,pem.c_str(),pem.size()+1);
  UNITY_BEGIN();
#ifdef IOTA_CORE_TEST
  RUN_TEST(test_core_end_bare_window);
  RUN_TEST(test_core_end_signed_sources);
#endif
  RUN_TEST(test_signed_install_receipt);
  RUN_TEST(test_status_never_reads_trust_slots);
  RUN_TEST(test_mount_cleans_only_unique_staging);
  RUN_TEST(test_flash_mode_preflight);
  RUN_TEST(test_untrusted_never_queues_copy);
  RUN_TEST(test_pinned_trust_and_fallback);
  RUN_TEST(test_policy_admission);
  RUN_TEST(test_window_and_confirmation);
  RUN_TEST(test_lost_peer_locks_instead_of_restoring_unsigned);
  RUN_TEST(test_unsigned_unstamped_needs_override);
  RUN_TEST(test_sd_downgrade);
  RUN_TEST(test_upload_logs_the_pause);
  RUN_TEST(test_upload_holds_off_the_watchdog);
  RUN_TEST(test_upload_needs_admin_password);
  RUN_TEST(test_upload_ignores_local_access);
  RUN_TEST(test_refused_upload_closed_at_start);
  RUN_TEST(test_upload_needs_header);
  RUN_TEST(test_stale_authorisation_not_reused);
  RUN_TEST(test_aborted_upload_not_installed);
  RUN_TEST(test_upload_limits);
  RUN_TEST(test_policy_routes);
  RUN_TEST(test_signed_default);
  RUN_TEST(test_legacy_removed);
  fs::current_path(cwd); fs::remove_all(temp);
  return UNITY_END();
}
