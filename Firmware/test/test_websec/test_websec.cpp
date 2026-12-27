// PRIVATE (never on the public fork until the S* fixes are published): web server access checks.
// S20: SD paths SdFat would rewrite (trailing dot or space, "//", "." and ".." components) are refused
// before any check; the /iotawatt directory can't be deleted. S25: /esp_spiffs/ needs a login. S28: state
// changes from another site (Sec-Fetch-Site) are refused; read-only requests (Home Assistant's) aren't.
// S29: no GET /update. S30: uploads to the ESP filesystem need the same confirmation.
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

        // auth() as auth.cpp decides it for these tests: logged in at the given level or not.
static bool hostUserOK = true, hostAdminOK = true;
bool auth(authLevel level){ return level == authAdmin ? hostAdminOK : hostUserOK; }

static void put(const char* p, const char* s){ auto f = SD.create(p); f->writeAt(0, (const uint8_t*)s, strlen(s)); f->size = strlen(s); }
static int lastCode(){ TEST_ASSERT_FALSE(server.responses.empty()); return server.responses.back().code; }
static bool leaked(const char* secret){
  if(server._client.written.find(secret) != std::string::npos) return true;
  for(auto& r : server.responses) if(r.body.find(secret) != std::string::npos) return true;
  return false;
}

void setUp(void){
  server.reset(); hostLog.clear(); SD.reset(); hostSpiffs.clear(); hostUserOK = hostAdminOK = true;
  put("/iotawatt/auth.txt", "SECRET-AUTH"); put("/config.txt", "{\"SECRET\":1}");
  put("/iotawatt/iotalog.log", "LOG"); put("/index.htm", "<html>");
}
void tearDown(void){}

static void test_sd_path_safe(void){
  for(const char* ok : {"/", "/index.htm", "/iotawatt/", "/iotawatt/iotamsgs.txt", "/graphs/a b.txt", "/esp_spiffs/x.txt"})
    TEST_ASSERT_TRUE_MESSAGE(sdPathSafe(ok), ok);
  for(const char* bad : {"", "index.htm", "/CONFIG~1.PRE", "/iotawatt/AUTHTX~1.TMP", "//iotawatt/auth.txt", "/iotawatt//auth.txt", "/iotawatt/auth.txt.",
                         "/iotawatt/auth.txt ", "/iotawatt./auth.txt", "/./config.txt", "/../config.txt",
                         "/a/..", "/config.txt.", "/a\\b", "/...", "/x. /y"})
    TEST_ASSERT_FALSE_MESSAGE(sdPathSafe(bad), bad);
  TEST_ASSERT_FALSE(sdPathSafe(nullptr));
}

// S20: aliases of the auth file and the config aren't served (403 before; here 400), even to admin.
static void test_aliases_not_served(void){
  for(const char* alias : {"/iotawatt/auth.txt.", "//iotawatt/auth.txt", "/iotawatt/auth.txt ", "/iotawatt//auth.txt"}){
    server.reset(); server._uri = alias;
    loadFromSdCard(String(alias));
    TEST_ASSERT_FALSE_MESSAGE(leaked("SECRET-AUTH"), alias);
    TEST_ASSERT_EQUAL_INT_MESSAGE(400, lastCode(), alias);
  }
  hostAdminOK = false;                                  // a user-level login and a config alias
  for(const char* alias : {"/config.txt.", "/CONFIG.TXT.", "//config.txt"}){
    server.reset(); server._uri = alias;
    loadFromSdCard(String(alias));
    TEST_ASSERT_FALSE_MESSAGE(leaked("SECRET"), alias);
  }
}

// S20: protected files can't be deleted through an alias; the /iotawatt directory can't be deleted.
static void test_delete_protection(void){
  for(const char* p : {"/config.txt.", "/iotawatt/auth.txt.", "//iotawatt/iotalog.log", "/iotawatt", "/IoTaWatt/", "/iotawatt/"}){
    server.reset(); server._method = HTTP_DELETE; server.argv["path"] = p;
    handleDelete();
    TEST_ASSERT_TRUE_MESSAGE(lastCode() == 400 || lastCode() == 423, p);
  }
  TEST_ASSERT_TRUE(SD.exists("/config.txt"));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/auth.txt"));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotalog.log"));
}

// The card, too: a name that could not be copied is no reason to skip the protection or to take a neighbour.
static void test_delete_without_memory(void){
  bool all = false;
  for(int n = 0; !all; ++n){                          // until nothing is left to refuse
    all = true;
    SD.mkdir("/backup/2026");
    put("/iotawatt/histlog.log", "LOG"); put("/backup/2026/file.txt", "a"); put("/backup/2026file.txt", "b");
    for(const char* p : {"/iotawatt/histlog.log", "/backup/2026"}){
      server.reset(); server._method = HTTP_DELETE; server.argv["path"] = p;
      String::failBuild = n;
      handleDelete();
      all = all && String::failBuild >= 0;
      String::failBuild = -1;
    }
    TEST_ASSERT_TRUE_MESSAGE(SD.exists("/iotawatt/histlog.log"), "a protected log was deleted");
    TEST_ASSERT_TRUE_MESSAGE(SD.exists("/backup/2026file.txt"), "a neighbour was deleted");
  }
  TEST_ASSERT_FALSE(SD.exists("/backup/2026"));
}

