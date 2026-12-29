#include "influxDB2_uploader.h"
#include "unixSeconds.h"
#include "influxEscape.h"

Uploader *influxDB_v2 = nullptr;

/*****************************************************************************************
 *          handle_query_s()
 * **************************************************************************************/
uint32_t influxDB2_uploader::handle_query_s(){
    trace(T_influx2,20);

    // Set range for lookback.
    // Initially 1 hour, then x10 each successive iteration.

    uint32_t rangeFloor = MAX(Current_log.firstKey(), _uploadStartDate);
    uint32_t timenow = UTCtime();
    if(_futurePoint && !futurePoint(_futurePoint)){
        _futurePoint = _lastSent = _lookbackHours = 0;
        _script = nullptr;
    }
    if(!_script){
        // A slow RTC must not hide newer rows. Flux excludes stop itself.
        // Only the first window looks ahead; older windows meet at their edges.
        _rangeStop = _lookbackHours ? _rangeBegin : (_futurePoint ? timenow + 1 : UINT32_MAX);
        // Stay anchored to the first window even if NTP steps the clock.
        // Extend by 1, 9, 90, ... hours, checking before converting to seconds.
        uint32_t from = _lookbackHours ? _rangeBegin : timenow - timenow % _interval;
        uint32_t hours = _lookbackHours ? 9 * _lookbackHours : 1;
        _lookbackHours += hours;
        _rangeBegin = hours > from / 3600 ? rangeFloor : MAX(from - hours * 3600, rangeFloor);
    }

    // If entire range searched (with no success),
    // Set to start at _uploadStartDate or now()
    
    if(_rangeBegin >= _rangeStop){
        _futurePoint = _lookbackHours = 0;  // no usable point, even on the second pass
        _lastSent = timenow;
        if(_uploadStartDate){
            _lastSent = _uploadStartDate;
        }
        else if(timenow >= Current_log.firstKey()){
            log("%s: No point in search range and no start date. Skipping backlog.", _id);
        }
        _lastSent -= _lastSent % _interval;
        log("%s: Start posting %s", _id, localDateString(firstBoundary()).c_str());
        _state = write_s;
        return 1;
    }

    // Build a flux query to find last record in set of measurements.
    
    reqData.flush();
    reqData.printf_P(PSTR("from(bucket: %s)\n"), fluxString(_bucket).c_str());
    reqData.printf_P(PSTR("  |> range(start: %u, stop: %u)\n"), _rangeBegin, _rangeStop);
    reqData.printf_P(PSTR("  |> filter(fn: (r) =>"));
    
        // add each measurement

    String connectOr("");
    Script *script = _script ? _script : _outputs->first();
    trace(T_influx2,20);
    while(script)
    {
        trace(T_influx2,21);
        reqData.printf_P(PSTR("%s\n    (r._measurement == %s"), connectOr.c_str(), fluxString(varStr(_measurement, script).c_str()).c_str());
        if(_tagSet){
            trace(T_influx2, 22);
            influxTag* tag = _tagSet;
            while(tag){
                reqData.printf_P(PSTR(" and r[%s] == %s"), fluxString(tag->key).c_str(), fluxString(varStr(tag->value, script).c_str()).c_str());
                tag = tag->next;
            }
        }
        reqData.printf_P(PSTR(" and r._field == %s)"), fluxString(varStr(_fieldKey, script).c_str()).c_str());
        connectOr = F(" or");
        script = script->next();
        if(reqData.available() >= 768) break;
    }
    _script = script;  // resume the same range with the next bounded filter
    trace(T_influx2,20);
    reqData.print(F(")\n  |> last()\n  |> map(fn: (r) => ({_time: (uint(v:r._time)) / uint(v:1000000000)}))\n"));
            // P0-6: last() gives a row per table, and every tag the filter doesn't name splits a
            // series into more tables; the reply could outgrow the transport's limit. Only the newest
            // time is used: merge the tables and send that one row. Only _time is projected: the
            // reply is split on commas without CSV quoting, so a quoted name ("Volts,AC") would
            // misalign the columns and skip the backlog.
    reqData.print(F("  |> group()\n  |> keep(columns: [\"_time\"])\n  |> sort(columns: [\"_time\"], desc: true)\n  |> limit(n: 1)\n"));

    // Initiate the HTTP request.

    String endpoint(F("/api/v2/query?orgID="));
    endpoint += urlEncode(_orgID);              // B136: encoded, as in the write endpoint
    HTTPPost(endpoint.c_str(), checkQuery_s, F("application/vnd.flux"));
    return 1;
}

/*****************************************************************************************
 *          setRequestHeaders()
 * **************************************************************************************/
void influxDB2_uploader::setRequestHeaders(){
    String auth(F("Token "));
    auth += _token;
    _request->setReqHeader(F("Authorization"), auth.c_str());
}

/*****************************************************************************************
 *         handle_checkQuery_s()
 * **************************************************************************************/
