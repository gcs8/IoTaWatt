#ifndef IOTAWATT_HOST_TEST
#include "IotaWatt.h"
#endif
#include "PVoutput_uploader.h"
#include "civilTime.h"
#include <new>

/******************************************************************************************************
*    PVoutput server class, modeled after framework by Brendon Costa and updated to
*    use newer facilities in IoTaWatt.  Thanks to Brendon for pioneering work,
*    help sorting out the specifications, and configuration code.
******************************************************************************************************/

// null pointer until configured (or if deleted);

PVoutput_uploader *PVoutput = nullptr;

const char P_getstatus[] PROGMEM = "getstatus.jsp";
const char P_getsystem[] PROGMEM = "getsystem.jsp";
const char P_addbatchstatus[] PROGMEM = "addbatchstatus.jsp";

    // This is the worm hole that the scheduler uses to get into the class state machine.
    // It invokes the tick method of the class.
    // On return, it checks for no-schedule return and invokes the stop() method. 

uint32_t PVoutputTick(struct serviceBlock* serviceBlock) {
    trace(T_PVoutput,0);
    PVoutput_uploader *pvoutput = (PVoutput_uploader*)serviceBlock->serviceParm;
    if(pvoutput){
        trace(T_PVoutput,1);
        uint32_t reschedule = pvoutput->tick(serviceBlock);
        trace(T_PVoutput,2);
        if(reschedule){
           return reschedule; 
        } else {
            log("PVoutput: Stopped.");
            if(PVoutput == pvoutput){       // tick() returns 0 after an end() deleted the instance
                pvoutput->stop();
            }
        }
        trace(T_PVoutput,3);
    }
    return 0;
}

        // stop() - At the first opportunity, enter _state = stopped and idle.

void PVoutput_uploader::stop(){
    _stop = true;
    _restart = false;
}

        // restart() - At the first opportunity, restart the state sequence from the beginning (getSystemService)

void PVoutput_uploader::restart(){
    _unconfirmed = false;
    _dateRefused = false;
    if(_state == stopped){
        _restart = true;
    } else {
        _stop = false;
        _restart = false;
    }
}

        // end() - At the first opportunity, delete this instance of PVoutput_uploader

void PVoutput_uploader::end(){
    _end = true;
    if(!_started){
        delete this;
    }
}

        // Get the current status as a Json object.

void PVoutput_uploader::getStatusJson(JsonObject& status){
    status[F("id")] = _id;
    status[F("status")] = (_started && _state != stopped) ? "running" : "stopped";
    status[F("lastpost")] = local2UTC(_lastPostTime);
    if(_statusMessage) status[F("message")] = _statusMessage;
    else if(_unconfirmed) status[F("message")] = F("Upload unconfirmed, retrying");
}

//********************************************************************************************************************
//          
//                                 TTTTT   III    CCC   K   K   
//                                   T      I    C   C  K  K                   
//                                   T      I    C      K K                  
//                                   T      I    C   C  K  K                  
//                                   T     III    CCC   K   K
// 
//******************************************************************************************************************/
uint32_t PVoutput_uploader::tick(struct serviceBlock* serviceBlock){
    trace(T_PVoutput,0);
    if(_end) return handle_stopped_s();
    if(!timeValid || !Boot::ledger.uploads()){
        if(_stop && _state != stopped) return tickUploadStatus();  // stop branch only
        return 1000;
    }
            // stop/end are otherwise only checked in uploadStatus, which a service that can't reach
            // the server (bad key, no internet) never gets to. Route there from the start-up states.
    if((_stop || _end) && (_state == initialize || _state == getSystemService || _state == checkSystemService ||
                           _state == getStatus || _state == gotStatus)){
        _state = uploadStatus;
    }
    switch (_state) {
        case initialize:            {return handle_initialize_s();}
        case getSystemService:      {return tickGetSystemService();}
        case checkSystemService:    {return tickCheckSystemService();}
        case getStatus:             {return tickGetStatus();}
        case gotStatus:             {return tickGotStatus();}
        case uploadStatus:          {return tickUploadStatus();}
        case checkUploadStatus:     {return tickCheckUploadStatus();}

        case HTTPpost:              {return handle_HTTPpost_s();}
        case HTTPwait:              {return handle_HTTPwait_s();}
        case limitWait:             {return tickLimitWait();}
        case stopped:               {return handle_stopped_s();}
        default:
            log("%s: Unrecognize state, stopping", _id);
            return 0;
    }
}

uint32_t PVoutput_uploader::handle_stopped_s(){
    if(_end){
        delete_uploader(_id);
        delete this;
        return 0;
    }
    if(_restart){
        _restart = false;
        _stop = false;
        _state = getSystemService;
        return 1; 
    }
    if(_stop){
        return UTCtime() + 1;
    }
            // Started again. If it was stopped before it ever got the system and status (stop set at
            // boot, B64), set up first: the upload step needs the interval and the last post time.
    _state = _interval ? uploadStatus : (_started ? getSystemService : initialize);
    return 1;
    
}

