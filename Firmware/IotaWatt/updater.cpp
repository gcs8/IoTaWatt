#include "IotaWatt.h"

bool   unpackUpdate(String updateVersion);

static const char updateURL_P[] PROGMEM = IOTA_UPDATE_HOST;
static const char updatePath_P[] = IOTA_VERSIONS_PATH;

/*************************************************************************************************
 * 
 *          updater - Service to check and update firmware
 * 
 *************************************************************************************************/
uint32_t updater(struct serviceBlock* _serviceBlock) {
  enum states {initialize, checkAutoUpdate, getVersion, waitVersion, createFile, download, waitDownload, install, getTable, waitTable};
  static states state = initialize;
  static asyncHTTPrequest* request = nullptr;
  static String updateVersion;
  static File releaseFile;
  static bool upToDate = false;
  static bool parseError = false;
  static int checkResponse = 0;
  static char* _updateClass = nullptr;
  static uint32_t lastVersionCheck = 0;
  static long latestTableVersion = -1;
  static uint32_t HTTPtoken = 0;

  trace(T_UPDATE,0); 
  if( ! WiFi.isConnected()){
    return UTCtime() + 1;
  }

  switch(state){

    case initialize: {
      trace(T_UPDATE,1);
      if( ! updateClass){
        updateClass = charstar("NONE");
      } 
      tableVersion = getTablesVersion();

            // IoTaWatt Reimagined never replaces itself with an official IoTaWatt release (which would
            // silently undo it): the service ends here. Update from Tools, Firmware update (README.md).

      if(strcmp(updateClass, "NONE") != 0){
        log("Updater: %s doesn't install official IoTaWatt releases automatically: auto-update class %s ignored.",
            IOTAWATT_PRODUCT, updateClass);
      }
      return 0;
    }

    case checkAutoUpdate: {
      trace(T_UPDATE,2); 
      if( ! updateClass){
        updateClass = charstar("NONE");
      }
      if(strcmp(updateClass, _updateClass) != 0){
        delete[] _updateClass;
        _updateClass = charstar(updateClass);
        log("Updater: Auto-update class changed to %s", _updateClass);
        if (strcmp(updateClass, "NONE") != 0){
          lastVersionCheck = 0;
          upToDate = false;
          state = getVersion;
          return 1;
        }
      }
      else if (strcmp(_updateClass, "NONE") != 0 && UTCtime() - lastVersionCheck > updaterServiceInterval){
        lastVersionCheck = UTCtime();
        state = getVersion;
        return 1;
      }
      return UTCtime() + 7;
    }

    case getVersion: {
      trace(T_UPDATE,3); 
      if( ! WiFi.isConnected()){
        return UTCtime() + 1;
      }
      HTTPtoken = HTTPreserve(T_UPDATE);
      if( ! HTTPtoken){
        return UTCtime() + 1;
      }
      if( ! request){
        request = new asyncHTTPrequest;
      }
      request->setDebug(false);
      String URL(FPSTR(updateURL_P));
      URL += FPSTR(updatePath_P);
      if( ! request->open("GET", URL.c_str())){
        HTTPrelease(HTTPtoken);
        return UTCtime() + 60;
      }
      request->setTimeout(10);
      if( ! request->send()){
        request->abort();
        HTTPrelease(HTTPtoken);;
        return UTCtime() + 60;
      }
      state = waitVersion;
      return 1;
    }

    case waitVersion: {
      trace(T_UPDATE,4); 
      if(request->readyState() != 4){
        return UTCtime() + 1;
      }
      HTTPrelease(HTTPtoken);
      int responseCode = request->responseHTTPcode();
      String responseText = request->responseText();
      delete request;
      request = nullptr;

          // Handle error response

      if(responseCode != 200){
        if( responseCode != checkResponse){
          log("Updater: Invalid response from server. HTTPcode: %d", responseCode);
        }
        checkResponse = responseCode;
        state = checkAutoUpdate;
        if(responseCode == 403){
          lastVersionCheck = UTCtime();
        }
        return UTCtime() + 301;
      }
      JsonDocument Json;
      DeserializationError jsonError = deserializeJson(Json, responseText);
      JsonObject response = Json.as<JsonObject>();
      if(jsonError || response.isNull()){
        if(!parseError){
          log("Updater: could not parse versions.json file.");
        }
        parseError = true;
        state = checkAutoUpdate;
        lastVersionCheck = UTCtime();
        return 1;
      }
      parseError = false;

      // Check for "classes" object

      JsonObject classes = response[F("classes")];
      if(classes.isNull()){
        if(!parseError){
          log("Updater: versions.json is invalid.");
        }
        parseError = true;
        state = checkAutoUpdate;
        lastVersionCheck = UTCtime();
        return 1;
      }      

            // Check if response contains the configured auto-update class

      if( ! classes[updateClass].isNull()){
        updateVersion = classes[updateClass].as<const char*>();
        if(updateVersion.equals(IOTAWATT_VERSION)){
          if( ! upToDate){
            log("Updater: Auto-update is current for class %s.", updateClass);
            upToDate = true;
          }
        }
        else {
          log("Updater: Update from %s to %s", IOTAWATT_VERSION, updateVersion.c_str());
          state = createFile;
          return 1;
        }
      }
      else {
        log("Updater: Unrecognized auto-update class %s.", updateClass);
        upToDate = true;
      }

            // Check tables file version

            // Tables come over plain HTTP, unsigned (S6): only when auto-update is on, and checked
            // before use (tablesFileValid).
      if( ! response[F("tables")].isNull() && strcmp(updateClass, "NONE") != 0){
        latestTableVersion = parseSemanticVersion(response[F("tables")].as<const char *>());
        if (latestTableVersion > tableVersion){
          log("Updater: update tables from %s to %s", displaySemanticVersion(tableVersion).c_str(), displaySemanticVersion(latestTableVersion).c_str());
          state = getTable;
          return 1;
        }
      }

      state = checkAutoUpdate;
      lastVersionCheck = UTCtime();
      return 1;
    }

    case createFile: {
      trace(T_UPDATE,5); 
      log("Updater: download %s", updateVersion.c_str());
      String filePath = "download/" + updateVersion + ".bin";
      deleteRecursive(filePath);
      releaseFile = SD.open(filePath.c_str(), FILE_WRITE);
      if(! releaseFile){
        log("Updater: Cannot create download file.");
        state = checkAutoUpdate;
        return UTCtime() + 60;
      }
      state = download;
      return 1;
    }
      
    case download: {
      trace(T_UPDATE,6);   
      if( ! WiFi.isConnected()){
        return UTCtime() + 1;
      }
      HTTPtoken = HTTPreserve(T_UPDATE, true);
      if( ! HTTPtoken){
        return UTCtime() + 1;
      }
      if( ! request){
        request = new asyncHTTPrequest;
      }
      String URL = String(FPSTR(updateURL_P)) + String(F(IOTA_VERSIONS_DIR)) + updateVersion + ".bin";
      request->setDebug(false);
      trace(T_UPDATE,6);   
      if( ! request->open("GET", URL.c_str())){
        log("Updater: Cannot GET %s.", URL.c_str());
        HTTPrelease(HTTPtoken);
        state = checkAutoUpdate;
        lastVersionCheck = UTCtime();
        return 1;
      }
      trace(T_UPDATE,6);   
      request->setTimeout(5);
      request->onData([](void* arg, asyncHTTPrequest* request, size_t available){
        uint8_t *buf = new uint8_t[500];
        while(request->available()){
          size_t read = request->responseRead(buf, 500);
          releaseFile.write(buf, read);
        }
        delete[] buf;
        });
      request->send();

          // Writing to the SD in async handler can cause problems. If we return
          // and keep sampling, the onData handler could interupt another service
          // in the middle of SDcard work.  So we will go synchronous here and wait
          // for the entire update blob to be transfered and written to SD.
          // Takes about 5-10 seconds.

      setLedCycle(LED_UPDATING);
      while(request->readyState() != 4){
        yield();
      }
      trace(T_UPDATE,6);   
      endLedCycle();
      HTTPrelease(HTTPtoken);
      size_t fileSize = releaseFile.size();
      releaseFile.close();
      trace(T_UPDATE,6);   
      if(request->responseHTTPcode() != 200){
        log("Updater: Download failed HTTPcode %d", request->responseHTTPcode());
        delete request;
        request = nullptr;
        String filePath = "download/" + updateVersion + ".bin";
        deleteRecursive(filePath);
        state = checkAutoUpdate;
        lastVersionCheck = UTCtime();
        return 1;
      }
      log("Updater: Release downloaded %dms, size %d", request->elapsedTime(), fileSize);
      releaseFile.close();
      delete request;
      request = nullptr;
      state = install;
      return 1;
    }

    case install: {
      trace(T_UPDATE,7); 
      if(unpackUpdate(updateVersion)){
        if(installUpdate(updateVersion)){
          log ("Updater: Firmware updated, restarting.");
          delay(500);
          Boot::restart(Boot::Update);
        }
      }
      lastVersionCheck = UTCtime();                 // back off like the other failure paths
      state = checkAutoUpdate;
      return 1;                                     // was missing: fell through into getTable
    }

    case getTable: {
      trace(T_UPDATE,10); 
      if( ! WiFi.isConnected()){
        return UTCtime() + 1;
      }
      HTTPtoken = HTTPreserve(T_UPDATE);
      if( ! HTTPtoken){
        return 250;
      }
      if( ! request){
        request = new asyncHTTPrequest;
      }
      String URL(FPSTR(IOTA_UPDATE_HOST));
      URL += F(IOTA_TABLE_DIR);
      URL += displaySemanticVersion(latestTableVersion);
      URL += ".txt";
      request->setDebug(false);
      if( ! request->open("GET", URL.c_str())){
        HTTPrelease(HTTPtoken);
        return UTCtime() + 60;
      }
      request->setTimeout(10);
      if( ! request->send()){
        request->abort();
        HTTPrelease(HTTPtoken);;
        return UTCtime() + 60;
      }
      state = waitTable;
      return 1;
    }

    case waitTable: {
      trace(T_UPDATE,20); 
      if(request->readyState() != 4){
        return 250;
      }
      HTTPrelease(HTTPtoken);
      int responseCode = request->responseHTTPcode();

          // Handle response

      if(responseCode == 200){
        if(SD.exists(F(IOTA_NEW_TABLE_PATH))) SD.remove(F(IOTA_NEW_TABLE_PATH));
        File tableFile = SD.open(F(IOTA_NEW_TABLE_PATH), FILE_WRITE);
        if(!tableFile){
          log("Updater: Cannot create %s.", IOTA_NEW_TABLE_PATH);
          delete request;                           // returning 0 (false) ended the updater service for good
          request = nullptr;
          lastVersionCheck = UTCtime();
          state = checkAutoUpdate;
          return UTCtime() + 60;
        }
        uint8_t buf[512];
        uint32_t total = 0;
        while(request->available()){
          int len = request->responseRead(buf, 512);
          total += len;
          if(total > 32768) break;                    // S23: no larger than a valid tables file (checked below)
          tableFile.write(buf, len);
        }
        tableFile.close();
        if( ! tablesFileValid(IOTA_NEW_TABLE_PATH, latestTableVersion)){
          log("Updater: downloaded tables rejected (not a valid tables file for %s).", displaySemanticVersion(latestTableVersion).c_str());
          SD.remove(F(IOTA_NEW_TABLE_PATH));
          delete request;
          request = nullptr;
          lastVersionCheck = UTCtime();
          state = checkAutoUpdate;
          return UTCtime() + 60;
        }
        SD.remove(F(IOTA_TABLE_PATH));
        SDFS.rename(F(IOTA_NEW_TABLE_PATH), F(IOTA_TABLE_PATH));
        tableVersion = getTablesVersion();
      }
      delete request;
      request = nullptr;
      lastVersionCheck = UTCtime();
      state = checkAutoUpdate;
      return 100;
    }
  }
  return UTCtime() + 1;
}


