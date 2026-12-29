// Config -> device, inputs, outputs, integrations, uploaders, DST, phase tables.
// Real setConfig.cpp, IotaScript, IotaLog and JSON splitter; fakes only for uploaders/PVOutput/integrators.
#include <unity.h>
#include <atomic>
#include <new>
#include <fstream>
#include <unistd.h>

// The harness re-creates globals per test without freeing them; exit-time leak reports would be noise.
// test_reload_does_not_leak measures the firmware's own allocations instead.
extern "C" const char* __asan_default_options() { return "detect_leaks=0"; }
static std::atomic<long> liveAllocs{0};
void* operator new(size_t n){ liveAllocs++; void* p = malloc(n ? n : 1); if(!p) throw std::bad_alloc(); return p; }
void* operator new[](size_t n){ liveAllocs++; void* p = malloc(n ? n : 1); if(!p) throw std::bad_alloc(); return p; }
static bool noMemory;
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  void* p = noMemory ? nullptr : malloc(n ? n : 1); if(p) liveAllocs++; return p;
}
void operator delete(void* p) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete[](void* p) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete(void* p, size_t) noexcept { if(p){ liveAllocs--; free(p); } }
void operator delete[](void* p, size_t) noexcept { if(p){ liveAllocs--; free(p); } }
#include <sstream>
#include "trace.h"
#include "serviceBlock.h"
#include "host_config_deps.h"
#include "host_recovery.h"
#include "jsonSplit.cpp"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "setConfig.cpp"
#include "iotaInputChannel.cpp"

static std::string tablesText;
static void putFile(const char* path, const std::string& text){
  auto d = SD.create(path); d->writeAt(0, (const uint8_t*)text.data(), text.size()); d->size = text.size();
}
static std::string getFile(const char* path){
  auto d = SD.data(path); if(!d) return "<missing>";
  std::string s(d->size, 0); d->readAt(0, (uint8_t*)s.data(), d->size); return s;
}

void setUp(void){
  SD.reset(); hostLog.clear(); hostSpiffs.clear(); ESP.restarts = 0; factoryVref = VrefVolts = 2.5f;
  for(auto& u : hostUploaders) delete u.second;
  hostUploaders.clear(); hostUploaderAccept = true;
  maxInputs = 0; inputChannel = nullptr;                  // first config after "boot"
  outputs = new ScriptSet(); integrations = new ScriptSet();
  timezoneRule = nullptr; localTimeDiff = 0; PVoutput = nullptr; simsolar = nullptr;
  delete[] deviceName; deviceName = charstar("IotaWatt");
  putFile("/tables.txt", tablesText);
}
void tearDown(void){}

static const char* FULL = R"({
 "format":2, "timezone":"-5", "update":"MAJOR", "logdays":30,
 "device":{"name":"house","version":5,"channels":"15","burden":[0,20,20,20,20,20,20,20,20,20,20,20,20,20,20],
           "httpsproxy":"http://proxy.lan"},
 "dstrule":{"adj":60,"utc":false,"begin":{"month":3,"weekday":1,"instance":2,"time":120},
            "end":{"month":11,"weekday":1,"instance":1,"time":120}},
 "inputs":[
   {"channel":0,"name":"Volts","type":"VT","model":"TDC DA-10-09","cal":9.8,"phase":1.14},
   {"channel":1,"name":"Main1","type":"CT","model":"SCT013-000","turns":2000,"cal":100,"phase":2.7,"vchan":0,"signed":true},
   {"channel":2,"name":"Dryer","type":"CT","model":"AcuCT-H040-50","turns":"1000","phase":1,"vchan":0,"double":true,"reverse":true},
   null,null,null,null,null,null,null,null,null,null,null,null],
 "outputs":[{"name":"Total","units":"Watts","script":"@1+@2"},{"name":"Voltage","units":"Volts","script":"@0"}],
 "integrators":[{"name":"solar","units":"Wh","script":"@1"}],
 "influxdb2":{"type":"influxdb2","url":"http://influx.lan:8086","bucket":"b","orgid":"0123456789abcdef"},
 "pvoutput":{"type":"pvoutput","apikey":"x","systemid":12345,"outputs":[]},
 "simsolar":{"sunrise":360,"sunset":1200,"power":"4000"}
})";

static void test_full_config(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  TEST_ASSERT_EQUAL_STRING("house", deviceName);
  TEST_ASSERT_EQUAL_INT32(-300, localTimeDiff);
  TEST_ASSERT_EQUAL_STRING("http://proxy.lan", HTTPSproxy);
  TEST_ASSERT_NOT_NULL(timezoneRule);
  TEST_ASSERT_EQUAL_INT(3, timezoneRule->begPeriod.month); TEST_ASSERT_EQUAL_INT(2, timezoneRule->begPeriod.instance);
  TEST_ASSERT_EQUAL_INT(11, timezoneRule->endPeriod.month); TEST_ASSERT_EQUAL_INT(60, timezoneRule->adjMinutes);
  TEST_ASSERT_EQUAL_UINT32(30, Current_log.setDays(30));
  TEST_ASSERT_EQUAL_INT(15, maxInputs);
  IotaInputChannel* v = inputChannel[0]; IotaInputChannel* c1 = inputChannel[1]; IotaInputChannel* c2 = inputChannel[2];
  TEST_ASSERT_EQUAL_STRING("Volts", v->_name);  TEST_ASSERT_EQUAL_INT(channelTypeVoltage, v->_type);
  TEST_ASSERT_EQUAL_STRING("Main1", c1->_name); TEST_ASSERT_EQUAL_INT(channelTypePower, c1->_type);
  TEST_ASSERT_EQUAL_FLOAT(2000.0f / 20.0f, c1->_calibration);         // turns / burden overrides cal
  TEST_ASSERT_TRUE(c1->_signed);
  TEST_ASSERT_EQUAL_FLOAT(1000.0f / 20.0f, c2->_calibration);         // quoted "1000"
  TEST_ASSERT_TRUE(c2->_double); TEST_ASSERT_TRUE(c2->_reverse);
  TEST_ASSERT_EQUAL_FLOAT(2.0f, c2->_vmult);                          // double: vmult x2
  TEST_ASSERT_FALSE(inputChannel[3]->isActive());
  TEST_ASSERT_EQUAL_INT(2, outputs->count());
  TEST_ASSERT_NOT_NULL(outputs->script("Total"));
  TEST_ASSERT_EQUAL_INT(1, integrations->count());
  TEST_ASSERT_TRUE(hostUploaders.count("influxDB2"));
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"influxdb2\",\"url\":\"http://influx.lan:8086\",\"bucket\":\"b\",\"orgid\":\"0123456789abcdef\"}",
                           hostUploaders["influxDB2"]->lastConfig.c_str());
  TEST_ASSERT_FALSE(hostUploaders.count("Emoncms"));
  TEST_ASSERT_NOT_NULL(PVoutput);
  TEST_ASSERT_TRUE(PVoutput->lastConfig.find("\"systemid\":12345") != std::string::npos);
  TEST_ASSERT_NOT_NULL(simsolar);
  TEST_ASSERT_EQUAL_INT(360, simsolar->sunrise); TEST_ASSERT_EQUAL_UINT32(4000, simsolar->cfgPower);
  TEST_ASSERT_EQUAL_STRING("[0,20,20,20,20,20,20,20,20,20,20,20,20,20,20]", hostSpiffs["/config/device/burden.txt"].c_str());
}

