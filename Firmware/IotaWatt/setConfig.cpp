#ifdef IOTAWATT_HOST_TEST
#include "host_config_deps.h"           // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#include "uploaders/Uploader_Registry.h"
#endif
#include "webui.h"
#include "configFile.h"
#include "theme.h"

static bool configDevice(const char*);
bool configDST(const char* JsonStr);
bool configInputs(const char*);
void configPhaseShift();
bool configMasterPhaseArray();
bool configOutputs(const char*);
bool exportLogConfig(const char *configObj);
bool configIntegrators(const char *);

// Sensor calibration is limited to a quarter turn. Derived voltage references
// can span a full turn: phaseAccumulate wraps the start index modulo samples.
static bool finiteValue(float x){ return x == x && (x - x) == 0; }     // not NaN (x != x) and not inf (inf - inf is NaN)

static float configPhase(float phase, int channel, float limit){
  if(finiteValue(phase) && phase >= -limit && phase <= limit) return phase;
  log("Config input %d: phase correction not valid, using 0.", channel);
  return 0;
}
bool configSimSolar(const char *);

static float factoryVref;
// The config's name, for a password record without one. Only loadConfig()
// hands it over, once the whole config is applied. A live save never does.
static std::unique_ptr<char[]> configName;
static bool applyConfig(ConfigFile& config);

static bool migrateConfig(ConfigFile& config, int& source){
  Settings::Slots slots(Settings::Config);
  if(slots.hasRecord || !config.rewind() || !slots.begin()) return false;
  uint8_t buf[256];
  for(size_t left=config.size(); left; ){
    size_t n = MIN(left, sizeof buf);
    if(!config.read(buf,n) || !slots.append(buf,n)){ slots.abandon(); return false; }
    left -= n;
  }
  if(!slots.finish() || !slots.publish()) return false;
  source = slots.newest();
  return true;
}

static bool mirrorConfig(ConfigFile& config){
  const char tmp[] = IOTA_CONFIG_PATH ".tmp";
  if(!config.rewind()) return false;
  auto out = spiffsOpenWrite(tmp);
  if(!out) return false;
  uint8_t buf[256];
  for(size_t left=config.size(); left; ){
    size_t n = MIN(left, sizeof buf);
    if(!config.read(buf,n) || out.write(buf,n) != n) return false;
    left -= n;
  }
  out.close();
  File mirror = spiffsOpenRead(tmp);
  if(!mirror || mirror.size() != config.size() || !config.rewind()) return false;
  uint8_t check[256];
  for(size_t left=config.size(); left; ){
    size_t n = MIN(left, sizeof buf);
    if(!config.read(buf,n) || (size_t)mirror.read(check,n) != n || memcmp(buf,check,n)) return false;
    left -= n;
  }
  mirror.close();
  return spiffsRename(tmp, IOTA_CONFIG_PATH);
}

static bool activate(int source, bool migrate, bool mirror){
  ConfigFile config;
  if(!config.open(source) || !config.parse()) return false;
  // A fallback copied into a slot would pass for the primary on the next boot.
  migrate = migrate && SdMedia::canWrite() && (source == Legacy || !authNeedsRealm());
  if(migrate && config.size() > Settings::ConfigMax)
    log("Config exceeds 16 KiB; using original read-only.");
  else if(migrate && !migrateConfig(config,source)) log("Config: using fallback read-only.");
  if(mirror && !mirrorConfig(config)) log("Config: flash mirror not updated.");
  configSource() = source;
  memcpy(configSHA256, config.hash, sizeof config.hash);
  getNewConfig = false;                 // from here on it's partly applied: never again
  metricsAccess() = MetricsAccess::Off;
  return applyConfig(config);
}

// Reopen only the validated fallback after Publish. If it changed, or
// migration fails, keep the read-only source selected during Configure.
void publishConfigFallback(bool upstream){
  int& source = configSource();
  const bool legacy = source == Legacy;
  if(source >= 0 || !hasSD || SdMedia::stage != SdMedia::Idle || (!legacy && authNeedsRealm())) return;
  ConfigFile config;
  if(!config.open(source) || config.size() > Settings::ConfigMax ||
     memcmp(config.hash,configSHA256,sizeof config.hash) || !migrateConfig(config,source)){
    log("Config: using fallback read-only.");
    return;
  }
  if(legacy && upstream) Current_log.upstreamUpgrade();
}

// The web handler has already committed the new generation before HTTP
// success. Apply outside the request, after the upload buffer is released.
bool updateConfig(){
  Settings::Slots slots(Settings::Config);
  int current = slots.newest();
  return !slots.ioError && current >= 0 && activate(current, false, true);
}

