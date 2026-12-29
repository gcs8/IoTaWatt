#include "Emoncms_uploader.h"
#include "sdDelete.h"
#include "unixSeconds.h"
Uploader *emoncms = nullptr;

/*****************************************************************************************
 *          handle_query_s()
 * **************************************************************************************/
        // With encryption on, the query would send the apikey in the clear (Emoncms has no encrypted
        // read), so resume from the position saved on the SD card instead (S9).

#define EMONCMS_POSITION_FILE "/iotawatt/emoncms.pos"
#define EMONCMS_POSITION_SAVE_S 300

        // The position is saved with a hash of where it was posted to (server, node, userid), so a
        // position isn't reused for another Emoncms target (S24). "<time> <hash>"; a file without the
        // hash (written before) is accepted, so an upgrade doesn't send everything again.

static uint32_t emoncmsTargetHash(const String& target){
    uint32_t h = 2166136261u;                       // FNV-1a
    for(unsigned int i = 0; i < target.length(); i++){ h ^= (uint8_t)target[i]; h *= 16777619u; }
    return h;
}

static uint32_t emoncmsReadPosition(uint32_t targetHash){
    SdMedia::Stream f = SdMedia::open(F(EMONCMS_POSITION_FILE), FILE_READ);
    if( ! f) return 0;
    char buf[24] = {0};
    size_t size = f.size();
    if(!size || size >= sizeof buf || f.read((uint8_t*)buf, size) != int(size)) return 0;
    f.close();
    const char* space = strchr(buf, ' ');
    size_t digits = space ? space - buf : size;
    uint32_t position;
    if(!parseUnixSeconds(buf, digits, position)) return 0;
    if(space){
        char hash[9];
        snprintf_P(hash, sizeof hash, PSTR("%08x"), targetHash);
        if(size != digits + 9 || strcasecmp(space + 1, hash) != 0) return 0;
    }
    return position;
}

static void emoncmsSavePosition(uint32_t lastSent, uint32_t targetHash){
    if(!sdRemove(F(EMONCMS_POSITION_FILE))) return;
    SdMedia::Stream f = SdMedia::open(F(EMONCMS_POSITION_FILE), FILE_WRITE);
    if( ! f) return;
    char buf[24];
    int n = snprintf_P(buf, sizeof(buf), PSTR("%u %08x"), lastSent, targetHash);
    f.write((uint8_t*)buf, n);
    f.close();
}

// Only the last accepted position, never an in-flight post. Replacement
// teardown runs inside Selector and must not touch the candidate card.
void Emoncms_uploader::checkpoint(){
    if(_encrypt && _url && _lastSent > _lastSaved && SdMedia::canWrite()){
        emoncmsSavePosition(_lastSent, positionTarget());
        _lastSaved = _lastSent;
    }
}

uint32_t Emoncms_uploader::positionTarget(){
    String target = _url->build();
    target += '|';
    target += _node;
    target += '|';
    if(_userID) target += _userID;
    return emoncmsTargetHash(target);
}

// Both cursor sources need a baseline and a complete bulk after alignment.
bool Emoncms_uploader::resumeAt(uint32_t cursor){
    cursor -= cursor % _interval;
    if(UINT32_MAX - cursor < uint32_t(_interval) * (1 + _bulkSend)) return false;
    _lastSent = cursor;
    _cursorTarget = positionTarget();
    _cursorFailures = 0;
    delete[] _statusMessage;
    _statusMessage = nullptr;
    _state = write_s;
    return true;
}

uint32_t Emoncms_uploader::invalidCursor(){
    delete[] _statusMessage;
    _statusMessage = charstar(F("Invalid resume time; retrying."));
    if(!_cursorFailures) log("%s: Invalid resume time; retrying.", _id);
    delay(60u << _cursorFailures, query_s);
    if(_cursorFailures < 4) ++_cursorFailures; // 1, 2, 4, 8, then 16 minutes
    return 1;
}

uint32_t Emoncms_uploader::handle_query_s(){
    trace(T_Emoncms,20);
    if(_encrypt){
        uint32_t saved = _lastSent ? _lastSent : emoncmsReadPosition(positionTarget());
        if(clampFuture(saved)) saved = MAX(saved, _uploadStartDate);
        // Treat an unusable checkpoint like a missing one. Never send a
        // plaintext query or save the rejected cursor on stop/remount.
        if(saved && !resumeAt(saved)) saved = 0;
        if(!saved && !resumeAt(_uploadStartDate ? _uploadStartDate : Current_log.lastKey())) return invalidCursor();
        _lastSaved = _lastSent;
        if(saved) log("%s: Start posting at %s (saved position)", _id, localDateString(firstBoundary()).c_str());
        else log("%s: Start posting at %s (no saved position)", _id, localDateString(firstBoundary()).c_str());
        return 1;
    }
    String endpoint(F("/input/get?node="));
    endpoint += _node;
    _encrypted = false;
    _resumeScan.reset();
    HTTPGet(endpoint.c_str(), checkQuery_s);
    return 1;
}

        // P0-6: the reply lists every input on the node and can be far larger than the transport's
        // limit on unread bytes (HTTP_DEFAULT_RX_LIMIT). Read the query's reply as it arrives.