// Phase arrays come from tables.txt; values are stored x100.
static void test_phase_tables(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  IotaInputChannel* c1 = inputChannel[1];                             // SCT013-000
  TEST_ASSERT_NOT_NULL(c1->_p50); TEST_ASSERT_NOT_NULL(c1->_p60);
  TEST_ASSERT_EQUAL_INT16(310, c1->_p50[0]); TEST_ASSERT_EQUAL_INT16(400, c1->_p50[1]);
  TEST_ASSERT_EQUAL_INT16(270, c1->_p60[0]);
  IotaInputChannel* v = inputChannel[0];                              // TDC DA-10-09: p60 [1.14]
  TEST_ASSERT_NOT_NULL(v->_p60);
  TEST_ASSERT_EQUAL_INT16_MESSAGE(114, v->_p60[0], "TDC DA-10-09 must not get TDC DA-10-09-E6's table");
  TEST_ASSERT_NULL(v->_p50);
}

static void test_older_tables_name_only_missing_models(void){
  putFile("/tables.txt", R"({"VT":[{"model":"TDC DA-10-09","p60":[1.14]}],"CT":[{"model":"SCT013-000","p50":[3.1]}]})");
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_NOT_NULL(inputChannel[0]->_p60);
  TEST_ASSERT_NOT_NULL(inputChannel[1]->_p50);
  int warnings = 0;
  for(auto& line : hostLog) if(line.find("tables.txt") != std::string::npos){
    TEST_ASSERT_EQUAL_STRING("Config: no phase tables in /tables.txt for AcuCT-H040-50.", line.c_str());
    ++warnings;
  }
  TEST_ASSERT_EQUAL_INT(1, warnings);
}

// getPhase(): pick the phase-correction segment from the table by current (CT) or voltage (VT).
static void test_phase_lookup_by_current(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  IotaInputChannel* c1 = inputChannel[1];                              // SCT013-000 p60 [2.7,4,2.6,8,2.5,12,...,44,2.1]
  inputChannel[0]->dataBucket.Hz = 60;
  TEST_ASSERT_EQUAL_FLOAT(2.7f, c1->getPhase(1.0f));
  TEST_ASSERT_EQUAL_FLOAT(2.6f, c1->getPhase(5.0f));
  TEST_ASSERT_EQUAL_FLOAT(2.5f, c1->getPhase(8.0f));                   // at a breakpoint: next segment
  TEST_ASSERT_EQUAL_FLOAT(2.1f, c1->getPhase(100.0f));
  TEST_ASSERT_EQUAL_FLOAT(2.1f, c1->getPhase(400.0f));                 // > 327.67 A: still the last segment
  TEST_ASSERT_EQUAL_FLOAT(2.1f, c1->getPhase(5000.0f));
  inputChannel[0]->dataBucket.Hz = 50;
  TEST_ASSERT_EQUAL_FLOAT(3.1f, c1->getPhase(1.0f));                   // 50 Hz table
}

static void test_burden_file_in_spiffs_wins(void){
  hostSpiffs["/config/device/burden.txt"] = "[0,24,10]";
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_EQUAL_FLOAT(24.0f, inputChannel[1]->_burden);
  TEST_ASSERT_EQUAL_FLOAT(2000.0f / 24.0f, inputChannel[1]->_calibration);
}

static void test_short_burden_list_on_reload(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_FLOAT(20, inputChannel[1]->_burden);

  hostSpiffs["/config/device/burden.txt"] = "[0]";
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_EQUAL_FLOAT(2000.0f / 24, inputChannel[1]->_calibration);
  TEST_ASSERT_EQUAL_FLOAT(0, inputChannel[0]->_burden);
}

static void test_channel_count_change_restarts(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  std::string fewer = FULL; fewer.replace(fewer.find("\"channels\":\"15\""), 15, "\"channels\":\"14\"");
  putFile("/config.txt", fewer);
  activate(Legacy, false, false);
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);                             // B13 (report only): 14|15 is still 15
}

static void test_comments_accepted(void){
  std::string c = FULL; c.insert(1, " /* edited by hand */ ");
  c.insert(c.find("\"outputs\""), "/* outputs follow */\n ");
  for(const char* tail : {" /* unterminated", " // notes\n{}", " /", " /* notes */ junk"}){
    putFile("/config.txt", c + tail);
    TEST_ASSERT_FALSE(activate(Legacy, false, false));
  }
  c += " /* calibration notes */ // more notes";
  putFile("/config.txt", c);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_EQUAL_INT(2, outputs->count());
}

static void test_unquoted_value_is_rejected_and_kept(void){
  std::string bad = FULL; bad.replace(bad.find("\"MAJOR\""), 7, "MAJOR");
  putFile("/config.txt", bad);
  putFile("/config-1.txt", FULL);
  TEST_ASSERT_FALSE(activate(Legacy, false, false));
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING(bad.c_str(), getFile("/config.txt").c_str()); // B14: left untouched
  String active;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).read(configSource(), active));
  TEST_ASSERT_EQUAL_STRING(FULL, active.c_str());
}

static void test_out_of_range_values(void){
  std::string c = FULL;
  c.replace(c.find("\"vchan\":0,\"signed\""), 9, "\"vchan\":99");
  c.replace(c.find("\"burden\":"), 9, "\"chanaddr\":[40,1,2],\"chanaref\":[9,9,9],\"burden\":");
  putFile("/config.txt", c);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_EQUAL_UINT8(0, inputChannel[1]->_vchannel);             // B26: out of range -> 0, logged
  TEST_ASSERT_EQUAL_UINT8(0, inputChannel[0]->_addr);                 // B30: 40 rejected, default kept
  TEST_ASSERT_EQUAL_UINT8(1, inputChannel[1]->_addr);
  TEST_ASSERT_EQUAL_UINT8(9, inputChannel[2]->_aRef);                 // B7: chanaref applied
  bool vlog = false, alog = false;
  for(auto& l : hostLog){ vlog |= l.find("voltage reference 99") != std::string::npos; alog |= l.find("chanaddr[0] = 40") != std::string::npos; }
  TEST_ASSERT_TRUE(vlog); TEST_ASSERT_TRUE(alog);
}

// B125: values the sampling code uses as indexes or multipliers are checked: chanaref over 15 (it
// indexes a 2-entry table), a phase beyond +-90 degrees (the sample shift then read outside the sample
// buffer), NaN or infinite phase, vmult and refvolts (NaN stayed in the data log's sums until a restart).
static void test_sampling_values_checked(void){
  std::string c = FULL;
  c.replace(c.find("\"vchan\":0,\"signed\""), 8, "\"phase\":400,\"vphase\":\"nan\",\"vmult\":\"inf\",\"vchan\":0");
  c.replace(c.find("\"burden\":"), 9, "\"chanaref\":[9,40,9],\"refvolts\":\"nan\",\"burden\":");
  float vref = VrefVolts;
  putFile("/config.txt", c);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_TRUE_MESSAGE(inputChannel[1]->_aRef <= 15, "chanaref 40 applied");
  TEST_ASSERT_EQUAL_UINT8(9, inputChannel[2]->_aRef);
  TEST_ASSERT_TRUE_MESSAGE(fabs(inputChannel[1]->_phase) <= 90, "phase 400 applied");
  TEST_ASSERT_TRUE_MESSAGE(std::isfinite(inputChannel[1]->_vphase), "vphase NaN applied");
  TEST_ASSERT_TRUE_MESSAGE(std::isfinite(inputChannel[1]->_vmult), "vmult inf applied");
  TEST_ASSERT_EQUAL_FLOAT_MESSAGE(vref, VrefVolts, "refvolts NaN applied");
  TEST_ASSERT_TRUE(configInputs(R"([{"channel":0,"type":"VT","phase":-91,"vphase":-361},
                                   {"channel":1,"type":"CT","phase":91,"vphase":361}])"));
  for(int i : {0, 1}){
    TEST_ASSERT_EQUAL_FLOAT(0, inputChannel[i]->_phase);
    TEST_ASSERT_EQUAL_FLOAT(0, inputChannel[i]->_vphase);
  }
}

