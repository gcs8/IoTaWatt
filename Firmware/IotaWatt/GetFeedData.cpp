#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
size_t sendChunk(char* buf, size_t bufPos);
#else
#include "IotaWatt.h"
#endif
#include "feedArgs.h"                      // the request fields: pure, so the host tests build it too

// Called synchronously after heavy-request admission. Bound work before
// allocating the per-series list and do not buffer the entire result.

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

#define FEED_MAX_IDS 64
// The handler runs synchronously. Allow four full-length series, or a
// shorter window for wider requests. Both endpoints are inclusive.
#define FEED_MAX_VALUES 8192

// Accept bare or bracketed lists. Validate before allocating request nodes;
// a well-formed ID whose channel no longer exists still produces null.
static unsigned feedIdCount(const String& ids){
  unsigned end = ids.length();
  if(!end || end > 2048) return 0;
  unsigned start = 0;
  if(ids[0] == '['){
    if(ids[--end] != ']') return 0;
    start = 1;
  }
  unsigned count = 0;
  for(unsigned i = start; i <= end; ++i){
    if(i == end || ids[i] == ','){
      if(i - start < 3 || ++count > FEED_MAX_IDS) return 0;
      char source = ids[start], type = ids[start + 1];
      if(source != 'I' && source != 'O') return 0;
      if(type != 'V' && type != 'P' && type != 'E' && !(source == 'O' && type == 'O')) return 0;
      start = i + 1;
    } else if(ids[i] == '[' || ids[i] == ']' || (unsigned char)ids[i] <= ' ') return 0;
  }
  return count;
}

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
  static uint32_t startTime;
  enum   states   {setup, process} static state = setup;
       
  switch (state) {
    
    case setup: {
      trace(T_GFD,0);
      startTime = millis();

        // Validate the request parameters
      
      startUnixTime = feedUnixTime(server.arg("start").c_str());      // B130: unsigned (toInt() saturated at
      endUnixTime = feedUnixTime(server.arg("end").c_str());          // 2038); the interval is per request
      intervalSeconds = 0;
      if(server.hasArg("interval")){
        intervalSeconds = feedUnixTime(server.arg("interval").c_str());
      }
      else if(server.hasArg("mode")){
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
      const unsigned idCount = feedIdCount(idParm);
      const uint32_t rows = 1 + (endUnixTime - startUnixTime) / intervalSeconds;
      if(!idCount || rows * idCount > FEED_MAX_VALUES){
        server.send(400, "text/plain", "Invalid or oversized feed request");
        state = setup;
        serverAvailable = true;
        return 0;
      }
      int i = 0;
      if(idParm.startsWith("[")){
        idParm[idParm.length()-1] = ',';
        i = 1;
      } else {
        if(!idParm.concat(",")){
          serverAvailable = true;
          server.send(503, "text/plain", "Busy");
          return 0;
        }
      }
      reqRoot = new req;
      req* reqPtr = reqRoot;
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
        else if(id.charAt(0) == 'O' && outputs){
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
            // Add this segment to buf (S4: a row can be longer than the buffer).

        trace(T_GFD,5);
        appendChunked(buf, bufPos, chunkSize, *replyData);
        replyData->remove(0);
        
        *replyData += ',';
        // Check the distance before adding: UINT32_MAX is itself a valid end.
        if(endUnixTime - UnixTime < intervalSeconds) break;
        if(!server.client().connected() || millis() - startTime >= 60000UL){
          server.client().stop(1);  // never present a partial range as complete
          break;
        }
        UnixTime += intervalSeconds;
      }
      trace(T_GFD,7);

          // All entries generated, terminate Json and send.
      
      if(server.client().connected()){
        replyData->setCharAt(replyData->length()-1,']');
        appendChunked(buf, bufPos, chunkSize, *replyData);
        sendChunk(buf, bufPos);
        sendChunk(buf, 6);
        server.client().stop();
      }
      delete replyData;
      replyData = nullptr;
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