// S20: an upload named like the config with a trailing dot doesn't overwrite it.
static void test_upload_alias(void){
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  HTTPUpload& u = server.upload();
  u.filename = "/config.txt."; u.status = UPLOAD_FILE_START; handleFileUpload();
  memcpy(u.buf, "{\"evil\":1}", 10); u.currentSize = 10; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  auto d = SD.data("/config.txt"); std::string c(d->size, 0); d->readAt(0, (uint8_t*)c.data(), d->size);
  TEST_ASSERT_EQUAL_STRING("{\"SECRET\":1}", c.c_str());
}

// S25: files on the ESP's own filesystem (the burden file: settings) were served before any login; they
// are control plane now: admin.
static void test_spiffs_needs_login(void){
  hostUserOK = true; hostAdminOK = false;
  server.reset(); server._uri = "/esp_spiffs/burden.txt";
  loadFromSdCard(String("/esp_spiffs/burden.txt"));
  TEST_ASSERT_FALSE(leaked("BURDEN"));
  TEST_ASSERT_EQUAL_INT(401, lastCode());
  hostAdminOK = true;                                   // admin: on to the file (the stand-in has none)
  server.reset(); server._uri = "/esp_spiffs/burden.txt";
  loadFromSdCard(String("/esp_spiffs/burden.txt"));
  TEST_ASSERT_EQUAL_INT(404, lastCode());
}

// S27 regression tests for the first fixes.
// S2: an upload to the ESP filesystem is authenticated at its start, and that covers only that upload:
// chunks of a refused upload, and chunks without a START, write nothing.
static void test_spiffs_upload_authenticated(void){
  hostSpiffsWrites = 0; hostAdminOK = false;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
  HTTPUpload& u = server.upload();
  u.filename = "/esp_spiffs/x.txt"; u.status = UPLOAD_FILE_START; handleFileUpload();
  memcpy(u.buf, "evil", 4); u.currentSize = 4; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  TEST_ASSERT_EQUAL_INT(0, hostSpiffsWrites);
  u.status = UPLOAD_FILE_WRITE; handleFileUpload();             // a stray chunk, no START
  TEST_ASSERT_EQUAL_INT(0, hostSpiffsWrites);
  hostAdminOK = true;
  u.status = UPLOAD_FILE_START; handleFileUpload();
  u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  TEST_ASSERT_EQUAL_INT(2, hostSpiffsWrites);                     // created, then the chunk
}

// S30: an upload to the ESP filesystem from another site is refused at its start, like one to the SD.
static void test_spiffs_upload_needs_confirmation(void){
  hostSpiffsWrites = 0;
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST; server.reqHeaders["Sec-Fetch-Site"] = "cross-site";
  HTTPUpload& u = server.upload();
  u.filename = "/esp_spiffs/burden.txt"; u.status = UPLOAD_FILE_START; handleFileUpload();
  memcpy(u.buf, "evil", 4); u.currentSize = 4; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, hostSpiffsWrites, "a cross-site upload wrote to the ESP filesystem");
  TEST_ASSERT_EQUAL_INT(428, lastCode());
}

// S3: the SD card ignores case, and so do the access checks: /CONFIG.TXT isn't served to a user login,
// the auth file isn't served at all, the config and logs can't be deleted in another case.
static void test_case_insensitive_checks(void){
  hostAdminOK = false;
  for(const char* p : {"/CONFIG.TXT", "/Config.txt"}){
    server.reset(); server._uri = p; loadFromSdCard(String(p));
    TEST_ASSERT_FALSE_MESSAGE(leaked("SECRET"), p);
  }
  hostAdminOK = true;
  server.reset(); server._uri = "/IOTAWATT/AUTH.TXT"; loadFromSdCard(String("/IOTAWATT/AUTH.TXT"));
  TEST_ASSERT_FALSE(leaked("SECRET-AUTH"));
  for(const char* p : {"/CONFIG.TXT", "/IoTaWatt/IotaLog.log"}){
    server.reset(); server._method = HTTP_DELETE; server.argv["path"] = p; handleDelete();
    TEST_ASSERT_EQUAL_INT_MESSAGE(423, lastCode(), p);
  }
  TEST_ASSERT_TRUE(SD.exists("/config.txt"));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotalog.log"));
}

// S28: changes requested by a browser from another site are refused; the pages, scripts and typed URLs work.
// confirm: false = sent by a browser from another site (Sec-Fetch-Site: cross-site), true = from the
// IoTaWatt's own page (it adds X-IotaWatt-Request).
static const HostResponse& call(HTTPMethod m, const char* uri, std::initializer_list<std::pair<const char*, std::string>> a,
                                bool confirm, const char* fetchSite = "cross-site"){
  server.reset(); server._method = m; server._uri = uri;
  for(auto& kv : a) server.argv[kv.first] = kv.second;
  if(confirm){ server.reqHeaders["X-IotaWatt-Request"] = "1"; server.reqHeaders["Sec-Fetch-Site"] = "same-origin"; }
  else if(fetchSite) server.reqHeaders["Sec-Fetch-Site"] = fetchSite;
  webGuard = WebGuard();
  handleRequest();
  TEST_ASSERT_FALSE(server.responses.empty());
  return server.responses.back();
}