void Emoncms_uploader::setResponseReader(){
    if(_POSTrequest->completionState != checkQuery_s) return;
    _request->onData([](void* uploader, asyncHTTPrequest*, size_t){
        static_cast<Emoncms_uploader*>(uploader)->readQuery();
    }, this);
}

void Emoncms_uploader::readQuery(){
    if(_request->responseHTTPcode() != 200) return;     // an error page stays under the limit
    char buf[64];
    while(size_t n = _request->responseRead((uint8_t*)buf, sizeof buf)) _resumeScan.feed(buf, n);
}

/*****************************************************************************************
 *          handle_checkQuery_s()
 * **************************************************************************************/
uint32_t Emoncms_uploader::handle_checkQuery_s(){
    trace(T_Emoncms,30);
    if(_request->responseHTTPcode() != 200){
        log("%s: Query failed %d", _id, _request->responseHTTPcode());
        delay(5, query_s);
        return 15;
    }
    readQuery();                // what onData() left, or the whole reply
    uint32_t resume = _uploadStartDate;
    if (_resumeScan.nodeMissing()){
        trace(T_Emoncms,31);
        log("%s: No existing inputs found for node %s.", _id, _node);
        if(!resume) resume = _lastSent ? _lastSent : Current_log.lastKey();
    }
    else {
        trace(T_Emoncms,32);
        if(!_resumeScan.finish()) return invalidCursor();
        uint32_t latest = _resumeScan.latest();
        clampFuture(latest);
        resume = MAX(resume, latest);
    }
    if(!resumeAt(resume)) return invalidCursor();
    log("%s: Start posting at %s", _id, localDateString(firstBoundary()).c_str());
    return 1;
}

/*****************************************************************************************
 *          handle_write_s())
 * **************************************************************************************/
