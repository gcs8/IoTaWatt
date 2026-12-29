#include "influxBase.h"
#include "influxEscape.h"
#include <memory>
#include <new>

// asyncHTTPrequest takes ownership of the body at send(), with no producer
// callback. Stream the backlog as independently acknowledged, line-aligned
// POSTs. Never split a field or advance the confirmed cursor on a retry.
static constexpr size_t writeBytes = 768;

static inline void lpPut(char* dst, size_t cap, size_t& pos, char c){
    if(pos < cap) dst[pos] = c;
    ++pos;
}

static void lpPutEscaped(char* dst, size_t cap, size_t& pos, const char* s, bool escEquals){
    if(!s) return;
    for(; *s; ++s){
        char c = *s;
        if(c == ',' || c == ' ' || (escEquals && c == '=')) lpPut(dst, cap, pos, '\\');
        lpPut(dst, cap, pos, c);
    }
}

static bool lpPutVarEscaped(char* dst, size_t cap, size_t& pos, const char* in, Script* script, bool escEquals){
    if(!in) return false;
    size_t start = pos;
    while(*in){
        if(*in == '$'){
            if(strncmp_P(in, PSTR("$device"), 7) == 0){
                if(!deviceName) return false;
                lpPutEscaped(dst, cap, pos, deviceName, escEquals);
                in += 7;
                continue;
            }
            if(strncmp_P(in, PSTR("$name"), 5) == 0){
                if(!script) return false;
                lpPutEscaped(dst, cap, pos, script->name(), escEquals);
                in += 5;
                continue;
            }
            if(strncmp_P(in, PSTR("$units"), 6) == 0){
                if(!script) return false;
                char u[6];
                strcpy_P(u, reinterpret_cast<PGM_P>(script->getUnits_P()));
                lpPutEscaped(dst, cap, pos, u, escEquals);
                in += 6;
                continue;
            }
        }
        char c = *in++;
        if(c == ',' || c == ' ' || (escEquals && c == '=')) lpPut(dst, cap, pos, '\\');
        lpPut(dst, cap, pos, c);
    }
    return pos > start;
}

// Single-pass zero-allocation InfluxDB line-protocol formatter.
// Returns the required byte length (0 on empty/invalid field or suffix overflow).
// Writes dst[0..len-1] only while pos < cap (never overflows dst).
size_t influxBase::formatPoint(char* dst, size_t cap, Script* script, double value, uint32_t key, bool heap){
    size_t pos = 0;
    if(heap){
        char lit[6];
        strcpy_P(lit, PSTR("heap"));
        lpPutEscaped(dst, cap, pos, lit, false);
    } else if(!lpPutVarEscaped(dst, cap, pos, _measurement, script, false)){
        return 0;
    }
    for(auto tag = _tagSet; tag; tag = tag->next){
        lpPut(dst, cap, pos, ',');
        size_t beforeKey = pos;
        lpPutEscaped(dst, cap, pos, tag->key, true);
        if(pos == beforeKey) return 0;
        lpPut(dst, cap, pos, '=');
        if(!lpPutVarEscaped(dst, cap, pos, tag->value, script, true)) return 0;
    }
    lpPut(dst, cap, pos, ' ');
    if(heap){
        char lit[6];
        strcpy_P(lit, PSTR("value"));
        lpPutEscaped(dst, cap, pos, lit, true);
    } else if(!lpPutVarEscaped(dst, cap, pos, _fieldKey, script, true)){
        return 0;
    }
    char suffix[64];
    int n = snprintf_P(suffix, sizeof suffix, PSTR("=%.*f %u\n"), heap ? 0 : script->precision(), value, key);
    if(n <= 0 || size_t(n) >= sizeof suffix) return 0;
    if(pos < cap){
        size_t copy = size_t(n);
        if(copy > cap - pos) copy = cap - pos;
        memcpy(dst + pos, suffix, copy);
    }
    pos += size_t(n);
    return pos;
}

bool influxBase::point(String& line, Script* script, double value, uint32_t key, bool heap){
    std::unique_ptr<char[]> buf(new (std::nothrow) char[writeBytes]);
    if(!buf) return false;
    size_t n = formatPoint(buf.get(), writeBytes, script, value, key, heap);
    return n > 0 && n <= writeBytes && line.concat(buf.get(), n);
}