// #183: POST /api/v1/remove is DELETE /edit under another name: the same login, path rules and answers.
static void test_remove_by_post(void){
  struct { HTTPMethod m; const char* uri; } forms[] = {{HTTP_DELETE, "/edit"}, {HTTP_POST, "/api/v1/remove"}};
  const char* kept[] = {"/config.txt", "/iotawatt/auth.txt", "/iotawatt/iotalog.log"};
  struct { const char* path; int code; const char* body; } cases[] = {
    {"/user/a.txt", 200, ""}, {"/user", 200, ""}, {"/user/none.txt", 400, "BAD PATH\r\n"}, {"/", 400, "BAD PATH\r\n"},
    {"", 400, "BAD PATH\r\n"}, {"/config.txt.", 400, "BAD PATH\r\n"}, {"//iotawatt/iotalog.log", 400, "BAD PATH\r\n"},
    {"/user/../config.txt", 400, "BAD PATH\r\n"}, {"/CONFIG.TXT", 423, "Restricted File\r\n"},
    {"/iotawatt/auth.txt", 423, "Restricted File\r\n"}, {"/IoTaWatt/IotaLog.log", 423, "Restricted File\r\n"},
    {"/iotawatt", 423, "Restricted File\r\n"},
  };
  for(auto& f : forms){
    for(auto& c : cases){
      setUp(); SD.mkdir("iotawatt"); SD.mkdir("user"); put("/user/a.txt", "A");
      const auto& r = call(f.m, f.uri, {{"path", c.path}}, true);
      TEST_ASSERT_EQUAL_INT_MESSAGE(c.code, r.code, c.path);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(c.body, r.body.c_str(), c.path);
      TEST_ASSERT_EQUAL_INT_MESSAGE(c.code != 200, SD.exists("/user/a.txt"), c.path);
      for(auto k : kept) TEST_ASSERT_TRUE_MESSAGE(SD.exists(k), k);
    }
    setUp();
    TEST_ASSERT_EQUAL_INT(f.m == HTTP_POST ? 400 : 500, call(f.m, f.uri, {}, true).code);   // no path at all
    for(bool viewer : {false, true}){
      setUp(); put("/a.txt", "A"); hostAdminOK = false; hostUserOK = viewer;
      TEST_ASSERT_EQUAL_INT(401, call(f.m, f.uri, {{"path", "/a.txt"}}, true).code);
      TEST_ASSERT_TRUE(SD.exists("/a.txt"));
    }
  }
  // Another site can send a POST without asking first, not a DELETE. Nothing used this address before,
  // so it needs our header whatever Origin, Referer or Sec-Fetch-Site say, or don't.
  setUp(); put("/a.txt", "A"); put("/b.txt", "B");
  for(const char* from : {"", "http://m", "http://evil.example", "null"}){
    server.reset(); server._method = HTTP_POST; server._uri = "/api/v1/remove"; server.argv["path"] = "/a.txt";
    server.reqHeaders["Host"] = "m";
    if(*from) server.reqHeaders["Origin"] = from;
    webGuard = WebGuard(); handleRequest();
    TEST_ASSERT_EQUAL_INT_MESSAGE(428, lastCode(), from);
    TEST_ASSERT_TRUE(SD.exists("/a.txt"));
  }
  // Only path= names the file, wherever it stands. "a" sorts and arrives before it.
  TEST_ASSERT_EQUAL_INT(400, call(HTTP_POST, "/api/v1/remove", {{"a", "/a.txt"}}, true).code);
  TEST_ASSERT_EQUAL_INT(400, call(HTTP_POST, "/api/v1/remove", {{"plain", "/a.txt"}}, true).code);
  TEST_ASSERT_EQUAL_INT(200, call(HTTP_POST, "/api/v1/remove", {{"a", "/a.txt"}, {"path", "/b.txt"}}, true).code);
  TEST_ASSERT_TRUE(SD.exists("/a.txt") && !SD.exists("/b.txt"));
  // No other method deletes. A route the firmware doesn't have, which is what older firmware sees: 404.
  put("/a.txt", "A");
  for(HTTPMethod m : {HTTP_GET, HTTP_HEAD, HTTP_PUT, HTTP_DELETE})
    TEST_ASSERT_EQUAL_INT(404, call(m, "/api/v1/remove", {{"path", "/a.txt"}}, true).code);
  TEST_ASSERT_EQUAL_INT(404, call(HTTP_POST, "/api/v1/removed", {{"path", "/a.txt"}}, true).code);
  TEST_ASSERT_TRUE(SD.exists("/a.txt"));
}

static void test_no_lab_dns_commands(){
  for(auto action : {"dnsset", "dnsrestore"}){
    const auto& r = !strcmp(action,"dnsset")
      ? call(HTTP_GET, "/command", {{"lab",action},{"ip","192.0.2.53"}}, true)
      : call(HTTP_GET, "/command", {{"lab",action}}, true);
    TEST_ASSERT_EQUAL(400,r.code);
    TEST_ASSERT_EQUAL_STRING("Unrecognized request",r.body.c_str());
  }
}

static void test_changes_need_confirmation(void){
  ESP.restarts = 0;
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_GET, "/command", {{"restart", "yes"}}, false).code);
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  call(HTTP_GET, "/command", {{"restart", "yes"}}, true);
  TEST_ASSERT_EQUAL_INT(1, ESP.restarts);
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_GET, "/command", {{"deletelog", "both"}}, false).code);
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotalog.log"));
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_GET, "/command", {{"disconnect", "yes"}}, false).code);
  hostSavedPwds = 0;
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_POST, "/auth", {{"newadmin", "x"}}, false).code);
  TEST_ASSERT_EQUAL_INT(0, hostSavedPwds);
  hostWifiSwitches.clear();
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_POST, "/wifi", {{"ssid", "Evil"}, {"psk", "longenough"}}, false).code);
  TEST_ASSERT_EQUAL_INT(0, (int)hostWifiSwitches.size());               // another site can't move it to its network
}

