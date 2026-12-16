// Wi-Fi roaming decisions (wifiRoam.h): when to scan, and which access point to move to. Tracker F3.
#include <unity.h>
#include "wifiRoam.h"
#include "wifiSwitch.h"
#include "WiFi.cpp"

static roamCandidate ap(uint8_t id, int32_t rssi, bool same = true, int32_t ch = 1){
  roamCandidate c{}; memset(c.bssid, 0, 6); c.bssid[5] = id; c.rssi = rssi; c.channel = ch; c.sameSSID = same; return c;
}
static const uint8_t CUR[6] = {0, 0, 0, 0, 0, 1};

void setUp(void){
  linkState = {}; WiFi = {}; MDNS = {}; LLMNR = {};
  Boot::ledger.begin(Boot::Software, false); adminH1 = nullptr;
  wifiConnectTime = wifiRestarts = Boot::resets = hostMillis = 0;
  deviceName = "IotaWatt"; trialSSID = ""; gotIP = false;
  wifiStart();
}
void tearDown(void){ if(wifiPortalActive()) closePortal(0); }

static void test_choose_needs_clear_gain(void){
  roamCandidate l[] = {ap(1, -80), ap(2, -73)};                  // current (-80) and one 7 dB stronger
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(CUR, -80, l, 2));
  l[1].rssi = -72;                                               // 8 dB: move
  TEST_ASSERT_EQUAL_INT(1, roamChoose(CUR, -80, l, 2));
}

static void test_choose_strongest_of_same_network(void){
  roamCandidate l[] = {ap(2, -60, false), ap(3, -70), ap(1, -82), ap(4, -61), ap(5, -55, false)};
  TEST_ASSERT_EQUAL_INT(3, roamChoose(CUR, -82, l, 5));          // -61; not the stronger other networks
}

static void test_choose_ignores_current_and_bad_readings(void){
  roamCandidate l[] = {ap(1, -40), ap(2, 0), ap(3, 31), ap(4, -127)};
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(CUR, -85, l, 4));          // own BSSID; 0/positive/absurd RSSI
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(CUR, -85, nullptr, 3));
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(CUR, -85, l, 0));
  roamCandidate one[] = {ap(1, -60)};
  TEST_ASSERT_EQUAL_INT(0, roamChoose(nullptr, -85, one, 1));    // no current BSSID: anything clearly stronger
}

static void test_should_scan(void){
  const uint32_t now = 1000000;
  TEST_ASSERT_FALSE(roamShouldScan(false, -85, now, 0, 0));      // disabled
  TEST_ASSERT_FALSE(roamShouldScan(true, -70, now, 0, 0));       // not weak (threshold is "weaker than -70")
  TEST_ASSERT_TRUE(roamShouldScan(true, -71, now, 0, 0));
  TEST_ASSERT_FALSE(roamShouldScan(true, 0, now, 0, 0));         // no reading
  TEST_ASSERT_FALSE(roamShouldScan(true, -85, now, now - WIFI_ROAM_SCAN_S + 1, 0));   // scanned recently
  TEST_ASSERT_TRUE(roamShouldScan(true, -85, now, now - WIFI_ROAM_SCAN_S, 0));
  TEST_ASSERT_FALSE(roamShouldScan(true, -85, now, 0, now - WIFI_ROAM_HOLD_S + 1));   // moved recently
  TEST_ASSERT_TRUE(roamShouldScan(true, -85, now, 0, now - WIFI_ROAM_HOLD_S));
}

// 24Nov2026 on Carl's device: stuck at -79..-82 dBm on channel 6 with channel 1 at -61..-65.
static void test_carls_case(void){
  roamCandidate l[] = {ap(1, -81, true, 6), ap(2, -63, true, 1)};
  TEST_ASSERT_TRUE(roamShouldScan(true, -81, 5000, 0, 0));
  TEST_ASSERT_EQUAL_INT(1, roamChoose(CUR, -81, l, 2));
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(l[1].bssid, -63, l, 2));   // and then stays (no move back)
  TEST_ASSERT_FALSE(roamShouldScan(true, -63, 5100, 5000, 5000));
}