// "ntp" device setting: trimmed text, blank/missing/wrong type = automatic (nullptr), cleared on reload.
static void test_ntp_setting(void){
  struct { const char* device; const char* expect; } cases[] = {
    {"{\"ntp\":\"ntp.lan\"}", "ntp.lan"},
    {"{\"ntp\":\"  ntp1.lan, 10.0.0.1  \"}", "ntp1.lan, 10.0.0.1"},
    {"{\"ntp\":\"\"}", nullptr}, {"{\"ntp\":\"   \"}", nullptr}, {"{}", nullptr},
    {"{\"ntp\":null}", nullptr}, {"{\"ntp\":[\"a\"]}", nullptr}, {"{\"ntp\":{}}", nullptr},
    {"{\"ntp\":12345}", "12345"},                                      // number: its text (jStr), harmless
  };
  for(auto& c : cases){
    setUp();
    putFile("/config.txt", (std::string("{\"device\":") + c.device + "}").c_str());
    activate(Legacy, false, false);
    if(c.expect) TEST_ASSERT_EQUAL_STRING_MESSAGE(c.expect, ntpServers, c.device);
    else TEST_ASSERT_NULL_MESSAGE(ntpServers, c.device);
  }
  setUp();                                                             // removing the setting clears it
  putFile("/config.txt", "{\"device\":{\"ntp\":\"ntp.lan\"}}"); activate(Legacy, false, false);
  putFile("/config.txt", "{\"device\":{\"name\":\"house\"}}"); activate(Legacy, false, false);
  TEST_ASSERT_NULL(ntpServers);
}

// "ntpinterval" device setting (upstream #368): seconds, 300..86400, default 3600; junk = default.
static void test_ntpinterval_setting(void){
  struct { const char* device; uint32_t expect; } cases[] = {
    {"{}", 3600}, {"{\"ntpinterval\":900}", 900}, {"{\"ntpinterval\":\"600\"}", 600},
    {"{\"ntpinterval\":10}", 300}, {"{\"ntpinterval\":-5}", 300}, {"{\"ntpinterval\":999999}", 86400},
    {"{\"ntpinterval\":0}", 3600}, {"{\"ntpinterval\":\"x\"}", 3600}, {"{\"ntpinterval\":null}", 3600},
    {"{\"ntpinterval\":[1]}", 3600}, {"{\"ntpinterval\":1e9}", 86400},
  };
  for(auto& c : cases){
    setUp(); timeSynchInterval = 1;                                    // must be set either way
    putFile("/config.txt", (std::string("{\"device\":") + c.device + "}").c_str());
    activate(Legacy, false, false);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(c.expect, timeSynchInterval, c.device);
  }
}

// "sdwebui" device setting: true/"true"/1 turns the SD override on; anything else (or missing) is off.
static void test_sdwebui_setting(void){
  struct { const char* device; bool expect; } cases[] = {
    {"{\"sdwebui\":true}", true}, {"{\"sdwebui\":\"true\"}", true}, {"{\"sdwebui\":1}", true},
    {"{\"sdwebui\":false}", false}, {"{\"sdwebui\":\"false\"}", false}, {"{\"sdwebui\":0}", false},
    {"{}", false}, {"{\"sdwebui\":null}", false}, {"{\"sdwebui\":[1]}", false}, {"{\"sdwebui\":\"yes\"}", false},
  };
  for(auto& c : cases){
    setUp(); webuiFromSD = !c.expect;                                  // must be set either way
    putFile("/config.txt", (std::string("{\"device\":") + c.device + "}").c_str());
    activate(Legacy, false, false);
    TEST_ASSERT_EQUAL_MESSAGE(c.expect, webuiFromSD, c.device);
  }
}

static void test_device_theme_reload(){
  for(auto value : {R"("a-123456789012345678901")", R"("a-1234567890123456789012")",
                    R"("board\u0000x")", R"("../a")", R"("recovery")", "false", "null", ""}){
    setUp(); strcpy(Theme::device, "old");
    std::string key = *value ? std::string("\"theme\":") + value : "";
    putFile("/config.txt", ("{\"device\":{" + key + "}}").c_str());
    TEST_ASSERT_TRUE(activate(Legacy, false, false));
    bool valid = !strcmp(value, R"("a-123456789012345678901")");
    TEST_ASSERT_EQUAL_STRING(valid ? "a-123456789012345678901" : "", Theme::device);
    int warnings = 0;
    for(auto& l : hostLog) if(l.find("invalid theme") != std::string::npos) ++warnings;
    TEST_ASSERT_EQUAL_INT_MESSAGE(!valid && *value, warnings, value);
  }
}

// Roaming is opt-in, including after a config reload.
static void test_roam_setting(void){
  struct { const char* device; bool expect; } cases[] = {
    {"{}", false}, {"{\"roam\":true}", true}, {"{\"roam\":false}", false}, {"{\"roam\":\"false\"}", false},
    {"{\"roam\":0}", false}, {"{\"roam\":null}", false}, {"{\"roam\":\"no\"}", false},
  };
  for(auto& c : cases){
    setUp(); wifiRoam = !c.expect;
    putFile("/config.txt", (std::string("{\"device\":") + c.device + "}").c_str());
    activate(Legacy, false, false);
    TEST_ASSERT_EQUAL_MESSAGE(c.expect, wifiRoam, c.device);
  }
}

static void test_minimal_and_wrong_types(void){
  const char* cases[] = {
    "{}",
    "{\"device\":{}}",
    "{\"inputs\":[1,\"a\",[2],{\"channel\":\"zero\"}],\"outputs\":[1,null,{}]}",
    "{\"outputs\":[{\"name\":1,\"units\":2,\"script\":3}]}",
  };
  for(const char* c : cases){
    setUp();
    putFile("/config.txt", c);
    TEST_ASSERT_TRUE(activate(Legacy, false, false));
    TEST_ASSERT_NOT_NULL_MESSAGE(outputs, c);                         // B28: never null
    TEST_ASSERT_EQUAL_INT_MESSAGE(15, maxInputs, c);                  // B42: channels always exist
  }
  putFile("/config.txt", "{\"device\":5,\"inputs\":{\"a\":1},\"outputs\":\"x\",\"integrators\":7,\"dstrule\":[1],\"pvoutput\":\"no\"}");
  TEST_ASSERT_FALSE(activate(Legacy, false, false)); // wrong section types must not replace the running config
  TEST_ASSERT_NOT_NULL(outputs);
  TEST_ASSERT_EQUAL_INT(15, maxInputs);
}