uint32_t PVoutput_uploader::handle_initialize_s(){
    trace(T_PVoutput,10);
    if( ! History_log.isOpen()){
        return UTCtime() + 10;
    }
    _id = charstar(F("PVoutput"));
    log("%s: started", _id);
    _started = true;
    _state = getSystemService;
    return 1;
}

uint32_t PVoutput_uploader::tickGetSystemService(){
    trace(T_PVoutput,20);
    reqData.flush();                        // starting over: forget a batch still being built
    _reqEntries = 0;
    reqData.print(F("donations=1"));
    HTTPPost(FPSTR(P_getsystem), checkSystemService);
    return 1;
}

uint32_t PVoutput_uploader::tickCheckSystemService(){
    trace(T_PVoutput,25);
    switch (_HTTPresponse) {
        default:{
            log("%s: Unrecognized HTTP completion, getSystemService %.40s", _id, response->peek(40).c_str());
            delete[] _statusMessage;
            _statusMessage = charstar(F("getservice failed, HTTPcode: "), String(request->responseHTTPcode()).c_str());
            _state = getSystemService;
            return UTCtime() + 60;
        }
        case OK: {
            trace(T_PVoutput,30);
            _interval = response->parsel(0,15) * 60;
            if(_interval != 300 && _interval != 600 && _interval != 900){       // B110: 0 divided by zero
                log("%s: getsystem reply has no valid interval: %.40s", _id, response->peek(40).c_str());
                delete[] _statusMessage;
                _statusMessage = charstar(F("getsystem: unexpected reply"));
                delete response;
                response = nullptr;
                _interval = 0;                    // 0: getsystem hasn't succeeded (handle_stopped_s, B64)
                _state = getSystemService;
                return UTCtime() + 60;
            }
            if(response->parsel(2,0)){
                _donator = true;
            }
            if(!_unconfirmed && _donator) log("%s: System %s, interval %d, donator mode  ", _id, response->parseString(0,0).c_str(), _interval/60);
            else if(!_unconfirmed) log("%s: System %s, interval %d, freeload mode  ", _id, response->parseString(0,0).c_str(), _interval/60);
            delete response;
            response = nullptr;
            _state = getStatus;
            return 1;
        }
        case LOAD_IN_PROGRESS:
        case RATE_LIMIT:
        case HTTP_FAILURE: {
            delete[] _statusMessage;
            _statusMessage = charstar(F("getservice failed, HTTPcode: "), String(request->responseHTTPcode()).c_str());
            _state = getSystemService;
            return UTCtime() + 1;
        }
    }
}

uint32_t PVoutput_uploader::tickGetStatus(){
    trace(T_PVoutput,70);
    HTTPPost(FPSTR(P_getstatus), gotStatus);
    return 1;
}

// Match complete fields, not substrings. Batch rows may come back in any order.
static bool matchesStatus(const char*& rows, uint32_t at, bool batch = false){
    const auto date = Civil::fromDays(at / UNIX_DAY);
    char label[16];
    snprintf_P(label, sizeof label, PSTR("%04d%02d%02d,%02u:%02u,"), date.year, date.month, date.day,
               unsigned(at / 3600 % 24), unsigned(at / 60 % 60));
    auto trim = [](const char* p){ while(isspace((unsigned char)*p)) ++p; return p; };
    const char* row = rows;
    while(row){
        const char* p = trim(row);
        auto field = [&](const char* value, size_t n){
            if(strncmp(p, value, n)) return false;
            p = trim(p+n);
            if(*p != ',') return false;
            p = trim(p+1);
            return true;
        };
        if(field(label, 8) && field(label+9, 5)){
            if(!batch) return *p != 0;
            if(*p != '1' && *p != '0') return false;
            p = trim(p+1);
            if(*p && *p != ';') return false;
            if(row == rows) rows = *p ? p+1 : p; // ordered replies take one pass
            return true;
        }
        if(!batch) break;
        row = strchr(row, ';');
        if(row) ++row;
    }
    return false;
}

