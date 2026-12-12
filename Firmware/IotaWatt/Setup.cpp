#include "IotaWatt.h"
#include <sntp.h>                       // sntp_servermode_dhcp()
#include "splitstr.h"
#include "uploaders/Uploader_Registry.h"
#include "auth.h"
#if __has_include("buildId.h")
#include "buildId.h"                    // IOTAWATT_BUILD: the commit built (scripts/build_id.py)
#endif
#ifndef IOTAWATT_BUILD
#define IOTAWATT_BUILD "unknown"
#endif

static Ticker supervisor;

static bool mountSD(){
  for(uint32_t hz : {SD_SCK_MHZ(25), SD_SCK_MHZ(8), SD_SCK_MHZ(4)}){
    digitalWrite(pin_CS_ADC0, HIGH);     // shared with greenLed during recovery
    digitalWrite(pin_CS_ADC1, HIGH);
    digitalWrite(pin_CS_SDcard, HIGH);
    SDFS.setConfig(SDFSConfig(pin_CS_SDcard, hz));
    if(SDFS.begin()) return true;
    digitalWrite(pin_CS_SDcard, HIGH);
    delay(100);
  }
  return false;
}

static void startSDServices();
static uint32_t probeSD(serviceBlock*);

void setup()
{
  Boot::begin(ESP.getResetInfoPtr()->reason, IOTAWATT_BUILD);
  supervisor.attach(10, Boot::supervise);

  //*************************************** Start Serial connection (if any)***************************
   
  Serial.begin(115200, SERIAL_8N1, SERIAL_TX_ONLY);
  delay(250);

  //*************************************** Start SPI *************************************************

  pinMode(pin_CS_ADC0, OUTPUT);                // Make sure all the CS pins are HIGH
  digitalWrite(pin_CS_ADC0,HIGH);
  pinMode(pin_CS_ADC1,OUTPUT);
  digitalWrite(pin_CS_ADC1,HIGH);
  pinMode(pin_CS_SDcard,OUTPUT);
  digitalWrite(pin_CS_SDcard,HIGH);
  
  pinMode(redLed,OUTPUT);
  digitalWrite(redLed,LOW);

  //*************************************** Initialize SPI *******************************************
  
  SPI.begin();
  Serial.println("\r\nSPI started.");
   
  //*************************************** Initialize the SD card ************************************

  hasSD = mountSD();
  if(hasSD) log("SD initialized.");
  else log("SD unavailable. Retrying once a minute.");
  
  //*************************************** Check RTC   *****************************
  
  Wire.begin(pin_I2C_SDA, pin_I2C_SCL);
  rtc.begin();
  if (rtc.isRunning())
  {
    if(rtc.lostPower()){
      powerFailRestart = true;
      rtc.resetLostPower();
    }
    timeRefNTP = rtc.now().unixtime() + SECONDS_PER_SEVENTY_YEARS;
    timeRefMs = millis();
    RTCrunning = true;
    log("Real Time Clock is running. Unix time %d ", UTCtime());
  }
  else {
    log("Real Time Clock not running.");
  }
  programStartTime = UTCtime();
  
    //**************************************** Display the trace ****************************************
  if(powerFailRestart){
    log("Reset Reason: Power-fail restart.");
  }
  else {
    log("Reset reason: %s", ESP.getResetReason().c_str());
    logTrace();
  }
  log("ESP8266 ID: %d, RTC %s",ESP.getChipId(), rtc.model().c_str());

  // ****************************************** Flush the trace ************************************

  traceEntry.seq = 0;
  for(int i=0; i<32; i++) trace(0,0);

//*************************************** Process the EEPROM ****************************************

EEprom* EE = new EEprom;
uint8_t* EEbytes = (uint8_t*) EE;
size_t EEsize = sizeof(EEprom);

    // Initialize the EEprom for testing.
    // Ordinarily this is done in manufacturing but homegrown users
    // can activate this code to initialize their EEprom.

// EEPROM.begin(EEsize);
// memcpy(EE->id, "IoTaWatt", 8);
// EE->EEversion = 0;
// EE->deviceMajorVersion = 5;
// EE->deviceMinorVersion = 0;
// EE->mfgDate = 0;
// EE->mfgLot = 0;
// EE->mfgBurden = 20;
// EE->mfgRefVolts = 2500;
// for(int i=0; i<EEsize; i++){
//   EEPROM.write(i,EEbytes[i]);
// }
// EEPROM.end();

EEPROM.begin(EEsize);
for(int i=0; i<EEsize; i++){
  EEbytes[i] = EEPROM.read(i);
}
if( ! memcmp(EE->id, "IoTaWatt", 8)){
  if(EE->EEversion > 0){
    log("EEPROM unrecognized version %d", EE->EEversion);
  } else {
    deviceMajorVersion = EE->deviceMajorVersion;
    deviceMinorVersion  = EE->deviceMinorVersion;
    VrefVolts = (float)EE->mfgRefVolts / 1000.0;
  }
} 
EEPROM.end();
delete EE;
EE = nullptr;

//**************************************** Display software version *********************************

log("IoTaWatt %d.%s, %s firmware version %s, build %s", deviceMajorVersion, deviceMajorVersion < 5 ? "x" : String(deviceMinorVersion).c_str(), IOTAWATT_PRODUCT, IOTAWATT_VERSION, IOTAWATT_BUILD);

//*************************************** Mount the SPIFFS ******************************************

if(spiffsBegin()){
  log("SPIFFS mounted.");
} else {
  if(spiffsFormat()){
    log("SPIFFS formated");
    if(spiffsBegin()){
      log("SPIFFS mounted.");
    }
  } else {
    log("SPIFFS format failed");
  }
}

//*************************** */ Initialize the uploader registry **********************************

declare_uploaders();

//************************************* Process Config file *****************************************
  deviceName = charstar(F(DEVICE_NAME));
  updateClass = charstar(F("NONE"));

  if(hasSD) startSDServices();

#ifdef IOTAWATT_EMBED_WEBUI
  log("webui: %s web UI %s", webuiFromSD ? "SD card (embedded as fallback)," : "embedded", WEBUI_ID);
#endif 

//*************************************** Start the WiFi  connection *****************************
  WiFi.hostname(deviceName);
  WiFi.setAutoConnect(true);
  WiFi.setAutoReconnect(true);
  sntp_servermode_dhcp(1);              // accept time servers from DHCP option 42 (read by timeSync)
  WiFi.begin();
  if(WiFi.status() != WL_CONNECTED){
    WiFi.reconnect();
  }

        // If the RTC is not running or power fail restart
        // Use the WiFi Manager.

  if(hasSD && Boot::ledger.tier == Boot::Normal && (!RTCrunning || powerFailRestart)){
    uint32_t autoConnectTimeout = millis() + 3000UL;
    while(WiFi.status() != WL_CONNECTED){
      if(millis() > autoConnectTimeout){
        setLedCycle(LED_CONNECT_WIFI);
        WiFiManager wifiManager;
        wifiManager.setDebugOutput(false);
        wifiManager.setConfigPortalTimeout(120);
        String ssid = "iota" + String(ESP.getChipId());
        log("Connecting with WiFiManager.");
        wifiManager.autoConnect(ssid.c_str(), deviceName);
        endLedCycle();
        if(!WiFi.isConnected()) WiFi.reconnect();
        break;
      }
      yield();
    }
  }

 //*************************************** Start the web server ****************************

  server.onNotFound(handleRequest);
  const char * headerkeys[] = {
    "X-configSHA256",
    "Accept-Encoding",               // embedded web UI: gzip or not (webServer.cpp)
    "X-IotaWatt-Request",            // a page confirms a change (S28, webServer.cpp)
    "Sec-Fetch-Site",                // where a browser request comes from (S28)
    "X-IotaWatt-Update",             // local updates (webServer.cpp)
  };
  size_t headerkeyssize = sizeof(headerkeys)/sizeof(char*);
  server.collectHeaders(headerkeys, headerkeyssize );
#ifdef CORE_3_0
  server.addHook(webRequestHook);       // S37: the login decided before any request body is read
#endif
  server.begin();
  log("HTTP server started");
  WiFi.mode(WIFI_STA);
  
 //*************************************** Start the logging services *********************************

  NewService(WiFiService, T_WiFi); 
  NewService(timeSync, T_timeSync);
  NewService(statService, T_stats);
  if(!hasSD){
    setLedCycle(LED_SD_INIT_FAILURE);
    NewService(probeSD);
  }
  else if(!validConfig){
    setLedCycle(LED_BAD_CONFIG);
  }

}  // setup()
/***************************************** End of Setup **********************************************/