/***********************************************************************************************************
 * bool installUpdate(String version)
 * 
 * Install the update in the directory "version".
 * Directory contains the ESP8266 binary "iotawatt.bin" with an md5 hash appended.
 * After binary is successfully updated, the ESP is restarted.
 * Upon restart, any files remaining in the update directory are 
 * placed in the SD root directory, replacing any pre-existing version.
 * 
 **********************************************************************************************************/

bool installUpdate(String version){
  UpdaterClass update;
  File inFile;
  String inPath = version + "/iotawatt.bin";
  inFile = SD.open((char*)inPath.c_str());
  if( ! inFile) return false;
  uint32_t inLen = inFile.size() - 32;
  if( ! update.begin(inLen)){                       // room for it beside the running firmware?
    log("Updater: not enough room in flash for %u bytes (%u free), not installed.", inLen, ESP.getFreeSketchSpace());
    inFile.close();
    return false;
  }
  int buffSize = 512;
  uint8_t* buff = new uint8_t[buffSize];
  while(inLen){
    dataLogWDTFeed();                    // B147: the flash takes ~20 s with logging paused; the WDT
    int chunk = MIN(inLen, buffSize);    // must not restart the device in the middle of it (that
    inFile.read(buff, chunk);            // once left the old firmware running, with no answer)
    update.write(buff, chunk);
    inLen -= chunk;
  }
  inFile.read(buff,32);
  update.setMD5((char*)buff);
  delete[] buff;
  if( ! update.end()){
    int error = update.getError();
    xbuf errorMsg;
    update.printError(errorMsg);
    log("Updater: %s", errorMsg.readStringUntil('\r').c_str());
    log("Updater: update failed");
    return false; 
  }
  SD.remove((char*)inPath.c_str());
  log("Updater: firmware upgraded to version %s", version.c_str());
  return true;
}

        // A tables file is a JSON object of at most 32 KB with the expected version and the VT and CT
        // model lists (checked from a depth-1 summary, so the whole file isn't parsed into memory).