bool loadConfig(bool upstream){
  // Replacements can reload configuration in this boot. Never promote a
  // previous card's live override into the EEPROM default.
  static bool captured;
  if(!captured || SdMedia::stage == SdMedia::Idle){ factoryVref = VrefVolts; captured = true; }
  Settings::Slots slots(Settings::Config);
  if(slots.ioError) slots = Settings::Slots(Settings::Config);
  int current = slots.newest();
  if(current >= 0){
    for(int i : {current, 1-current}){
      if(activate(i, false, false)){
        bool fallback = i != current || slots.ioError || slots.lostNewest();
        authNameLoaded(configName.release(), !fallback);
        if(fallback) log("Config: using slot %c (fallback)", 'A'+i);
  else log("Config: using slot %c", 'A'+i);
        return true;
      }
    }
  } else if(!slots.hasRecord && !slots.ioError){
    if(activate(Legacy, true, false)){
      authNameLoaded(configName.release(), true);
      // Only the boot that actually published the legacy SD config may
      // import Current. Read-only fallbacks and flash restores never arm it.
      if(upstream && configSource() >= 0) Current_log.upstreamUpgrade();
      log("Config: using config.txt");
      return true;
    }
  }
  for(int source : {Flash, FlashPrev}){
    if(activate(source, true, false)){
      authNameLoaded(configName.release(), false);
      log("Config: using SPIFFS %s", source == Flash ? IOTA_CONFIG_PATH : IOTA_CONFIG_PATH ".prev");
      return true;
    }
  }
  // Never revive a pending upload, or a stale legacy file after migration.
  if(!slots.hasRecord && !slots.ioError && activate(Older, true, false)){
    authNameLoaded(configName.release(), false);
    log("Config: using config-1.txt");
    return true;
  }
  // Keep the newest readable bytes available to the authenticated editor
  // even when there is no configuration safe to apply.
  configSource() = current >= 0 ? current : Legacy;
  log("Config: no valid generation.");
  return false;
}