// B69: an access point a move to failed is skipped, even when clearly the strongest.
static void test_choose_skips_avoided(void){
  roamCandidate l[] = {ap(1, -82), ap(2, -55), ap(3, -66)};
  TEST_ASSERT_EQUAL_INT(1, roamChoose(CUR, -82, l, 3));
  TEST_ASSERT_EQUAL_INT(2, roamChoose(CUR, -82, l, 3, l[1].bssid));     // the next best instead
  roamCandidate only[] = {ap(1, -82), ap(2, -55)};
  TEST_ASSERT_EQUAL_INT(-1, roamChoose(CUR, -82, only, 2, only[1].bssid));
}

static void test_avoid_and_scan_timeouts(void){
  const uint32_t t = 2000000;
  TEST_ASSERT_FALSE(roamStillAvoided(t, 0));                             // nothing failed
  TEST_ASSERT_TRUE(roamStillAvoided(t, t));
  TEST_ASSERT_TRUE(roamStillAvoided(t + WIFI_ROAM_AVOID_S - 1, t));
  TEST_ASSERT_FALSE(roamStillAvoided(t + WIFI_ROAM_AVOID_S, t));
  TEST_ASSERT_FALSE(roamScanOverdue(t + WIFI_ROAM_SCAN_TIMEOUT_S - 1, t)); // B70: a scan that never ends
  TEST_ASSERT_TRUE(roamScanOverdue(t + WIFI_ROAM_SCAN_TIMEOUT_S, t));
}

// F18: what a network change accepts, and when it is done or goes back.
static void test_wifi_switch(void){
  TEST_ASSERT_TRUE(wifiCredentialsValid("Home", "longenough"));
  TEST_ASSERT_TRUE(wifiCredentialsValid("Cafe", ""));                                        // open network
  TEST_ASSERT_TRUE(wifiCredentialsValid("12345678901234567890123456789012", "12345678"));   // 32-byte name
  TEST_ASSERT_TRUE(wifiCredentialsValid("Hex", "0123456789abcdef0123456789abcdef0123456789ABCDEF0123456789abcdef"));
  TEST_ASSERT_FALSE(wifiCredentialsValid("", "longenough"));
  TEST_ASSERT_FALSE(wifiCredentialsValid("123456789012345678901234567890123", "longenough"));  // 33
  TEST_ASSERT_FALSE(wifiCredentialsValid("Home", "short"));
  TEST_ASSERT_FALSE(wifiCredentialsValid("Home", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));
  TEST_ASSERT_FALSE(wifiCredentialsValid(nullptr, "x"));
  const uint32_t t = 1800000000;
  TEST_ASSERT_EQUAL_INT(wifiSwitchWaiting, wifiSwitchCheck(t + 10, t, false));
  TEST_ASSERT_EQUAL_INT(wifiSwitchDone, wifiSwitchCheck(t + 10, t, true));
  TEST_ASSERT_EQUAL_INT(wifiSwitchWaiting, wifiSwitchCheck(t + WIFI_SWITCH_TIMEOUT_S - 1, t, false));
  TEST_ASSERT_EQUAL_INT(wifiSwitchRevert, wifiSwitchCheck(t + WIFI_SWITCH_TIMEOUT_S, t, false));
  TEST_ASSERT_EQUAL_INT(wifiSwitchDone, wifiSwitchCheck(t + 600, t, true));                  // connected wins
}

// Run the firmware service against a station that can see the AP only on
// an actual connection attempt. The fake clock advances outside the service.
static void tick(uint32_t seconds){
  wifiPortalPoll();                     // first pass after a queued reply
  hostMillis = uint64_t(seconds) * 1000;
  wifiPortalPoll();                     // the next loop runs before service dispatch
  WiFiService(nullptr);
  wifiPortalPoll();
  TEST_ASSERT_EQUAL_UINT64(uint64_t(seconds) * 1000, hostMillis);
  TEST_ASSERT_FALSE(WiFi.persistentMode);
  TEST_ASSERT_EQUAL(0, Boot::resets);
}

