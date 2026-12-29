#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"         // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "Uploader.h"
#include "splitstr.h"

void Uploader::getStatusJson(JsonObject& status)
{
    // Set status information in callers's json object.


    trace(T_uploader,110);
    status[F("id")] = _id;
    if(_state == stopped_s){
        status[F("status")] = "stopped";
    } else {
        status[F("status")] = "running";
    }
    status[F("lastpost")] = _lastSent;
    if(_statusMessage){
        status[F("message")] = _statusMessage;
    }
    trace(T_uploader,110);
}

void Uploader::end()
{
    trace(T_uploader,120);
    checkpoint();
    if( ! _serviceStarted){               // B113: no service will ever reach stopped_s to delete it
        delete this;
        return;
    }
    _stop = true;
    _end = true;
}
 
    // This is the worm hole that the scheduler uses to get into the class state machine.
    // It invokes the dispatch method of the class.
    // On return, it checks for no_schedule return and invokes the stop() method. 

uint32_t uploader_dispatch(struct serviceBlock* serviceBlock) {
    trace(T_uploader,0);
    Uploader*_this = (Uploader*)serviceBlock->serviceParm;
    trace(T_uploader,1);
    uint32_t reschedule = _this->dispatch(serviceBlock);
    trace(T_uploader,1);
    if(reschedule){
        return reschedule;
    } 
    trace(T_uploader,0);
    return 0;
}


uint32_t Uploader::dispatch(struct serviceBlock *serviceBlock)
{
    trace(T_uploader,2,_state);
    // Retired configuration: never let a late HTTP completion persist its
    // Emoncms cursor onto a replacement volume.
    if(_end){
        if(_state == HTTPwait_s){
            if(_request) _request->abort();
            HTTPrelease(_HTTPtoken);
        }
        return handle_stopped_s();
    }
    // Recovery starts before any upload. Allow cleanup, never a query or HTTP transition.
    // A missing remote cursor can mean "start at the log's end", even on a late reply.
    const bool starting = _state == initialize_s || _state == query_s || _state == checkQuery_s;
    if(!timeValid || !Boot::ledger.uploads() ||
       (starting && (!Current_log.isOpen() || !Current_log.lastKey()))){
        if(_stop && _state != stopped_s) stop();
        return 1000;
    }
    if( ! _outputs && (_state == initialize_s || _state == query_s || _state == write_s)){
        stop();                             // configured without outputs (config() returned false): nothing to send
        return 1;
    }
    // The scan may have crossed a gap after packing good rows. Rebuild
    // from the last ACK rather than holding those rows until the scan end.
    if(_state == HTTPpost_s && _POSTrequest->completionState == checkWrite_s && _postEnd > UTCtime()){
        reqData.flush();
        uint32_t wait = transportRetry(); // also forget any pending Influx probe
        delete _POSTrequest;             // Influx cleared it; Emoncms did not
        _POSTrequest = nullptr;
        _state = write_s;
        return UTCtime() + wait;
    }
    switch (_state) {
        case initialize_s:
            return handle_initialize_s();
        case query_s:
            _rawResume = 0;
            return handle_query_s();
        case checkQuery_s:
            return handle_checkQuery_s();
        case write_s:
            // NTP may confirm the clock after the original resume scan.
            if(!_stop && !oldRecord && _lastSent > _uploadStartDate &&
               futurePoint(MAX(_lastSent, _rawResume))){
                _lastSent = 0;
                _state = query_s;
                return 1; // recheck the open log before querying
            }
            return handle_write_s();
        case checkWrite_s:
            return handle_checkWrite_s();
        case stopped_s:
            return handle_stopped_s();
        case HTTPpost_s:
            return handle_HTTPpost_s();
        case HTTPwait_s:
            return handle_HTTPwait_s();
        case delay_s:
            return handle_delay_s();
    }
    trace(T_uploader,3,_state);
    log("%s: Unrecognized state, stopping;",_id);
    delete this;
    return 0;
}

