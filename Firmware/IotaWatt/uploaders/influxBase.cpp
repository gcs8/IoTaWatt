#include "influxBase.h"
#include "influxEscape.h"

// asyncHTTPrequest takes ownership of the body at send(), with no producer
// callback. Stream the backlog as independently acknowledged, line-aligned
// POSTs. Never split a field or advance the confirmed cursor on a retry.
static constexpr size_t writeBytes = 768;

bool influxBase::point(String& line, Script* script, double value, uint32_t key, bool heap){
    auto append = [&](const String& part){ return part.length() && line.concat(part.c_str()); };
    if(heap ? !line.concat("heap") : !append(lpMeasurement(varStr(_measurement, script).c_str()))) return false;
    for(auto tag = _tagSet; tag; tag = tag->next){
        if(!line.concat(",") || !append(lpKey(tag->key)) || !line.concat("=") ||
           !append(lpKey(varStr(tag->value, script).c_str()))) return false;
    }
    char suffix[64];
    int n = snprintf_P(suffix, sizeof suffix, PSTR("=%.*f %u\n"), heap ? 0 : script->precision(), value, key);
    return n > 0 && size_t(n) < sizeof suffix && line.concat(" ") &&
           (heap ? line.concat("value") : append(lpKey(varStr(_fieldKey, script).c_str()))) && line.concat(suffix);
}

// A reboot can lose the field cursor between POSTs. If this configuration
// can span POSTs, replay the newest timestamp once on server discovery.
// Identical series/field/timestamp writes are idempotent in InfluxDB.
void influxBase::replayPartial(){
    if(_wide && _lastSent > MAX(Current_log.firstKey(), _uploadStartDate) && _lastSent >= uint32_t(_interval))
        _lastSent -= _interval;
}

// A short String/row is local pressure, not a rejected sample. Rebuild from
// the confirmed cursor, including any prefix built on an earlier tick.
uint32_t influxBase::retryBuild(){
    reqData.flush();
    freeRecords();
    return UTCtime() + backoff();
}

influxBase::Rejected* influxBase::rejected(unsigned field){
    for(auto& bad : _rejected) if(bad.field == field) return &bad;
    return nullptr;
}

// Only probe before queuing any production rows. Rebuild the same interval
// afterwards: a successful probe may be repeated (idempotent series + time),
// but it cannot acknowledge its siblings or poison a normal batch.
uint32_t influxBase::probe(Rejected& bad, const String& line){
    if(reqData.write(line.c_str()) != line.length()) return retryBuild();
    _probe = &bad;
    freeRecords();
    HTTPPost(writeEndpoint().c_str(), checkWrite_s, "text/plain");
    return 1;
}

uint32_t influxBase::handle_write_s(){
    if(_stop){ stop(); return 1; }
    if(!oldRecord){
        if(!dataForPost() && !_skip && !_isolateThrough) return UTCtime() + 1;
        if(uint32_t retry = openRecords()) return retry;
        _lastPost = _lastSent;
        _postSkip = 0;
    }
    size_t limit = writeBytes;
    // One rejected field at a time while diagnosing a mixed batch. Omit
    // optional telemetry here: it must never poison a production point.
    bool isolate = _isolateThrough != 0;
    String heap;
    bool heapDue = _heapReject.retry && !reqData.available() && UTCtime() >= _heapReject.retry;
    if(_heap && (heapDue || (!isolate && !_heapReject.retry))){
        if(!point(heap, _outputs->first(), ESP.getFreeHeap(), UTCtime(), true)) return retryBuild();
        if(heapDue) return probe(_heapReject, heap);
        if(heap.length() <= limit/2) limit -= heap.length();
        else heap = "";
    }

    while(newRecord->UNIXtime + _interval <= Current_log.lastKey()){
        if(micros() > bingoTime) return 10;
        if(!nextRecord()){
            if(uint32_t retry = readFailed(newRecord->UNIXtime + _interval)) return retry;
            break;
        }
        uint32_t key = oldRecord->UNIXtime;
        double hours = newRecord->logHours - oldRecord->logHours;
        if(hours <= 0 || !isfinite(hours)) continue;

        // Prefer whole timestamps. Only a wide timestamp or a poison probe
        // needs an intra-record cursor. Influx merges fields by series + time.
        String row;
        unsigned index = 0;
        bool full = false;
        for(Script* script = _outputs->first(); script; script = script->next()){
            if(++index <= _skip && key == _skipKey) continue;
            auto* bad = rejected(index);
            if(bad && (reqData.available() || UTCtime() < bad->retry)) continue;
            double value = script->run(oldRecord, newRecord);
            if(!isfinite(value)) continue;
            String line;
            if(!point(line, script, value, key, false) || line.length() > writeBytes) return retryBuild();
            if(bad) return probe(*bad, line);
            if(line.length() > limit){ heap = ""; limit = writeBytes; }
            if(reqData.available() + row.length() + line.length() > limit || (isolate && row.length())){
                full = true;
                if(!reqData.available()) _postSkip = index - 1;
                break;
            }
            if(isolate) _postField = index;
            if(!row.concat(line.c_str())) return retryBuild();
        }
        if(full && reqData.available()) break;
        if(!row.length()) continue;
        if(reqData.write((const uint8_t*)row.c_str(), row.length()) != row.length()){
            return retryBuild();
        }
        _postKey = key;
        if(_postSkip) break;
        _lastPost = key;
        if(isolate) break;
    }
    if(!reqData.available()){
        // Keep the scan position across an all-missing run, but not the
        // two log records while waiting for the next sample.
        _resumeAfter = _lastSent;
        _resume = newRecord->UNIXtime;
        freeRecords();
        return UTCtime() + 1;
    }
    _sentHeap = heap.length() && reqData.available() + heap.length() <= writeBytes;
    if(_sentHeap && reqData.write(heap.c_str()) != heap.length()){
        return retryBuild();
    }
    freeRecords();
    HTTPPost(writeEndpoint().c_str(), checkWrite_s, "text/plain");
    return 1;
}