// Unchanged: a script or curl (no Sec-Fetch-Site), a URL typed into the address bar ("none"), and a
// same-origin request without the header (an older copy of a page) still change things.
static void test_scripts_and_typed_urls_unchanged(void){
  Boot::begin(Boot::PowerOn, "test");
  ESP.restarts = 0;
  call(HTTP_GET, "/command", {{"restart", "yes"}}, false, nullptr);         // curl
  Boot::begin(Boot::Software, "test");  // each accepted restart ends a boot
  call(HTTP_GET, "/command", {{"restart", "yes"}}, false, "none");          // typed
  Boot::begin(Boot::Software, "test");
  call(HTTP_GET, "/command", {{"restart", "yes"}}, false, "same-origin");
  TEST_ASSERT_EQUAL_INT(3, ESP.restarts);
  Boot::begin(Boot::Software, "test");
  TEST_ASSERT_EQUAL_INT(428, call(HTTP_GET, "/command", {{"restart", "yes"}}, false, "same-site").code);
  TEST_ASSERT_EQUAL_INT(3, ESP.restarts);
}

// #140: no browser sends Sec-Fetch-Site to a plain-HTTP address on the network. Origin and Referer
// must name the address in Host, exactly. Neither: curl, a script or a typed address.
static void test_origin_and_referer(void){
  const std::string longest(4000, 'x');
  struct { std::string host, origin, referer; bool ok; } cases[] = {
    {"192.0.2.7", "", "", true},
    {"192.0.2.7", "http://192.0.2.7", "", true}, {"192.0.2.7", "https://192.0.2.7", "", true},
    {"Meter.local", "http://meter.LOCAL", "", true}, {"meter.local:8080", "http://meter.local:8080", "", true},
    {"[fe80::1]", "http://[fe80::1]", "", true},
    {"192.0.2.7", "", "http://192.0.2.7", true}, {"192.0.2.7", "", "http://192.0.2.7/", true},
    {"192.0.2.7", "", "http://192.0.2.7/user/a.htm?b=http://evil.example/", true}, {"192.0.2.7", "", "http://192.0.2.7?a", true},
    {"192.0.2.7", "", "http://192.0.2.7/" + longest, true},
    {"192.0.2.7", "null", "", false}, {"192.0.2.7", "null", "http://192.0.2.7/", false},
    {"192.0.2.7", "http://evil.example", "", false}, {"192.0.2.7", "http://evil.example", "http://192.0.2.7/", false},
    {"192.0.2.7", "http://192.0.2.7.evil.example", "", false}, {"192.0.2.7", "http://192.0.2.77", "", false},
    {"192.0.2.77", "http://192.0.2.7", "", false}, {"192.0.2.7", "http://192.0.2.7:8080", "", false},
    {"192.0.2.7:8080", "http://192.0.2.7", "", false}, {"192.0.2.7", "http://192.0.2.7/", "", false},
    {"192.0.2.7", "http://192.0.2.7@evil.example", "", false}, {"192.0.2.7", "ftp://192.0.2.7", "", false},
    {"192.0.2.7", "http:/", "", false}, {"192.0.2.7", "http", "", false}, {"192.0.2.7", "h", "", false},
    {"192.0.2.7", "192.0.2.7", "", false}, {"192.0.2.7", "httpss://192.0.2.7", "", false},
    {"192.0.2.7", longest, "", false}, {"192.0.2.7", "http://192.0.2.7" + longest, "", false},
    {"", "http://", "", false}, {"", "http://evil.example", "", false}, {"", "", "http:///", false},
    {"192.0.2.7", "", "http://evil.example/", false}, {"192.0.2.7", "", "http://evil.example/http://192.0.2.7/", false},
    {"192.0.2.7", "", "http://evil.example/" + longest, false}, {"192.0.2.7", "", "http://192.0.2.7.evil.example/", false},
    {"192.0.2.7", "", "http://192.0.2.7:8080/", false}, {"192.0.2.7", "", "http://192.0.2.7@evil.example/", false},
    {"192.0.2.7", "", "about:blank", false}, {"192.0.2.7", "", longest, false},
  };
  auto from = [](const std::string& host, const std::string& origin, const std::string& referer){
    server.reset();
    for(auto& h : {std::make_pair("Host", host), {"Origin", origin}, {"Referer", referer}})
      if(h.second.size()) server.reqHeaders[h.first] = h.second;
  };
  for(auto& c : cases){
    const auto name = c.host + " | " + c.origin.substr(0, 60) + " | " + c.referer.substr(0, 60);
    from(c.host, c.origin, c.referer);
    TEST_ASSERT_EQUAL_MESSAGE(c.ok, requestConfirmed(), name.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(!c.ok, server.responses.size() == 1 && lastCode() == 428, name.c_str());
    from(c.host, c.origin, c.referer);
    server.reqHeaders["X-IotaWatt-Request"] = "1";                // our pages, behind any proxy
    TEST_ASSERT_TRUE_MESSAGE(requestConfirmed(), name.c_str());
  }
  // A proxy with HTTPS passes Sec-Fetch-Site on. It still counts when the names look right.
  from("192.0.2.7", "https://192.0.2.7", ""); server.reqHeaders["Sec-Fetch-Site"] = "same-site";
  TEST_ASSERT_FALSE(requestConfirmed());
  // A header the core had no memory to keep is not a missing one. The next request starts afresh.
  size_t length;
  const std::string named = "Host: m\r\nReferer: http://evil.example/\r\n\r\n", plain = "Host: m\r\nX-Origin: a\r\n\r\n";
  webEarlyCheck("GET", "/command", named.data(), named.size(), 1, length);
  from("m", "", "");
  TEST_ASSERT_FALSE(requestConfirmed());
  // Half a head can't get this far. If it did, it would count as another site's.
  webEarlyCheck("GET", "/command", plain.data(), plain.size()-2, 1, length);
  from("m", "", "");
  TEST_ASSERT_FALSE(requestConfirmed());
  webEarlyCheck("GET", "/command", plain.data(), plain.size(), 1, length);
  from("m", "", "");
  TEST_ASSERT_TRUE(requestConfirmed());
}

// Everything that changes something, asked for by another site's page: refused, and nothing happens.
static void test_other_site_changes_nothing(void){
  Boot::begin(Boot::PowerOn, "test");
  struct { HTTPMethod m; const char *uri, *arg, *value; } changes[] = {
    {HTTP_GET, "/command", "restart", "yes"}, {HTTP_GET, "/command", "disconnect", "yes"}, {HTTP_GET, "/command", "deletelog", "both"},
    {HTTP_GET, "/command", "rotatelogs", "yes"}, {HTTP_GET, "/command", "safemode", "exit"}, {HTTP_GET, "/command", "resetintegration", "Net"},
    {HTTP_POST, "/auth", "newadmin", "x"}, {HTTP_POST, "/wifi", "ssid", "Evil"}, {HTTP_POST, "/edit", "path", "/a.txt"},
  };
  ESP.restarts = 0; hostSavedPwds = 0; hostWifiSwitches.clear();
  for(auto& c : changes) for(const char* name : {"Origin", "Referer"}){
    server.reset(); server._method = c.m; server._uri = c.uri; server.argv[c.arg] = c.value;
    server.reqHeaders["Host"] = "192.0.2.7"; server.reqHeaders[name] = "http://evil.example/";
    webGuard = WebGuard();
    handleRequest();
    TEST_ASSERT_EQUAL_INT_MESSAGE(428, lastCode(), c.arg);
  }
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  TEST_ASSERT_EQUAL_INT(0, hostSavedPwds);
  TEST_ASSERT_EQUAL_INT(0, (int)hostWifiSwitches.size());
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotalog.log"));
  hostSpiffsWrites = 0;
  for(const char* path : {"/index.htm", "/new.txt", "/esp_spiffs/burden.txt"}){
    server.reset(); server._uri = "/edit"; server._method = HTTP_POST;
    server.reqHeaders["Host"] = "192.0.2.7"; server.reqHeaders["Origin"] = "null";
    HTTPUpload& u = server.upload();
    u.filename = path; u.status = UPLOAD_FILE_START; handleFileUpload();
    memcpy(u.buf, "<evil>", 6); u.currentSize = 6; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
    u.status = UPLOAD_FILE_END; handleFileUpload();
    TEST_ASSERT_EQUAL_INT_MESSAGE(428, lastCode(), path);
  }
  TEST_ASSERT_EQUAL_INT(0, hostSpiffsWrites);
  TEST_ASSERT_FALSE(SD.exists("/new.txt") || SD.exists("/new.txt.part"));
  // Reading stays open to all: Home Assistant, a dashboard, a link.
  server.reset(); server._uri = "/status"; server.reqHeaders["Host"] = "192.0.2.7"; server.reqHeaders["Referer"] = "http://evil.example/";
  webGuard = WebGuard();
  handleRequest();
  TEST_ASSERT_TRUE(server.responses.empty() || lastCode() != 428);
}

// An upload (/edit POST, handled outside handleRequest) from another site is refused at its start.
static void test_upload_needs_confirmation(void){
  server.reset(); server._uri = "/edit"; server._method = HTTP_POST; server.reqHeaders["Sec-Fetch-Site"] = "cross-site";
  HTTPUpload& u = server.upload();
  u.filename = "/index.htm"; u.status = UPLOAD_FILE_START; handleFileUpload();
  memcpy(u.buf, "<evil>", 6); u.currentSize = 6; u.status = UPLOAD_FILE_WRITE; handleFileUpload();
  u.status = UPLOAD_FILE_END; handleFileUpload();
  TEST_ASSERT_EQUAL_INT(428, lastCode());
  auto d = SD.data("/index.htm"); std::string c(d->size, 0); d->readAt(0, (uint8_t*)c.data(), d->size);
  TEST_ASSERT_EQUAL_STRING("<html>", c.c_str());
}

// An upgrade leaves the old pages and graphs on SD. Even a deliberate SD override
// must not revive the old UI, serve saved graphs, or permit writes via the old API.
static void test_graph_routes_retired(void){
  SD.mkdir("graphs"); put("/graphs/AbC+12_x.txt", "stale");
  for(const char* path : {"/graph.htm", "/graph.js", "/graph2.htm", "/graph2.js", "/uplot.min.css", "/uplot.min.js"})
    put(path, "stale");
  for(bool overrideSD : {false, true}){
    webuiFromSD = overrideSD;
    for(const char* path : {"/graph", "/graph.htm", "/graph.js", "/graph2", "/graph2.htm", "/GRAPH2.HTM",
                            "/graph2.js", "/graph2.js.src", "/uplot.min.js", "/uplot.min.css",
                            "/graph/getall", "/graph/getallplus", "/graphs/AbC+12_x.txt"}){
      TEST_ASSERT_EQUAL_INT_MESSAGE(404, call(HTTP_GET, path, {}, false).code, path);
      TEST_ASSERT_FALSE(leaked("stale"));
    }
    for(const char* path : {"/graph/create", "/graph/update", "/graph/delete"})
      TEST_ASSERT_EQUAL_INT_MESSAGE(404, call(HTTP_POST, path, {{"id", "AbC+12_x.txt"}}, true).code, path);
  }
  webuiFromSD = false;
  TEST_ASSERT_TRUE(SD.exists("/graphs/AbC+12_x.txt"));
  TEST_ASSERT_TRUE(SD.exists("/graph2.htm"));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/iotalog.log"));
}

// S29: GET /update?release= installed a release from /download/ without the local-update checks (an
// admin password set, a Digest login, the page's header, no older version without asking). It's gone:
// every install must go through a protected POST.
static void test_get_update_gone(void){
  hostBegins = 0;
  put("/download/03_00_d1.bin", "IotaWatt03_00_d1");
  TEST_ASSERT_NOT_EQUAL(200, call(HTTP_GET, "/update", {{"release", "03_00_d1"}}, true).code);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, hostBegins, "GET /update began a flash");
}

