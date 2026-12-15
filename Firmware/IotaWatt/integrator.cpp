#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"          // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "sdDelete.h"
 
    // The integrator Service is created at startup to synchronize the 
    // integration log with the datalog, including [re]creating.
    // When the log catches up to the datalog, the datalog Service
    // takes over with direct calls to create new entries at the
    // same time as datalog records, eliminating race conditions. 

const char intDirectory_P[] PROGMEM = IOTA_INTEGRATIONS_DIR;

uint32_t integrator_dispatch(struct serviceBlock* serviceBlock) {
    trace(T_integrator,0);
    integrator *_this = (integrator *)serviceBlock->serviceParm;
    trace(T_integrator,1);
    uint32_t reschedule = _this->dispatch(serviceBlock);
    trace(T_integrator,1);
    if(reschedule){
        return reschedule;
    } 
    trace(T_integrator,0);
    return 0;
}

uint32_t integrator::dispatch(struct serviceBlock *serviceBlock)
{
    trace(T_integrator,2,_state);
    // Never open or advance an integration on a pre-anchor scheduler tick.
    if(!timeValid && _state != end_s) return 1000;
    switch (_state) {
        case initialize_s:
            serviceBlock->priority = priorityLow;
            return handle_initialize_s();
        case integrate_s:
            return handle_integrate_s();
        case end_s:
            return handle_end_s();
    }
    trace(T_integrator,3,_state);
    log("%s: Unrecognized state, stopping;",_id);
    return 0;
}

integrator::~integrator(){
    bool closed = !_log || _log->closeForRotation();
    String filepath(FPSTR(intDirectory_P)); // includes trailing slash
    filepath += _name;
    filepath += ".log";
    if(closed && sdRemove(filepath)) log("%s: Integration log %s deleted.", _id, _name);
    delete _log;
    delete[] _name;
    delete _oldRec;
    delete _newRec;
};

uint32_t integrator::handle_initialize_s(){
    trace(T_integrator,10);

    if(!Current_log.isOpen() || !Current_log.lastKey()){
        return UTCtime() + 5;
    }

    bool firstTry = !_starting;
    _starting = true;
    if(firstTry) log("%s: Started", _id);

    // Insure /iotawatt/integrations exists.

    if( ! SD.exists(FPSTR(intDirectory_P))){
        if(!SD.mkdir(FPSTR(intDirectory_P))){
            if(firstTry) log("%s: could not create integration directory.", _id);
            return UTCtime() + 5;
        } 
    }

    // Open the integration log

    trace(T_integrator,10);
    String filepath(FPSTR(intDirectory_P));
    filepath += '/';
    filepath += _name;
    filepath += ".log";
    if(!_log) _log = new IotaLog(sizeof(intRecord), 5, 366, 32);
    trace(T_integrator,10);
    if(_log->begin(filepath.c_str())){
        if(firstTry) log("%s: Couldn't open integration file %s.", _id, filepath.c_str());
        delete _log;
        _log = nullptr;
        return UTCtime() + 5;
    }
    trace(T_integrator,10);

    intRecord start;
    start.UNIXtime = _log->lastKey();
    if(start.UNIXtime){
        // An unreadable tail must not reset cumulative totals. After the
        // retry window, walk back to a readable baseline, one slot per tick.
        if(_baseline < 0) _baseline = _log->lastSerial();
        if(_log->readSerial((IotaLogRecord*)&start, _baseline) ||
           !isfinite(start.sumNegative) || !isfinite(start.sumNet)){
            if(uint32_t wait = _readRetry.delaySeconds(_log->lastKey())) return UTCtime() + wait;
            // Probe the oldest readable key, not the failed tail or its sector.
            intRecord probe;
            probe.UNIXtime = _log->firstKey();
            if(!_log->isOpen() || _log->readKey((IotaLogRecord*)&probe)) return UTCtime() + 32;
            if(probe.serial < _baseline){
                if(!_gap) log("%s: unreadable integration tail at %u", _id, _log->lastKey());
                _gap = true;
                --_baseline;
                return 10;
            }
            _baseline = -1; // no safe baseline: retry later, never invent a total
            _readRetry.reset();
            return UTCtime() + 60;
        }
        start.UNIXtime = _log->lastKey();
        _readRetry.reset();
        log("%s: Last log entry %s", _id, localDateString(start.UNIXtime).c_str());
    }
    else {
        uint32_t first = Current_log.firstKey();
        uint32_t last = Current_log.lastKey();
        start.UNIXtime = last - first > 86400 ? last - 86400 : first;
        log("%s: New log starting %s", _id, localDateString(start.UNIXtime).c_str());
    }
    _intRec = start;
    _state = integrate_s;
    return 1;
}