static bool applyConfig(ConfigFile& config){
  RemoteLog::Target syslog;
  bool validSyslog = config.readSyslog(syslog);
  RemoteLog::sender.configure(validSyslog ? syslog : RemoteLog::Target{});
  if(!validSyslog) log("Config warning: invalid syslog settings, forwarding disabled.");
  trace(T_CONFIG,0);
  JsonObject Config = config.top.as<JsonObject>();
  trace(T_CONFIG,4);

  //************************************** Process misc first level stuff **************************
  

  localTimeDiff = 60.0 * jFloat(Config[F("timezone")]);
    
  if( ! Config[F("logdays")].isNull()){
    log("Current log overide days: %d", Current_log.setDays(jInt<int>(Config[F("logdays")])));
  }      

  //************************************ Configure device ***************************

  trace(T_CONFIG,5);
  JsonArray deviceArray = Config[F("device")];
  if( ! deviceArray.isNull()){
    const char* deviceStr = config.take(deviceArray);
    if(!deviceStr) return false;
    if(!configDevice(deviceStr)) return false;
  }
  else {
    configDevice("{}");               // no "device" section: use defaults, so the input channels exist
  }  

  //************************************ Configure DST rule *********************************

  trace(T_CONFIG,10);
  delete timezoneRule;
  timezoneRule = nullptr;
  JsonArray dstruleArray = Config[F("dstrule")];
  if( ! dstruleArray.isNull()){
    const char* dstruleStr = config.take(dstruleArray);
    if(!dstruleStr) return false;
    configDST(dstruleStr);
  }  

  //************************************ Configure input channels ***************************

  trace(T_CONFIG,15);
  JsonArray inputsArray = Config[F("inputs")];
  if( ! inputsArray.isNull()){
    const char* inputsStr = config.take(inputsArray);
    if(!inputsStr) return false;
    configInputs(inputsStr);
  }

  //************************************ Lookup phase shift in tables ***********************

  trace(T_CONFIG,20);
  configMasterPhaseArray();

  // ************************************ configure integrators *************************

  {      
    trace(T_CONFIG,25);
    JsonArray integratorsArray = Config[F("integrators")];
    const char* integratorsStr;
    if( ! integratorsArray.isNull()){
      integratorsStr = config.take(integratorsArray);
      if(!integratorsStr) return false;
    } else {
      integratorsStr = "[]";
    }
    configIntegrators(integratorsStr);
  }

  // ************************************ configure outputs *******************************

  {      
    trace(T_CONFIG,30);
    trace(T_CONFIG,30,1);
    JsonArray outputsArray = Config[F("outputs")];
    const char* outputsStr;
    if( ! outputsArray.isNull()){
      outputsStr = config.take(outputsArray);
      if(!outputsStr) return false;
    } else {
      outputsStr = "[]";
    }
    trace(T_CONFIG,30,2);
    delete outputs;
    outputs = nullptr;
    configOutputs(outputsStr);
    if( ! outputs){                           // parse failed: never leave outputs null (status/query/feed use it)
      outputs = new ScriptSet();
    }
    trace(T_CONFIG,30,3);
  }
  
#ifndef IOTAWATT_LAB
    // Never start an uploader on scratch records, including on config reload.
    // *************************** configure Uploader based uploaders ***********************

  {
    trace(T_CONFIG,35);
    char **uploader_names = get_uploader_list();
    for (int i = 0; uploader_names[i]; i++){
      char uploader_name_lower[16];
      strcpy(uploader_name_lower, uploader_names[i]);
      for (int j = 0; uploader_names[i][j]; j++){
        uploader_name_lower[j] = tolower(uploader_names[i][j]);
      }
      JsonArray uploader_array = Config[uploader_name_lower];
      if( ! uploader_array.isNull()){
        trace(T_CONFIG,35,1);
        const char* config_json = config.take(uploader_array);
        if(!config_json) return false;
        trace(T_CONFIG,35,2);
        Uploader * uploader = new_uploader(uploader_names[i]);
        trace(T_CONFIG,35,3);
        if(!uploader->config(config_json)){
          log("%s: Invalid configuration.", uploader_names[i]);
          delete_uploader(uploader_names[i]);       // ends it: B113, a second end() would use it after it's freed
        }
        trace(T_CONFIG,35);
      }
      else{
        delete_uploader(uploader_names[i]);
      }
    }
  }

  
      // ************************ configure PVoutput (not Uploader based) ******************

  {
    trace(T_CONFIG,50);
    JsonArray PVoutputArray = Config[F("pvoutput")];
    if( ! PVoutputArray.isNull()){
      const char* PVoutputStr = config.take(PVoutputArray);
      if(!PVoutputStr) return false;
      if(! PVoutput){
        PVoutput = new PVoutput_uploader();
      }
      if( ! PVoutput->config(PVoutputStr)){
        log("PVoutput: Invalid configuration."); 
      } 
    }   
    else if(PVoutput){
      PVoutput->end();
    }    
  }

#endif
      //***************************************** configure simsolar ***************************************

    trace(T_CONFIG,55);
    JsonArray simSolarArray = Config[F("simsolar")];
    if( ! simSolarArray.isNull()){
      const char* simSolarStr = config.take(simSolarArray);
      if(!simSolarStr) return false;
      configSimSolar(simSolarStr);
    } 
    else {
      delete simsolar;
      simsolar = nullptr;
    }



  MetricsAccess mode = config.readMetrics();
  metricsAccess() = mode == MetricsAccess::Invalid ? MetricsAccess::Off : mode;
  if(RemoteLog::sender.target.port) log("Config: syslog enabled.");
  trace(T_CONFIG,70);
  return true;

}  // End of setConfig

bool configSimSolar(const char* JsonStr){
  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonObject simConfig = Json.as<JsonObject>();
  if(parseError || simConfig.isNull()){
    log("simsolar: Json parse failed");
  }
  if( ! simsolar){
    simsolar = new simSolar;
  }
  uint32_t sunrise = jInt<int>(simConfig[F("sunrise")]);
  uint32_t sunset = jInt<int>(simConfig[F("sunset")]);
  uint32_t power = jInt<int>(simConfig[F("power")]);
  simsolar->config(sunrise, sunset, power);
  return true;
} 
//************************************** configDevice() ********************************************

static size_t configuredBurdens;

void reportFlashFallback(bool configured){
  if(!spiffsUnavailable()) return;
  bool covered = configured && configuredBurdens;
  for(size_t i = configuredBurdens; covered && i < maxInputs; ++i){
    if(inputChannel[i]->isActive()) covered = false;
  }
  if(covered) log("Flash files unavailable. Using burden values from the configuration.");
  else log("Flash files unavailable. Missing burdens default to 24 ohms. Readings may be wrong. Set device.burden in the configuration.");
}