// Unchanged: read-only requests need no header. These are Home Assistant's (iotawattpy), and the
// measuring /command actions.
static void test_read_only_unchanged(void){
  TEST_ASSERT_EQUAL_INT(200, call(HTTP_GET, "/status", {{"wifi", "yes"}}, false).code);
  TEST_ASSERT_EQUAL_INT(200, call(HTTP_GET, "/status", {{"inputs", "yes"}, {"outputs", "yes"}}, false).code);
  TEST_ASSERT_NOT_EQUAL(428, call(HTTP_GET, "/query", {{"show", "series"}}, false).code);
  TEST_ASSERT_NOT_EQUAL(428, call(HTTP_GET, "/query", {{"select", "[time.iso,x.watts]"}, {"begin", "y"}, {"end", "s"}, {"group", "all"}}, false).code);
  TEST_ASSERT_NOT_EQUAL(428, call(HTTP_GET, "/command", {{"sample", "0"}}, false).code);
  TEST_ASSERT_NOT_EQUAL(428, call(HTTP_GET, "/index.htm", {}, false).code);
}


// S37: the request hook's header peek. It finds the end of the header block, reads the fields it needs
// (any case, spaces around values), and says "not complete" when the block isn't all there yet.
static void test_peek_headers(void){
  const char* full = "Host: x\r\nauthorization:  Digest username=\"admin\"  \r\ncontent-LENGTH: 1234\r\n"
                     "Content-Type: multipart/form-data; boundary=b\r\n\r\nBODY";
  webHeaders h = webPeekHeaders(full, strlen(full));
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_EQUAL_UINT32(strlen(full) - 4, h.length);            // up to and with the blank line
  TEST_ASSERT_EQUAL_STRING("Digest username=\"admin\"", h.authorization.c_str());
  TEST_ASSERT_EQUAL_UINT32(1234, h.contentLength);
  TEST_ASSERT_TRUE(h.multipart);
  TEST_ASSERT_FALSE(h.chunked);
  const char* part = "Host: x\r\nAuthorization: Digest";
  TEST_ASSERT_FALSE_MESSAGE(webPeekHeaders(part, strlen(part)).complete, "an incomplete block was taken as complete");
  TEST_ASSERT_FALSE(webPeekHeaders(nullptr, 0).complete);
  const char* chunked = "Transfer-Encoding: chunked\r\n\r\n";
  TEST_ASSERT_TRUE(webPeekHeaders(chunked, strlen(chunked)).chunked);
  const char* none = "\r\nBODY\r\n\r\nContent-Length: 99\r\n";       // no headers: as the hook sees it, the
  h = webPeekHeaders(none, strlen(none));                               // blank line first, then the body
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_EQUAL_UINT32(2, h.length);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, h.contentLength, "body lines were read as headers");
  const char* zpad = "Content-Length: 000000000000000000000001000000\r\n\r\n";
  h = webPeekHeaders(zpad, strlen(zpad));
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_EQUAL_UINT32(1000000, h.contentLength);
  const char* huge = "Content-Length: 999999999999999999999999999999\r\n\r\n";
  h = webPeekHeaders(huge, strlen(huge));
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, h.contentLength);
  const char* emptyCl = "Content-Length:  \t \r\n\r\n";
  h = webPeekHeaders(emptyCl, strlen(emptyCl));
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_EQUAL_UINT32(0, h.contentLength);
  const char* malformed[] = {
    "Content-Length: +1000000\r\n\r\n",
    "Content-Length: -1\r\n\r\n",
    "Content-Length: \v1000000\r\n\r\n",
    "Content-Length: \f1\r\n\r\n",
    "Content-Length: \v\r\n\r\n",
    "Content-Length: \f\r\n\r\n",
    "Content-Length: 1 2\r\n\r\n",
    "Content-Length: 12a\r\n\r\n",
    "Content-Length: abc\r\n\r\n",
    "Content-Length: 1000000\r\nContent-Length: 0\r\n\r\n",
  };
  for(const char* hdr : malformed){
    h = webPeekHeaders(hdr, strlen(hdr));
    TEST_ASSERT_TRUE(h.complete);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(UINT32_MAX, h.contentLength, hdr);
  }
}