void Uploader::stop(){
    checkpoint();
    log("%s: stopped, Last post %s", _id, _lastSent ? localDateString(_lastSent).c_str() : "unknown");
    freeRecords();
    // delete _request;
    // _request = nullptr;
    reqData.flush();
    delete _url;
    _url = nullptr;
    trace(T_uploader, 7);
    _stop = true;
    _state = stopped_s;
}

void Uploader::discardRequest(){
    if(_state == HTTPwait_s) HTTPrelease(_HTTPtoken);
    delete _request; _request = nullptr;
    delete _POSTrequest; _POSTrequest = nullptr;
    reqData.flush(); freeRecords();
}

uint32_t Uploader::handle_stopped_s(){
    trace(T_uploader,5);
    if(_end){
        trace(T_uploader,6);
        delete this;
        return 0;
    }
    if(_stop){
        return UTCtime() + 1;
    }
    delete[] _statusMessage;
    _statusMessage = nullptr;
    trace(T_uploader,8);
    _lastSent = _resume = 0;
    _readRetry.reset();
    _state = query_s;
    return 1;
}

uint32_t Uploader::handle_initialize_s(){
    trace(T_uploader,10);
    log("%s: Starting, interval:%d, url:%s", _id, _interval, _url->buildPublic().c_str());   // S35: no credentials
    _state = query_s;
    return 1;
}



//********************************************************************************************************************
//
//                      H   H   TTTTT   TTTTT   PPPP
//                      H   H     T       T     P   P
//                      HHHHH     T       T     PPPP
//                      H   H     T       T     P
//                      H   H     T       T     P
//
//*********************************************************************************************************************    

// Subsystem to initiate HTTP transactions and wait for completion.
// Handles directing to HTTPS proxy when configured and requested.

void Uploader::setHTTPRequest(methods method, const char* endpoint, states completionState, const char* contentType, uint8_t progmemMask){
    if( ! _POSTrequest) _POSTrequest = new POSTrequest;
    delete[] _POSTrequest->endpoint;
    delete[] _POSTrequest->contentType;
#ifndef IOTAWATT_HOST_TEST
    _POSTrequest->endpoint = (progmemMask & 1)
        ? charstar(reinterpret_cast<const __FlashStringHelper*>(endpoint))
        : charstar(endpoint);
    _POSTrequest->contentType = (progmemMask & 2)
        ? charstar(reinterpret_cast<const __FlashStringHelper*>(contentType))
        : charstar(contentType);
#else
    (void)progmemMask;
    _POSTrequest->endpoint = charstar(endpoint);
    _POSTrequest->contentType = charstar(contentType);
#endif
    _POSTrequest->completionState = completionState;
    _POSTrequest->method = method;
    _state = HTTPpost_s;
}

void Uploader::HTTPPost(const char* endpoint, states completionState, const char* contentType){
    setHTTPRequest(method_POST, endpoint, completionState, contentType, 0);
}

#ifndef IOTAWATT_HOST_TEST
void Uploader::HTTPPost(const __FlashStringHelper* endpoint, states completionState, const __FlashStringHelper* contentType){
    setHTTPRequest(method_POST, reinterpret_cast<const char*>(endpoint), completionState, reinterpret_cast<const char*>(contentType), 3);
}

void Uploader::HTTPPost(const char* endpoint, states completionState, const __FlashStringHelper* contentType){
    setHTTPRequest(method_POST, endpoint, completionState, reinterpret_cast<const char*>(contentType), 2);
}
#endif

void Uploader::HTTPGet(const char* endpoint, states completionState){
    setHTTPRequest(method_GET, endpoint, completionState, nullptr, 0);
}

void Uploader::HTTP(const char *method, const char* endpoint, states completionState, const char* contentType){
    if(strcmp_P(method, PSTR("GET")) == 0) HTTPGet(endpoint, completionState);
    else HTTPPost(endpoint, completionState, contentType);
}