// False only if there was no memory for configName.
static bool configDevice(const char* JsonStr){

  hasRTC = true;
  VrefVolts = factoryVref; // dropping a live override restores the factory value
  ADC_selectPin[0] = pin_CS_ADC0;
  ADC_selectPin[1] = pin_CS_ADC1;

  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonObject device = Json.as<JsonObject>();
  if(parseError || device.isNull()){
    log("device: Json parse failed");
  }
  bool ok = true;
  configName.reset();
  if(authNeedsRealm()){
    JsonString name = device[F("name")].as<JsonString>();
    if(!parseError && usableRealm(name.c_str(), name.size())){
      configName.reset(new(std::nothrow) char[name.size()+1]);
      ok = bool(configName);
      if(ok) memcpy(configName.get(),name.c_str(),name.size()+1);
    }
  } else if( ! device[F("name")].isNull()){
    String name = jStr(device[F("name")]);
        // B144: the name is the Digest realm, and the stored password hashes were made with it. A new name
        // with passwords set (a restored backup, a hand edit) would lock both logins out until the SD card
        // is edited, so it is kept; Setup already refuses the change while passwords are set.
    if( ! *name.c_str()){                       // charstar() gives NULL, and Wi-Fi needs a name to start
      log("device: blank name ignored.");
    }
    else if(adminH1 && deviceName && ! name.equals(deviceName)){
      log("device: name stays %s: passwords are set (the name is part of the login). Remove them to rename.", deviceName);
    }
    else {
      delete[] deviceName;
      deviceName = charstar(name.c_str());
    }
  }

        // Time sync interval ("ntpinterval", seconds): default 3600, kept within 300 .. 86400.

  {
    int32_t interval = jInt<int32_t>(device[F("ntpinterval")]);
    timeSynchInterval = interval ? constrain(interval, 300, 86400) : 3600;
  }
  webuiFromSD = jBool(device[F("sdwebui")]);                                 // web UI files from SD instead of embedded (webui.h)
  Theme::device[0] = 0; // config reload or removal must not retain the old theme
  if(device[F("theme")].is<JsonVariant>()){
    JsonString id = device[F("theme")].as<JsonString>();
    if(Theme::valid(id.c_str(), id.size())) memcpy(Theme::device, id.c_str(), id.size() + 1);
    else log("device: invalid theme ignored");
  }
  wifiRoam = jBool(device[F("roam")]);                     // opt-in (wifiRoam.h)

        // Time servers: blank or missing = automatic (DHCP option 42, then the defaults).

  delete[] ntpServers;
  ntpServers = nullptr;
  {
    String ntp = jStr(device[F("ntp")]);
    ntp.trim();
    if(ntp.length()){
      ntpServers = charstar(ntp.c_str());
    }
  }
      
  if( ! device[F("refvolts")].isNull()){
    float refvolts = jFloat(device[F("refvolts")]);
    if(finiteValue(refvolts) && refvolts > 0) VrefVolts = refvolts;     // B125: NaN, inf, 0 or less: kept
    else log("Config refvolts not valid, keeping %.3f.", VrefVolts);
  } 
          
  trace(T_CONFIG,5);

            // If first time after restart
            // Instantiate the inputs: the board's MAXINPUTS (B13). The config's "channels" is not used: since
            // 2020 (upstream 5cdad0a) "channels.as<unsigned>() | MAXINPUTS" was a bitwise OR and always gave
            // MAXINPUTS, and the input count belongs to the build (ADC wiring, the log's 15-input records),
            // not to the configuration. The web UI still writes "channels": 15; it is ignored.

  if(maxInputs == 0) {
    inputChannel = new IotaInputChannel*[MAXINPUTS];
    for(int i=0; i<MAXINPUTS; i++){
      inputChannel[i] = new IotaInputChannel(i);
      String name = "Input(" + String(i) + ")";
      inputChannel[i]->_name = charstar(name);
    }
    maxInputs = MAXINPUTS;
  }

        // Override all defaults with user specification
 
  if( ! device[F("chanaddr")].isNull()){
    for(int i=0; i<MIN(maxInputs,device[F("chanaddr")].size()); i++){
      unsigned int addr = jInt<unsigned int>(device[F("chanaddr")][i]);
      if(addr > 15){                          // 2 ADCs x 8 ports; addr >> 3 indexes ADC_selectPin[2]
        log("Config chanaddr[%d] = %u out of range, keeping %d.", i, addr, inputChannel[i]->_addr);
        continue;
      }
      inputChannel[i]->_addr = addr;
    }
  }
  
  if( ! device[F("chanaref")].isNull()){
    for(int i=0; i<MIN(maxInputs,device[F("chanaref")].size()); i++){
      unsigned int aref = jInt<unsigned int>(device[F("chanaref")][i]);
      if(aref > 15){                          // B125: as chanaddr: aref >> 3 indexes ADC_selectPin[2]
        log("Config chanaref[%d] = %u out of range, keeping %d.", i, aref, inputChannel[i]->_aRef);
        continue;
      }
      inputChannel[i]->_aRef = aref;
    }
  }
          // Get burden values.
          // If there is a burden file in the spiffs, use that.
          // else, if there is a burden object in the config, use that.
          // else, the default in the IotaInputChannel constructor prevails.

  char burdenFileName[32];
  strcpy_P(burdenFileName, PSTR("/config/device/burden.txt"));
  JsonDocument burdenDoc;
  JsonArray burden = device[F("burden")];
  configuredBurdens = burden.size();
  if(spiffsFileExists(burdenFileName)){
    String stored = spiffsRead(burdenFileName);
    if(!deserializeJson(burdenDoc, stored) && burdenDoc.is<JsonArray>()) burden = burdenDoc.as<JsonArray>();
    else log("Invalid flash burden; keeping SD calibration.");
  } else if(!burden.isNull()){
    String stored;
    serializeJson(burden, stored);
    String tmp = String(burdenFileName) + F(".tmp");
    if(tmp.length() == strlen(burdenFileName)+4 && stored.length() == measureJson(burden) &&
       spiffsWrite(tmp.c_str(), stored) == stored.length() && spiffsRead(tmp.c_str()) == stored){
      if(!spiffsRename(tmp.c_str(), burdenFileName)) log("Cannot save flash burden.");
    }
  }
  // Reloads and fallback slots reuse the channels. Missing values must not come from the previous attempt.
  for(int i=0; i<maxInputs; i++){
    inputChannel[i]->_burden = (size_t)i < burden.size() ? jFloat(burden[i]) : IotaInputChannel::defaultBurden;
  }

  delete[] HTTPSproxy;
  HTTPSproxy = nullptr;
  if( ! device[F("httpsproxy")].isNull()){
    HTTPSproxy = charstar(jStr(device[F("httpsproxy")]));
  }
  return ok;
}