// S37 review: a refused request's connection is closed only after what already arrived is read and dropped
// (closing with unread data makes TCP reset the connection, and the client can lose the 401).
static void test_refused_connection_drained(void){
  server._client.received = std::string(3000, 'b');
  webCloseRefused(server._client);
  TEST_ASSERT_TRUE(server._client.stopped);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, server._client.available(), "unread bytes left: the close would reset the connection");
  server.reset();
  server._client.received = std::string(20000, 'b');                    // more than a few packets: stop anyway
  webCloseRefused(server._client);
  TEST_ASSERT_TRUE(server._client.stopped);
}

// S37: what the request hook does with a request, before its body is read. A body that may not proceed is
// refused (401) or bounded (413) at once; a request without a body, or whose headers aren't all there, is
// left to the router, which answers it as before. The login is decided from the peeked header once.
static void test_early_check(void){
  size_t len = 0;
  auto check = [&](const char* method, const char* path, const char* headers){
    return webEarlyCheck(method, String(path), headers, strlen(headers), 0x0a00a8c0, len); };
  hostAdminOK = hostUserOK = false;
  hostDecides = 0;
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/edit", "Content-Length: 9000000\r\nContent-Type: multipart/form-data; boundary=b\r\n\r\n"),
                                "an upload without a login wasn't refused before its body");
  TEST_ASSERT_EQUAL_INT(1, hostDecides);
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/auth", "Content-Length: 40\r\n\r\n"), "a POST without a login");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/auth", "Content-Length: 000000000000000000000001000000\r\n\r\n"),
                                "zero-padded Content-Length must not bypass early refusal");
  const char* malformedEarly[] = {
    "Content-Length: +1000000\r\n\r\n",
    "Content-Length: -1\r\n\r\n",
    "Content-Length: \v1000000\r\n\r\n",
    "Content-Length: \f1\r\n\r\n",
    "Content-Length: \v\r\n\r\n",
    "Content-Length: \f\r\n\r\n",
    "Content-Length: 1 2\r\n\r\n",
    "Content-Length: 12a\r\n\r\n",
    "Content-Length: 999999999999999999999999999999\r\n\r\n",
    "Content-Length: 1000000\r\nContent-Length: 0\r\n\r\n",
  };
  for(const char* hdr : malformedEarly){
    TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/auth", hdr), hdr);
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyContinue, check("POST", "/edit", "Content-Length: \r\n\r\n"),
                                "empty Content-Length behaves as no body");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/update/upload", "Transfer-Encoding: chunked\r\n\r\n"),
                                "a chunked body without a login");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyContinue, check("POST", "/edit", "Content-Length: 0\r\n\r\n"),
                                "a bodyless POST (curl --digest's probe) must reach the router for its challenge");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyContinue, check("GET", "/status", "Host: x\r\n\r\n"), "a GET is the router's");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyContinue, check("POST", "/edit", "Content-Length: 9000"), "headers not all here");
  hostUserOK = true;                                                     // a user login: reads only
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyRefuse, check("POST", "/auth", "Authorization: Digest x\r\nContent-Length: 40\r\n\r\n"),
                                "a user login posting to the control plane");
  hostAdminOK = true;
  TEST_ASSERT_EQUAL_STRING("Digest x", hostDecidedAuthorization.c_str());
  TEST_ASSERT_EQUAL_INT(webEarlyContinue, check("POST", "/auth", "Authorization: Digest x\r\nContent-Length: 4000\r\n\r\n"));
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/auth", "Authorization: Digest x\r\nContent-Length: 900000\r\n\r\n"),
                                "a POST body the handler would hold in memory isn't bounded");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/auth", "Authorization: Digest x\r\nTransfer-Encoding: chunked\r\n\r\n"),
                                "a chunked POST body has no length to bound");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyContinue, check("POST", "/edit", "Authorization: Digest x\r\nContent-Length: 900000\r\nContent-Type: multipart/form-data; boundary=b\r\n\r\n"),
                                "an upload is streamed to the SD card: no bound here");
  hostUserOK = true; hostAdminOK = false;                                  // a user login (or LAN access): reads
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/index.htm", "Authorization: Digest u\r\nContent-Length: 20000\r\n\r\n"),
                                "a user-level body (no page posts there) held in memory");
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/index.htm", "Authorization: Digest u\r\nContent-Length: 20000\r\nContent-Type: multipart/form-data; boundary=b\r\n\r\n"),
                                "multipart to a user-level path: its fields are held in memory too");
  TEST_ASSERT_EQUAL_INT(webEarlyContinue, check("POST", "/index.htm", "Authorization: Digest u\r\nContent-Length: 500\r\n\r\n"));
  hostAdminOK = true;
  TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/auth", "Authorization: Digest x\r\nContent-Length: 900000\r\nContent-Type: multipart/form-data; boundary=b\r\n\r\n"),
                                "multipart exempt only on the upload routes");
  for(const char* hdr : malformedEarly){
    TEST_ASSERT_EQUAL_INT_MESSAGE(webEarlyTooLarge, check("POST", "/auth", hdr), hdr);
  }
  const char* last = "Content-Length: 10\r\n\r\n";
  check("POST", "/auth", last);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(strlen(last), len, "the header length the hook consumes");
}