uint32_t PVoutput_uploader::tickGotStatus(){
    trace(T_PVoutput,75);
    switch (_HTTPresponse) {
        default: {
            delete[] _statusMessage;
            _statusMessage = charstar(F("getstatus failed: "), response->peek(40).c_str());
            log("%s: %s", _id, _statusMessage);
            _state = getSystemService;
            return UTCtime() + 3600;
        }
        case LOAD_IN_PROGRESS:
        case RATE_LIMIT:
        case HTTP_FAILURE: {
            delete[] _statusMessage;
            _statusMessage = charstar(F("getstatus failed, HTTPcode: "), String(request->responseHTTPcode()).c_str());
            _state = getStatus; 
            return UTCtime() + 2;
        }   
        case NO_STATUS: {
            trace(T_PVoutput,76);
            _lastPostTime = 0;
            break;
        }
        case OK: {
            trace(T_PVoutput,77); 
            _lastPostTime = response->parseDate(0,0) + response->parseTime(0,1);
            break;
        } 
    }

            // B134: a reply dated in the future (a server-side glitch, or a wrapped value) would set the
            // posting point ahead of now: the up-to-date check then returns until the clock caught up, so
            // nothing was posted for hours or years.

    const char* last = response->parsePointer(0, 0);
    if(_lastPostTime > localTime()){
        log("%s: status date %s is in the future, starting from now.", _id, datef(_lastPostTime).c_str());
        _lastPostTime = localTime();
        _lastPostTime -= _lastPostTime % _interval;
    } else if(_unconfirmed && _lastPostTime && !_reload && matchesStatus(last, _lastPostTime)){
        _lastPostTime += _interval;  // getstatus returns the start of the last interval already taken
    }

    trace(T_PVoutput,78);
    uint32_t lookback = localTime() - UNIX_DAY * (_donator ? PV_DONATOR_STATUS_DAYS : PV_DEFAULT_STATUS_DAYS);   // B119: was (x - y) ? 90 : 14
    lookback -= lookback % UNIX_DAY;
    if(_lastPostTime < lookback || _reload){
        _lastPostTime = lookback;
    }
    uint32_t first = UTC2Local(History_log.firstKey());
    if(first > _lastPostTime) _lastPostTime = first + (_interval - first % _interval) % _interval;
    if(_lastPostTime < _beginPosting){
        _lastPostTime = _beginPosting;
    }

    trace(T_PVoutput,78);
    if(!_unconfirmed && _reload) log("%s: Reload status beginning %s", _id, datef(_lastPostTime).c_str());
    else if(!_unconfirmed) log("%s: Start status beginning %s", _id, datef(_lastPostTime).c_str());
    
    trace(T_PVoutput,79);
    delete response;
    response = nullptr;
    reqData.flush();
    _reqEntries = 0;
    _lastReqTime = _lastPostTime;
    _noEnergyUntil = 0;
    _readRetry.reset();
    _state = uploadStatus;
    return 1;
    
}
        // uploadStatus()
        // We have the (local) [date/]time of the last post in _lastPostTime.
        // This gets tricky because the datalog is in UTC and we are posting in local time.
        // Another wrinkle is that we use the power of the interval after the timestamp rather than before
        // as in other services, so the posting will be delayed by interval. Another way to say that is
        // we subtract interval to get the timestamp of each status.
        // Report maximum statuses unless current where we revert to single writes.

uint32_t PVoutput_uploader::postBatch(){
    delete oldRecord;
    oldRecord = nullptr;
    delete newRecord;
    newRecord = nullptr;
    if(_reqEntries){
        _sentEntries = _reqEntries;
        HTTPPost(FPSTR(P_addbatchstatus), checkUploadStatus);
        _reqEntries = 0;
    }
    return 1;
}

uint32_t PVoutput_uploader::readFailed(){
    if(uint32_t wait = _readRetry.delaySeconds(_lastReqTime)) return UTCtime() + wait;
    if(!_readRetry.canSkip(History_log, UTCtime())) return postBatch();
    _readRetry.skip(_id, _lastReqTime);
    _lastReqTime += _interval;
    if(!_reqEntries) _lastPostTime = _lastReqTime;
    return postBatch();
}