//********************************** configure DST *********************************************

static void loadDstPeriod(JsonVariantConst period, dateTimeRule& out){
  out.month = jInt<int>(period[F("month")]);
  out.weekday = jInt<int>(period[F("weekday")]);
  out.instance = jInt<int>(period[F("instance")]);
  out.time = jInt<int>(period[F("time")]);
}

bool configDST(const char* JsonStr){
  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonVariantConst dstRule = Json.as<JsonVariantConst>();
  if(parseError){
    log("DST: Json parse failed");
    return false;
  }
  timezoneRule = new tzRule;
  timezoneRule->useUTC = jBool(dstRule[F("utc")]);
  timezoneRule->adjMinutes = jInt<int>(dstRule[F("adj")]);
  loadDstPeriod(dstRule[F("begin")], timezoneRule->begPeriod);
  loadDstPeriod(dstRule[F("end")], timezoneRule->endPeriod);

  /******************************************************************************************************************************
   * 
   *    Activate this code to test a dst rule.  Will run through ten years at one minute intervals and
   *    log changes in offset between local and UTC.
   * 
    
  Serial.printf("timezoneRule: minutes %d, UTC %s\r\n", timezoneRule->adjMinutes, timezoneRule->useUTC ? "true" : "false");
  Serial.printf("  begin: month %d, weekday %d, instance %d, time %d\r\n", timezoneRule->begPeriod.month, 
                 timezoneRule->begPeriod.weekday, timezoneRule->begPeriod.instance, timezoneRule->begPeriod.time);
  Serial.printf("    end: month %d, weekday %d, instance %d, time %d\r\n", timezoneRule->endPeriod.month, 
                 timezoneRule->endPeriod.weekday, timezoneRule->endPeriod.instance, timezoneRule->endPeriod.time);

  uint32_t utime = 1451606400UL;   // 01/01/2016 00:00:00
  uint32_t ltime = utime;
  int32_t adj = 0;
  for(uint32_t days=1; days<=365*10; days++){
    for(uint32_t min=0; min<(60*24); min++){
      utime+=60;
      ltime = UTC2LocalTimeutime);
      if(ltime - utime != adj){
        adj = ltime - utime;
        Serial.printf("UTC %s, local %s, offset %f\r\n", datef(utime).c_str(), datef(ltime).c_str(), float(adj/3600.0));
      }
    }
    yield();
  }              
********************************************************************************************************************************/
  return true;
} 