bool tablesFileValid(const char* path, long expectedVersion){
  File tableFile = SD.open(path, FILE_READ);
  if( ! tableFile) return false;
  if(tableFile.size() == 0 || tableFile.size() > 32768){
    tableFile.close();
    return false;
  }
  String summary = JsonSummary(tableFile, 1);
  tableFile.close();
  JsonDocument Json;
  if(deserializeJson(Json, summary)) return false;
  JsonObject table = Json.as<JsonObject>();
  if(table.isNull() || ! table[F("version")].is<const char*>()) return false;
  if(parseSemanticVersion(table[F("version")].as<const char*>()) != expectedVersion) return false;
  return table[F("VT")].is<JsonArray>() && table[F("CT")].is<JsonArray>();
}

long getTablesVersion(){
  File tableFile;
  tableFile = SD.open(F(IOTA_TABLE_PATH), FILE_READ);
  if(!tableFile){
    return -1;
  }
  JsonDocument Json;
  String tableSummary = JsonSummary(tableFile, 1);
  DeserializationError jsonError = deserializeJson(Json, tableSummary);
  JsonObject table = Json.as<JsonObject>();
  tableFile.close();

  if (jsonError || table.isNull()) {
    log("Table file parse failed.");
    return -1;
  }
  if( ! table[F("version")].isNull()){
    return parseSemanticVersion(table[F("version")].as<const char*>());
  }
  return -1;
}