uint32_t PVoutput_uploader::tickUploadStatus(){
    trace(T_PVoutput,80);

            // This is the basic heartbeat of the service,
            // and also a clean place to stop it,
            // so check for a stop, restart, or end request.

    if(_stop || _end){
        trace(T_PVoutput,81);
        delete oldRecord;
        oldRecord = nullptr;
        delete newRecord;
        newRecord = nullptr;
        delete request;
        request = nullptr;
        delete response;
        response = nullptr;
        _state = stopped;
        return 1;
    }

    if(_restart){
        trace(T_PVoutput,82);
        _restart = false;
        _state = getSystemService;
        return 1;
    }
    
    if(_readRetry.retryAt > UTCtime()) return _readRetry.retryAt;

    // PVOutput has one slot per wall time. In autumn local2UTC selects
    // the later occurrence: wait for that sample and include both hours
    // in the day's energy. In spring advance to the next real boundary.
    uint32_t start = local2UTC(_lastReqTime);
    uint32_t end = local2UTC(_lastReqTime + _interval);
    if(end <= start) end = start + _interval;
    const bool waiting = end <= start || end > History_log.lastKey() || end > UTCtime();

            // Write buffer if not empty and any one of the following is true:
            // Maximum enries per write
            // reqData larger than PV_REQDATA_LIMIT
            // Last entry is current
            // Last entry is last entry for a day
            
    if(_reqEntries &&
      (_lastReqTime == _noEnergyUntil ||    // the refused rows end here
       _reqEntries >= (_donator ? PV_DONATOR_STATUS_LIMIT : PV_DEFAULT_STATUS_LIMIT) ||
      (reqData.available() >= PV_REQDATA_LIMIT) ||
      waiting ||
      _lastReqTime / UNIX_DAY != _lastPostTime / UNIX_DAY)){
        return postBatch();
    }

            // If up-to-date, just return.

    if(waiting){
        trace(T_PVoutput,85);
        delete oldRecord;
        oldRecord = nullptr;
        delete newRecord;
        newRecord = nullptr;
        delete request;
        request = nullptr;
        delete response;
        response = nullptr;
        delete _POSTrequest;
        reqData.flush();
        _POSTrequest = nullptr;
        return UTCtime() + 1;
    }

    // A resume date or a skipped read can itself land in the spring gap.
    if(UTC2Local(start) != _lastReqTime){
        _lastReqTime += _interval;
        return 1;
    }

            // Insure base energy values for the current day are set.

    uint32_t dayStart = _lastReqTime - _lastReqTime % UNIX_DAY;
    if(_baseTime != dayStart){
        trace(T_PVoutput,83);
        if( ! oldRecord){
            oldRecord = new IotaLogRecord;
        }
        const uint32_t midnight = local2UTC(dayStart);
        // The first retained day may start after midnight.
        oldRecord->UNIXtime = MAX(midnight, History_log.firstKey());
        if(History_log.readKey(oldRecord)){
            oldRecord->UNIXtime = 0;
            if(uint32_t wait = _readRetry.delaySeconds(dayStart)) return UTCtime() + wait;
            if(!_readRetry.canSkip(History_log, UTCtime())) return postBatch();
            // Only the daily energy needs midnight. Retry this interval without it.
            log("%s: midnight unreadable, omitting energy for %u", _id, dayStart);
            _baseGeneration = _baseConsumption = NAN;
            _baseTime = dayStart;
            return 1;
        }
        // Ask integrators for midnight itself. One that starts later has no
        // total for it, so its part of a day never passes for the whole day.
        oldRecord->UNIXtime = midnight;
        bool validBase = true;
        Script* script = _outputs->first();
        while(script){
            if(strcmp_P(script->name(), PSTR("generation")) == 0){
                _baseGeneration = script->totalWh(oldRecord);
                if(!isfinite(_baseGeneration)) validBase = false;
            }
            else if(strcmp_P(script->name(), PSTR("consumption")) == 0){
                _baseConsumption = script->totalWh(oldRecord);
                if(!isfinite(_baseConsumption)) validBase = false;
            }
            script = script->next();
        }
        // A transient integration read must not blank the whole day. Bound
        // retries like History above; catch-up also invalidates a missing base.
        if(!validBase){
            if(uint32_t wait = _readRetry.delaySeconds(dayStart)) return UTCtime() + wait;
        }
        _baseTime = dayStart;
    }

            // Get the bracketing history log records (careful to convert to UTC)

    if( ! oldRecord){
        oldRecord = new IotaLogRecord;
    }
    if( ! newRecord) {
        newRecord = new IotaLogRecord;
    }
    uint32_t first = History_log.firstKey();
    start = MAX(start, first);
    if(oldRecord->UNIXtime != start){
        trace(T_PVoutput,86);
        if(newRecord->UNIXtime == start){
            IotaLogRecord* temp = oldRecord;
            oldRecord = newRecord;
            newRecord = temp;
        } else {
            oldRecord->UNIXtime = start;
            if(History_log.readKey(oldRecord)){
                oldRecord->UNIXtime = 0; // a failed lookup is not a cache hit on retry
                return readFailed();
            }
        }
    }
    newRecord->UNIXtime = MAX(end, first);
    if(History_log.readKey(newRecord)){
        newRecord->UNIXtime = 0;
        return readFailed();
    }
    _readRetry.success(_id, _lastReqTime);

            // See if there was any measurement during this interval
            // Skip ahead if not.

    trace(T_PVoutput,87);
    double elapsedHours = newRecord->logHours - oldRecord->logHours;
    if(elapsedHours <= 0 || !isfinite(elapsedHours)){
        _lastReqTime = UTC2Local(end);
        if(_reqEntries == 0){
            _lastPostTime = _lastReqTime;
        }
        return 1;
    }

            // Got all the ingredients,
            // prep reqData for new status.

    trace(T_PVoutput,87);
    // send() consumes reqData. Keep the actual labels across gaps and clock changes.
    _postEnd = end;
    _sentMinutes[_reqEntries] = (_lastReqTime - _lastPostTime) / 60;
    if(_reqEntries++ == 0){
        reqData.print(F("data="));
    } else {
        reqData.print(';');
    }
    {
        char dFmt[10], tFmt[6];
        strcpy_P(dFmt, PSTR("YYYYMMDD"));
        strcpy_P(tFmt, PSTR("hh:mm"));
        reqData.printf_P(PSTR("%s,%s"), datef(_lastReqTime, dFmt).c_str(), datef(_lastReqTime, tFmt).c_str());
    }

            // run the scripts to collect the data.

    double powerGeneration(-1);
    double powerConsumption(-1);
    double voltage(-1);
    double energyConsumption(-1);
    double energyGeneration(-1);
    double extended[6];
    int    extendedPrecision[6];
    int    lastExtended(-1); 
    bool   haveExtended[6]{false,false,false,false,false,false};

    Script* script = _outputs->first();
    trace(T_PVoutput,88);
    while(script){
        if(strcmp_P(script->name(), PSTR("generation")) == 0){
            energyGeneration = script->totalWh(newRecord) - _baseGeneration;
            powerGeneration = script->run(oldRecord, newRecord, Watts);
        }
        else if(strcmp_P(script->name(), PSTR("consumption")) == 0){
            energyConsumption = script->totalWh(newRecord) - _baseConsumption;
            powerConsumption = script->run(oldRecord, newRecord, Watts);  
        }
        else if(strcmp_P(script->name(), PSTR("voltage")) == 0){
            voltage = script->run(oldRecord, newRecord, Volts);    
        }
        else if(strncmp_P(script->name(), PSTR("extended_"), 9) == 0){
            long ndx = strtol(script->name()+9,nullptr,10) - 1;
            if(ndx >= 0 && ndx <=5){
                if(ndx > lastExtended){
                    lastExtended = ndx;
                }
                haveExtended[ndx] = true;
                extended[ndx] = script->run(oldRecord, newRecord);
                extendedPrecision[ndx] = script->precision();
            }
        }
        script = script->next();
    }

            // Add the collected data to the status

    trace(T_PVoutput,88);
    auto addPower = [this](double energy, double power){
        if(!isfinite(power) || power < 0) reqData.print(F(",,"));
        else if(_lastReqTime < _noEnergyUntil || !isfinite(energy) || energy < 0) reqData.printf_P(PSTR(",,%.0f"), power);
        else reqData.printf_P(PSTR(",%.0f,%.0f"), energy, power);
    };
    addPower(energyGeneration, powerGeneration);
    addPower(energyConsumption, powerConsumption);
    if(isfinite(voltage) && voltage >= 0){
        reqData.printf_P(PSTR(",,%.1f"), voltage);
    } else {
        reqData.print(F(",,"));
    }
    if(_donator && lastExtended >= 0){
        for(int ndx=0; ndx<=lastExtended; ndx++){
            reqData.print(',');
            if(haveExtended[ndx] && isfinite(extended[ndx])){
                reqData.printf_P(PSTR("%.*f"), extendedPrecision[ndx], extended[ndx]);
            }
        }
    }

            // Increment interval and do it again.

    trace(T_PVoutput,89);
    _lastReqTime = UTC2Local(end);
    return 1;
}