uint32_t Uploader::handle_HTTPpost_s(){

    // Initiate the post request.
    // If WiFi not connected or can't get semaphore
    // just return.

    trace(T_uploader,120);
    if( ! WiFi.isConnected()){
        return UTCtime() + 1;
    }

    if(_useProxyServer && HTTPSproxy == nullptr){
        log("%s: No HTTPS proxy - stopping.", _id);
        _statusMessage = charstar(F("No HTTPS proxy configured."));
        stop();
        return 1;
    }

    _HTTPtoken = HTTPreserve(T_uploader);
    if( ! _HTTPtoken){
        return 15;
    }
    _HTTPstart = millis();

    // Setup request.

    if( ! _request){
        _request = new asyncHTTPrequest;
    }
    _request->setTimeout(3);
    _request->setDebug(false);
    if(_request->debug())    {
        Serial.println(ESP.getFreeHeap()); 
        char fmt[10];
        strcpy_P(fmt, PSTR("hh:mm:ss"));
        Serial.println(datef(localTime(), fmt));
        Serial.println(reqData.peekString(reqData.available()));
    }
    trace(T_uploader,120);
    {
            // B136: a 200-byte buffer cut a long server URL or endpoint short, and the request then went to a
            // truncated address. Built in a String now, with a bound and a status message instead of silence.

        String URL;
        if(_useProxyServer){
            trace(T_uploader,121);
            URL = String(HTTPSproxy) + _POSTrequest->endpoint;
        }
        else {
            trace(T_uploader,122);
            URL = _url->build() + _POSTrequest->endpoint;
        }
        if(URL.length() > 500){                 // a configuration error: it won't get shorter by retrying
            log("%s: URL longer than 500 characters - stopping.", _id);
            HTTPrelease(_HTTPtoken);
            delete _request;
            _request = nullptr;
            stop();
            delete[] _statusMessage;
            _statusMessage = charstar(F("URL too long (over 500 characters): stopped."));
            return 1;
        }

        trace(T_uploader,123);
        char methodBuf[5];
        strcpy_P(methodBuf, _POSTrequest->method == method_POST ? PSTR("POST") : PSTR("GET"));
        if( ! _request->open(methodBuf, URL.c_str())){
            trace(T_uploader,123);
            HTTPrelease(_HTTPtoken);
            delete _request;
            _request = nullptr;
            return UTCtime() + transportRetry();
        }
    }
    if(_useProxyServer){
        _request->setReqHeader(F("X-proxypass"),  _url->build().c_str());
    }
    _request->setRxLimit();             // P0-6: each request starts bounded and without a reader;
    _request->onData(nullptr);          // the request object is reused for every query and write
    setResponseReader();
    bool sent = true;
    if(_POSTrequest->method == method_GET){
        trace(T_uploader,124,1);
        setRequestHeaders();
        sent = _request->send();
    }
    else {
        trace(T_uploader,124,2);
        _request->setReqHeader(F("content-type"), _POSTrequest->contentType);
        setRequestHeaders();
        sent = _request->send(&reqData, reqData.available());
    }
    if(!sent){
        trace(T_uploader,125);
        HTTPrelease(_HTTPtoken);
        reqData.flush();
        delete _request;
        _request = nullptr;
        _lastPost = _lastSent;
        return UTCtime() + transportRetry();
    }
    reqData.flush();
    trace(T_uploader,126);
    _state = HTTPwait_s;
    return 10; 
}

uint32_t Uploader::handle_HTTPwait_s(){
    trace(T_uploader,90);
    if(_request && _request->readyState() != 4 && millis() - _HTTPstart >= HTTP_REQUEST_DEADLINE_MS){
        // P0-6 (F-H9): an unanswered lookup or connect held the only HTTP token. Abandon the request
        // (abort() finishes it with a negative code and detaches a client still resolving, so nothing
        // is deleted under a pending lookup); the completion state backs off as for any failure.
        trace(T_uploader,94);
        log("%s: no HTTP reply in %lu s, abandoned", _id, HTTP_REQUEST_DEADLINE_MS / 1000);
        _request->abort();
    }
    if(_request && _request->readyState() == 4){
        HTTPrelease(_HTTPtoken);
        trace(T_uploader,91);
        delete[] _statusMessage;
        _statusMessage = nullptr;
        _state = _POSTrequest->completionState;
        delete _POSTrequest;
        _POSTrequest = nullptr;
        trace(T_uploader,9);
        return 1;
    }
    trace(T_uploader,93);
    return 10;
}

