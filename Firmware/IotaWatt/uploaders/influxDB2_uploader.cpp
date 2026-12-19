#include "influxDB2_uploader.h"
#include "splitstr.h"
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
    timenow -= timenow % _interval;
    if(!_script){
        _rangeStop = MAX(timenow - (_lookbackHours * 3600), rangeFloor);
        _lookbackHours = _lookbackHours ? (_lookbackHours * 10) : 1;
        _rangeBegin = MAX(timenow - (_lookbackHours * 3600), rangeFloor);
    }

    // If entire range searched (with no success),
    // Set to start at _uploadStartDate or now()
    
    if(_rangeBegin >= _rangeStop){
        _lastSent = timenow;
        if(_uploadStartDate){
            _lastSent = rangeFloor;
        }
        _lastSent -= _lastSent % _interval;
        log("%s: Start posting %s", _id, localDateString(_lastSent + _interval).c_str());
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
uint32_t influxDB2_uploader::handle_checkQuery_s(){
    trace(T_influx2,30);

    // Deal with failure.

    if(_request->responseHTTPcode() != 200){
        trace(T_influx2,31);
        delete[] _statusMessage;
        _statusMessage = charstar(F("Last sent query failed. HTTPcode "), String(_request->responseHTTPcode()).c_str());
        _script = nullptr;
        _lookbackHours = 0;
        delete _request;
        _request = nullptr;
        delay(backoff(60), query_s);
        return 1;
    }

    // retrieve the response and parse first line.

    String response = _request->responseText();
    trace(T_influx2,30);
    splitstr headline(response.c_str(), ',', '\n');
    trace(T_influx2,32);

    // If no second line, query again.

    const char *datapos = strchr(response.c_str(), '\n');
    trace(T_influx2,32);
    if(!datapos){
        trace(T_influx2,33);
        return queryComplete();
    }

    // Have second line, parse that

    trace(T_influx2,34);
    splitstr dataline(datapos + 1, ',', '\n');
    trace(T_influx2,34);
    if(dataline.length() == 0 || dataline.length() != headline.length()){
        return queryComplete();
    }
    for (int i = 0; i < headline.length(); i++){
        if(strcmp_P(headline[i], PSTR("_time")) == 0 || strcmp_P(headline[i], PSTR("_time\r")) == 0){   // lines end in CRLF
            char *data = dataline[i];
            if(data){
                uint32_t latest = strtoul(data, nullptr, 10);
                if(latest >= MAX(Current_log.firstKey(), _uploadStartDate)) return queryComplete(latest);
            }
        }
    }
    delete[] _statusMessage;
    _statusMessage = charstar(F("Last sent query invalid, delay and retry."));
    _lookbackHours = 0;
    _script = nullptr;
    delay(backoff(60), query_s);
    return 1;
}

uint32_t influxDB2_uploader::queryComplete(uint32_t latest){
    _lastSent = MAX(latest, _lastSent);
    _state = query_s;
    if(_script) return 1;
    _failures = 0;
    if(_lastSent){
        replayPartial();
        _lookbackHours = 0;
        _state = write_s;
        if(!_stop) log("%s: Resume posting %s", _id, localDateString(_lastSent + _interval).c_str());
    }
    return 1;
}

uint32_t influxDB2_uploader::transportRetry(){
    auto wait = influxBase::transportRetry();
    if(_state == query_s){ _script = nullptr; _lookbackHours = 0; }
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
    _lookbackHours = 0;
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