uint32_t PVoutput_uploader::tickCheckUploadStatus(){
    trace(T_PVoutput,90);
    switch (_HTTPresponse) {
        default:{
            // PVOutput takes no energy below an earlier value of the day, and one such
            // row spoils the batch. Send the same rows once more with the power only.
            if(request->responseHTTPcode() == 400 && _HTTPresponse == UNRECOGNIZED && _lastReqTime > _noEnergyUntil){
                // Not if the scripts or integrators changed meanwhile: build the rows from those.
                _noEnergyUntil = _baseTime ? _lastReqTime : 0;
                _lastReqTime = _lastPostTime;
                reqData.flush();
                _reqEntries = 0;
                _state = uploadStatus;
                return UTCtime() + 15;
            }
            delete[] _statusMessage;
            _statusMessage = charstar(F("Unrecognized HTTP completion, upload "), response->peek(80).c_str());
            log("%s: %s", _id, _statusMessage);
            _state = getSystemService;
            return UTCtime() + 1800;
        }

        case DATE_TOO_OLD:
        case DATE_IN_FUTURE:
            if(!_dateRefused) log("%s: upload date refused at %s", _id, datef(_lastPostTime).c_str());
            _dateRefused = true;
            break;
        case OK: {
            const char* rows = response->parsePointer(0, 0);
            for(int i = 0; i < _sentEntries; ++i){
                uint32_t at = _lastPostTime + _sentMinutes[i] * 60;
                if(matchesStatus(rows, at, true)) continue;
                // Retry once, then recheck the interval and server cursor without using up the shared quota.
                const bool again = _unconfirmed && i == 0;
                if(!_unconfirmed) log("%s: upload unconfirmed at %s, retrying", _id, datef(at).c_str());
                _statusMessage = charstar(F("Upload unconfirmed, retrying"));
                _unconfirmed = true;
                _lastReqTime = _lastPostTime = at;
                _state = again ? getSystemService : uploadStatus;
                return UTCtime() + (again ? 1800 : 15);
            }
            if(_unconfirmed) log("%s: upload resumed", _id);
            _unconfirmed = false;
            _dateRefused = false;
            break;
        }
        case LOAD_IN_PROGRESS: 
            delete[] _statusMessage;
            _statusMessage = charstar(F("Load in progress?"));
            _lastReqTime = _lastPostTime;       // B128: the batch wasn't taken: build it again from the last
            reqData.flush();                    // confirmed point, or its records are skipped for good
            _reqEntries = 0;
            _state = uploadStatus;
            return UTCtime() + 15;

        case RATE_LIMIT:  
        case HTTP_FAILURE:   
            trace(T_PVoutput,92);
            if(request->responseHTTPcode() == _errorCode){
                if(++_errorCount == 10){
                    log("%s: %s", _id, _statusMessage);
                }
            }
            else {
                _errorCode = request->responseHTTPcode();
                delete[] _statusMessage;
                _statusMessage = charstar(F("HTTP completion, upload "), String(_errorCode).c_str());
                _errorCount = 0;
            }
            _lastReqTime = _lastPostTime;       // B128: as above: the batch is resent, not skipped
            reqData.flush();
            _reqEntries = 0;
            _state = uploadStatus;
            return UTCtime() + 15;

    }
    trace(T_PVoutput,91);
    _lastPostTime = _lastReqTime;
    _state = uploadStatus;
    return 1;
}