void Uploader::setRequestHeaders(){};

void Uploader::delay(uint32_t seconds, states resumeState){
    _delayResumeTime = UTCtime() + seconds;
    _delayResumeState = resumeState;
    _state = delay_s;
}

uint32_t Uploader::handle_delay_s(){
    if(_stop){
        stop();
        return 1;
    }
    // Short retry delays may cross the last unsigned second.
    if(int32_t(UTCtime() - _delayResumeTime) >= 0){
        _state = _delayResumeState;
        return 1;
    }
    return UTCtime() + 1;
}

//********************************************************************************************************************
//
//               CCC     OOO    N   N   FFFFF   III    GGG
//              C   C   O   O   NN  N   F        I    G
//              C       O   O   N N N   FFF      I    G  GG
//              C   C   O   O   N  NN   F        I    G   G
//               CCC     OOO    N   N   F       III    GGG
//
//********************************************************************************************************************

bool Uploader::config(const char* json){
    if(applyConfig(json)) return true;
    // The common parser has already replaced the URL and scripts. Never
    // dispatch a rejected revision, even when reconfiguring a live service.
    if(_serviceStarted){
        discardRequest();
        stop();
        _revision = -1;
    }
    return false;
}

bool Uploader::applyConfig(const char *jsonConfig)
{
    trace(T_uploader, 100);

    // Parse json configuration

    JsonDocument Json;
    DeserializationError parseError = deserializeJson(Json, jsonConfig);
    JsonObject config = Json.as<JsonObject>();
    if (parseError || config.isNull())
    {
        log("%s: Config parse failed", _id);
        return false;
    }

    // If config not changed, return success.

    trace(T_uploader, 100);
    if (_revision == jInt<int32_t>(config[F("revision")]) && _integrationsGeneration == integrationsGeneration)
    {
        return true;                        // B124: also rebuilt when the integration list changed
    }
        // Both are remembered only when the configuration is taken (at the end): one that fails below
        // (bad URL, no outputs, the derived checks) must be retried, not look unchanged next time.

    checkpoint(); // before changing the target used to identify the position
    // parse and validate url

    trace(T_uploader, 100);
    if(!_url){
        _url = new xurl;
    }
    if (! _url->parse(jStr(config[F("url")]).c_str()))
    {
        log("%s: invalid URL", _id);
        return false;
    }
    _url->query(nullptr);
    _useProxyServer = false;
    if(strcasecmp_P(_url->method(), PSTR("https://")) == 0){
        if(HTTPSproxy){
            _useProxyServer = true;
        }
        else {
            log("%s: HTTPS specified but no HTTPSproxy server configured, stopping.", _id);
            return false;
        }
    }

    // Gather and check parameters

    trace(T_uploader, 100);
    _interval = jInt<unsigned int>(config[F("postInterval")]);
    if (!_interval || (_interval % 5 != 0))
    {
        log("%s: Invalid interval", _id);
        return false;
    }
    _bulkSend = jInt<unsigned int>(config[F("bulksend")]);
    _bulkSend = constrain(_bulkSend, 1, 10);
    _stop = jBool(config[F("stop")]);
    _uploadStartDate = jInt<unsigned int>(config[F("begdate")]);

        // Build the measurement scriptset

    trace(T_uploader,101);
    delete _outputs;
    _outputs = nullptr;                     // a config without outputs leaves none, not a freed one (B65)
    _script = nullptr;                      // B114: it pointed into the old outputs
    JsonVariant var = config[F("outputs")];
    if(var.is<JsonArray>() && var.as<JsonArray>().size()){      // B114: an empty list crashed the query
        trace(T_uploader,102);
        _outputs = new ScriptSet(var.as<JsonArray>());
    }
    else {
        log("%s: No outputs, stopping.", _id);
        return false;
    }

    // Callback to derived class for unique configuration requirements
    // if that goes OK (true) then start the Service.

    if (configCB(config))
    {
        trace(T_uploader,105);
        if( ! _serviceStarted) {              // not on _state: a second config before the
            trace(T_uploader,105);              // service first ran started a second one (B100)
            serviceBlock *sb = NewService(uploader_dispatch, T_uploader);
            sb->serviceParm = (void *)this;
            _serviceStarted = true;
        }
        _revision = jInt<int32_t>(config[F("revision")]);
        _integrationsGeneration = integrationsGeneration;
        trace(T_uploader,106);
        if(_stop) stop();                   // at once, without asking the server first
        return true;
    }

    // Callback failed, return false;

    return false;
}

