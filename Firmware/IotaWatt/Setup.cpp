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

static void startSDServices(bool upstream);
#include "liveLogs.h"
#include "sdMount.h"
#include "configFile.h"
#include "statCursor.h"
static void detachSDUsers(bool replacement);
static void resumeSDUsers(bool replacement);
#include "sdRecovery.h"

void setup()
{
  // Part of the signed sketch, not metadata provided by the transport.
  // Git hashes identify builds but do not order them. Compare UTC build IDs.
  static const struct { uint32_t magic[2], epoch; char id[12]; } stamp PROGMEM __attribute__((used)) =
    {{0x31545749, 0x21444942}, IOTAWATT_BUILD_UTC, IOTAWATT_BUILD};
  char build[sizeof stamp.id];
  memcpy_P(build, stamp.id, sizeof build);
  Boot::begin(ESP.getResetInfoPtr()->reason, build);
  supervisor.attach(10, Boot::supervise);

  //*************************************** Start Serial connection (if any)***************************
   
  Serial.setRxBufferSize(32);           // receive only the recovery command (authConsole)
  Serial.begin(115200, SERIAL_8N1, SERIAL_FULL);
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
  Serial.println(F("\r\nSPI started."));
   
  //*************************************** Initialize the SD card ************************************

  hasSD = mountSD();
  const bool upstream = hasSD && IotaLog::upstreamCard(); // before our first message
  if(hasSD) log("SD initialized at %u MHz.", unsigned(SdMedia::mhz));
  else if(SdMedia::phase != SdMedia::Stopped) log("SD unavailable. Retrying once a minute.");
  Boot::storageEvents();
  
  //*************************************** Check RTC   *****************************
  
  // First snapshot only. timeSync verifies advancement before logging.
  checkRTC();
  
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

{
  EEPROMClass eeprom;
  eeprom.begin(EEsize);
  for(int i=0; i<EEsize; i++){
    EEbytes[i] = eeprom.read(i);
  }
  if( ! memcmp_P(EE->id, PSTR("IoTaWatt"), 8)){
    if(EE->EEversion > 0){
      log("EEPROM unrecognized version %d", EE->EEversion);
    } else {
      deviceMajorVersion = EE->deviceMajorVersion;
      deviceMinorVersion  = EE->deviceMinorVersion;
      VrefVolts = (float)EE->mfgRefVolts / 1000.0;
    }
  }
  eeprom.end();
}
delete EE;
EE = nullptr;

//**************************************** Display software version *********************************

if(deviceMajorVersion < 5){
  log("IoTaWatt %d.x, " IOTAWATT_PRODUCT " firmware version " IOTAWATT_VERSION ", build " IOTAWATT_BUILD ", CPU %u MHz",
      deviceMajorVersion, unsigned(ESP.getCpuFreqMHz()));
} else {
  log("IoTaWatt %d.%u, " IOTAWATT_PRODUCT " firmware version " IOTAWATT_VERSION ", build " IOTAWATT_BUILD ", CPU %u MHz",
      deviceMajorVersion, unsigned(deviceMinorVersion), unsigned(ESP.getCpuFreqMHz()));
}

//*************************************** Mount the SPIFFS ******************************************

if(spiffsBegin()){
  log("SPIFFS mounted.");
} else {
  log("SPIFFS unavailable; preserving flash, settings degraded.");
}

//*************************** */ Initialize the uploader registry **********************************

declare_uploaders();

//************************************* Process Config file *****************************************
  deviceName = charstar(F(DEVICE_NAME));

  if(hasSD) startSDServices(upstream);
  else {
    SdMedia::attached = false;
    authNoCard(); // use the flash credentials, including their Digest realm
  }
  SdMedia::startVisit();

#ifdef IOTAWATT_EMBED_WEBUI
  if(webuiFromSD) log("webui: SD card (embedded as fallback), web UI " WEBUI_ID);
  else log("webui: embedded web UI " WEBUI_ID);
#endif 

//*************************************** Start the WiFi  connection *****************************
  sntp_servermode_dhcp(1);              // accept time servers from DHCP option 42 (read by timeSync)
  wifiStart();                         // association and setup run alongside logging

 //*************************************** Start the web server ****************************

  server.onNotFound(handleRequest);
  server.collectHeaders(
    F("X-configSHA256"),
    F("Origin"),                        // setup form must originate on the hotspot
    F("Accept-Encoding"),               // embedded web UI: gzip or not (webServer.cpp)
    F("X-IotaWatt-Request"),            // a page confirms a change (S28, webServer.cpp)
    F("Sec-Fetch-Site"),                // where a browser request comes from (S28)
    F("X-IotaWatt-Update")              // local updates (webServer.cpp)
  );
#ifdef CORE_3_0
  server.addHook(webRequestHook);       // S37: the login decided before any request body is read
#endif
  webStartStation();
  log("HTTP server started");
  
 //*************************************** Start the logging services *********************************

  NewService(WiFiService, T_WiFi); 
  NewService(timeSync, T_timeSync);
  NewService(statService, T_stats);
#ifndef IOTAWATT_BENCH
  NewService(SdRecovery::dispatch);
#endif
  Boot::storageEvents();
  if(!hasSD){
    setLedCycle(LED_SD_INIT_FAILURE);
    if(SdMedia::phase != SdMedia::Stopped) NewService(probeSD);
  }
  else if(!validConfig){
    setLedCycle(LED_BAD_CONFIG);
  }

#ifdef IOTAWATT_BENCH
  extern void runBench();
  runBench();
#endif
}  // setup()
/***************************************** End of Setup **********************************************/