//********************************************************************************************************************
//
//                      H   H   TTTTT   TTTTT   PPPP
//                      H   H     T       T     P   P
//                      HHHHH     T       T     PPPP
//                      H   H     T       T     P
//                      H   H     T       T     P

//*********************************************************************************************************************

const char reqHeaderApikey[] PROGMEM = "X-Pvoutput-Apikey";
const char reqHeaderRate[] PROGMEM = "X-Rate-Limit";
const char reqHeaderSystemId[] PROGMEM = "X-Pvoutput-SystemId";
const char respHeaderRemaining[] PROGMEM = "X-Rate-Limit-Remaining";
const char respHeaderLimit[] PROGMEM = "X-Rate-Limit-Limit";
const char respHeaderReset[] PROGMEM = "X-Rate-Limit-Reset";
const char reqHeaderContentType[] PROGMEM = "Content-type";

//void PVoutput_uploader::HTTPPost(const __FlashStringHelper *URI, states completionState, const __FlashStringHelper *contentType){
    
void PVoutput_uploader::HTTPPost(const __FlashStringHelper *URI, states completionState, const char* contentType){
    trace(T_PVoutput,100);
    delete _POSTrequest;
    _POSTrequest = new POSTrequest;
    _POSTrequest->URI = charstar(URI);
    if(contentType){
        _POSTrequest->contentType = charstar(contentType);
    } else {
        _POSTrequest->contentType = charstar(F("application/x-www-form-urlencoded"));
    }
    _POSTrequest->completionState = completionState;
    _state = HTTPpost;
}

uint32_t PVoutput_uploader::handle_HTTPpost_s(){
    trace(T_PVoutput,110);
    if(_POSTrequest->completionState == checkUploadStatus && _postEnd > UTCtime()){
        // A clock correction can leave only a prefix due. Rebuild it before
        // sending, or let uploadStatus process a stop or reload first.
        reqData.flush();
        delete _POSTrequest;
        _POSTrequest = nullptr;
        _lastReqTime = _lastPostTime;
        _state = uploadStatus;
        return 1;
    }
    if(!WiFi.isConnected()) return UTCtime() + 1;

    _HTTPtoken = HTTPreserve(T_influx);
    if( ! _HTTPtoken){
        return 15;
    }
    _HTTPstart = millis();

    if( ! request){
        request = new asyncHTTPrequest;
    }
    request->setTimeout(3);
    request->setDebug(false);
    {
        String URL;
        if(HTTPSproxy){
            URL = HTTPSproxy;
        }
        else {
            URL = F("HTTP://pvoutput.org");
        }
        URL += F("/service/r2/");
        URL += _POSTrequest->URI;

        char postBuf[5];
        strcpy_P(postBuf, PSTR("POST"));
        if( ! request->open(postBuf, URL.c_str())){
            releaseHTTP();
            return UTCtime() + 10;
        }
    }
    if(HTTPSproxy){
        request->setReqHeader(F("X-proxypass"), F("HTTPS://pvoutput.org"));
    }
    request->setReqHeader(FPSTR(reqHeaderApikey), _apiKey);
    request->setReqHeader(FPSTR(reqHeaderSystemId), _systemID);
    request->setReqHeader(FPSTR(reqHeaderRate), F("1"));
    if(_POSTrequest->contentType){
        request->setReqHeader(FPSTR(reqHeaderContentType), _POSTrequest->contentType);
    }
    bool sent = reqData.available() ? request->send(&reqData, reqData.available()) : request->send();
    if( ! sent){
        // P0-6: the result was ignored and the wait went on holding the only HTTP token. Fail it like a
        // lost connection: the completion state rebuilds and resends (send() consumed reqData).
        request->abort();
        releaseHTTP();
        _HTTPresponse = HTTP_FAILURE;
        _state = _POSTrequest->completionState;
        delete _POSTrequest;
        _POSTrequest = nullptr;
        return UTCtime() + 10;
    }
    _state = HTTPwait;
    return 1;
}