// What doesn't fit, is empty or can't be read to its end is no table: half of one is a wrong phase.
static void test_tables_array_longer_than_100_chars(void){
  // configMasterPhaseArray copies each array into a 100-byte buffer (B44).
  std::string c = FULL; c.replace(c.find("\"SCT013-000\""), 12, "\"Long\"");
  // Keep both other models present so only a failure reading Long can warn.
  const std::string head = R"({"VT":[{"model":"TDC DA-10-09","p60":[1.14]}],"CT":[{"model":"AcuCT-H040-50","p60":[1.5]},{"model":"Long","p60":[)";
  const std::string fits = std::string(95, ' ') + "2.75";                      // 99 characters
  auto phase = [&](const std::string& arr, bool badEnd = false){
    setUp();
    std::string t = arr + "]}]}";
    if(badEnd) t = std::string(512 - head.size() - 99, ' ').append(head) + t;  // the 100th begins a sector
    else t = head + t;
    putFile("/tables.txt", t);
    if(badEnd) SD.data("/tables.txt")->badSectors.insert(1);
    putFile("/config.txt", c);
    TEST_ASSERT_TRUE(activate(Legacy, false, false));
    int said = 0;
    for(auto& l : hostLog) said += l.find("tables.txt") != std::string::npos;
    TEST_ASSERT_EQUAL_INT(inputChannel[1]->_p60 ? 0 : 1, said);
    return inputChannel[1]->_p60 ? inputChannel[1]->_p60[0] : -1;
  };
  TEST_ASSERT_EQUAL_INT(275, phase(fits));
  TEST_ASSERT_EQUAL_INT(-1, phase(" " + fits));
  TEST_ASSERT_EQUAL_INT(-1, phase(fits, true));
  TEST_ASSERT_EQUAL_INT(-1, phase(""));
  TEST_ASSERT_EQUAL_INT(-1, phase(std::string(25000, ',')));                   // 50 KB: no memory, every boot
  TEST_ASSERT_EQUAL_INT(275, phase(fits));
  noMemory = true;
  TEST_ASSERT_TRUE(configMasterPhaseArray());
  noMemory = false;
  TEST_ASSERT_NULL(inputChannel[1]->_p60);
}

// B126: a tables.txt whose "p50": isn't followed by its own array: the size was counted up to the first
// "]" (2 entries) but the copy took the next "[" (here 30 values) and wrote past the master array. And an
// even-length array let lookupPhase() read past its end.
static void test_tables_hostile(void){
  std::string thirty; for(int i = 0; i < 30; i++) thirty += (i ? "," : "") + std::to_string(i + 1);
  std::string t = "{\"version\":\"9.9.9\",\"CT\":[{\"model\":\"Odd\",\"p50\":0],\"x\":[" + thirty + "],\"p60\":[1.5,10]}]}";
  putFile("/tables.txt", t);
  std::string c = FULL; c.replace(c.find("\"SCT013-000\""), 12, "\"Odd\"");
  putFile("/config.txt", c);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));                          // ASan: no write past the array
  int16_t* p60 = inputChannel[1]->_p60;
  TEST_ASSERT_NOT_NULL(p60);
  TEST_ASSERT_EQUAL_INT16(150, p60[0]);
  TEST_ASSERT_EQUAL_INT16_MESSAGE(0, p60[1], "an even-length array must end after an odd number of values");
  TEST_ASSERT_FLOAT_WITHIN(0.01, 1.5, inputChannel[1]->lookupPhase(p60, 50));
}

// A sector of tables.txt that can't be read inside an array hung every boot: the scan for its "]" never
// ended. The model in it has no table then, the others keep theirs, and one message says so.
static void test_tables_unreadable_sector(void){
  putFile("/tables.txt", "{\"version\":\"9.9.9\",\"CT\":[{\"model\":\"AcuCT-H040-50\",\"p60\":[1.5]}," + std::string(380, ' ') +
                         "{\"model\":\"SCT013-000\",\"p60\":[2.7," + std::string(100, ' ') + "4,2.6]}]}");
  putFile("/config.txt", FULL);
  SD.data("/tables.txt")->badSectors.insert(1);
  alarm(10);                                                                 // it hung here
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  alarm(0);
  TEST_ASSERT_TRUE(inputChannel[1]->isActive());
  TEST_ASSERT_NULL(inputChannel[1]->_p60);
  TEST_ASSERT_EQUAL_INT16(150, inputChannel[2]->_p60[0]);
  int said = 0;
  for(auto& l : hostLog) said += l.find("tables.txt") != std::string::npos;
  TEST_ASSERT_EQUAL_INT(1, said);
}

// B137: a config whose inputs array gets shorter leaves the channels past its end measuring with their old
// settings (name, calibration, active). They are reset now.
// B13: the input count is the board's MAXINPUTS; the config's "channels" (7, "15", 99 or none) doesn't
// change it, and a later config saying something else doesn't restart the device.
// B144: with passwords set, a configuration with another device name (a restored backup) keeps the
// current name: it is the Digest realm the password hashes were made with, so a new one locked both
// logins out. Without passwords the name changes as before.
static void test_name_kept_while_passwords_set(void){
  static uint8_t hash[16];
  putFile("/config.txt", FULL);                                // "name":"house"
  adminH1 = hash;
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  adminH1 = nullptr;
  TEST_ASSERT_EQUAL_STRING_MESSAGE("IotaWatt", deviceName, "the device was renamed with passwords set");
  bool said = false; for(auto& l : hostLog) said |= l.find("name stays IotaWatt") != std::string::npos;
  TEST_ASSERT_TRUE(said);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));                   // no passwords: renamed as before
  TEST_ASSERT_EQUAL_STRING("house", deviceName);
}

// A blank or unusable name must never leave deviceName NULL: Wi-Fi reads it on
// every boot, so the meter couldn't start until its card was edited.
static void test_blank_name_is_ignored(void){
  for(const char* name : {"\"\"", "{}", "[]", "null", "\"\\u0000\"", "\"\\u0000x\""}){
    putFile("/config.txt", std::string("{\"device\":{\"name\":") + name + "}}");
    TEST_ASSERT_TRUE_MESSAGE(activate(Legacy, false, false), name);
    TEST_ASSERT_NOT_NULL_MESSAGE(deviceName, name);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("IotaWatt", deviceName, name);
  }
}

static void test_channels_is_the_board_count(void){
  for(const char* ch : {"\"channels\":7,", "\"channels\":\"15\",", "\"channels\":99,", ""}){
    for(auto& u : hostUploaders) delete u.second;
    hostUploaders.clear(); maxInputs = 0; inputChannel = nullptr; ESP.restarts = 0;
    std::string c = FULL;
    const std::string from = "\"channels\":\"15\",";
    size_t at = c.find(from);
    TEST_ASSERT_TRUE(at != std::string::npos);
    c.replace(at, from.size(), ch);
    putFile("/config.txt", c);
    TEST_ASSERT_TRUE_MESSAGE(activate(Legacy, false, false), ch);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("house", deviceName, ch);          // the device section was read
    TEST_ASSERT_EQUAL_INT_MESSAGE(MAXINPUTS, maxInputs, ch);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, ESP.restarts, ch);
  }
}

static void test_shorter_inputs_reset_the_rest(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_TRUE(inputChannel[2]->_active);
  std::string c = FULL;
  size_t a = c.find("\"inputs\":[");
  size_t b = c.find("\"outputs\":");
  TEST_ASSERT_TRUE(a != std::string::npos && b != std::string::npos && a < b);
  c.replace(a, b - a,
    "\"inputs\":[{\"channel\":0,\"name\":\"Volts\",\"type\":\"VT\",\"model\":\"TDC DA-10-09\",\"cal\":9.8,\"phase\":1.14},"
    "{\"channel\":1,\"name\":\"Main1\",\"type\":\"CT\",\"model\":\"SCT013-000\",\"turns\":2000,\"cal\":100,\"phase\":2.7,\"vchan\":0,\"signed\":true}],\n ");
  putFile("/config.txt", c);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_TRUE_MESSAGE(inputChannel[1]->_active, "channel 1 was reset as well");
  TEST_ASSERT_FALSE_MESSAGE(inputChannel[2]->_active, "channel 2 kept measuring with its old settings");
  TEST_ASSERT_NULL_MESSAGE(inputChannel[2]->_name, "channel 2 kept its old name");
}