uint32_t Emoncms_uploader::handle_write_s(){
    trace(T_Emoncms,60);
    
    // This is the predominant state of the uploader
    // It will wait until there is enough data for the next post
    // then build the payload and initiate the post operation.

    if(_stop){
        stop();
        return 1;
    }

    // If not enough data to post, set wait and return.

    if( ! dataForPost()){
        reqData.flush();
        freeRecords();
        return UTCtime() + 1;
    }

    // If datalog buffers not allocated, do so now and prime latest.

    trace(T_Emoncms,60);
    if(! oldRecord){
        trace(T_Emoncms,61);
        if(uint32_t retry = openRecords()) return retry;
    }

    // Build post transaction from datalog records.

    while(reqData.available() < size_t(uploaderBufferLimit) &&
          uint64_t(newRecord->UNIXtime) + _interval <= Current_log.lastKey()){

        if(int32_t(micros() - bingoTime) >= 0){
            return 15;
        }

        // Next interval.

        trace(T_Emoncms,60);
        if(!nextRecord()){
            if(uint32_t retry = readFailed(newRecord->UNIXtime + _interval)) return retry;
            break;
        }

        // Compute the time difference between log entries.
        // If zero, don't bother.

        trace(T_Emoncms,62);    
        double elapsedHours = newRecord->logHours - oldRecord->logHours;
        if(elapsedHours <= 0 || !isfinite(elapsedHours)){
            trace(T_Emoncms,63);
            if(uint64_t(newRecord->UNIXtime) + _interval <= Current_log.lastKey()){
                return 1;
            }
            return UTCtime() + 1;
        }

        // Bulk frames carry a positive signed offset, not another epoch.
        // The last ACK can predate the whole log. Keep the wire base near
        // the first frame even when the build spans several dispatches.
        if(!reqData.available()) _postBase = oldRecord->UNIXtime - _interval;
        int64_t offset = int64_t(oldRecord->UNIXtime) - _postBase;
        if(offset <= 0 || offset > INT32_MAX){
            freeRecords();
            reqData.flush();
            delay(5, query_s);
            return 15;
        }

        // If first frame, add preamble.

        trace(T_Emoncms,62);
        if(reqData.available() == 0){
            reqData.printf_P(PSTR("time=%u&data=["), unsigned(_postBase));
        }
        else {
            reqData.write(',');
        }
        reqData.printf_P(PSTR("[%d,\"%s\""), int(offset), _node);
            
                // Build measurements for this interval

        if( ! _outputs){  
            trace(T_Emoncms, 63);
            for (int i = 0; i < maxInputs; i++) {
                IotaInputChannel *_input = inputChannel[i];
                double value1 = (newRecord->accum1[i] - oldRecord->accum1[i]) / elapsedHours;
                if( ! _input || !isfinite(value1)){
                    reqData.print(F(",null"));
                }
                else if(_input->_type == channelTypeVoltage){
                    reqData.printf_P(PSTR(",%.1f"), value1);
                }
                else if(_input->_type == channelTypePower){
                    reqData.printf_P(PSTR(",%.1f"), value1);
                }
                else{
                    reqData.printf_P(PSTR(",%.0f"), value1);
                }
            }
        }
        else {
            trace(T_Emoncms,64);
            Script* script = _outputs->first();
            int index=1;
            while(script){
                while(index++ < String(script->name()).toInt()) reqData.print(F(",null"));
                double value1 = script->run(oldRecord, newRecord);
                if(isfinite(value1)){
                    char valstr[40];
                    int end = script->precision() ? snprintf_P(valstr, sizeof(valstr), PSTR(",%.*f"), script->precision(), value1) : 0;
                    if(end > 0 && end < (int)sizeof(valstr)){
                        while(valstr[--end] == '0'){
                            valstr[end] = 0;
                        }
                        if(valstr[end] == '.'){
                            valstr[end] = 0;
                        }
                        reqData.write(valstr);
                    }
                    else {
                        reqData.printf_P(PSTR(",%.*f"), script->precision(), value1);
                    }
                } else {
                    reqData.print(F(",null"));
                }
                script = script->next();
            }
        }
        trace(T_Emoncms,65);
        reqData.write(']');
        _lastPost = oldRecord->UNIXtime;
    }
    if(!reqData.available()) return UTCtime() + 1;
    reqData.write(']');

    // Free the buffers

    freeRecords();

    // if not encrypted protocol, send plaintext payload.

    if(!_encrypt){
        _encrypted = false;
        HTTPPost(F("/input/bulk"), checkWrite_s, F("application/x-www-form-urlencoded"));
        return 1;
    }

    // Encrypted protocol, encrypt the payload
    // Note: beginning with firmware 02_09_00, the Crypto library no longer provides AES128CBC.
    // The code here has been changed to blockchain the input and use AES128 to produce AES128CBC output.

    trace(T_Emoncms,70);  
    
    uint8_t IV[16];
    ESP.random(IV, sizeof IV);

        // Initialize sha256, shaHMAC and cypher

    trace(T_Emoncms, 70);  
    SHA256* sha256 = new SHA256;
    sha256->reset();
    SHA256* shaHMAC = new SHA256;
    shaHMAC->resetHMAC(_cryptoKey,16);
    AES128* cypher = new AES128;
    cypher->setKey(_cryptoKey, 16);
    size_t supply = reqData.available();
    reqData.write(IV, 16);

    // Now chain the blocks and encrypt with AES128
    
    trace(T_Emoncms,70);     
    uint8_t* temp = new uint8_t[16+16];
    while(supply){
        size_t len = MIN(supply, 16);
        reqData.read(temp, len);
        supply -= len;
        sha256->update(temp, len);
        shaHMAC->update(temp, len);
        size_t padlen = 0;
        
            // if end of input,
            // add padding.

        if(!supply){
            padlen = 16 - (len % 16);
            for(int i=0; i<padlen; i++){
                temp[len+i] = padlen;
            }
            len += padlen;
        }
        for (int i = 0; i < 16; i++){
            IV[i] ^= temp[i];
        }

            // encrypt and output.
            
        cypher->encryptBlock(IV, IV);
        reqData.write(IV, 16);

            // if full block of padding,
            // add the extra block.

        if(padlen == 16){
            for (int i = 0; i < 16; i++){
                IV[i] ^= temp[16 + i];
            }
            cypher->encryptBlock(IV, IV);
            reqData.write(IV, 16);
        }
    }
    trace(T_Emoncms,70);
    delete[] temp;
    delete cypher;
    
    // finalize the Sha256 and shaHMAC

    trace(T_Emoncms,71); 
    sha256->finalize(_sha256, 32);
    delete[] _base64Sha;
    _base64Sha = charstar(base64encode(_sha256, 32).c_str());
    shaHMAC->finalizeHMAC(_cryptoKey, 16, _sha256, 32);
    delete sha256;
    delete shaHMAC;

    // Now base64 encode and send

    trace(T_Emoncms,71); 
    base64encode(&reqData); 
    trace(T_Emoncms,71);
    _encrypted = true;
    HTTPPost(F("/input/bulk"), checkWrite_s, F("aes128cbc"));
    return 1;
}