static void test_hour_offline_then_ap_returns(){
  uint8_t admin[16]{}; adminH1 = admin;
  int last = 0, during = 0;
  for(int t = 0; t <= 3900; t++){
    if(t == 3600) WiFi.available = true;
    int attempts = WiFi.attempts;
    tick(t);
    if(t < 1800) TEST_ASSERT_FALSE(wifiPortalActive());
    if(t == 1800) TEST_ASSERT_TRUE(wifiPortalActive());
    if(t == 1920) TEST_ASSERT_FALSE(wifiPortalActive());
    if(attempts != WiFi.attempts){
      TEST_ASSERT_TRUE(t - last <= 300);
      last = t;
      if(wifiPortalActive()) during++;
    }
  }
  TEST_ASSERT_TRUE(during && wifiRestarts && wifiConnectTime);
  TEST_ASSERT_TRUE(WiFi.attempts < 50 && WiFi.writes == 0);
}

static void test_hotspot_avoids_last_station_network(){
  WiFi.statusCode = WL_CONNECTED; WiFi.ip = IPAddress(192,168,4,20);
  tick(0); wifiForget(); tick(1);
  TEST_ASSERT_TRUE(wifiPortalActive());
  TEST_ASSERT_EQUAL_UINT32(IPAddress(192,168,244,1), WiFi.softAPIP());
  TEST_ASSERT_TRUE(WiFi.configuredBeforeStart);
  TEST_ASSERT_EQUAL_UINT32(WiFi.softAPIP(), portalDNS->address);
}

static void test_lease_before_ap_start_cancels_setup(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart(); tick(0);
  hostMillis = 60000; WiFiService(nullptr); // AP mode requested, not yet started
  WiFi.available = true; WiFi.begin();
  wifiPortalPoll();
  TEST_ASSERT_FALSE(WiFi.apConfigured || wifiPortalActive());
  TEST_ASSERT_EQUAL(WIFI_STA, WiFi.mode);
}

static void test_failed_listener_does_not_consume_only_boot_offer(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart(); tick(0);
  hostListenOK = false; tick(60); hostListenOK = true;
  TEST_ASSERT_FALSE(wifiPortalActive());
  tick(61); TEST_ASSERT_FALSE(wifiPortalActive()); // no rapid mode cycling
  tick(90); TEST_ASSERT_TRUE(wifiPortalActive());
}

static void test_failed_setup_keeps_retrying_station(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart(); tick(0);
  hostListenOK = false; tick(60);
  WiFi.available = true;
  for(int t = 61; t <= 155; t++) tick(t);
  hostListenOK = true;
  TEST_ASSERT_TRUE(wifiConnectTime && !wifiPortalActive());
}

static void test_late_lease_cannot_share_the_setup_subnet(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart(); tick(0); tick(60);
  TEST_ASSERT_TRUE(wifiPortalActive());
  wifiPortalUsed();
  WiFi.statusCode = WL_CONNECTED; WiFi.ip = IPAddress(192,168,4,20); WiFi.lease({});
  wifiPortalPoll();                      // before the next dispatch
  TEST_ASSERT_FALSE(wifiPortalActive());
}

static void test_hotspot_avoids_wide_station_network(){
  WiFi.statusCode = WL_CONNECTED; WiFi.ip = IPAddress(192,168,9,40);
  WiFi.mask = IPAddress(255,255,0,0);
  tick(0); wifiForget(); tick(1);
  TEST_ASSERT_EQUAL_UINT32(IPAddress(172,31,244,1), WiFi.softAPIP());
}

static void test_portal_and_trial_rollback(){
  WiFi.saved = "";
  tick(0);
  TEST_ASSERT_TRUE(wifiPortalActive() && WiFi.mode == WIFI_AP_STA);
  TEST_ASSERT_EQUAL_UINT32(IPAddress(192,168,4,1), WiFi.softAPIP());
  wifiSwitchStart("wrong", "badtrial");
  WiFi.statusCode = WL_WRONG_PASSWORD;
  tick(60); tick(61);
  TEST_ASSERT_FALSE(wifiSwitching());
  TEST_ASSERT_EQUAL(0, WiFi.writes);
  for(int t = 120; t <= 1000; t++){ tick(t); TEST_ASSERT_TRUE(wifiPortalActive()); }
  WiFi.available = true;
  wifiSwitchStart("new", "trialkey");
  TEST_ASSERT_EQUAL(0, WiFi.writes);
  tick(1001);
  TEST_ASSERT_FALSE(wifiPortalActive());
  TEST_ASSERT_EQUAL_STRING("new", WiFi.saved.c_str());
  wifiSwitchStart("new", "trialkey"); tick(1002);
  WiFi.available = false;
  wifiSwitchStart("other", "badtrial");
  TEST_ASSERT_EQUAL_STRING("new", WiFi.saved.c_str()); // power loss here still boots on the confirmed network
  tick(1062); tick(1063);
  TEST_ASSERT_EQUAL_STRING("new", WiFi.SSID().c_str());
  TEST_ASSERT_EQUAL(1, WiFi.writes);
  wifiSwitchStart("other", "badtrial"); tick(1123);
  WiFi.available = true;               // correct the trial before rollback dispatch
  wifiSwitchStart("fixed", "trialkey"); tick(1124);
  TEST_ASSERT_EQUAL_STRING("fixed", WiFi.saved.c_str());
  wifiForget(); tick(1125);
  TEST_ASSERT_TRUE(wifiPortalActive() && WiFi.saved == "");
}