// Saving a config in the web UI reloads it; on an 80 KB device a leak per reload adds up.
static void test_reload_does_not_leak(void){
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(activate(Legacy, false, false));
  TEST_ASSERT_TRUE(activate(Legacy, false, false));                     // warm up: first-time allocations
  hostLog.clear(); hostLog.reserve(64);                          // the harness keeps log lines: not a leak
  long before = liveAllocs.load();
  for(int i = 0; i < 50; i++){ TEST_ASSERT_TRUE(activate(Legacy, false, false)); hostLog.clear(); }
  long grown = liveAllocs.load() - before;
  printf("live allocations after 50 reloads: %+ld\n", grown);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(0, (int32_t)grown, "allocations leaked per config reload");
}

static void test_reject_scalar_prefixes(){
  unsigned accepted = 0;
  for(const char* bad : {R"([{"channel":0"name":"Main"}])", "[trueoops]", "[0:1]"}){
    putFile("/section", bad);
    auto file = SdMedia::open("/section");
    accepted += validSection(file,0,strlen(bad),true,false);
  }
  TEST_ASSERT_EQUAL_UINT(0,accepted);
}

static void test_section_parser_matches_arduinojson(){
  // Mutate the interior of real section spans (the splitter supplies the
  // outer delimiters). ArduinoJson also accepts a prefix, so check EOF.
  putFile("/config.txt", FULL);
  auto config = SdMedia::open("/config.txt");
  JsonDocument summary;
  TEST_ASSERT_FALSE(deserializeJson(summary,configSummary(config,config.size())));
  uint32_t seed = 1307;
  auto rnd = [&](){ seed = seed * 1664525u + 1013904223u; return seed >> 8; };
  const char bytes[] = "{}[]\"\\,:0123456789+-.eEtruefalsnux /*";
  unsigned cases = 0, mismatches = 0;
  for(JsonPair pair : summary.as<JsonObject>()){
    JsonArray loc = pair.value().as<JsonArray>();
    if(loc.isNull()) continue;
    std::string fixture(FULL + loc[0].as<unsigned>(),loc[1].as<unsigned>());
    TEST_ASSERT_GREATER_THAN(2,fixture.size());
    for(int i=0;i<900;i++){
      std::string text = fixture;
      size_t at = 1 + rnd() % (text.size()-2);
      char c = bytes[rnd() % (sizeof bytes - 1)];
      if(i%3 == 0) text.insert(at,1,c);
      else if(i%3 == 1) text.erase(at,1);
      else text[at] = c;
      putFile("/section",text);
      auto file = SdMedia::open("/section");
      JsonDocument doc;
      bool expected = !deserializeJson(doc,file) && file.position() == text.size();
      bool actual = validSection(file,0,text.size(),false,false);
      if(expected != actual && ++mismatches <= 5)
        printf("case %u expected %d at %zu: %s\n",cases,expected,at,text.c_str());
      ++cases;
    }
  }
  // Top-level scalars pass through configSummary before ArduinoJson;
  // also compare the original bytes through the section reader.
  for(const char* gap : {" ","\n","\t","\r\n","  \t "}){
    for(const char* value : {"12","true","-1","1e3","0.2"}){
      for(size_t at=1; at<strlen(value); ++at){
        std::string text = "{\"a\": " + std::string(value).insert(at,gap) + "}";
        JsonDocument doc;
        bool expected = !deserializeJson(doc,text);
        putFile("/config.txt",text);
        auto file = SdMedia::open("/config.txt");
        ConfigFile source;
        bool accepted = source.open(Legacy) && source.parse();
        if(accepted != expected || validSection(file,0,text.size(),false,true) != expected) ++mismatches;
        ++cases;
      }
    }
  }
  printf("section mutations: %u, disagreements: %u\n",cases,mismatches);
  TEST_ASSERT_GREATER_THAN(5000,cases);
  TEST_ASSERT_EQUAL_UINT(0,mismatches);
}

// Top-level bytes reach ArduinoJson through configSummary, which used to
// drop whitespace and so joined "1 2" into 12. Mutate the root object's own
// bytes (outside sections): whitespace and comments inside and between
// tokens, and single-byte edits; compare the whole config path with a full
// parse that must consume the input.
static void test_top_level_matches_arduinojson(){
  std::string fixture = FULL;
  std::vector<size_t> top;
  int depth = 0; bool quoted = false;
  for(size_t i=0; i<fixture.size(); ++i){
    char c = fixture[i];
    if(depth == 1) top.push_back(i);
    if(quoted){ if(c == '\\') ++i; else if(c == '"') quoted = false; continue; }
    if(c == '"') quoted = true;
    else if(c == '{' || c == '[') ++depth;
    else if(c == '}' || c == ']') --depth;
  }
  TEST_ASSERT_GREATER_THAN(100, top.size());
  const char* gaps[] = {" ", "\n", "\t", "\r\n", "/**/", "// x\n", " /* y */ "};
  const char bytes[] = "{}[]\",:0123456789+-.eEtruefalsnux /*";
  uint32_t seed = 2026;
  auto rnd = [&](){ seed = seed * 1664525u + 1013904223u; return seed >> 8; };
  unsigned cases = 0, mismatches = 0, joined = 0;
  for(int i=0; i<4000; ++i){
    std::string text = fixture;
    size_t at = top[rnd() % top.size()];
    switch(i % 4){
      case 0: case 1: text.insert(at, gaps[rnd() % 7]); break;
      case 2: text.insert(at, 1, bytes[rnd() % (sizeof bytes - 1)]); break;
      case 3: text[at] = bytes[rnd() % (sizeof bytes - 1)]; break;
    }
    JsonDocument doc;
    bool expected = !deserializeJson(doc, "[" + text + "\n]") && doc.size() == 1;
    putFile("/config.txt", text);
    ConfigFile config;
    bool actual = config.open(Legacy) && config.parse();
    if(!expected) ++joined;
    if(actual != expected && ++mismatches <= 5) printf("top case %d expected %d: ...%s...\n", i, expected,
                                                       text.substr(at > 20 ? at-20 : 0, 50).c_str());
    ++cases;
  }
  // Neon r4: separated scalars at the top level.
  for(const char* text : {"{\"timezone\": 1 2}", "{\"a\":tr ue}", "{\"a\":1/**/2}", "{\"a\":-\n1}"}){
    putFile("/config.txt", text);
    ConfigFile config;
    if(config.open(Legacy) && config.parse()){ ++mismatches; printf("accepted %s\n", text); }
    ++cases;
  }
  printf("top-level mutations: %u (%u invalid), disagreements: %u\n", cases, joined, mismatches);
  TEST_ASSERT_EQUAL_UINT(0, mismatches);
}

static void test_comment_boundaries_match_arduinojson(){
  // Insert comments around punctuation outside strings, including both
  // ends of the root. Frame the oracle so it must consume the suffix.
  std::string fixture = FULL;
  std::vector<size_t> boundaries;
  bool quoted = false;
  for(size_t i=0; i<fixture.size(); ++i){
    if(quoted && fixture[i] == '\\'){ ++i; continue; }
    if(fixture[i] == '"') quoted = !quoted;
    if(!quoted && strchr("{}[],:",fixture[i])){
      boundaries.push_back(i); boundaries.push_back(i+1);
    }
  }
  uint32_t seed = 491;
  unsigned mismatches = 0;
  for(int i=0; i<1200; ++i){
    seed = seed * 1664525u + 1013904223u;
    std::string text = fixture;
    text.insert(boundaries[(seed >> 8) % boundaries.size()], i%2 ? "/* ] } */" : "// { [\n");
    if(i%3 == 0) text += " // notes";
    if(i%3 == 1) text += " /* notes */";
    if(i%5 == 0) text += "\n!";
    JsonDocument doc;
    bool expected = !deserializeJson(doc, "[" + text + "\n]") && doc.size() == 1;
    putFile("/config.txt",text);
    ConfigFile config;
    bool actual = config.open(Legacy) && config.parse();
    if(actual != expected) ++mismatches;
  }
  printf("comment mutations: 1200, disagreements: %u\n",mismatches);
  TEST_ASSERT_EQUAL_UINT(0,mismatches);
}

