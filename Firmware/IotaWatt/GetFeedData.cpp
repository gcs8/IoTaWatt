#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
size_t sendChunk(char* buf, size_t bufPos);
#else
#include "IotaWatt.h"
#endif
#include "feedArgs.h"                      // the request fields: pure, so the host tests build it too

/***************************************************************************************************
 *  GetFeedData SERVICE.
 *  
 *  The web server does a pretty good job of handling file downloads and uploads asynchronously, 
 *  but assumes that any callbacks to new handlers get the job completely done befor returning. 
 *  The GET /feed/data/ request takes a long time and generates a lot of data so it needs to 
 *  run as a SERVICE so that sampling can continue while it works on providing the data.  
 *  To accomplish that without modifying ESP8266WebServer, we schedule this SERVICE and
 *  block subsequent calls to server.handleClient() until the request is satisfied, at which time
 *  this SERVICE returns with code 0 to cause it's serviceBlock to be deleted.  When a new /feed/data
 *  request comes in, the web server handler will reshedule this SERVICE with NewService.
 * 
 *  The process time per dispatch is determined to try to balance sampling with response time.
 *  When a new request is soon after another, the process time is decreased to maintain
 *  sampling at the expense of response time.
 * 
 *  ********NOTE*******
 *  7/22/2018 Made this a direct call from webserver so entire transaction is handled without
 *  returning to allow sampling. This seems to eliminate memory leak problems with sending the
 *  response data after essentially ending the transaction by returning from the initial webserver call.
 *  Improves query response times, but stops sampling for about 1.3-1.5sec for a typical graph request.
 * 
 *  Stopping sampling doesn't mean power is not logged.  It only means that changes to power
 *  during that period will not be measured. 
 * 
 *  Other solutions that can be explored in the future might be:
 * 
 *  1) sample power directly from within the webserver handler (ugh).
 *  2) determine what is not being cleaned up and find a way to do so. Suspect it's 
 *     request headers as the problem is more severe when digest auth headers are collected.
 *  3) Try using asyncwebserver.
 *   
 **************************************************************************************************/

        // Append text to the chunk buffer (data starts at offset 6, after the chunk-size header that
        // sendChunk() writes; sendChunk() adds \r\n), sending full chunks as needed.

static void appendChunked(char* buf, size_t& bufPos, size_t chunkSize, const String& text){
  const char* p = text.c_str();
  size_t len = text.length();
  while(len){
    if(bufPos >= chunkSize - 3){
      sendChunk(buf, bufPos);
      bufPos = 6;
    }
    size_t n = MIN(len, chunkSize - 3 - bufPos);
    memcpy(buf + bufPos, p, n);
    bufPos += n;
    p += n;
    len -= n;
  }
}

#define FEED_MAX_IDS 64                 // more than any graph asks for; bounds the work per request