static void startSDServices(){
  // This runs once, whether the card mounted at boot or during a later probe.
  const auto& boot = Boot::ledger;
  log("Current boot: reason=%u, tag=%u%s, streak=%u, tier=%u%s", boot.reason, boot.lastTag,
      boot.lastTag == Boot::DataStall ? " (DataStall)" : boot.lastTag == Boot::Supervisor ? " (Supervisor)" : "",
      boot.streak, boot.tier, boot.tier == Boot::Normal ? "" : " (safe mode)");
  const auto& prior = Boot::previous;
  if(prior.magic){
    log("Previous boot: uptime=%u ms, minHeap=%u, minBlock=%u, reason=%u, tag=%u, priorTrace=%u",
        prior.uptimeMs, prior.minHeap, prior.minBlock, prior.reason, prior.lastTag, prior.priorTrace);
  }
  copyUpdate(String(IOTAWATT_VERSION));
  releaseCleanup(IOTAWATT_VERSION);

        // B144: the passwords first: their file records the device name they were made with (the Digest
        // realm), and a configuration naming another device mustn't change it, or every login fails.
        // Before that line, older password files carry no realm and the configuration's name is used.

  authLoadPwds();
  if(authRealm && authRealm[0] && strcmp(authRealm, deviceName) != 0){
    delete[] deviceName;
    deviceName = charstar(authRealm);
  }
  validConfig = setConfig("config.txt");
  if(! validConfig){
    log("config file invalid, attempting recovery.");
    validConfig = recoverConfig();
    log("configuration recovery %ssuccessful.", validConfig ? "" : "un");
  }

  log("Local time zone: %+d:%02d%s", (int)localTimeDiff/60, (int)localTimeDiff%60, timezoneRule ? ", using DST/BST when in effect." : "");
  log("device name: %s", deviceName);

  // No SD means no password file. Don't even register the upload handlers until auth is loaded.
  server.on(F("/edit"), HTTP_POST, handleUploadDone, handleFileUpload);
  server.on(F("/update/upload"), HTTP_POST, handleUpdateUploadDone, handleUpdateUpload);
  NewService(updater, T_UPDATE);
  NewService(dataLog, T_datalog);
  NewService(historyLog, T_history);
}