static void test_fuzz_mutated_config(void){
  uint32_t seed = 8080;
  auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
  const char junk[] = "{}[]\",:0123456789-.ae \n/*";
  for(int iter = 0; iter < 1500; iter++){
    setUp();
    std::string c = FULL;
    int edits = 1 + rnd() % 6;
    for(int e = 0; e < edits; e++){
      size_t at = rnd() % c.size();
      switch(rnd() % 3){
        case 0: c.erase(at, 1 + rnd() % 8); break;
        case 1: c.insert(at, 1, junk[rnd() % (sizeof(junk) - 1)]); break;
        default: c[at] = junk[rnd() % (sizeof(junk) - 1)];
      }
    }
    putFile("/config.txt", c);
    activate(Legacy, false, false);
    TEST_ASSERT_NOT_NULL(outputs);
  }
}

// B94: the SD stand-in's File::find() matches as Arduino's findMulti() does, overlapping prefixes too
// (the tables lookup by model depends on it).
static void test_stand_in_find(void){
  auto open = [](const char* s){ auto f = SD.create("/find.txt"); f->writeAt(0, (const uint8_t*)s, strlen(s)); f->size = strlen(s); return SD.open("/find.txt"); };
  File f = open("xxaaabyy"); TEST_ASSERT_TRUE(f.find("aab")); f.close();
  f = open("abababc");      TEST_ASSERT_TRUE(f.find("ababc")); f.close();
  f = open("aaaa");         TEST_ASSERT_FALSE(f.find("aab")); f.close();
  f = open("aXbb");         TEST_ASSERT_FALSE(f.findUntil("bb", 2, "X", 1)); f.close();
  SD.remove("/find.txt");
}

static void test_config_stack_boundaries(){
  // The root is summarized separately. Exercise the deepest scalar in a section.
  for(int depth : {10,11}){
    putFile("/config.txt", "{\"nested\":" + std::string(depth,'[') + "1" + std::string(depth,']') + "}");
    TEST_ASSERT_EQUAL(depth == 10, activate(Legacy,false,false));
  }
  // Every channel needs a distinct phase-table row. A surplus channel is ignored.
  std::string inputs, table;
  for(int i=0; i<=15; ++i){
    auto n = std::to_string(i);
    if(i) inputs += ',';
    inputs += "{\"channel\":" + n + ",\"type\":\"VT\",\"model\":\"m" + n + "\"}";
    table += "{\"model\":\"m" + n + "\",\"p60\":[" + n + "]}";
    if(i < 14) continue;
    putFile("/tables.txt",table);
    putFile("/config.txt", "{\"device\":{\"version\":5},\"inputs\":[" + inputs + "]}");
    TEST_ASSERT_TRUE(activate(Legacy,false,false));
    TEST_ASSERT_EQUAL(15,maxInputs);
    TEST_ASSERT_NOT_NULL(inputChannel[14]->_p60);
    TEST_ASSERT_EQUAL(1400,*inputChannel[14]->_p60);
  }
}

static void test_integrations_cannot_recurse(){
  // A reload must not bind to the old list or to another row of the new list.
  TEST_ASSERT_TRUE(configIntegrators(R"([{"name":"a","units":"Wh","script":"#1"}])"));
  TEST_ASSERT_TRUE(configIntegrators(R"([{"name":"a","units":"Wh","script":"!a"},{"name":"b","units":"Wh","script":"!a"}])"));
  auto* a = static_cast<integrator*>(integrations->first()->getParm());
  a->value = 17;
  IotaLogRecord now{};
  for(auto* script=integrations->first(); script; script=script->next()){
    TEST_ASSERT_EQUAL_DOUBLE(0, script->run(nullptr,&now,Watts));
    TEST_ASSERT_EQUAL(0,a->lastMethod);
  }
}

// B124: configIntegrators() bumps integrationsGeneration when the list's names or order change (scripts
// hold indexes into it), and not when it's the same list again.
static void test_integrations_generation(void){
  configIntegrators("[{\"name\":\"a\",\"units\":\"Wh\",\"script\":\"@1\"},{\"name\":\"b\",\"units\":\"Wh\",\"script\":\"@1\"}]");
  uint32_t g = integrationsGeneration;
  configIntegrators("[{\"name\":\"a\",\"units\":\"Wh\",\"script\":\"@1\"},{\"name\":\"b\",\"units\":\"Wh\",\"script\":\"@1\"}]");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(g, integrationsGeneration, "the same list changed the generation");
  configIntegrators("[{\"name\":\"b\",\"units\":\"Wh\",\"script\":\"@1\"}]");     // "a" deleted: b moves to 0
  TEST_ASSERT_TRUE_MESSAGE(integrationsGeneration != g, "deleting an integration didn't change the generation");
  configIntegrators("[]");
}

static void test_config_commit_cuts(){
  const String next = R"({"device":{"name":"new"},"inputs":[{"channel":0,"type":"VT","cal":12}]})";
  for(int cut = -4; cut <= (int)(next.length()+2*sizeof(Settings::Header)); ++cut){
    SD.reset();
    putFile("/config.txt", FULL);
    TEST_ASSERT_TRUE(loadConfig());
    TEST_ASSERT_TRUE(interruptedSave(cut, [&]{ return Settings::Slots(Settings::Config).save(next); }));
    TEST_ASSERT_EQUAL_STRING("house", deviceName);
    TEST_ASSERT_TRUE(loadConfig());
    String active;
    TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).read(configSource(), active));
    TEST_ASSERT_TRUE(active == FULL || active == next);
  }
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(next));
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_EQUAL_STRING(FULL, getFile("/config.txt").c_str());
  TEST_ASSERT_EQUAL_STRING(next.c_str(), hostSpiffs["/config.txt"].c_str());
  TEST_ASSERT_EQUAL_STRING("new", deviceName);
}

static void test_legacy_limit_and_slot_read_fallback(){
  putFile("/config.txt", std::string(Settings::ConfigMax, ' ') + FULL);
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING("house",deviceName);
  TEST_ASSERT_EQUAL_INT(Legacy,configSource());
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/config.a"));
  putFile("/config.txt",FULL);
  TEST_ASSERT_TRUE(loadConfig());
  String copy;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).read(1,copy));
  TEST_ASSERT_EQUAL_STRING(FULL,copy.c_str());
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save("{}"));
  SD.data("/iotawatt/config.b")->badSectors.insert(0);
  hostLog.clear();
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING("house",deviceName);
  bool noted = false;
  for(auto& line : hostLog) noted |= line.find("(fallback)") != std::string::npos;
  TEST_ASSERT_TRUE(noted);
}