uint32_t getFeedData(){ //(struct serviceBlock* _serviceBlock){
  // trace T_GFD

  struct req {
    req* next;
    int channel;
    char queryType;
    Script* output;
    req(){next=nullptr; channel=0; queryType=' '; output=nullptr;};
    ~req(){delete next;};
  }; 

  static IotaLogRecord* logRecord = nullptr;
  static IotaLogRecord* lastRecord = nullptr;
  static bool lastValid;
  static size_t   chunkSize = 1600;
  static char* buf = nullptr;
  static size_t bufPos = 0;
  static String*  replyData = nullptr;
  static req*     reqRoot = nullptr;
  static uint32_t startUnixTime;
  static uint32_t endUnixTime;
  static uint32_t intervalSeconds;
  static uint32_t UnixTime;
  static uint32_t lastReqTime = 0;
  static uint32_t processInterval;
  static uint32_t startTime;
  static bool     modeRequest;
  enum   states   {setup, process} static state = setup;
       
  switch (state) {
    
    case setup: {
      trace(T_GFD,0);
      startTime = millis();
      processInterval = 3000 / (uint32_t)(frequency + 0.1);
      if((millis() - lastReqTime) > 10000){
        processInterval = 6000 / (uint32_t)(frequency + 0.1);
      }
      lastReqTime = millis();

        // Validate the request parameters
      
      startUnixTime = feedUnixTime(server.arg("start").c_str());      // B130: unsigned (toInt() saturated at
      endUnixTime = feedUnixTime(server.arg("end").c_str());          // 2038); the interval is per request
      intervalSeconds = 0;
      if(server.hasArg("interval")){
        intervalSeconds = feedUnixTime(server.arg("interval").c_str());
        modeRequest = false;
      }
      else if(server.hasArg("mode")){
        modeRequest = true;
        intervalSeconds = feedModeInterval(server.arg("mode").c_str());
      }
      if((startUnixTime % 5) ||
         (endUnixTime % 5) ||
         (intervalSeconds % 5) ||
         ( ! intervalSeconds) ||
         (endUnixTime < startUnixTime) ||
         ((endUnixTime - startUnixTime) / intervalSeconds > 2000)) {
        server.send(400, "text/plain", "Invalid request");
        state = setup;
        serverAvailable = true;
        return 0;    
      }
      
          // Parse the ID parm into a list.
      
      String idParm = server.arg("id");
      int idCount = 1;
      for(unsigned int c=0; c<idParm.length(); c++) if(idParm[c] == ',') idCount++;
      if(idCount > FEED_MAX_IDS){
        server.send(400, "text/plain", "Too many ids");
        state = setup;
        serverAvailable = true;
        return 0;
      }
      if( ! reqRoot) reqRoot = new req;
      req* reqPtr = reqRoot;
      int i = 0;
      if(idParm.startsWith("[")){
        idParm[idParm.length()-1] = ',';
        i = 1;
      } else {
        idParm += ",";
      }
      while(i < idParm.length()){
        reqPtr->next = new req;
        reqPtr = reqPtr->next;
        String id = idParm.substring(i,idParm.indexOf(',',i));
        String name = id.substring(2);
        i = idParm.indexOf(',',i) + 1;
        if(id.charAt(0) == 'I'){
          for(int j=0; j<maxInputs; j++){
            if(inputChannel[j]->isActive() &&
               name.equals(inputChannel[j]->_name)){
               reqPtr->channel = inputChannel[j]->_channel;
               reqPtr->output = nullptr;
               reqPtr->queryType = id.charAt(1);
               break;
            }
          }
        }
        else if(id.charAt(0) == 'O'){
          Script* script = outputs->first();
          while(script){
            if(name.equals(script->name())){
              reqPtr->channel = -1;
              reqPtr->output = script;
              reqPtr->queryType = id.charAt(1);
              break;
            } 
            script = script->next(); 
          }  
        }
      }
          
      logRecord = new IotaLogRecord;
      lastRecord = new IotaLogRecord;
     
      if(startUnixTime >= History_log.firstKey()){   
        lastRecord->UNIXtime = startUnixTime - intervalSeconds;
      } else {
        lastRecord->UNIXtime = History_log.firstKey();
      }
      lastValid = logReadKey(lastRecord) == IotaLog::OK;
      
          // Using String for a large buffer abuses the heap
          // and takes up a lot of time. We will build 
          // relatively short response elements with String
          // and copy them to this larger buffer.

      buf = new char[chunkSize+8];
      bufPos = 6;
      replyData = new String();
      
          // Setup buffer to do it "chunky-style"
      
      server.setContentLength(CONTENT_LENGTH_UNKNOWN);
      server.send(200,"application/octet-stream","");
      *replyData= "[";
      UnixTime = startUnixTime;
      state = process;
    }
  
    case process: {
      trace(T_GFD,1);

          // Loop to generate entries
      
      while(UnixTime <= endUnixTime) {
        logRecord->UNIXtime = UnixTime;
        int rtc = logReadKey(logRecord);
        trace(T_GFD,2);
        *replyData += '[';  //  + String(UnixTime) + "000,";
        double elapsedHours = lastValid && !rtc ? logRecord->logHours - lastRecord->logHours : 0;
        req* reqPtr = reqRoot;
        while((reqPtr = reqPtr->next) != nullptr){
          int channel = reqPtr->channel;
          double value = NAN;
          int precision = 1;
          if(elapsedHours > 0 && isfinite(elapsedHours)){
            char type = reqPtr->queryType;
            if(type == 'E') precision = 3;
            if(channel >= 0){
              trace(T_GFD,3);
              if(type == 'V' || type == 'P') value = (logRecord->accum1[channel] - lastRecord->accum1[channel]) / elapsedHours;
              else if(type == 'E') value = logRecord->accum1[channel] / 1000.0;
            }
            else if(reqPtr->output){
              trace(T_GFD,4);
              if(type == 'V') value = reqPtr->output->run(lastRecord, logRecord, Volts);
              else if(type == 'P') value = reqPtr->output->run(lastRecord, logRecord, Watts);
              else if(type == 'E') value = reqPtr->output->run(nullptr, logRecord, kWh);
              else if(type == 'O'){
                value = reqPtr->output->run(lastRecord, logRecord);
                precision = reqPtr->output->precision();
              }
            }
          }
          if(isfinite(value)) *replyData += String(value, precision);
          else *replyData += "null";
          *replyData += ',';
        } 
           
        replyData->setCharAt(replyData->length()-1,']');
        IotaLogRecord* swapRecord = lastRecord;
        lastValid = !rtc;
        lastRecord = logRecord;
        logRecord = swapRecord;
        UnixTime += intervalSeconds;

            // If not enough room in buffer for this segment, 
            // Write the buffer chunk.

            // Add this segment to buf (S4: a row can be longer than the buffer).

        trace(T_GFD,5);
        appendChunked(buf, bufPos, chunkSize, *replyData);
        replyData->remove(0);
        
        *replyData += ',';
      }
      trace(T_GFD,7);

          // All entries generated, terminate Json and send.
      
      replyData->setCharAt(replyData->length()-1,']');
      appendChunked(buf, bufPos, chunkSize, *replyData);
      sendChunk(buf, bufPos);

      delete replyData;
      replyData = nullptr;
      
          // Send terminating zero chunk, clean up and exit.    
      
      sendChunk(buf, 6);
      server.client().stop();
      trace(T_GFD,7);
      delete[] buf;
      buf = nullptr;
      delete reqRoot;
      reqRoot = nullptr;
      delete logRecord;
      logRecord = nullptr;
      delete lastRecord;
      lastRecord = nullptr;
      state = setup;
      serverAvailable = true;
      return 0;                                       // Done for now, return without scheduling.
    }
  }
  return 0;
}