// An isolated field or daily probe can advance server discovery even for
// a narrow row. Replay the newest multi-output timestamp once on restart:
// identical series/field/timestamp writes are idempotent in InfluxDB.
void influxBase::replayPartial(){
    if(_outputs->count() > 1 && _lastSent > MAX(Current_log.firstKey(), _uploadStartDate) &&
       _lastSent >= uint32_t(_interval))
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
uint32_t influxBase::probe(Rejected& bad, const char* line, size_t len){
    if(reqData.write((const uint8_t*)line, len) != len) return retryBuild();
    _probe = &bad;
    _oomLogged = false;
    freeRecords();
    HTTPPost(writeEndpoint().c_str(), checkWrite_s, F("text/plain"));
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
    std::unique_ptr<char[]> rowBuf(new (std::nothrow) char[writeBytes]);
    if(!rowBuf){
        if(!_oomLogged){
            log("%s: out of memory allocating write buffer", _id);
            _oomLogged = true;
        }
        return retryBuild();
    }
    size_t limit = writeBytes;
    // One rejected field at a time while diagnosing a mixed batch. Omit
    // optional telemetry here: it must never poison a production point.
    bool isolate = _isolateThrough != 0;
    uint32_t heapFree = 0, heapTime = 0;
    size_t heapLen = 0;
    bool heapDue = _heapReject.retry && !reqData.available() && UTCtime() >= _heapReject.retry;
    if(_heap && (heapDue || (!isolate && !_heapReject.retry))){
        heapFree = ESP.getFreeHeap();
        heapTime = UTCtime();
        if(heapDue){
            _postEnd = heapTime; // this probe has no log row of its own
            size_t n = formatPoint(rowBuf.get(), writeBytes, _outputs->first(), heapFree, heapTime, true);
            if(!n || n > writeBytes) return retryBuild();
            return probe(_heapReject, rowBuf.get(), n);
        }
        size_t n = formatPoint(nullptr, 0, _outputs->first(), heapFree, heapTime, true);
        if(!n) return retryBuild();
        if(n <= limit / 2){
            heapLen = n;
            limit -= heapLen;
        }
    }

    while(uint64_t(newRecord->UNIXtime) + _interval <= postThrough()){
        if(int32_t(micros() - bingoTime) >= 0) return 10;
        if(!nextRecord()){
            if(uint32_t retry = readFailed(newRecord->UNIXtime + _interval)) return retry;
            break;
        }
        uint32_t key = oldRecord->UNIXtime;
        double hours = newRecord->logHours - oldRecord->logHours;
        if(hours <= 0 || !isfinite(hours)) continue;

        // Prefer whole timestamps. Only a wide timestamp or a poison probe
        // needs an intra-record cursor. Influx merges fields by series + time.
        size_t rowLen = 0;
        unsigned index = 0;
        bool full = false;
        for(Script* script = _outputs->first(); script; script = script->next()){
            if(++index <= _skip && key == _skipKey) continue;
            auto* bad = rejected(index);
            if(bad && (reqData.available() || UTCtime() < bad->retry)) continue;
            double value = script->run(oldRecord, newRecord);
            if(!isfinite(value)) continue;
            size_t avail = writeBytes - rowLen;
            size_t n = formatPoint(rowBuf.get() + rowLen, avail, script, value, key, false);
            if(!n || n > writeBytes) return retryBuild();
            if(bad){
                if(n > avail){
                    formatPoint(rowBuf.get(), writeBytes, script, value, key, false);
                    return probe(*bad, rowBuf.get(), n);
                }
                return probe(*bad, rowBuf.get() + rowLen, n);
            }
            if(n > limit){ heapLen = 0; limit = writeBytes; }
            if(reqData.available() + rowLen + n > limit || (isolate && rowLen)){
                full = true;
                if(!reqData.available()) _postSkip = index - 1;
                break;
            }
            if(isolate) _postField = index;
            rowLen += n;
        }
        if(full && reqData.available()) break;
        if(!rowLen) continue;
        if(reqData.write((const uint8_t*)rowBuf.get(), rowLen) != rowLen){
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
        _oomLogged = false;
        _resumeAfter = _lastSent;
        _resume = newRecord->UNIXtime;
        freeRecords();
        return UTCtime() + 1;
    }
    _sentHeap = heapLen && reqData.available() + heapLen <= writeBytes;
    if(_sentHeap){
        _postEnd = MAX(_postEnd, heapTime);
        size_t n = formatPoint(rowBuf.get(), writeBytes, _outputs->first(), heapFree, heapTime, true);
        if(n != heapLen || reqData.write((const uint8_t*)rowBuf.get(), n) != n){
            return retryBuild();
        }
    }
    freeRecords();
    rowBuf.reset();
    _oomLogged = false;
    HTTPPost(writeEndpoint().c_str(), checkWrite_s, F("text/plain"));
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
    for(auto script = _outputs->first(); script; script = script->next()){
        unsigned bytes = 0;
        auto fits = [&](const char* p){
            unsigned before = bytes;
            while(*p){
                if(!strncmp_P(p, PSTR("$device"), 7)){ bytes += deviceName ? strlen(deviceName) : 0; p += 7; }
                else if(!strncmp_P(p, PSTR("$name"), 5)){ bytes += strlen(script->name()); p += 5; }
                else if(!strncmp_P(p, PSTR("$units"), 6)){ bytes += strlen_P(reinterpret_cast<PGM_P>(script->getUnits_P())); p += 6; }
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
    }
    // sort the measurements by measurement name

    _outputs->sort([this](Script* a, Script* b)->int {
        return strcmp(varStr(_measurement, a).c_str(), varStr(_measurement, b).c_str());
    });
    discardRequest();
    _state = initialize_s;
    _readRetry.reset();
    _lastSent = _resume = _isolateThrough = _skip = _bad = _failures = 0;
    _probe = nullptr;
    _oomLogged = false;
    _heapReject = {};
    for(auto& bad : _rejected) bad = {};
    return true;
}

String influxBase::varStr(const char* in, Script* script)
{
    // Return String with variable substitutions.

  String out;
  while(*in){ 
    if(strncmp_P(in, PSTR("$device"), 7) == 0){                  // strncmp: memcmp read past the end of short strings
      if(!out.concat(deviceName)) return {};
      in += 7;
    }
    else if(strncmp_P(in, PSTR("$name"), 5) == 0){
      if(!out.concat(script->name())) return {};
      in += 5;
    }
    else if(strncmp_P(in, PSTR("$units"), 6) == 0){
      if(!out.concat(script->getUnits_P())) return {};
      in += 6;
    }
    else {
      if(!out.concat(in++, 1)) return {};
    }
  } 
  return out;
}
