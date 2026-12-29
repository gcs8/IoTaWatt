#include "influxDB_uploader.h"
#include "influxEscape.h"

Uploader *influxDB_v1 = nullptr;

    /*****************************************************************************************
     *          handle_query_s()
     * **************************************************************************************/
    uint32_t
    influxDB_uploader::handle_query_s()
{

    trace(T_influx1,20);
    if(_futurePoint && !resumeClockReady()){
        _futurePoint = _lastSent = 0;
        _script = nullptr;
    }
    if (!_script) {
        _script = _outputs->first();
    }
    reqData.flush();
    reqData.print(F("db="));
    reqData.print(formEncode(_database));
    reqData.print(F("&epoch=s"));
    if(_retention){
        reqData.print(F("&rp="));
        reqData.print(formEncode(_retention));
    }
    trace(T_influx1,20);
            // Quoted names and values (B50); the whole query is one form-encoded value.
    String query(F("SELECT LAST("));
    query += iqlIdent(varStr(_fieldKey, _script).c_str());
    query += F(") FROM ");
    query += iqlIdent(varStr(_measurement, _script).c_str());
    influxTag *tag = _tagSet;
    while(tag){
        query += tag == _tagSet ? F(" WHERE ") : F(" AND ");
        query += iqlIdent(tag->key);
        query += '=';
        query += iqlString(varStr(tag->value, _script).c_str());
        tag = tag->next;
    }
    if(_futurePoint){
        query += _tagSet ? F(" AND time <= ") : F(" WHERE time <= ");
        query += String(UTCtime());
        query += 's';
    }
    reqData.print(F("&q="));
    reqData.print(formEncode(query.c_str()));
    
        // Send the request

    trace(T_influx1,20);
    HTTPPost(F("/query"), checkQuery_s, F("application/x-www-form-urlencoded"));
    return 1;
}

/*****************************************************************************************
 *          handle_checkQuery_s()
 * **************************************************************************************/
