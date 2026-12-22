// Compile the same router, auth and query implementations as test_ha_contract.
#define CORE_3_0                             // core 3 router; call handleRequest directly, not via the hook
#define IOTAWATT_HOST_WEB                     // CSVquery uses the web stand-ins (one fake server)
#include "host_auth_deps.h"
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
#include "auth.cpp"
#include "webServer.cpp"
#include "messageFile.h"
#include "webui.cpp"
#include <iostream>

// One process per scenario: no shared SD, rate limiter or boot ledger.
static void store(const char* path, const std::string& data){
  auto f = SD.create(path);
  f->size = data.size();
  f->writeAt(0, (const uint8_t*)data.data(), f->size);
}

static void setupScenario(JsonDocument& seed){
  JsonDocument config;
  deviceName = charstar(seed["name"].as<const char*>());
  hasSD = !seed["noSD"].as<bool>();
  validConfig = hasSD && !seed["fresh"].as<bool>();
  getNewConfig = false;
  if(!validConfig) configSource() = Legacy;
  if(seed["locked"]){
    static uint8_t login[16] = {};  // synthetic admin, public viewer reads
    adminH1 = login;
    authOptions.mode = ReadMode::Open;
    authSource = AuthSource::SDCard;
  }
  if(seed["config"].is<std::string>()){
    auto text = seed["config"].as<std::string>();
    store(IOTA_CONFIG_PATH, text);
    ConfigFile active;
    if(!active.open(configSource()) || deserializeJson(config, text)) std::abort();
    memcpy(configSHA256, active.hash, sizeof configSHA256);
  }
  if(seed["tables"].is<std::string>()) store("/tables.txt", seed["tables"].as<std::string>());
  static IotaInputChannel* channels[15];
  inputChannel = channels;
  maxInputs = config["inputs"].size();
  if(maxInputs > 15) std::abort();
  for(int i = 0; i < maxInputs; ++i){
    auto item = config["inputs"][i];
    auto ch = channels[i] = new IotaInputChannel(i);
    if(item.isNull()) continue;
    ch->_type = item["type"] == "VT" ? channelTypeVoltage : channelTypePower;
    ch->_name = charstar(item["name"].as<const char*>());
    ch->_vmult = item["vmult"] | 1.0;
    ch->_lastPhase = 0;
    ch->active(true);
  }
  for(JsonObject sample : seed["inputs"].as<JsonArray>()){
    int i = sample["channel"];
    if(i < 0 || i >= 15) std::abort();
    if(sample["Vrms"].isNull()){
      statRecord.accum1[i] = sample["Watts"].as<double>();
      double pf = sample["Pf"].as<double>();
      statRecord.accum2[i] = pf ? fabs(statRecord.accum1[i] / pf) : 0;
    } else {
      statRecord.accum1[i] = sample["Vrms"];
      statRecord.accum2[i] = sample["Hz"];
    }
  }
  delete outputs;
  outputs = new ScriptSet(config["outputs"].as<JsonArray>());
  integrations = new ScriptSet();
  if(validConfig) Current_log.begin(IOTA_CURRENT_LOG_PATH);
  IotaLogRecord record;
  hostUTC = 1795388400;
  int selected = seed["channel"] | 0;
  if(selected < 0 || selected >= 15) std::abort();
  for(JsonArray point : seed["samples"].as<JsonArray>()){
    if(!record.UNIXtime){
      record.UNIXtime = point[0].as<uint32_t>() - 5;
      if(Current_log.write(&record)) std::abort();
    }
    record.UNIXtime = hostUTC = point[0];
    record.logHours += 5.0/3600;
    record.accum1[selected] += point[1].as<double>() * 5.0/3600;
    if(Current_log.write(&record)) std::abort();
  }
  hostLocalTime = hostUTC;
  wifiConnectTime = hostUTC - 600;
  Boot::begin(Boot::PowerOn, "test");
  if(seed["restricted"]){
    // This fixture models a script crash, not just any restricted boot.
    for(int i = 0; i < 3; ++i) Boot::ledger.begin(Boot::Exception, true, true);
  }
}

int main(){
  setenv("TZ", "UTC", 1);
  tzset();
  std::string line;
  JsonDocument seed;
  if(!std::getline(std::cin, line) || deserializeJson(seed, line)) return 1;
  setupScenario(seed);
  while(std::getline(std::cin, line)){
    JsonDocument request, row;
    if(deserializeJson(request, line)) return 1;
    server.reset();
    hostMillis += 5000;
    Boot::dispatched();
    ESP.freeHeap = 40000;
    server._uri = request["path"].as<std::string>();
    for(JsonPair arg : request["args"].as<JsonObject>())
      server.argv[arg.key().c_str()] = arg.value().as<std::string>();
    // Model the hook's verified decision only for explicitly signed-in reads.
    // Unmarked rows exercise the normal viewer/challenge path.
    if(request["admin"]){
      if(!adminH1) return 1;
      authRequest.decided = true;
      authRequest.who = authWhoAdmin;
    }
    handleRequest();
    if(server.responses.size() != 1 || (server.client().headerDone && !server.client().http10 && !server.client().finalChunk)) return 2;
    const auto& r = server.responses.front();
    row["status"] = r.code;
    auto headers = row["headers"].to<JsonObject>();
    if(!r.type.empty()) headers["Content-Type"] = r.type;
    for(const auto& h : server.sentHeaders) headers[h.first] = h.second;
    row["body"] = !r.body.empty() ? r.body : !server.content.empty() ? server.content : server.client().written;
    serializeJson(row, std::cout);
    std::cout << '\n';
  }
}