// The real loop around the real updateConfig(). Nothing is sampled or served.
static serviceBlock* serviceQueue;
static uint32_t lastCrossUs, bingoTime;
static bool sampling, serverAvailable;
static void samplePower(int,int){}
static void setLedState(){}
static void authConsole(){}
static void authRequestReset(){}
static void wifiPortalPoll(){}
static void wifiRefreshName(){}
static struct { void handleClient(){} } server;
uint32_t UTCtime(){ return 0; }
uint64_t millisAtUTCTime(uint32_t){ return 0; }
#define IotaWatt_h
#include "Loop.cpp"

// A saved configuration whose first read failed was never applied: the request was cleared before the try.
// Fail each read in turn. Either nothing is applied yet and a later pass does it, or it's never repeated.
static void test_saved_config_survives_a_read_error(){
  const String next = R"({"device":{"name":"new"},"inputs":[{"channel":0,"type":"VT","cal":12}]})";
  int retried = 0, dropped = 0;
  for(unsigned n = 1; n < 400; ++n){
    setUp();
    putFile("/config.txt", FULL);
    TEST_ASSERT_TRUE(loadConfig());
    metricsAccess() = MetricsAccess::User;
    TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(next));
    auto slot = SD.data(configSource() ? "/iotawatt/config.a" : "/iotawatt/config.b");
    slot->failRead = slot->reads + n;
    getNewConfig = true;
    loop();
    slot->failRead = 0;
    const bool pending = getNewConfig;
    if(pending) TEST_ASSERT_EQUAL_STRING("house", deviceName);
    TEST_ASSERT_TRUE(metricsAccess() == (pending ? MetricsAccess::User : MetricsAccess::Off));
    hostMillis += 1999; loop();
    TEST_ASSERT_EQUAL(pending, getNewConfig != 0);               // a pause between tries
    hostMillis += 1; hostLog.clear(); loop();
    TEST_ASSERT_FALSE(getNewConfig);
    if(pending) TEST_ASSERT_EQUAL_STRING("new", deviceName);
    else TEST_ASSERT_TRUE(hostLog.empty());
    pending ? ++retried : ++dropped;
  }
  TEST_ASSERT_TRUE(retried && dropped);                          // the reads before and after the start
  // One that stays unreadable is given up.
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(next));
  for(auto name : {"/iotawatt/config.a", "/iotawatt/config.b"}) SD.data(name)->badSectors.insert(0);
  getNewConfig = true;
  auto fails = [](int tries){
    for(int i = 0; i < tries; ++i){ TEST_ASSERT_TRUE(getNewConfig); loop(); hostMillis += 2000; }
  };
  fails(4);
  getNewConfig = true;                                           // saved again: that one gets all five
  fails(5);
  TEST_ASSERT_FALSE(getNewConfig);
}

static void test_metrics_opt_in(){
  for(auto json : {R"({"metrics":true})", R"({"metrics":"open"})", R"({"metrics":"open\u0000no"})",
                   R"({"metrics":1})", R"({"metrics":false})", "{}"}){
    TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(json));
    TEST_ASSERT_TRUE(updateConfig());
    auto expected = !strcmp(json,R"({"metrics":true})") ? MetricsAccess::User :
                    !strcmp(json,R"({"metrics":"open"})") ? MetricsAccess::Open : MetricsAccess::Off;
    TEST_ASSERT_TRUE(metricsAccess() == expected);
  }
}

static void test_syslog_config(){
  auto& remote = RemoteLog::sender;
  for(const char* s : {R"({"host":"splunk.local"})", R"({"host":"192.0.2.4","port":"514"})",
                       R"({"enabled":false})", R"({"host":"192.0.2.4","enabled":false})", R"({"host":"2001:db8::1"})"}){
    setUp();
    remote.configure({{192,0,2,4},514});
    putFile("/config.txt",std::string("{\"syslog\":") + s + "," + (FULL+1));
    TEST_ASSERT_TRUE_MESSAGE(loadConfig(false),s);
    TEST_ASSERT_EQUAL(0,remote.target.port);
    TEST_ASSERT_EQUAL(MAXINPUTS,maxInputs);
    TEST_ASSERT_EQUAL_STRING("Main1",inputChannel[1]->_name);
    bool warned = false;
    for(auto& l : hostLog) warned |= l.find("invalid syslog") != std::string::npos;
    TEST_ASSERT_TRUE(warned);
  }
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(R"({"syslog":{"host":"192.0.2.4"}})"));
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_EQUAL(514,remote.target.port);
  TEST_ASSERT_EQUAL(4,remote.target.ip[3]);
  remote.pending = 7;
  TEST_ASSERT_TRUE(loadConfig(false));
  TEST_ASSERT_EQUAL(7,remote.pending);
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(R"({"syslog":null})"));
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_FALSE(remote.target.port);
  TEST_ASSERT_FALSE(remote.pending);
}

static void test_private_config(){
  putFile("/config.txt", R"({"device":{"refvolts":2.7}})");
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_FLOAT(2.7f,VrefVolts);
  SD.reset();
  hostSpiffs["/config.txt"] = "{}";
  SdMedia::stage = SdMedia::Configure;
  bool ok = loadConfig();
  SdMedia::stage = SdMedia::Idle;
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL_FLOAT(2.5f,VrefVolts);
  TEST_ASSERT_EQUAL(Flash,configSource());
  TEST_ASSERT_FALSE(SD.exists("/iotawatt"));
  publishConfigFallback(false);
  TEST_ASSERT_TRUE(configSource() >= 0);
}

static void test_invalid_detail_and_fallback_order(){
  VrefVolts = 2.47f;
  putFile("/config.txt", FULL);
  TEST_ASSERT_TRUE(loadConfig());
  String bad = R"({"device":{"name":"wrong"},"inputs":[{"cal":oops}]})";
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(bad)); // valid CRC, bad JSON
  TEST_ASSERT_FALSE(updateConfig());
  TEST_ASSERT_EQUAL_STRING("house", deviceName);
  TEST_ASSERT_EQUAL_FLOAT(9.8f, inputChannel[0]->_calibration);
  hostSpiffs["/config.txt"] = R"({"device":{"name":"flash"}})";
  hostSpiffs["/config/device/burden.txt"] = "[0,24]";
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING("house", deviceName);
  TEST_ASSERT_EQUAL_FLOAT(2000.0f / 24, inputChannel[1]->_calibration);
  SD.data("/iotawatt/config.a")->writeAt(sizeof(Settings::Header), (const uint8_t*)"!", 1);
  hostSDSpace = 0;
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING("flash", deviceName);
  TEST_ASSERT_EQUAL_FLOAT(2.47f, VrefVolts);
  TEST_ASSERT_EQUAL_STRING("[0,24]", hostSpiffs["/config/device/burden.txt"].c_str());
  SD.reset(); SD.failCreate = true; // no slots; migration cannot write anything
  TEST_ASSERT_TRUE(loadConfig());
  TEST_ASSERT_EQUAL_STRING("flash", deviceName);
  SD.failCreate = false;
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save(R"({"device":{"refvolts":2.7}})"));
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_EQUAL_FLOAT(2.7f, VrefVolts);
  TEST_ASSERT_TRUE(Settings::Slots(Settings::Config).save("{}"));
  TEST_ASSERT_TRUE(updateConfig());
  TEST_ASSERT_EQUAL_FLOAT(2.47f, VrefVolts);
}

static const char* upstreamBoot = "\r\n** Restart **\r\n\nIoTaWatt 5.0, Firmware version 02_08_04\r\n"
                                  "1/10/26 12:00:00z dataLog: service started.\r\n";

