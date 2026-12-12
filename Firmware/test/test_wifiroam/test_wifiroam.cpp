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
  hostMillis = uint64_t(seconds) * 1000;
  WiFiService(nullptr);
  wifiPortalPoll();
  TEST_ASSERT_EQUAL_UINT64(uint64_t(seconds) * 1000, hostMillis);
  TEST_ASSERT_FALSE(WiFi.persistentMode);
  TEST_ASSERT_EQUAL(0, Boot::resets);
}

static void test_hour_offline_then_ap_returns(){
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

static void test_portal_and_trial_rollback(){
  WiFi.saved = "";
  tick(0);
  TEST_ASSERT_TRUE(wifiPortalActive() && WiFi.mode == WIFI_AP_STA);
  wifiSwitchStart("wrong", "badtrial");
  WiFi.statusCode = WL_WRONG_PASSWORD;
  tick(60); tick(61);
  TEST_ASSERT_FALSE(wifiSwitching());
  TEST_ASSERT_EQUAL(0, WiFi.writes);
  tick(120);
  TEST_ASSERT_TRUE(!wifiPortalActive() && WiFi.mode == WIFI_STA);
  tick(180);
  TEST_ASSERT_TRUE(wifiPortalActive());
  WiFi.available = true;
  wifiSwitchStart("new", "trialkey");
  TEST_ASSERT_EQUAL(0, WiFi.writes);
  tick(181);
  TEST_ASSERT_FALSE(wifiPortalActive());
  TEST_ASSERT_EQUAL_STRING("new", WiFi.saved.c_str());
  wifiSwitchStart("new", "trialkey"); tick(182);
  WiFi.available = false;
  wifiSwitchStart("other", "badtrial");
  TEST_ASSERT_EQUAL_STRING("new", WiFi.saved.c_str()); // power loss here still boots on the confirmed network
  tick(242); tick(243);
  TEST_ASSERT_EQUAL_STRING("new", WiFi.SSID().c_str());
  TEST_ASSERT_EQUAL(1, WiFi.writes);
  wifiForget(); tick(244);
  TEST_ASSERT_TRUE(wifiPortalActive() && WiFi.saved == "");
}

static void test_lost_dhcp_and_gateway(){
  WiFi.statusCode = WL_CONNECTED; // no lease
  for(int t = 0; t <= 301; t++) tick(t);
  TEST_ASSERT_TRUE(!wifiConnectTime && wifiRestarts == 1);
  WiFi.available = true; WiFi.gateway = false;
  for(int t = 302; t <= 530; t++) tick(t);
  TEST_ASSERT_TRUE(wifiRestarts >= 2);
  WiFi.gateway = true;
  for(int t = 531; t <= 900; t++) tick(t);
  TEST_ASSERT_TRUE(wifiConnectTime && wifiRestarts == 2);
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
  TEST_ASSERT_EQUAL(4, MDNS.starts);
  TEST_ASSERT_EQUAL(4, LLMNR.starts);
  TEST_ASSERT_EQUAL(1, MDNS.services);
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
  RUN_TEST(test_portal_and_trial_rollback);
  RUN_TEST(test_lost_dhcp_and_gateway);
  RUN_TEST(test_discovery_follows_ip_and_late_sd);
  return UNITY_END();
}