bool Uploader::configCB(JsonObject &) { return true; };

/*****************************************************************************************
 *          Log records for the write states
 * **************************************************************************************/
bool Uploader::resumeClockReady(){
    const auto& clock = timeStatus();
    return ntpSynced && !clock.conflict && !clock.ahead && Current_log.lastKey() <= UTCtime();
}

bool Uploader::futurePoint(uint32_t cursor){
    uint32_t now = UTCtime();
    return cursor > now && cursor - now > 600 && resumeClockReady();
}

bool Uploader::clampFuture(uint32_t& cursor){
    if(!futurePoint(cursor)){
        _rawResume = cursor;
        return false;
    }
    log("%s: Resume time %u in the future. Skipping backlog; gaps possible.", _id, unsigned(cursor));
    cursor = Current_log.lastKey() - 1; // first aligned start at or after the log tail
    return true;
}

uint32_t Uploader::firstBoundary(){
    uint32_t key = _resume && _lastSent == _resumeAfter ? _resume : _lastSent + _interval;
    uint32_t first = Current_log.firstKey();
    if(key < first) key = first + (_interval - first % _interval) % _interval;
    return key;
}

bool Uploader::dataForPost(){
    // An ACK can leave less than one batch before the last Unix key.
    // Don't wrap the baseline itself, or the end of the bulk after it.
    if(UINT32_MAX - _lastSent < uint32_t(_interval)) return false;
    uint32_t key = firstBoundary();
    return key >= Current_log.firstKey() && uint64_t(key) + (_interval * _bulkSend) <= postThrough();
}

uint32_t Uploader::readFailed(uint32_t key){
    // A short post can itself fail. Rebuild it from _lastSent and only
    // use the new baseline once the good prefix has been acknowledged.
    uint32_t after = reqData.available() ? _lastPost : _lastSent;
    if(_resume != key + _interval || _resumeAfter != after){
        if(uint32_t wait = _readRetry.delaySeconds(key)) return UTCtime() + wait;
        if(!_readRetry.canSkip(Current_log, UTCtime())){
            freeRecords();
            return reqData.available() ? 0 : _readRetry.retryAt;
        }
        _readRetry.skip(_id, key);
        _resumeAfter = after;
        _resume = key + _interval;
    }
    freeRecords();
    return reqData.available() ? 0 : 1; // post the prefix, or prime again
}

uint32_t Uploader::openRecords(){
    if(oldRecord) return 0;
    if(_readRetry.retryAt > UTCtime()) return _readRetry.retryAt;
    oldRecord = new IotaLogRecord;
    newRecord = new IotaLogRecord;
    // Retention may have moved while the uploader was offline. Never
    // advance the acknowledged cursor until the server accepts the post.
    uint32_t key = firstBoundary();
    newRecord->UNIXtime = key;
    if(Current_log.readKey(newRecord)){
        freeRecords();
        // There is no prefix when opening a batch.
        return readFailed(key);
    }
    _readRetry.success(_id, key);
    return 0;
}

bool Uploader::nextRecord(){
    // Read into the spare. On failure keep the last valid boundary and
    // the partial request together, so the same interval is retried.
    oldRecord->UNIXtime = newRecord->UNIXtime + _interval;
    if(Current_log.readKey(oldRecord)) return false;
    _readRetry.success(_id, oldRecord->UNIXtime);
    IotaLogRecord *swap = oldRecord;
    oldRecord = newRecord;
    newRecord = swap;
    _postEnd = newRecord->UNIXtime;
    return true;
}

void Uploader::freeRecords(){
    delete oldRecord;
    oldRecord = nullptr;
    delete newRecord;
    newRecord = nullptr;
}