static auto upstreamCurrent(){
  SD.reset();
  putFile("/config.txt", FULL);
  putFile(IOTA_MESSAGE_LOG_PATH, upstreamBoot);
  auto data = SD.create(IOTA_CURRENT_LOG_PATH);
  for(int i = 0; i < 800; ++i){
    IotaLogRecord rec;
    rec.serial = 720 + i;
    rec.UNIXtime = 1795560000 + 5 * i;
    data->writeAt(i * 256, (uint8_t*)&rec, sizeof rec);
  }
  data->size = 800 * 256;
  return data;
}

static void test_current_upgrade_retries_short_read(){
  auto data = upstreamCurrent();
  TEST_ASSERT_TRUE(loadConfig(IotaLog::upstreamCard()));
  bool moved = false;
  data->shortRead = true;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
  TEST_ASSERT_FALSE(moved);
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/config.log"));
  data->shortRead = false;
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
  TEST_ASSERT_FALSE(moved);
  TEST_ASSERT_EQUAL_INT(720, Current_log.firstSerial());
  TEST_ASSERT_EQUAL_INT(1519, Current_log.lastSerial());
  for(int i = 0; i < 800; ++i){
    IotaLogRecord rec;
    TEST_ASSERT_EQUAL_INT(0, Current_log.readSerial(&rec, 720 + i));
    TEST_ASSERT_EQUAL_INT(720 + i, rec.serial);
    TEST_ASSERT_EQUAL_UINT32(1795560000 + 5 * i, rec.UNIXtime);
  }
  TEST_ASSERT_EQUAL_INT(0, Current_log.end());
}

static void test_current_upgrade_bounds_read_failures(){
  auto data = upstreamCurrent();
  TEST_ASSERT_TRUE(loadConfig(IotaLog::upstreamCard()));
  bool moved = false;
  data->shortRead = true;
  for(int attempt = 1; attempt < 40; ++attempt){
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_FALSE(moved);
  }
  TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
  TEST_ASSERT_TRUE(moved);
  TEST_ASSERT_EQUAL_INT(-1, Current_log.lastSerial());
  TEST_ASSERT_EQUAL_INT(0, Current_log.end());
}

static void test_upstream_banner_survives_device_name(){
  upstreamCurrent();
  putFile(IOTA_MESSAGE_LOG_PATH, std::string(upstreamBoot) + "1/10/26 12:00:06z device name: IoTaWatt Home\r\n");
  TEST_ASSERT_TRUE(IotaLog::upstreamCard());
}

// The same log bytes on an unknown card must NOT take the upgrade path.
static void test_current_upgrade_is_one_shot(){
  const char* marker = "/iotawatt/config.log";
  for(int fault = 0; fault < 6; ++fault){
    upstreamCurrent();
    if(fault == 3) SD.remove(IOTA_MESSAGE_LOG_PATH);
    if(fault == 4) putFile(IOTA_MESSAGE_LOG_PATH, std::string(upstreamBoot) + "\r\n** Restart **\r\n\n");
    if(fault == 5) SD.data(IOTA_MESSAGE_LOG_PATH)->shortRead = true;
    bool upstream = IotaLog::upstreamCard();
    TEST_ASSERT_EQUAL_INT(fault < 3, upstream);
    TEST_ASSERT_TRUE(loadConfig(upstream));
    bool moved = false;
    TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_EQUAL_INT(fault >= 3, moved);
    TEST_ASSERT_EQUAL_INT(0, Current_log.end());
    auto receipt = SD.data(marker);
    TEST_ASSERT_NOT_NULL(receipt.get());
    if(moved) continue;
    auto bytes = receipt->pages;
    if(fault == 1) SD.remove(marker);
    if(fault == 2) receipt->badSectors.insert(0);
    // Even if the old upstream banner remains, migration is spent.
    TEST_ASSERT_FALSE(IotaLog::upstreamCard());
    TEST_ASSERT_TRUE(loadConfig(false));
    if(fault == 2){
      // The old chain is safe in quarantine, but a transient read error
      // cannot prove that the receipt is spent. Retry before logging.
      TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
      TEST_ASSERT_TRUE(moved);
      TEST_ASSERT_FALSE(Current_log.isOpen());
      TEST_ASSERT_TRUE(receipt == SD.data(marker) && bytes == receipt->pages);
      receipt->badSectors.clear();
    }
    TEST_ASSERT_EQUAL_INT(0, Current_log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_EQUAL_INT(fault != 0, moved);
    TEST_ASSERT_EQUAL_INT(fault ? -1 : 1519, Current_log.lastSerial());
    TEST_ASSERT_EQUAL_INT(0, Current_log.end());
    if(fault != 1){
      TEST_ASSERT_TRUE(receipt == SD.data(marker));
      TEST_ASSERT_EQUAL_INT(fault == 0, bytes == receipt->pages);
    }
  }
}

int main(int, char**){
  for(const char* p : {"../SD/tables.txt", "SD/tables.txt", "../../SD/tables.txt"}){
    std::ifstream f(p); if(f){ std::stringstream ss; ss << f.rdbuf(); tablesText = ss.str(); break; }
  }
  if(tablesText.empty()){ printf("tables.txt not found\n"); return 1; }
  UNITY_BEGIN();
  RUN_TEST(test_current_upgrade_is_one_shot);
  RUN_TEST(test_upstream_banner_survives_device_name);
  RUN_TEST(test_current_upgrade_bounds_read_failures);
  RUN_TEST(test_current_upgrade_retries_short_read);
  RUN_TEST(test_config_commit_cuts);
  RUN_TEST(test_legacy_limit_and_slot_read_fallback);
  RUN_TEST(test_saved_config_survives_a_read_error);
  RUN_TEST(test_metrics_opt_in);
  RUN_TEST(test_syslog_config);
  RUN_TEST(test_private_config);
  RUN_TEST(test_invalid_detail_and_fallback_order);
  RUN_TEST(test_config_stack_boundaries);
  RUN_TEST(test_integrations_cannot_recurse);
  RUN_TEST(test_integrations_generation);
  RUN_TEST(test_stand_in_find);
  RUN_TEST(test_full_config);
  RUN_TEST(test_phase_tables);
  RUN_TEST(test_older_tables_name_only_missing_models);
  RUN_TEST(test_phase_lookup_by_current);
  RUN_TEST(test_burden_file_in_spiffs_wins);
  RUN_TEST(test_short_burden_list_on_reload);
  RUN_TEST(test_channel_count_change_restarts);
  RUN_TEST(test_comments_accepted);
  RUN_TEST(test_unquoted_value_is_rejected_and_kept);
  RUN_TEST(test_out_of_range_values);
  RUN_TEST(test_sampling_values_checked);
  RUN_TEST(test_ntp_setting);
  RUN_TEST(test_ntpinterval_setting);
  RUN_TEST(test_sdwebui_setting);
  RUN_TEST(test_device_theme_reload);
  RUN_TEST(test_roam_setting);
  RUN_TEST(test_minimal_and_wrong_types);
  RUN_TEST(test_tables_array_longer_than_100_chars);
  RUN_TEST(test_tables_hostile);
  RUN_TEST(test_tables_unreadable_sector);
  RUN_TEST(test_name_kept_while_passwords_set);
  RUN_TEST(test_blank_name_is_ignored);
  RUN_TEST(test_channels_is_the_board_count);
  RUN_TEST(test_shorter_inputs_reset_the_rest);
  RUN_TEST(test_reload_does_not_leak);
  RUN_TEST(test_reject_scalar_prefixes);
  RUN_TEST(test_section_parser_matches_arduinojson);
  RUN_TEST(test_comment_boundaries_match_arduinojson);
  RUN_TEST(test_top_level_matches_arduinojson);
  RUN_TEST(test_fuzz_mutated_config);
  return UNITY_END();
}