// S37: the level each request needs, from one table (routes) and one rule (files). Data plane = user;
// everything else = admin; SD files: root, /user/ = user; /config*, other folders, the ESP's
// files = admin, in any letter case (S3). Uploads are listed though their handlers are separate.
// An answer made without memory can't be wrong for lack of it: the lower level was the fallback.
static size_t levelMallocs = 0;
static bool countMallocs = false;
extern "C" void __sanitizer_malloc_hook(const volatile void*, size_t){ if(countMallocs) ++levelMallocs; }
static void test_sd_level_needs_no_memory(void){
  for(auto p : {"/backup/config-20261227000000-0123abcd.txt", "/IotaWatt/iotamsgs-long-name.txt", "/themes/board/long-file-name.js"}){
    const String path(p);
    countMallocs = true;
    const authLevel level = sdLevel(path);
    countMallocs = false;
    TEST_ASSERT_EQUAL_MESSAGE(p[1] == 't' ? authUser : authAdmin, level, p);
  }
  TEST_ASSERT_EQUAL(0, levelMallocs);
}

static void test_route_levels(void){
  struct { const char* uri; HTTPMethod m; authLevel level; } cases[] = {
    {"/status", HTTP_GET, authUser}, {"/query", HTTP_GET, authUser}, {"/feed/data.json", HTTP_GET, authUser},
    {"/feed/list.json", HTTP_GET, authUser},
    {"/nullreq", HTTP_GET, authUser},
    {"/command", HTTP_GET, authAdmin}, {"/vcal", HTTP_GET, authAdmin}, {"/list", HTTP_GET, authAdmin},
    {"/edit", HTTP_POST, authAdmin}, {"/edit", HTTP_PUT, authAdmin}, {"/edit", HTTP_DELETE, authAdmin},
    {"/api/v1/remove", HTTP_POST, authAdmin}, {"/api/v1/remove", HTTP_GET, authAdmin},
    {"/auth", HTTP_POST, authAdmin},
    {"/wifi", HTTP_POST, authAdmin}, {"/wifi/scan", HTTP_GET, authAdmin}, {"/DSTtest", HTTP_GET, authAdmin},
    {"/index.htm", HTTP_GET, authUser}, {"/user/app.htm", HTTP_GET, authUser}, {"/graphs/g1.txt", HTTP_GET, authAdmin},
    {"/config.txt", HTTP_GET, authAdmin}, {"/CONFIG.TXT", HTTP_GET, authAdmin}, {"/config-1.txt", HTTP_GET, authAdmin},
    {"/iotawatt/iotamsgs.txt", HTTP_GET, authAdmin}, {"/esp_spiffs/config.txt", HTTP_GET, authAdmin},
    {"/download/x.bin", HTTP_GET, authAdmin}, {"/status", HTTP_POST, authUser},     // not a route: a root file
  };
  for(auto& c : cases){
    char msg[64]; snprintf(msg, sizeof msg, "%s %d", c.uri, (int)c.m);
    TEST_ASSERT_EQUAL_INT_MESSAGE(c.level, webLevel(String(c.uri), c.m), msg);
  }
}