uint32_t PVoutput_uploader::handle_HTTPwait_s(){
    trace(T_PVoutput,120);
    if(request->readyState() != 4){
        if(millis() - _HTTPstart < HTTP_REQUEST_DEADLINE_MS){
            return 10;                      // P0-6: was 1, a busy poll for the whole transaction
        }
        // P0-6 (F-H9): as Uploader::handle_HTTPwait_s. abort() finishes it with a negative code, which
        // is HTTP_FAILURE below: token released, retried later.
        trace(T_PVoutput,125);
        log("%s: no HTTP reply in %lu s, abandoned", _id, HTTP_REQUEST_DEADLINE_MS / 1000);
        request->abort();
    }
    releaseHTTP();
    _state = _POSTrequest->completionState;
    delete _POSTrequest;
    _POSTrequest = nullptr;
    trace(T_PVoutput,121);

            // Get the flow control headers from PVoutput

    trace(T_PVoutput,120);
    if(request->respHeaderExists(FPSTR(respHeaderLimit))){
        _rateLimitLimit = strtol(request->respHeaderValue(FPSTR(respHeaderLimit)),nullptr,10);
    }
    if(request->respHeaderExists(FPSTR(respHeaderRemaining))){
        _rateLimitRemaining = strtol(request->respHeaderValue(FPSTR(respHeaderRemaining)),nullptr,10);
    }
    if(request->respHeaderExists(FPSTR(respHeaderReset))){
        _rateLimitReset = strtoul(request->respHeaderValue(FPSTR(respHeaderReset)),nullptr,10);
    }
    trace(T_PVoutput,122);

            // If communication failure,
            // Set completion 

    trace(T_PVoutput,120);
    if(request->responseHTTPcode() < 0){
        _HTTPresponse = HTTP_FAILURE;
        return UTCtime() + 3;
    }
    _errorCode = 0;
    _errorCount = 0;
    delete[] _statusMessage;
    _statusMessage = nullptr;
    trace(T_PVoutput,122);

            // Capture response.

    trace(T_PVoutput,121);
    delete response;
    response = new PVresponse(request); 
    trace(T_PVoutput,122);
    if( ! response->ok()){
        // P0-6: no heap to copy the reply. It was a throwing new[]: the core's OOM panic and a reset.
        delete response;
        response = nullptr;
        _HTTPresponse = HTTP_FAILURE;
        return UTCtime() + 3;
    }

            // Interpret response code.

    if(request->responseHTTPcode() == 200){
        trace(T_PVoutput,122);
        _HTTPresponse = OK;
        return 1;
    }
    
    if(request->responseHTTPcode() == 403 && response->contains(F("Exceeded")) && response->contains(F("requests per hour"))){
        char tFmt[6];
        strcpy_P(tFmt, PSTR("hh:mm"));
        _statusMessage = charstar(F("Transaction Rate-Limit exceeded.  Resume at "), datef(UTC2Local(_rateLimitReset), tFmt).c_str());
        log("%s: %s", _id, _statusMessage);
        trace(T_PVoutput,123);
        _HTTPresponse = RATE_LIMIT;
        _resumeState = _state;
        _state = limitWait;        
        return 1;
    }

    if(request->responseHTTPcode() == 400){
        trace(T_PVoutput,124);
        if(response->contains(F("Load in progress"))){
            _HTTPresponse = LOAD_IN_PROGRESS;
            return UTCtime() + 30;
        }
        if(response->contains(F("Date is in the future"))){
            _HTTPresponse = DATE_IN_FUTURE;
            return 1;
        }
        if(response->contains(F("Date is older than"))){
            _HTTPresponse = DATE_TOO_OLD;
            return 1;
        }
        if(response->contains(F("Moon "))){
            _HTTPresponse = MOON_POWERED;
            return 1;
        }
        if(response->contains(F("No status"))){
            _HTTPresponse = NO_STATUS;
            return 1;
        }
    }

                // Unrecognized response.

    Serial.printf_P(PSTR("%.40s\r\n"), response->parsePointer(0, 0));
    _HTTPresponse = UNRECOGNIZED;
    return 1;
}