// The Flux projection contains only _time plus result/table metadata. Walk
// header and row together without trimming the timestamp or allocating a
// field array from the reply. Allow LF or CRLF and a trailing blank line.
static bool fluxCursor(const String& response, uint32_t& latest){
    const char* header = response.c_str();
    if(!header || strlen(header) != response.length()) return false;
    latest = 0;
    if(!header[strspn(header, "\r\n")]) return true; // empty range
    const char* newline = strchr(header, '\n');
    if(!newline) return false;
    const char* row = newline + 1;
    const bool empty = !row[strspn(row, "\r\n")];
    bool found = false;
    for(;;){
        size_t nameLen = strcspn(header, ",\r\n");
        size_t len = strcspn(row, ",\r\n");
        if(nameLen == 5 && !strncmp_P(header, PSTR("_time"), 5)){
            if(found || (!empty && !parseUnixSeconds(row, len, latest))) return false;
            found = true;
        }
        header += nameLen;
        row += len;
        if(*header != ',') break;
        ++header;
        if(!empty){
            if(*row != ',') return false;
            ++row;
        }
    }
    if(*header == '\r') ++header;
    if(*row == '\r') ++row;
    return found && header == newline && (empty || (latest && *row == '\n' && !row[strspn(row, "\r\n")]));
}

uint32_t influxDB2_uploader::handle_checkQuery_s(){
    trace(T_influx2,30);

    // Deal with failure.

    if(_request->responseHTTPcode() != 200){
        trace(T_influx2,31);
        delete[] _statusMessage;
        _statusMessage = charstar(F("Last sent query failed. HTTPcode "), String(_request->responseHTTPcode()).c_str());
        _script = nullptr;
        _lookbackHours = 0;
        _lastSent = 0; // from an earlier part of this scan
        delete _request;
        _request = nullptr;
        delay(backoff(60), query_s);
        return 1;
    }

    // A malformed row must not masquerade as an empty range or a timestamp.
    // Neither must a reply that didn't fit in RAM: responseText() returns ""
    // for that too, but leaves an error code.
    uint32_t latest;
    String response = _request->responseText();
    if(_request->responseHTTPcode() == 200 && fluxCursor(response, latest) &&
       (!latest || (latest >= MAX(Current_log.firstKey(), _uploadStartDate) && latest < _rangeStop))){
        return queryComplete(latest);
    }
    delete[] _statusMessage;
    _statusMessage = charstar(F("Last sent query invalid, delay and retry."));
    _lookbackHours = 0;
    _script = nullptr;
    _lastSent = 0;
    delete _request; // don't hold the reply through the wait
    _request = nullptr;
    delay(backoff(60), query_s);
    return 1;
}

uint32_t influxDB2_uploader::queryComplete(uint32_t latest){
    _lastSent = MAX(latest, _lastSent);
    _state = query_s;
    if(_script) return 1;
    _failures = 0;
    if(_lastSent){
        _lookbackHours = 0;
        // As for InfluxDB 1, look behind a distant point before skipping history.
        if(!_futurePoint && futurePoint(_lastSent)){
            _futurePoint = _lastSent;
            _lastSent = 0;
            return 1;
        }
        if(_futurePoint && !futurePoint(_futurePoint)) _lastSent = _futurePoint;
        _futurePoint = 0;
        _rawResume = _lastSent;
        if(_lastSent <= UTCtime() && _lastSent <= Current_log.lastKey()) replayPartial();
        _state = write_s;
        if(!_stop) log("%s: Resume posting %s", _id, localDateString(firstBoundary()).c_str());
    }
    return 1;
}

uint32_t influxDB2_uploader::handle_write_s(){
    // Wait on the server cursor, not on a local ACK from a backlog batch.
    if(!_stop && !oldRecord && _rawResume > UTCtime()) return 1000;
    return influxBase::handle_write_s();
}

uint32_t influxDB2_uploader::transportRetry(){
    auto wait = influxBase::transportRetry();
    if(_state == query_s){ _script = nullptr; _lookbackHours = 0; _lastSent = 0; }
    return wait;
}

/*****************************************************************************************
 *          writeEndpoint(): where influxBase::handle_write_s() posts
 * **************************************************************************************/
String influxDB2_uploader::writeEndpoint(){
    String endpoint(F("/api/v2/write?precision=s&orgID="));
    endpoint += urlEncode(_orgID);              // B136: as above
    endpoint += F("&bucket=");
    endpoint += urlEncode(_bucket);
    return endpoint;
}

//********************************************************************************************************************
//
//               CCC     OOO    N   N   FFFFF   III    GGG    CCC   BBBB
//              C   C   O   O   NN  N   F        I    G      C   C  B   B
//              C       O   O   N N N   FFF      I    G  GG  C      BBBB
//              C   C   O   O   N  NN   F        I    G   G  C   C  B   B
//               CCC     OOO    N   N   F       III    GGG    CCC   B BBB
//
//********************************************************************************************************************
bool influxDB2_uploader::configCB(JsonObject& config){
    trace(T_influx2, 101);
    delete[] _bucket;
    _bucket = charstar(jStr(config[F("bucket")]));
    _futurePoint = _lookbackHours = 0;
    if ( ! _bucket || strlen(_bucket) > 128 || strlen(_bucket) == 0)
    {
        log("%s: Bucket not specified", _id);
        return false;
    }

    trace(T_influx2, 101);
    delete[] _orgID;
    _orgID = charstar(jStr(config[F("orgid")]));
    if (!_orgID || strlen(_orgID) != 16)
    {
        log("%s: Invalid organization ID", _id);
        return false;
    }
    trace(T_influx2, 101);
    delete[] _token;
    _token = charstar(jStr(config[F("authtoken")]));
    if (!_token || strlen(_token) != 88)
    {
        log("%s: Invalid authorization token", _id);
        return false;
    }
    if( ! configLineProtocol(config)) return false;

            // if url contains /api/v2 path, remove it.

    String path = _url->path();
    if(path.endsWith(F("/api/v2"))){
        path.remove(path.length() - 7);
        _url->path(path.c_str());
    }

    return true;
}