static void test_lost_dhcp_and_gateway(){
  WiFi.statusCode = WL_CONNECTED; // no lease
  for(int t = 0; t <= 301; t++) tick(t);
  TEST_ASSERT_TRUE(!wifiConnectTime && wifiRestarts == 1);
  int drops = WiFi.drops;
  WiFi.available = true; WiFi.gateway = false;
  for(int t = 302; t < 3902; t++) tick(t);
  TEST_ASSERT_TRUE(wifiConnectTime && wifiRestarts == 1 && WiFi.drops - drops == 1);
}

static void test_gateway_blip_then_cold_cache(){
  WiFi.available = true;
  for(int t = 0; t < 600; t++){
    WiFi.gateway = t < 200 || t >= 300;
    tick(t);
    if(t == 30) TEST_ASSERT_EQUAL(0, linkState.misses);
  }
  TEST_ASSERT_TRUE(wifiConnectTime && !wifiRestarts && WiFi.drops == 1);
}

static void test_mode_deadline_only_when_sta_is_missing(){
  WiFi.mode = WIFI_OFF; WiFi.stuck = true;
  for(int t = 0; t < 3600; t++) tick(t);
  TEST_ASSERT_TRUE(wifiRestarts > 1 && wifiRestarts < 30);
  hostMillis = 3600000; WiFiService(nullptr);
  TEST_ASSERT_EQUAL(Boot::Wifi, Boot::ledger.intent);
}

static void test_wifi_restart_backoff(){
  for(int hours : {1, 2, 4, 8, 16, 24, 24}){
    hostMillis = Boot::resets = 0;
    WiFi = {}; WiFi.mode = WIFI_OFF; WiFi.stuck = true;
    wifiStart();
    for(int t = 0; t < hours * 3600; t++) tick(t);
    hostMillis = uint64_t(hours) * 3600000; WiFiService(nullptr);
    TEST_ASSERT_EQUAL(Boot::Wifi, Boot::ledger.intent);
    Boot::ledger.begin(Boot::Software, true);
  }
  Boot::ledger.intent = Boot::Admin;
  Boot::ledger.begin(Boot::Software, true);
  TEST_ASSERT_EQUAL(0, Boot::ledger.wifiBackoff);
}

static void test_auto_join_does_not_block_lan(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart();
  tick(0); tick(60); WiFi.clients = 1;
  for(int t = 70; t <= 160; t++){
    if(t == 100) WiFi.available = true;
    tick(t);
  }
  TEST_ASSERT_TRUE(wifiConnectTime && !wifiPortalActive());

  setUp(); Boot::ledger.reason = Boot::PowerOn; wifiStart();
  tick(0); tick(60); WiFi.clients = 1;
  tick(70); wifiPortalUsed();
  WiFi.available = true; tick(95);
  TEST_ASSERT_FALSE(wifiConnectTime);   // active setup inhibits STA scans
  WiFi.begin(); tick(100);              // SDK reconnected independently
  TEST_ASSERT_TRUE(wifiConnectTime && wifiPortalActive());
  tick(129); TEST_ASSERT_TRUE(wifiPortalActive());
  tick(130); TEST_ASSERT_FALSE(wifiPortalActive());
}