uint32_t PVoutput_uploader::tickLimitWait(){
    if(_stop || _end){
        delete[] _statusMessage;
        _statusMessage = nullptr;
        _state = uploadStatus;
        return 1;
    }
    if(UTCtime() > _rateLimitReset){
        trace(T_PVoutput,131);
        delete[] _statusMessage;
        _statusMessage = nullptr;
        _state = _resumeState;
        return 1;
    }
    trace(T_PVoutput,130);

                // Wait a second.

    return 1000;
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
bool PVoutput_uploader::config(const char* configObj){
    JsonDocument Json;
    DeserializationError parseError = deserializeJson(Json, configObj);
    JsonObject config = Json.as<JsonObject>();
    if(parseError || config.isNull()){
        log("%s: Json parse failed.", _id);
        return false; 
    }
    trace(T_PVoutput,200);
    if(config[F("type")].as<String>() != F("pvoutput")){
        return false;
    }
    // Without both, a request would pass NULL to strlen(). Remove the service,
    // as if it weren't configured, and keep what a running one still uses.
    if( ! *jStr(config[F("apikey")]).c_str() || ! *jStr(config[F("systemid")]).c_str()){
        log("PVoutput: API key or system ID missing, not used.");
        end();                              // may delete this
        return false;
    }
    _end = false;                           // configured again before a pending end() took effect
    trace(T_PVoutput,201);
    if(_revision == jInt<int32_t>(config[F("revision")]) && _integrationsGeneration == integrationsGeneration){
        return true;                        // B124: also rebuilt when the integration list changed
    }
    _revision = jInt<int32_t>(config[F("revision")]);
    invalidateBase();                       // the midnight totals belong to the old scripts,
    _noEnergyUntil = 0;                     // and so does a refused energy
    _integrationsGeneration = integrationsGeneration;
    _reload = jBool(config[F("reload")]);
    if(_started){                           // forget the batch or query of the old settings, ask this system again
        releaseHTTP();
        delete request; request = nullptr;
        delete response; response = nullptr;
        delete _POSTrequest; _POSTrequest = nullptr;
        _donator = _unconfirmed = _dateRefused = false;
        if(_state != initialize) _state = getSystemService;
    }
    _stop = jBool(config[F("stop")]);
    trace(T_PVoutput,202);
    _beginPosting = jInt<uint32_t>(config[F("begdate")]);
    delete[] _apiKey;
    _apiKey = charstar(jStr(config[F("apikey")]));
    delete[] _systemID;
    _systemID = charstar(jStr(config[F("systemid")]));
    trace(T_PVoutput,203);
    delete _outputs;
    JsonVariant var = config[F("outputs")];
    if( ! var.isNull()){
        trace(T_PVoutput,204);
        _outputs = new ScriptSet(var.as<JsonArray>());
    }
    else {
        _outputs = new ScriptSet();         // never leave the deleted pointer in place
    }
    trace(T_PVoutput,205);
    if( ! _started) {
        trace(T_PVoutput,206);
        serviceBlock *sb = NewService(PVoutputTick, T_PVoutput);
        sb->serviceParm = (void *)this;
        _started = true;
    }
    trace(T_PVoutput,207);
    return true; 
}

//******************************************************************************************************************
//
//              PPPP    V   V   RRRR    EEEEE    SSS    PPPP     OOO    N   N    SSS    EEEEE
//              P   P   V   V   R   R   E       S       P   P   O   O   NN  N   S       E
//              PPPP    V   V   RRRR    EEEE     SSS    PPPP    O   O   N N N    SSS    EEEE
//              P        V V    R  R    E           S   P       O   O   N  NN       S   E
//              P         V     R   R   EEEEE    SSS    P        OOO    N   N    SSS    EEEEE
//
//******************************************************************************************************************

PVresponse::PVresponse(asyncHTTPrequest* request){
    size_t length = request->available();
    _response = new (std::nothrow) char[length + 1];   // P0-6: up to the transport's limit (4 KiB)
    if( ! _response) return;
    _response[length] = 0;
    if(request->responseRead((uint8_t*)_response, length) != length || memchr(_response, 0, length)) _response[0] = 0;
}

PVresponse::~PVresponse(){
    delete[] _response;
}

size_t  PVresponse::sections(){
    char* pointer = _response;
    if(*pointer == 0) return 0;
    size_t section = 0;
    while(*pointer){
        if(*(pointer++) == ';') section++;
    }
    return section + 1;
}

size_t PVresponse::items(int section){
    char* pointer = parsePointer(section, 0);
    if( ! pointer || *pointer == 0) return 0;
    size_t item = 0;
    while(*pointer){
        if(*(pointer) == ';') break;
        if(*(pointer++) == ',') item++;
    }
    return item + 1;
}

char* PVresponse::parsePointer(int section, int item){
    char* pointer = _response;
    while(section){
        if( ! *pointer) return nullptr;
        if(*(pointer++) == ';') section--;
    }
    while(item){
        if( ! *pointer) return nullptr;
        if(*(pointer++) == ',') item--;
    }
    return pointer;
}

int32_t     PVresponse::parsel(int section, int item){
    char* pointer = parsePointer(section, item);
    if( ! pointer) return 0;
    return strtol(pointer, nullptr, 10);
}

uint32_t    PVresponse::parseul(int section, int item){
    char* pointer = parsePointer(section, item);
    if( ! pointer) return 0;
    return strtoul(pointer, nullptr, 10);
}

String      PVresponse::parseString(int section, int item){
    char* pointer = parsePointer(section, item);
    String str;
    if( ! pointer) return str;            // B110: no such item (a short or garbled reply)
    while(*pointer && *pointer != ',' && *pointer != ';'){
        str += *(pointer++);
    }
    return str;
}

uint32_t    PVresponse::parseDate(int section, int item){
    char* pointer = parsePointer(section, item);
    return YYYYMMDD2Unixtime(parseString(section, item).c_str());
}

uint32_t    PVresponse::parseTime(int section, int item){
    char fmt[8];
    strcpy_P(fmt, PSTR("%2d:%2d"));
    return HHMMSS2daytime(parseString(section, item).c_str(), fmt);
}

String  PVresponse::peek(int length, int offset){
    int len = strlen(_response);
    if(offset >= len) return String();
    if((length + offset) > len){
        length = len - offset;
    }
    char* str = new char[length+1];
    memcpy(str, _response+offset, length);
    str[length] = 0;
    String result(str);
    delete[] str;                         // B110: leaked on every unrecognised reply
    return result;
}

size_t  PVresponse::length(){
    return strlen(_response);
}

bool    PVresponse::contains(const char* string){
    return strstr(_response, string);
}

bool    PVresponse::contains(const __FlashStringHelper *str){
    return strstr_P(_response, (PGM_P)str);
}