//********************************** configInputs ***********************************************
bool configInputs(const char* JsonStr){
  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonVariant JsonInputs = Json.as<JsonVariant>();
  if(parseError){
    log("inputs: Json parse failed");
    return false;
  }

  for(int i=0; i<MIN(maxInputs,JsonInputs.size()); i++) {
    if(JsonInputs[i].is<JsonObject>()){
      JsonObject input = JsonInputs[i].as<JsonObject>();
      if(i != jInt<int>(input[F("channel")])){
        log("Config input channel mismatch: %d", i);
        continue;
      }
      delete[] inputChannel[i]->_name;
      inputChannel[i]->_name = charstar(jStr(input[F("name")]));
      delete[] inputChannel[i]->_model;
      inputChannel[i]->_model = charstar(jStr(input[F("model")]));
      if( ! inputChannel[i]->_name){            // missing name/model: defaults, never null (strcmp'd and printed)
        inputChannel[i]->_name = charstar(String(F("Input(")) + String(i) + ')');
      }
      if( ! inputChannel[i]->_model){
        inputChannel[i]->_model = new char[1];
        inputChannel[i]->_model[0] = 0;
      }
      // Fix name change that removed (USA) in table
      if(strcmp_P(inputChannel[i]->_model,PSTR("TDC DA-10-09(USA)")) == 0){
        inputChannel[i]->_model[12] = 0;
      }
      inputChannel[i]->_turns = jFloat(input[F("turns")]);
      inputChannel[i]->_calibration = jFloat(input[F("cal")]);
      if(inputChannel[i]->_turns && inputChannel[i]->_burden){
        inputChannel[i]->_calibration = inputChannel[i]->_turns / inputChannel[i]->_burden;
      }
      inputChannel[i]->_phase = configPhase(jFloat(input[F("phase")]), i, 90);
      inputChannel[i]->_vphase = configPhase(jFloat(input[F("vphase")]), i, 360);
      inputChannel[i]->_vchannel = ( ! input[F("vref")].isNull()) ? jInt<int>(input[F("vref")]) : 0;
      inputChannel[i]->active(true);
      String type = jStr(input[F("type")]);
      inputChannel[i]->_reverse = input[F("reverse")] | false;
      if(type == F("VT")) {
        inputChannel[i]->_type = channelTypeVoltage; 
        inputChannel[i]->_vchannel = i;
      }
      else if (type == F("CT")){
        inputChannel[i]->_type = channelTypePower;
        inputChannel[i]->_vchannel = jInt<int>(input[F("vchan")]);
        inputChannel[i]->_signed = input[F("signed")] | false;
        inputChannel[i]->_double = input[F("double")] | false;
      }  
      else{
        log("unsupported input type: %s", type.c_str());
      }
      if( ! input[F("vmult")].isNull() && finiteValue(jFloat(input[F("vmult")]))){     // B125: not NaN or inf
        inputChannel[i]->_vmult = jFloat(input[F("vmult")]);
      } 
      else {
        inputChannel[i]->_vmult = 1.0;
      }
      if(inputChannel[i]->_double){
        inputChannel[i]->_vmult *= 2.0;
      }
      {
        int vref = (type == F("CT")) ? jInt<int>(input[F("vchan")]) : ( ! input[F("vref")].isNull()) ? jInt<int>(input[F("vref")]) : inputChannel[i]->_vchannel;
        if(type == F("VT")) vref = i;
        if(vref < 0 || vref >= maxInputs){    // _vchannel is a byte: check before it truncates
          log("Config input %d: voltage reference %d out of range, using 0.", i, vref);
          inputChannel[i]->_vchannel = 0;     // used as an index on every sample
        }
      }
      
    }
    else {
      inputChannel[i]->reset();
    }
  }
  if(JsonInputs.is<JsonArray>()){                 // B137: a shorter array leaves the channels past its end as
    for(int i = JsonInputs.size(); i < maxInputs; i++) inputChannel[i]->reset();   // they were: still measuring
  }
  return true;
}

//********************************** configIntegrators ***********************************************

bool configIntegrators(const char* JsonStr){

      // Create new ScriptSet from Json config

  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonArray integratorsArray = Json.as<JsonArray>();
  if(parseError || integratorsArray.isNull()){
    log("integrators: Json parse failed");
    return false;
  }

      // Make existing integrations null so integrations can't reference integrations.

  ScriptSet *oldIntegrations = integrations;
  integrations = new ScriptSet();

      // Move integrators for enduring integrations

  ScriptSet* newIntegrations = new ScriptSet(integratorsArray);
  Script *newScript = newIntegrations->first();
  while(newScript){
    Script *oldScript = oldIntegrations->first();
    while(oldScript){
      if(strcmp(newScript->name(), oldScript->name()) == 0){
        newScript->setParm(oldScript->getParm());
        oldScript->setParm(nullptr);
        break;
      }
      oldScript = oldScript->next();
    }
    newScript = newScript->next();
  }

      // Remove integrators from abandoned integrations

  Script *oldScript = oldIntegrations->first();
  while(oldScript){
    if(oldScript->getParm()){
      ((integrator*)oldScript->getParm())->end();
      oldScript->setParm(nullptr);
    }
    oldScript = oldScript->next();
  }

        // Create integrators for new integrations and call config for all.

  newScript = newIntegrations->first();
  while(newScript){
    integrator *newIntegrator = (integrator *)newScript->getParm();
    if(! newIntegrator){ 
      newIntegrator = new integrator();
      newScript->setParm((void*)newIntegrator);
    }
    if(! newIntegrator->config(newScript)){
      log("integrator: config failed %s", newScript->name());
    }
    newScript = newScript->next();
  }

        // B124: scripts (outputs, uploaders) refer to an integration by its place in the list. If the names
        // or their order changed, uploaders rebuild their scripts even when their own section didn't.

  Script* a = oldIntegrations->first();
  Script* b = newIntegrations->first();
  while(a && b && strcmp(a->name(), b->name()) == 0){
    a = a->next();
    b = b->next();
  }
  if(a || b) integrationsGeneration++;

  delete oldIntegrations;
  delete integrations;
  integrations = newIntegrations;
  return true;
} 