uint32_t integrator::handle_integrate_s(){
    
    // While data is available

    while(Current_log.lastKey() >= _intRec.UNIXtime + _interval){

        if(!_oldRec){
            _oldRec = new IotaLogRecord;
            _newRec = new IotaLogRecord;
        }
        if(!_newRec->UNIXtime){
            uint32_t key = _intRec.UNIXtime + (_skipStart ? _interval : 0);
            key = MAX(key, Current_log.firstKey());
            _newRec->UNIXtime = key;
            if(Current_log.readKey(_newRec)){
                _newRec->UNIXtime = 0;
                return readFailed(key);
            }
            _skipStart = false;
        }

        if(_newRec->UNIXtime < _intRec.UNIXtime + _interval){
            // Keep the last good serial until readNext actually succeeds.
            _oldRec->serial = _newRec->serial;
            if(Current_log.readNext(_oldRec)) return readFailed(_intRec.UNIXtime + _interval);
            IotaLogRecord *swapRec = _oldRec;
            _oldRec = _newRec;
            _newRec = swapRec;
        }

        _readRetry.success(_id, _newRec->UNIXtime);
        if(!append(_oldRec, _newRec)) return UTCtime() + 5;

        if(int32_t((micros() + 2500u) - bingoTime) >= 0){
            return 10;
        }
    }
    
    delete _oldRec;
    _oldRec = nullptr;
    delete _newRec;
    _newRec = nullptr;
    _synchronized = true;
    return 0;
}

uint32_t integrator::readFailed(uint32_t key){
    if(uint32_t wait = _readRetry.delaySeconds(key)) return UTCtime() + wait;
    bool local = _readRetry.canSkip(Current_log, UTCtime());
    if(local){
        _readRetry.skip(_id, key);
        if(!append(nullptr, nullptr)) return UTCtime() + 5;
        _skipStart = key == _intRec.UNIXtime; // don't use a failed end as the next baseline
    }
    delete _oldRec;
    delete _newRec;
    _oldRec = _newRec = nullptr;
    return local ? 1 : _readRetry.retryAt;
}

// The cursor and sums are one transaction. Carry the previous totals
// through gaps, counting the delta only at the next actual sample.
bool integrator::append(IotaLogRecord* oldRecord, IotaLogRecord* newRecord){
    intRecord next = _intRec;
    next.UNIXtime += _interval;
    if(oldRecord && oldRecord->UNIXtime && newRecord->UNIXtime == next.UNIXtime){
        double hours = newRecord->logHours - oldRecord->logHours;
        // Equal hours are normal during datalog catch-up: carry the sums silently.
        double value = 0;
        if(hours != 0) value = isfinite(hours) && hours > 0 ? _script->run(oldRecord, newRecord, Wh) : NAN;
        if(value >= 0) next.sumPositive += value;
        else next.sumNegative += value;
        next.sumNet += value;
        if(!isfinite(next.sumPositive) || !isfinite(next.sumNegative) || !isfinite(next.sumNet)){
            if(!_gap) log("%s: invalid integration interval at %u, skipping gap", _id, next.UNIXtime);
            _gap = true;
            next = _intRec;
            next.UNIXtime += _interval;
        }
        else _gap = false;
    }
    if(_log->write((IotaLogRecord*)&next)) return false;
    _intRec = next;
    return true;
}

// The catch-up service has exited by the time dataLog takes over. Restart
// it on a failed live write, before accepting any more direct updates.
void integrator::newLogEntry(IotaLogRecord* oldRecord, IotaLogRecord* newRecord){
    if(!_synchronized) return;
    if(newRecord->UNIXtime == _intRec.UNIXtime + _interval && append(oldRecord, newRecord)) return;
    _synchronized = false;
    NewService(integrator_dispatch, T_integrator, this);
}