// S37: the router asks for the login before anything else: no handler runs, no file is opened, and a
// change isn't even checked for its confirmation header, until the request is allowed.
static void test_router_login_first(void){
  hostAdminOK = hostUserOK = false;
  server._uri = "/auth"; server._method = HTTP_POST; server.argv["newadmin"] = "x";
  server.reqHeaders["Sec-Fetch-Site"] = "cross-site";                      // would get S28's 428
  handleRequest();
  TEST_ASSERT_EQUAL_INT(1, (int)server.responses.size());
  TEST_ASSERT_EQUAL_INT_MESSAGE(401, lastCode(), "something ran before the login");
  server.reset(); server._uri = "/nosuchfile.htm";
  handleRequest();
  TEST_ASSERT_EQUAL_INT_MESSAGE(401, lastCode(), "a missing file answered 404 before the login: it tells what exists");
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_sd_path_safe);
  RUN_TEST(test_aliases_not_served);
  RUN_TEST(test_delete_protection);
  RUN_TEST(test_delete_without_memory);
  RUN_TEST(test_upload_alias);
  RUN_TEST(test_spiffs_needs_login);
  RUN_TEST(test_spiffs_upload_authenticated);
  RUN_TEST(test_spiffs_upload_needs_confirmation);
  RUN_TEST(test_graph_routes_retired);
  RUN_TEST(test_case_insensitive_checks);
  RUN_TEST(test_no_lab_dns_commands);
  RUN_TEST(test_changes_need_confirmation);
  RUN_TEST(test_origin_and_referer);
  RUN_TEST(test_other_site_changes_nothing);
  RUN_TEST(test_remove_by_post);
  RUN_TEST(test_scripts_and_typed_urls_unchanged);
  RUN_TEST(test_upload_needs_confirmation);
  RUN_TEST(test_read_only_unchanged);
  RUN_TEST(test_get_update_gone);
  RUN_TEST(test_peek_headers);
  RUN_TEST(test_refused_connection_drained);
  RUN_TEST(test_early_check);
  RUN_TEST(test_sd_level_needs_no_memory);
  RUN_TEST(test_route_levels);
  RUN_TEST(test_router_login_first);
  return UNITY_END();
}