/*****************************************************************************************
 *          handle_checkWrite_s()
 * **************************************************************************************/
uint32_t Emoncms_uploader::handle_checkWrite_s(){
    trace(T_Emoncms,91);

    // Check the result of a write transaction.
    // Usually success (204) just note the lastSent and
    // return to buildPost.

    if(_request->responseHTTPcode() == 200){
        delete[] _statusMessage;
        _statusMessage = nullptr;
        String response = _request->responseText();
        if((!_encrypted && response.startsWith(F("ok"))) || (_encrypted && response.startsWith(_base64Sha))){
            _lastSent = _lastPost; 
            if(_encrypt && SdMedia::canWrite() && _lastSent - _lastSaved >= EMONCMS_POSITION_SAVE_S){
                emoncmsSavePosition(_lastSent, positionTarget());
                _lastSaved = _lastSent;
            }
            _state = write_s;
            trace(T_Emoncms,93);
            return 1;
        }
        Serial.println(response.substring(0, 80));
        String msg = String(F("Invalid response: ")) + response.substring(0, 80);
        delete[] _statusMessage;                // B136: as above: a server answering wrongly leaked one per try
        _statusMessage = charstar(msg.c_str());
    }
    
    // Deal with failure.

    else {
        trace(T_Emoncms,92);
        char msg[100];
        sprintf_P(msg, PSTR("Post failed %d"), _request->responseHTTPcode());
        delete[] _statusMessage;
        _statusMessage = charstar(msg);
        delete _request;
        _request = nullptr;
    }

    // Try it again in awhile;

    delay(10, write_s);
    return 1;
}

/*****************************************************************************************
 *          setRequestHeaders()
 * **************************************************************************************/
void Emoncms_uploader::setRequestHeaders(){
    trace(T_Emoncms,95);
    if(_encrypted){
        String auth(_userID);
        auth += ':' + bin2hex(_sha256, 32);
        _request->setReqHeader(F("Authorization"), auth.c_str());
    }
    else {
        String auth(F("Bearer "));
        auth += bin2hex(_cryptoKey, 16).c_str();
        _request->setReqHeader(F("Authorization"), auth.c_str());
    }
    trace(T_Emoncms,95);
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
bool Emoncms_uploader::configCB(JsonObject& config){
    
    trace(T_Emoncms,100);
    String apikey = jStr(config[F("apikey")]);
    if(apikey.length() == 0){
        log("%s, apikey not specified.", _id);
        return false;
    }
    bool hex = apikey.length() == 32;
    for(int i = 0; hex && i < 32; i++) hex = isxdigit((unsigned char)apikey[i]);
    if( ! hex){                                 // B136: hex2bin() reads 32 characters; a shorter key read past
        log("%s, apikey must be 32 hexadecimal characters.", _id);   // the string, and a non-hex one decoded to garbage
        return false;
    }
    const bool sameKey = apikey.equalsIgnoreCase(bin2hex(_cryptoKey, 16));
    hex2bin(_cryptoKey, apikey.c_str(), 16);
    delete[] _node;
    _node = charstar(jStr(config[F("node")]));
    if( ! _node){
        log("%s, node not specified.", _id);
        return false; 
    }
    delete[] _userID;
    _userID = nullptr;
    // Keep the position only for its own destination. Without a user ID the key tells the account;
    // adding a user ID to the same server, node and key must not send everything again.
    bool keep = sameKey && positionTarget() == _cursorTarget;
    _userID = charstar(jStr(config[F("userid")]));
    if(_userID && positionTarget() == _cursorTarget) keep = true;
    if(!_userID || strlen(_userID) == 0){
        _encrypt = false;
        _lastSaved = 0;
        delete[] _sha256;
        _sha256 = nullptr;
    }
    else {
        _encrypt = true;
        if( ! _sha256) _sha256 = new uint8_t[32];     // kept across new revisions (B66)
    }
    trace(T_Emoncms,101);
    Script* script = _outputs->first();
    int index = 0;
    while(script){
        long number = String(script->name()).toInt();
        if(number > 100){                       // B136: each frame pads with ",null" up to the input number,
            log("%s: output %s: input numbers go up to 100, stopping.", _id, script->name());   // so 100000 meant
            return false;                       // ~500 KB per 10-second frame: out of heap, a restart
        }
        if(number <= index){
            log("%s: output sequence error, stopping.", _id);
            return false;
        }
        else {
            index = String(script->name()).toInt();
        }
        script = script->next();
    }
    trace(T_Emoncms,102);
    discardRequest();
    _state = initialize_s;
    _readRetry.reset();
    _resume = _cursorFailures = 0;
    if(!keep) _lastSent = 0;
    checkpoint();                               // a user ID was added: the card has no position for it yet
    return true; 
}