IotaLog* integrator::get_log(){
    return _log;
}

void integrator::end(){
    if(_synchronized){
        delete this;
    }
    else {
        _state = end_s;
    }
}

uint32_t integrator::handle_end_s(){
    log("%s: ended. Last entry %s", _id, localDateString(_intRec.UNIXtime).c_str());
    delete this;
    return 0;
}

double integrator::run(IotaLogRecord *oldRecord, IotaLogRecord *newRecord, units Units, char method){
    trace(T_integrator, 0);
    if(!_synchronized || newRecord->UNIXtime < _log->firstKey()) return NAN;
    
    // If being called for stats, no need for integration

    if (!oldRecord)
    {
        trace(T_integrator, 1);
        double operand = _script->run(oldRecord, newRecord, "Watts");
        trace(T_integrator, 1);

        if (method == '+' && operand < 0)
        {
            return 0;
        }
        else if (method == '-' && operand > 0)
        {
            return 0;
        }
        return operand;
    }

    
    double elapsedHours = 0;
    if(oldRecord->UNIXtime >= _log->firstKey()){
        trace(T_integrator, 3);
        elapsedHours = newRecord->logHours - oldRecord->logHours;
    }
    else {
        trace(T_integrator, 4);
        IotaLogRecord baseRecord;
        baseRecord.UNIXtime = _log->firstKey();
        if(Current_log.readKey(&baseRecord)) return NAN;
        elapsedHours = newRecord->logHours - baseRecord.logHours;
    }
    trace(T_integrator, 5);

    if(elapsedHours <= 0 || !isfinite(elapsedHours)) return NAN;

    // Set to produce Wh or Watts as appropriate;

    if(Units == Wh){
        trace(T_integrator, 6);
        elapsedHours = 1;
    }

    // Fetch the integration log records.

    trace(T_integrator, 8);

    // See if we already have either record (very likely).
    // If so, move to correct position.

    if(oldRecord->UNIXtime == newInt->UNIXtime || newRecord->UNIXtime == oldInt->UNIXtime){
        trace(T_integrator, 8, 1);
        intRecord *swap = oldInt;
        oldInt = newInt;
        newInt = swap;
    }

    // Publish the cache key only with its sums, never on a failed read.
    auto load = [this](intRecord* slot, uint32_t key){
        if(slot->UNIXtime == key) return true;
        intRecord rec;
        rec.UNIXtime = key;
        if(_log->readKey((IotaLogRecord*)&rec)) return false;
        *slot = rec;
        return true;
    };
    // CSVquery preserves the requested timestamp even when its end sample was clamped.
    if(!load(oldInt, MAX(oldRecord->UNIXtime, _log->firstKey())) ||
       !load(newInt, MIN(newRecord->UNIXtime, _log->lastKey()))) return NAN;

    trace(T_integrator, 11);

    if(method == '+'){
        trace(T_integrator, 12,1);
        return (newInt->sumPositive - oldInt->sumPositive) / elapsedHours;
    }
    else if(method == '-'){
        trace(T_integrator, 12,2);
        return (newInt->sumNegative - oldInt->sumNegative) / elapsedHours;
    }
    else if(method == 'N'){
        trace(T_integrator, 12,3);
        return (newInt->sumNegative - oldInt->sumNegative + newInt->sumPositive - oldInt->sumPositive) / elapsedHours;
    }
    trace(T_integrator, 13);
    return 0;
}

bool integrator::config(Script* script){
    trace(T_integrator,105);
    delete[] _id;                         // D3: config() runs on every config load; _name is the same string
    _id = charstar(script->name());
    _name = _id;
    _script = script;
    if( ! _serviceStarted) {              // not on _state: a load before the service first ran started a second one
        trace(T_integrator,105);
        serviceBlock *sb = NewService(integrator_dispatch, T_integrator);
        sb->serviceParm = (void *)this;
        _serviceStarted = true;
    }
    trace(T_integrator,106);
    return true;
}