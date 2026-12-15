#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include <memory>
#include "feedArgs.h"                      // the request fields: pure, so the host tests build it too
#include "webStream.h"

// Called synchronously after heavy-request admission. Bound work before
// allocating the per-series list and do not buffer the entire result.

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

uint32_t getFeedData(){
  // trace T_GFD
  struct req {
    req* next;
    int channel;
    char queryType;
    Script* output;
    req() : next(nullptr), channel(0), queryType(' '), output(nullptr) {}
    ~req(){ delete next; }
  };

  struct ServerAvailGuard {
    ~ServerAvailGuard(){ serverAvailable = true; }
  } availGuard;

  trace(T_GFD,0);
  const uint32_t startTime = millis();

  // Validate the request parameters.
  const uint32_t startUnixTime = feedUnixTime(server.arg(F("start")).c_str());      // B130: unsigned (toInt() saturated at
  const uint32_t endUnixTime = feedUnixTime(server.arg(F("end")).c_str());          // 2038); the interval is per request
  uint32_t intervalSeconds = 0;
  if(server.hasArg(F("interval"))){
    intervalSeconds = feedUnixTime(server.arg(F("interval")).c_str());
  }
  else if(server.hasArg(F("mode"))){
    intervalSeconds = feedModeInterval(server.arg(F("mode")).c_str());
  }
  if((startUnixTime % 5) ||
     (endUnixTime % 5) ||
     (intervalSeconds % 5) ||
     ( ! intervalSeconds) ||
     (endUnixTime < startUnixTime) ||
     ((endUnixTime - startUnixTime) / intervalSeconds > 2000)) {
    server.send(400, PSTR("text/plain"), F("Invalid request"));
    return 0;
  }

  // Parse the ID parm into a list.
  String idParm = server.arg(F("id"));
  const unsigned idCount = feedIdCount(idParm);
  const uint32_t rows = 1 + (endUnixTime - startUnixTime) / intervalSeconds;
  if(!idCount || rows * idCount > FEED_MAX_VALUES){
    server.send(400, PSTR("text/plain"), F("Invalid or oversized feed request"));
    return 0;
  }
  unsigned i = 0;
  if(idParm.length() && idParm[0] == '['){
    idParm[idParm.length()-1] = ',';
    i = 1;
  } else {
    if(!idParm.concat(F(","))){
      server.send(503, PSTR("text/plain"), F("Busy"));
      return 0;
    }
  }
  std::unique_ptr<req> reqRoot(new (std::nothrow) req);
  if(!reqRoot){
    server.send(503, PSTR("text/plain"), F("Busy"));
    return 0;
  }
  req* reqPtr = reqRoot.get();
  while(i < idParm.length()){
    reqPtr->next = new (std::nothrow) req;
    if(!reqPtr->next){
      server.send(503, PSTR("text/plain"), F("Busy"));
      return 0;
    }
    reqPtr = reqPtr->next;
    int comma = idParm.indexOf(',', i);
    if(comma < 0) break;
    String id = idParm.substring(i, comma);
    String name = id.substring(2);
    i = unsigned(comma) + 1;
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

  std::unique_ptr<IotaLogRecord> logRecord(new (std::nothrow) IotaLogRecord);
  std::unique_ptr<IotaLogRecord> lastRecord(new (std::nothrow) IotaLogRecord);
  if(!logRecord || !lastRecord){
    server.send(503, PSTR("text/plain"), F("Busy"));
    return 0;
  }

  if(startUnixTime >= History_log.firstKey()){
    lastRecord->UNIXtime = startUnixTime - intervalSeconds;
  } else {
    lastRecord->UNIXtime = History_log.firstKey();
  }
  bool lastValid = logReadKey(lastRecord.get()) == IotaLog::OK;

  WebStream stream;
  if(!stream.begin(PSTR("application/octet-stream"))){
    return 0;
  }

  trace(T_GFD,1);
  stream.write('[');
  uint32_t UnixTime = startUnixTime;
  uint32_t lastYield = startTime;
  bool firstRow = true;

  // Loop to generate entries with checked writes and a 25 ms yield cadence.
  while(UnixTime <= endUnixTime && stream.ok()) {
    logRecord->UNIXtime = UnixTime;
    int rtc = logReadKey(logRecord.get());
    trace(T_GFD,2);
    if(!firstRow) stream.write(',');
    firstRow = false;
    stream.write('[');
    double elapsedHours = lastValid && !rtc ? logRecord->logHours - lastRecord->logHours : 0;
    req* cur = reqRoot.get();
    bool firstCol = true;
    while((cur = cur->next) != nullptr && stream.ok()){
      if(!firstCol) stream.write(',');
      firstCol = false;
      int channel = cur->channel;
      double value = NAN;
      int precision = 1;
      if(elapsedHours > 0 && isfinite(elapsedHours)){
        char type = cur->queryType;
        if(type == 'E') precision = 3;
        if(channel >= 0){
          trace(T_GFD,3);
          if(type == 'V' || type == 'P') value = (logRecord->accum1[channel] - lastRecord->accum1[channel]) / elapsedHours;
          else if(type == 'E') value = logRecord->accum1[channel] / 1000.0;
        }
        else if(cur->output){
          trace(T_GFD,4);
          if(type == 'V') value = cur->output->run(lastRecord.get(), logRecord.get(), Volts);
          else if(type == 'P') value = cur->output->run(lastRecord.get(), logRecord.get(), Watts);
          else if(type == 'E') value = cur->output->run(nullptr, logRecord.get(), kWh);
          else if(type == 'O'){
            value = cur->output->run(lastRecord.get(), logRecord.get());
            precision = cur->output->precision();
          }
        }
      }
      if(isfinite(value)){
        char num[48];
#ifdef IOTAWATT_HOST_TEST
        snprintf(num, sizeof num, "%.*f", precision, value);
#else
        if(fabs(value) < 1e20) dtostrf(value, precision + 2, precision, num);
        else snprintf_P(num, sizeof num, PSTR("%.*f"), precision, value);
#endif
        stream.write(num, strlen(num));
      } else {
        stream.write("null", 4);
      }
    }
    stream.write(']');

    std::swap(lastRecord, logRecord);
    lastValid = !rtc;
    trace(T_GFD,5);

    if(!stream.ok()) break;
    // Check the distance before adding: UINT32_MAX is itself a valid end.
    if(endUnixTime - UnixTime < intervalSeconds) break;
    if(!server.client().connected() || uint32_t(millis() - startTime) >= 60000UL){
      stream.abort();  // never present a partial range as complete
      break;
    }
    if(uint32_t(millis() - lastYield) >= 25UL){
      yield();
      lastYield = millis();
    }
    UnixTime += intervalSeconds;
  }
  trace(T_GFD,7);

  // All entries generated, terminate Json and send final chunk.
  if(stream.ok()){
    stream.write(']');
    stream.finish();
  }
  trace(T_GFD,7);
  return 0;                                       // Done for now, return without scheduling.
}