static void test_trial_waits_for_reply(){
  WiFi.available = true; tick(0);
  TEST_ASSERT_TRUE(wifiSwitchStart("other", "trialkey"));
  WiFiService(nullptr);                 // same dispatch as the POST must not launch it
  TEST_ASSERT_EQUAL(0, WiFi.drops);
  TEST_ASSERT_EQUAL_STRING("house", WiFi.SSID().c_str());
  hostMillis += 125;                   // reply took time to send
  wifiPortalPoll();                    // first loop after handleClient returned
  hostMillis += 499; wifiPortalPoll();
  TEST_ASSERT_EQUAL(0, WiFi.drops);
  hostMillis++; wifiPortalPoll();
  TEST_ASSERT_EQUAL(1, WiFi.drops);
  TEST_ASSERT_EQUAL_STRING("other", WiFi.SSID().c_str());
}

static void test_passwordless_hotspot_needs_power_cycle(){
  for(int t = 0; t <= 3600; t++){ tick(t); TEST_ASSERT_FALSE(wifiPortalActive()); }
  setUp(); Boot::ledger.reason = Boot::PowerOn; wifiStart();
  tick(0); tick(59); TEST_ASSERT_FALSE(wifiPortalActive());
  tick(60); TEST_ASSERT_TRUE(wifiPortalActive());
  WiFi.clients = 1;
  int attempts = WiFi.attempts;
  for(int t = 61; t < 960; t++) tick(t);
  TEST_ASSERT_TRUE(wifiPortalActive() && WiFi.attempts > attempts);
  tick(960); TEST_ASSERT_FALSE(wifiPortalActive());
  tick(961); tick(962);
  tick(3000); TEST_ASSERT_FALSE(wifiPortalActive());
}

static void test_late_trial_keeps_window_but_online_consumes_boot_offer(){
  Boot::ledger.reason = Boot::PowerOn; wifiStart();
  tick(0); tick(60); tick(175);
  TEST_ASSERT_TRUE(wifiPortalActive());
  wifiSwitchStart("new", "trialkey"); tick(180);
  TEST_ASSERT_TRUE(wifiPortalActive());
  WiFi.available = true; WiFi.begin(); tick(181);
  TEST_ASSERT_FALSE(wifiPortalActive());
  WiFi.available = false; WiFi.disconnect(false,false);
  for(int t = 182; t < 2200; t++){ tick(t); TEST_ASSERT_FALSE(wifiPortalActive()); }
}

static void test_discovery_follows_ip_and_late_sd(){
  WiFi.available = true;
  tick(0); tick(1);
  TEST_ASSERT_EQUAL(1, MDNS.starts);
  deviceName = "meter"; wifiRefreshName(); tick(2);
  TEST_ASSERT_EQUAL_STRING("meter", MDNS.name.c_str());
  TEST_ASSERT_EQUAL_STRING("meter", LLMNR.name.c_str());
  WiFi.ip = 20; tick(3);
  WiFi.lease({}); tick(4); tick(5); // a fresh lease with the same address
  wifiRefreshName(); tick(6); // unrelated config save
  TEST_ASSERT_EQUAL(3, MDNS.starts);
  TEST_ASSERT_EQUAL(3, LLMNR.starts);
  WiFi.disconnect(false, false); tick(7);
  WiFi.begin(); WiFi.ip = 20; tick(8);
  TEST_ASSERT_EQUAL(4, MDNS.starts);
  TEST_ASSERT_EQUAL(4, LLMNR.starts);
  TEST_ASSERT_EQUAL(1, MDNS.services);
}

static void test_http_reserve_never_returns_zero_at_millis_rollover(){
  HTTPrequestFree = HTTPrequestMax;
  HTTPrequestStart[0] = 0;
  HTTPlock = 0;
  hostMillis = 0;
  uint32_t tok = HTTPreserve(42, false);
  TEST_ASSERT_NOT_EQUAL_UINT32(0, tok);
  TEST_ASSERT_EQUAL_INT(0, HTTPrequestFree);
  TEST_ASSERT_EQUAL_UINT32(0, HTTPreserve(43, false));
  WiFiService(nullptr);
  TEST_ASSERT_EQUAL_INT(0, Boot::resets); // must not falsely expire at millis()==0
  HTTPrelease(0);                         // releasing invalid token 0 must be a no-op
  TEST_ASSERT_EQUAL_INT(0, HTTPrequestFree);
  HTTPrelease(tok);
  TEST_ASSERT_EQUAL_INT(HTTPrequestMax, HTTPrequestFree);
  TEST_ASSERT_EQUAL_UINT32(0, HTTPrequestStart[0]);

  // Locked reservation at millis()==0 must also produce a non-zero token and lock.
  tok = HTTPreserve(44, true);
  TEST_ASSERT_NOT_EQUAL_UINT32(0, tok);
  TEST_ASSERT_EQUAL_UINT32(tok, HTTPlock);
  HTTPrelease(tok);
  TEST_ASSERT_EQUAL_UINT32(0, HTTPlock);
  TEST_ASSERT_EQUAL_INT(HTTPrequestMax, HTTPrequestFree);

  // A genuinely hung request acquired at millis()==0 still expires after 15 minutes.
  tok = HTTPreserve(45, false);
  TEST_ASSERT_NOT_EQUAL_UINT32(0, tok);
  hostMillis = 900001u;
  WiFiService(nullptr);
  TEST_ASSERT_EQUAL_INT(1, Boot::resets);
  TEST_ASSERT_EQUAL_INT(Boot::Http, Boot::ledger.intent);
  HTTPrelease(tok);
}