uint32_t influxBase::transportRetry(){
    // open() can retry the queued bytes, but a failed send() consumed them.
    if(!reqData.available()){
        _probe = nullptr;
        _state = _POSTrequest->completionState == checkWrite_s ? write_s : query_s;
        delete _POSTrequest;
        _POSTrequest = nullptr;
    }
    return backoff();
}

uint32_t influxBase::backoff(unsigned first){
    unsigned seconds = first << _failures;
    if(_failures < 6) ++_failures;
    return MIN(seconds, 300U);
}

uint32_t influxBase::handle_checkWrite_s(){
    int code = _request->responseHTTPcode();
    bool pointError = false;
    if(code == 400 || code == 422){
        char reason[192];
        size_t n = _request->responseRead((uint8_t*)reason, sizeof reason - 1);
        reason[n] = 0;
        // A generic 400 (database, proxy, policy...) is not evidence of a bad point.
        pointError = strstr_P(reason, PSTR("field type conflict")) || strstr_P(reason, PSTR("unable to parse")) ||
                     strstr_P(reason, PSTR("bad point")) || strstr_P(reason, PSTR("bad line"));
    }
    if(code != 204){ // reuse a healthy keep-alive connection across small posts
        delete _request;
        _request = nullptr;
    }
    _state = write_s;
    delete[] _statusMessage;
    _statusMessage = nullptr;
    if(_probe){
        if(code == 204) *_probe = {};
        else {
            _probe->retry = UTCtime() + (pointError ? 86400 : 300);
            if(pointError) log("%s: isolated probe still rejected (HTTP %d)", _id, code);
        }
        _probe = nullptr;
        return code == 204 || pointError ? 1 : UTCtime() + backoff(code == 429 ? 30 : 10);
    }
    if(_isolateThrough && (_badKey != _postKey || _badField != _postField)) _bad = 0;
    _badKey = _postKey;
    _badField = _postField;
    if(pointError && _sentHeap){
        // Retry the production batch without optional telemetry before
        // blaming any of its measurements.
        _heapReject.retry = UTCtime() + 86400;
        pointError = false;
    }
    if(!pointError) _bad = 0;
    else if(++_bad == 2 && !_isolateThrough){
        _isolateThrough = _postKey;
        _bad = 0;
    }
    if(code != 204 && _bad < 3){
        char msg[40];
        snprintf_P(msg, sizeof msg, PSTR("Post failed %d"), code);
        _statusMessage = charstar(msg);
        return UTCtime() + backoff(code == 429 ? 30 : 10);
    }
    if(code != 204){
        if(auto* slot = rejected(0)){ // zero denotes a vacant slot
            *slot = {_postField, UTCtime() + 86400};
            log("%s: skipping rejected field %u (HTTP %d)", _id, _postField, code);
        }
    }
    _bad = _failures = 0;
    _lastSent = _lastPost;
    _skip = _postSkip;
    _skipKey = _postKey;
    if(_lastSent >= _isolateThrough) _isolateThrough = 0;
    return 1;
}