//********************************** configOutputs ***********************************************

bool configOutputs(const char* JsonStr){
  JsonDocument Json;
  trace(T_CONFIG,31);
  DeserializationError parseError = deserializeJson(Json, JsonStr);
  JsonArray outputsArray = Json.as<JsonArray>();
  trace(T_CONFIG,31,1);
  if(parseError || outputsArray.isNull()){
    log("outputs: Json parse failed");
    return false;
  }
  trace(T_CONFIG,31,2);
  outputs = new ScriptSet(outputsArray);
  trace(T_CONFIG,31,3);
  return true;
} 

/********************************** configmasterPhaseArray ********************************************
 * 
 * Phase shift can be specified as an array of shift value steps dependent on Voltage (VT), or
 * current (CT) as well as frequency (50Hz or 60Hz).  These values go into the calculation of
 * net phase shift along with shift attributable to derived reference and timing in the sampling
 * code.  The net is used to shift the voltage array prior to calculating real power.
 * 
 * This function will:
 * 
 * 1) Build a working table of each unique model configured.
 * 2) Search the table.txt file for each model and the existence of either dynamic phase array.
 * 3) allocate a single array to contain each of the unique arrays.
 * 4) Parse each of the unique model/Hz arrays and add to the master array, zero delimited.
 * 5) Set pointers in each iotaInputChannel to their corresponding dynamic phase arrays
 * 
 * **********************************************************************************************/

struct  modelTable {
  char*     model;
  int32_t   p50_pos;                    // B126: int16_t wrapped in a file over 32 KB
  int32_t   p60_pos;
  int       p50_n;                      // entries counted for it (arrayCopy writes no more)
  int       p60_n;
  int16_t*  p50_ptr;
  int16_t*  p60_ptr;
};

        // 0 if the array can't be read to its "]", or has more values than arrayCopy() has room for.
        // After a failed read, available() stays positive.
int arraySize(SdMedia::Stream tableFile){
    int commas = 0, in;
    while((in = tableFile.read()) != ']'){
      if(in < 0 || commas == 99) return 0;
      if(in == ',') commas++;
    }
    return commas + 2;
}

        // B126: writes at most capacity entries (arraySize counted them up to the first "]", but the copy
        // starts at the next "[": with "p50":0],"x":[...] it wrote past the master array), and keeps an
        // odd number of values (phase, limit, ..., phase) so lookupPhase() stops at the terminator.

bool arrayCopy(SdMedia::Stream tableFile, int16_t** entry, int capacity){
    char buf[100];
    if( ! tableFile.find('[')){
      return false;
    }
    int count = 0;
    int len = 0, in;
    while((in = tableFile.read()) != ']'){
      if(in < 0 || len == int(sizeof buf) - 1) return false;   // half a value is worse than none
      buf[len++] = in;
    }
    buf[len] = 0;
    char* pos = buf;
    int16_t* start = *entry;
    while(*pos != 0 && count < capacity - 1){
      float num = strtof(pos, &pos);
      start[count++] = (num * 100) + 0.5;
      pos = strchr(pos, ',');
      if(pos == nullptr) break;
      pos++;
    }
    if(!count) return false;
    if(count % 2 == 0) count--;   // an even-length array: drop the last (a limit without a phase)
    start[count] = 0;
    *entry = start + capacity;                // the space counted for it, used or not
    return true;
}


// The catalogue served to browsers is gzip. Only its model names are plain text.
static void missingPhaseTables(const modelTable* table, int models){
#ifdef IOTAWATT_EMBED_WEBUI
  String names;
  for(int t=0; t<models; t++){
    if(table[t].p50_ptr || table[t].p60_ptr) continue;
    for(auto p = PSTR(WEBUI_PHASE_MODELS); pgm_read_byte(p); p += strlen_P(p)+1){
      if(!strcmp_P(table[t].model, p)){
        if(names.length()) names += F(", ");
        names += table[t].model;
        break;
      }
    }
  }
  if(names.length()) log("Config: no phase tables in " IOTA_TABLE_PATH " for %s.", names.c_str());
#endif
}