// ArduinoJson also accepts config-file syntax (comments, bare keys, single
// quotes) and stops at the first object. Check wire tokens and the end of
// the document too; leave structure and string escapes to deserializeJson.
static bool queryTokens(const String& response){
    const char* p = response.c_str();
    if(!p || strlen(p) != response.length()) return false;
    auto digit = [](char c){ return c >= '0' && c <= '9'; };
    unsigned depth = 0;
    while(*p){
        char c = *p++;
        if(c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if(c == '{' || c == '[') ++depth;
        else if(c == '}' || c == ']'){
            if(--depth == 0) return !p[strspn(p, " \t\r\n")];
        } else if(c == '"'){
            while(*p && *p != '"'){
                if(uint8_t(*p) < 32) return false;
                if(*p++ == '\\'){
                    if(!*p || *p == '\'') return false;
                    ++p;
                }
            }
            if(!*p) return false;
            ++p;
            p += strspn(p, " \t\r\n");
            if(*p == ':') ++p; // only a quoted string can be a key
        } else if(c != ','){
            --p;
            if(!strncmp(p, "true", 4) || !strncmp(p, "null", 4)){ p += 4; continue; }
            if(!strncmp(p, "false", 5)){ p += 5; continue; }
            if(*p == '-') ++p;
            if(!digit(*p)) return false;
            if(*p == '0') ++p;
            else while(digit(*p)) ++p;
            if(*p == '.'){
                if(!digit(*++p)) return false;
                while(digit(*p)) ++p;
            }
            if(*p == 'e' || *p == 'E'){
                ++p;
                if(*p == '+' || *p == '-') ++p;
                if(!digit(*p)) return false;
                while(digit(*p)) ++p;
            }
            if(!*p || !strchr(",]} \t\r\n", *p)) return false;
        }
    }
    return false;
}

static bool influxCursor(const String& response, uint32_t& latest){
    JsonDocument doc;
    if(deserializeJson(doc, response) || !queryTokens(response)) return false;
    JsonObjectConst root = doc.as<JsonObjectConst>();
    JsonArrayConst results = root[F("results")];
    JsonObjectConst result = results[0];
    if(!root[F("error")].isNull() || results.isNull()) return false;
    latest = 0;
    // A complete reply with no error and no time column has no cursor to give:
    // an empty database, or a server that takes v1 writes but answers every
    // query alike (Telegraf, VictoriaMetrics). Start as for an empty database.
    if(!results.size()) return true;
    if(results.size() != 1 || !result || !result[F("error")].isNull()) return false;
    if(result[F("series")].isNull()) return true;

    JsonArrayConst series = result[F("series")];
    if(series.isNull()) return false;
    if(!series.size()) return true;
    JsonArrayConst columns = series[0][F("columns")];
    if(series.size() != 1 || !columns.size()) return false;
    size_t time = columns.size();
    for(size_t i = 0; i < columns.size(); ++i){
        if(!columns[i].is<const char*>()) return false;
        if(columns[i] == F("time")){
            if(time != columns.size()) return false;
            time = i;
        }
    }
    if(time == columns.size()) return true;

    JsonArrayConst rows = series[0][F("values")];
    JsonArrayConst row = rows[0];
    if(rows.size() != 1 || row.size() != columns.size() || !row[time].is<uint32_t>()) return false;
    latest = row[time].as<uint32_t>();
    return latest != 0;
}

uint32_t influxDB_uploader::handle_checkQuery_s(){
    trace(T_influx1,30);
    int HTTPcode = _request->responseHTTPcode();
    
    if(HTTPcode == 401){
        log("%s: Authentication failed. Stopping influx service.", _id);
        stop();
        return 1;
    }

    uint32_t latest;
    if(HTTPcode != 200 || !influxCursor(_request->responseText(), latest)){
        trace(T_influx1,31);
        char message[100];
        if(HTTPcode == 200){
            strcpy_P(message, PSTR("Invalid resume query response, retrying."));
        }
        else if(HTTPcode < 0){
            trace(T_influx1,32);
            sprintf_P(message, PSTR("Query failed, code %d"), HTTPcode);
        }
        else {
            trace(T_influx1,33);
            char reason[51];
            reason[_request->responseRead((uint8_t*)reason, sizeof reason - 1)] = 0;
            snprintf_P(message, sizeof message, PSTR("Query failed, code %d, response: %.50s"), HTTPcode, reason);
        }
        trace(T_influx1,31);
        delete[] _statusMessage;                // B136: it was replaced without freeing the old one
        _statusMessage = charstar(message);
        _script = nullptr;
        _lastSent = 0; // discard partial results before restarting the output scan
        delete _request;
        _request = nullptr;
        delay(backoff(5), query_s);
        return 15;
    }

    trace(T_influx1,37);
    if( ! _script){                       // B114: the configuration changed during the query: start over
        _lastSent = 0;                    // from the new outputs only
        _state = query_s;
        return 1;
    }
    _lastSent = MAX(_lastSent, latest);
    _script = _script->next();
    if(_script){
        _state = query_s;
        return 1;
    }
    trace(T_influx1,37);

    _failures = 0;
    // Read LAST unbounded first so a slightly fast clock cannot hide a
    // recent ACK. Only a distant point warrants a second, bounded scan.
    if(!_futurePoint && futurePoint(_lastSent)){
        _futurePoint = _lastSent;
        _lastSent = 0;
        _state = query_s;
        return 1;
    }
    // No earlier point, or time became disputed while the reply was in flight.
    if(_futurePoint && (!_lastSent || !resumeClockReady())) _lastSent = _futurePoint;
    _futurePoint = 0;
    if(!clampFuture(_lastSent) && _lastSent <= Current_log.lastKey()) replayPartial();
    _lastSent = MAX(_lastSent, _uploadStartDate);
    if(_lastSent == 0){
        _lastSent = Current_log.lastKey();
    }
    _lastSent -= _lastSent % _interval;
    trace(T_influx1,37);
    if( ! _stop){
        log("%s: Start posting at %s", _id, localDateString(firstBoundary()).c_str());
    }
    _state = write_s;
    return 1;
}

/*****************************************************************************************
 *          writeEndpoint(): where influxBase::handle_write_s() posts
 * **************************************************************************************/
String influxDB_uploader::writeEndpoint(){
    String endpoint(F("/write?precision=s&db="));
    endpoint += urlEncode(_database);           // B136: the names go in a URL: a space or & broke the request
    if(_retention){
        endpoint += F("&rp=");
        endpoint += urlEncode(_retention);
    }
    return endpoint;
}

/*****************************************************************************************
 *          setRequestHeaders()
 * **************************************************************************************/
void influxDB_uploader::setRequestHeaders(){
    trace(T_influx1,95);
    _request->setDebug(false);
    if(_user && _pwd){
        xbuf xb;
        xb.printf_P(PSTR("%s:%s"), _user, _pwd);
        base64encode(&xb);
        String auth(F("Basic "));
        auth += xb.readString(xb.available());
        _request->setReqHeader(F("Authorization"), auth.c_str()); 
    }
    _request->setReqHeader(F("Content-Type"), F("application/x-www-form-urlencoded"));
    trace(T_influx1,95);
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
bool influxDB_uploader::configCB(JsonObject& config){
    trace(T_influx1, 101);
    _futurePoint = 0;
    delete[] _database;
    _database = charstar(jStr(config[F("database")]));
    delete[] _user;
    _user = charstar(jStr(config[F("user")]));
    delete[] _pwd;
    _pwd = charstar(jStr(config[F("pwd")]));
    delete[] _retention;                // was delete: allocated with new[] (charstar)
    _retention = charstar(jStr(config[F("retp")]));
    if(!_database || strlen(_database) > 128 || (_retention && strlen(_retention) > 128)) return false;
    if( ! configLineProtocol(config)) return false;

    // If port wasn't specified, set influxDB_v1 default port.

    if( ! _url->port()){
        char portBuf[6];
        strcpy_P(portBuf, PSTR(":8086"));
        _url->port(portBuf);
    }

    return true;
}