void influxBase::discardRequest(){
    if(_state == HTTPwait_s) HTTPrelease(_HTTPtoken);
    delete _request; _request = nullptr;
    delete _POSTrequest; _POSTrequest = nullptr;
    reqData.flush(); freeRecords();
}

bool influxBase::config(const char* json){
    if(Uploader::config(json)) return true;
    // The common parser has already replaced the URL and scripts. Never
    // dispatch a rejected revision, even when reconfiguring a live service.
    if(_serviceStarted){
        discardRequest();
        stop();
        _revision = -1;
    }
    return false;
}

bool influxBase::configLineProtocol(JsonObject& config){
    _heap = jBool(config[F("heap")]);

    trace(_traceModule, 101);
    delete[] _measurement;
    _measurement = charstar(jStr(config[F("measurement")]));
    if (!_measurement)
    {
        _measurement = charstar(F("$name"));
    }
    trace(_traceModule, 102);
    delete[] _fieldKey;
    _fieldKey = charstar(jStr(config[F("fieldkey")]));
    if (!_fieldKey)
    {
        _fieldKey = charstar(F("value"));
    }
    _stop = jBool(config[F("stop")]);

    // Build tagSet

    trace(_traceModule, 103);
    delete _tagSet;
    _tagSet = nullptr;
    JsonArray tagset = config[F("tagset")];
    if(tagset.size() > 16) return false;
    if ( ! tagset.isNull())
    {
        trace(_traceModule, 103);
        for (int i = tagset.size(); i > 0;)
        {
            i--;
            influxTag *tag = new influxTag;
            tag->next = _tagSet;
            _tagSet = tag;
            tag->key = charstar(jStr(tagset[i][F("key")]));
            tag->value = charstar(jStr(tagset[i][F("value")]));
            if ( ! tag->key || ! tag->value)
            {
                log("%s: tagset entry needs a key and a value", _id);
                return false;
            }
        }
    }
    
    // Bound substitution BEFORE sorting or building either resume query. In
    // particular a repeated $name can amplify a small config many times.
    size_t rowBound = _heap ? writeBytes/2 : 0;
    for(auto script = _outputs->first(); script; script = script->next()){
        unsigned bytes = 0;
        auto fits = [&](const char* p){
            unsigned before = bytes;
            while(*p){
                if(!strncmp(p, "$device", 7)){ bytes += deviceName ? strlen(deviceName) : 0; p += 7; }
                else if(!strncmp(p, "$name", 5)){ bytes += strlen(script->name()); p += 5; }
                else if(!strncmp(p, "$units", 6)){ bytes += strlen(script->getUnits()); p += 6; }
                else { ++bytes; ++p; }
                if(bytes > 320) return false;
            }
            if(bytes == before){
                log("%s: empty measurement, field or tag expansion", _id);
                return false;
            }
            return true;
        };
        if(!fits(_measurement) || !fits(_fieldKey)) return false;
        for(auto tag = _tagSet; tag; tag = tag->next){
            bytes += strlen(tag->key) + 2;
            if(bytes > 320 || !fits(tag->value)) return false;
        }
        rowBound += 2 * bytes + 64; // worst-case escaping, space and point() suffix
    }
    _wide = rowBound > writeBytes;
    // sort the measurements by measurement name

    _outputs->sort([this](Script* a, Script* b)->int {
        return strcmp(varStr(_measurement, a).c_str(), varStr(_measurement, b).c_str());
    });
    discardRequest();
    _state = initialize_s;
    _readRetry.reset();
    _lastSent = _resume = _isolateThrough = _skip = _bad = _failures = 0;
    _probe = nullptr;
    _heapReject = {};
    for(auto& bad : _rejected) bad = {};
    return true;
}

String influxBase::varStr(const char* in, Script* script)
{
    // Return String with variable substitutions.

  String out;
  while(*in){ 
    if(strncmp(in,"$device",7) == 0){                  // strncmp: memcmp read past the end of short strings
      if(!out.concat(deviceName)) return {};
      in += 7;
    }
    else if(strncmp(in,"$name",5) == 0){
      if(!out.concat(script->name())) return {};
      in += 5;
    }
    else if(strncmp(in,"$units",6) == 0){
      if(!out.concat(script->getUnits())) return {};
      in += 6;
    }
    else {
      if(!out.concat(in++, 1)) return {};
    }
  } 
  return out;
}