bool configMasterPhaseArray(){

  // Allocate a table for unique models

  trace(T_CONFIG,20,1);
  modelTable table[maxInputs];
  int models = 0;
  for (int i = 0; i < maxInputs; i++){
    if (inputChannel[i]->isActive()){
      int t;
      for (t = 0; t < models; t++){
        if (strcmp(inputChannel[i]->_model, table[t].model) == 0){
          break;
        }
      }
      if (t == models){
        table[t].model = inputChannel[i]->_model;
        table[t].p50_pos = 0;
        table[t].p60_pos = 0;
        table[t].p50_n = 0;
        table[t].p60_n = 0;
        table[t].p50_ptr = nullptr;
        table[t].p60_ptr = nullptr;
        models++;
      }
    }
  }

  // Lookup models in table file.
  // Count total masterPhaseArray entries required

  trace(T_CONFIG, 20, 2);
  SdMedia::Stream tableFile;
  tableFile = SdMedia::open(F(IOTA_TABLE_PATH), FILE_READ);
  if(!tableFile){
    missingPhaseTables(table, models);
    return false;
  }
  tableFile.setTimeout(0);              // or find() waits a second at the end and at an unreadable sector

  trace(T_CONFIG, 20, 3);
  int totalEntries = 0;
  bool unread = false;
  char p50[8], p60[8], brace[2] = {'}', 0};
  strcpy_P(p50, PSTR("\"p50\":"));
  strcpy_P(p60, PSTR("\"p60\":"));
  for(int t=0; t<models; t++){
    trace(T_CONFIG, 21);
    String quotedModel = String('"') + table[t].model + '"';   // exact match: "TDC DA-10-09" is a prefix of "TDC DA-10-09-E6"
    if(tableFile.seek(0) && tableFile.find(quotedModel.c_str())){
      trace(T_CONFIG, 22);
      int pos = tableFile.position();
      if(tableFile.findUntil(p50, 6, brace, 1)){
        table[t].p50_pos = tableFile.position();
        table[t].p50_n = arraySize(tableFile);
        unread |= !table[t].p50_n;
        totalEntries += table[t].p50_n;
      }
      else unread |= tableFile.available() && tableFile.read() < 0;
      if(tableFile.seek(pos) && tableFile.findUntil(p60, 6, brace, 1)){
        table[t].p60_pos = tableFile.position();
        table[t].p60_n = arraySize(tableFile);
        unread |= !table[t].p60_n;
        totalEntries += table[t].p60_n;
      }
      else unread |= tableFile.available() && tableFile.read() < 0;
    }
    else unread |= tableFile.available() > 0;   // stopped before the end of the file
  }

  // allocate master array to contain all of the individual arrays.
  // Pointers will be set to subarrays in master;

  trace(T_CONFIG, 20, 4);
  delete[] masterPhaseArray;
  masterPhaseArray = new(std::nothrow) int16_t[totalEntries];
  if(!masterPhaseArray && totalEntries){
    models = 0;                         // no memory: no tables
    unread = true;
  }
  int16_t* nextArray = masterPhaseArray;

        // Copy arrays into master and save pointers to them.

  trace(T_CONFIG, 20, 5);
  for(int t=0; t<models; t++){
    if(table[t].p50_n){
      table[t].p50_ptr = nextArray;
      if( ! tableFile.seek(table[t].p50_pos) || ! arrayCopy(tableFile, &nextArray, table[t].p50_n)){
        table[t].p50_ptr = nullptr;
        unread = true;
      }
    }
    if(table[t].p60_n){
      table[t].p60_ptr = nextArray;
      if( ! tableFile.seek(table[t].p60_pos) || ! arrayCopy(tableFile, &nextArray, table[t].p60_n)){
        table[t].p60_ptr = nullptr;
        unread = true;
      }
    }
  }

  // Set array pointers in inputs

  trace(T_CONFIG, 20, 6);
  for(int i=0; i<maxInputs; i++){
    IotaInputChannel* input = inputChannel[i];
    input->_p50 = nullptr;
    input->_p60 = nullptr;
    if(input->isActive()){
      for(int t=0; t<models; t++){
        if(strcmp(input->_model, table[t].model) == 0){
          input->_p50 = table[t].p50_ptr;
          input->_p60 = table[t].p60_ptr;
          break;
        }
      }
    }
  }
    
  trace(T_CONFIG, 20, 7);
  tableFile.close();
  if(unread) log("Config: can't read all of " IOTA_TABLE_PATH ", phase corrections are missing.");
  else missingPhaseTables(table, models);
  return true;
}