static void test_http_release_same_ms_token_frees_only_one_slot(){
  HTTPrequestMax = 2;
  HTTPrequestFree = 2;
  HTTPrequestStart[0] = HTTPrequestStart[1] = 0;
  HTTPrequestId[0] = HTTPrequestId[1] = 0;
  HTTPlock = 0;
  hostMillis = 12345u;

  uint32_t tok1 = HTTPreserve(10, false);
  uint32_t tok2 = HTTPreserve(20, false);
  TEST_ASSERT_EQUAL_UINT32(12345u, tok1);
  TEST_ASSERT_EQUAL_UINT32(12345u, tok2);
  TEST_ASSERT_EQUAL_INT(0, HTTPrequestFree);

  // Releasing one reservation must free only one matching slot, not both.
  HTTPrelease(tok1);
  TEST_ASSERT_EQUAL_INT(1, HTTPrequestFree);
  TEST_ASSERT_EQUAL_UINT32(0, HTTPrequestStart[0]);
  TEST_ASSERT_EQUAL_UINT32(12345u, HTTPrequestStart[1]);

  HTTPrelease(tok2);
  TEST_ASSERT_EQUAL_INT(2, HTTPrequestFree);
  TEST_ASSERT_EQUAL_UINT32(0, HTTPrequestStart[1]);

  // Restore default 1-slot capacity for any subsequent tests.
  HTTPrequestMax = 1;
  HTTPrequestFree = 1;
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_choose_needs_clear_gain);
  RUN_TEST(test_choose_strongest_of_same_network);
  RUN_TEST(test_choose_ignores_current_and_bad_readings);
  RUN_TEST(test_should_scan);
  RUN_TEST(test_carls_case);
  RUN_TEST(test_choose_skips_avoided);
  RUN_TEST(test_avoid_and_scan_timeouts);
  RUN_TEST(test_wifi_switch);
  RUN_TEST(test_hour_offline_then_ap_returns);
  RUN_TEST(test_hotspot_avoids_last_station_network);
  RUN_TEST(test_lease_before_ap_start_cancels_setup);
  RUN_TEST(test_failed_listener_does_not_consume_only_boot_offer);
  RUN_TEST(test_failed_setup_keeps_retrying_station);
  RUN_TEST(test_late_lease_cannot_share_the_setup_subnet);
  RUN_TEST(test_hotspot_avoids_wide_station_network);
  RUN_TEST(test_portal_and_trial_rollback);
  RUN_TEST(test_lost_dhcp_and_gateway);
  RUN_TEST(test_gateway_blip_then_cold_cache);
  RUN_TEST(test_mode_deadline_only_when_sta_is_missing);
  RUN_TEST(test_wifi_restart_backoff);
  RUN_TEST(test_auto_join_does_not_block_lan);
  RUN_TEST(test_trial_waits_for_reply);
  RUN_TEST(test_passwordless_hotspot_needs_power_cycle);
  RUN_TEST(test_late_trial_keeps_window_but_online_consumes_boot_offer);
  RUN_TEST(test_discovery_follows_ip_and_late_sd);
  RUN_TEST(test_http_reserve_never_returns_zero_at_millis_rollover);
  RUN_TEST(test_http_release_same_ms_token_frees_only_one_slot);
  return UNITY_END();
}