static void installSDUsers(){
  static bool registered;
  if(!registered){
    server.on(F("/edit"), HTTP_POST, handleUploadDone, handleFileUpload);
    server.on(F("/update/upload"), HTTP_POST, handleUpdateUploadDone, handleUpdateUpload);
    registered = true;
  }
  NewService(dataLog, T_datalog);
  NewService(historyLog, T_history);
}

static void detachSDUsers(bool replacement){
  retireLogServices();
  extern bool synchronized;
  synchronized = false;
  for(auto s = integrations->first(); s; s = s->next()){
    auto instance = static_cast<integrator*>(s->getParm());
    if(!instance) continue;
    if(replacement) instance->end(false); // abandon, never unlink on another card
    else instance->remount();
  }
  if(!replacement) return;
  getNewConfig = validConfig = sampling = webuiFromSD = false;
  metricsAccess() = MetricsAccess::Off;
  Boot::progress.logPending = Boot::progress.haveRecord = Boot::progress.tracking = false;
  for(auto names = get_uploader_list(); *names; ++names) delete_uploader(*names);
  if(PVoutput){ PVoutput->end(); PVoutput = nullptr; }
  delete integrations;
  integrations = new ScriptSet();
  delete outputs;
  outputs = new ScriptSet();
  for(int i = 0; i < maxInputs; ++i){
    inputChannel[i]->reset();
    inputChannel[i]->~IotaInputChannel();
    new(inputChannel[i]) IotaInputChannel(i);
    StatCursor::at(i) = {};
  }
}

static void resumeSDUsers(bool){
  logFailed = false;
  bool active = false;
  for(int i=0; i < maxInputs; ++i) active |= inputChannel[i]->isActive();
  if(!timeValid || !active) Boot::progress.logExpected = false;
  installSDUsers();
  wifiRefreshName();
  endLedCycle();
  if(!validConfig) setLedCycle(LED_BAD_CONFIG);
}

static void startSDServices(bool upstream){
  // This runs once, whether the card mounted at boot or during a later probe.
  const auto& boot = Boot::ledger;
  char tagNote[16];
  strcpy_P(tagNote, boot.lastTag == Boot::DataStall ? PSTR(" (DataStall)")
                  : boot.lastTag == Boot::Supervisor ? PSTR(" (Supervisor)") : PSTR(""));
  char tierNote[16];
  strcpy_P(tierNote, boot.tier == Boot::Normal ? PSTR("") : PSTR(" (safe mode)"));
  log("Current boot: reason=%u, tag=%u%s, streak=%u, tier=%u%s", boot.reason, boot.lastTag,
      tagNote, boot.streak, boot.tier, tierNote);
  const auto& prior = Boot::previous;
  if(prior.magic){
    log("Previous boot: uptime=%u ms, minHeap=%u, minBlock=%u, reason=%u, tag=%u, priorTrace=%u",
        prior.uptimeMs, prior.minHeap, prior.minBlock, prior.reason, prior.lastTag, prior.priorTrace);
  }

        // B144: the passwords first: their file records the device name they were made with (the Digest
        // realm), and a configuration naming another device mustn't change it, or every login fails.
        // Before that line, older password files carry no realm and the configuration's name is used.

  authLoadPwds();
  webUpdateBegin();
  validConfig = loadConfig(upstream);

  if(timezoneRule){
    log("Local time zone: %+d:%02d, using DST/BST when in effect.", (int)localTimeDiff/60, (int)localTimeDiff%60);
  } else {
    log("Local time zone: %+d:%02d", (int)localTimeDiff/60, (int)localTimeDiff%60);
  }
  log("device name: %s", deviceName);

  if(!hasSD){ SdMedia::attached = false; return; }
  Boot::rememberRate(SdMedia::rateHint);
  installSDUsers();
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
  if(wifiPortalActive()) return;       // loop drives the setup indication
  // GPIO0 is ADC0 CS. Never select it from a timer, even with bad config
  // (the web server can still be using the card). Blink red only.
  digitalWrite(redLed, LOW);
  if(ledColor[ledCount] == 0) ledCount = 0;
  if(ledColor[ledCount] == 'R')digitalWrite(redLed, HIGH);
  ledCount++;
}

void setLedState(){
  if(wifiPortalActive()){
    // Green is also ADC0 chip-select: leave it high while sampling. Pulse
    // only red in the loop, never select the ADC from a timer callback.
    digitalWrite(greenLed, HIGH);
    digitalWrite(redLed, (millis() / 500) & 1);
  }
  else if(validConfig){
    digitalWrite(greenLed, HIGH);
    digitalWrite(redLed, LOW);
    if( !RTCrunning || WiFi.status() != WL_CONNECTED){
      digitalWrite(redLed, HIGH);
    }
  }
}