static uint32_t probeSD(serviceBlock*){
  static uint32_t last = millis();
  if(millis() - last < 60000) return 1000;
  last = millis();
  Led_timer.detach();
  if(!mountSD()){
    setLedCycle(LED_SD_INIT_FAILURE);
    return 1000;
  }
  hasSD = true;
  startSDServices();
  WiFi.hostname(deviceName);
  endLedCycle();
  if(!validConfig) setLedCycle(LED_BAD_CONFIG);
  return 0;
}

void setLedCycle(const char* pattern){
  Led_timer.detach();
  ledCount = 0;
  strlcpy(ledColor, pattern, sizeof ledColor);
  Led_timer.attach(0.5, ledBlink);
}

void endLedCycle(){
  Led_timer.detach();
  setLedState();
}

void ledBlink(){
  digitalWrite(greenLed, LOW);
  digitalWrite(redLed, LOW);
  if(ledColor[ledCount] == 0) ledCount = 0;
  if(ledColor[ledCount] == 'R')digitalWrite(redLed, HIGH);
  else if(ledColor[ledCount] == 'G')digitalWrite(greenLed, HIGH);
  ledCount++;
}

void setLedState(){
  if(validConfig){
    digitalWrite(greenLed, HIGH);
    digitalWrite(redLed, LOW);
    if( !RTCrunning || WiFi.status() != WL_CONNECTED){
      digitalWrite(redLed, HIGH);
    }
  }
} 