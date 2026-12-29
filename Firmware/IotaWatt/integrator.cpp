#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"          // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#include "uploaders/PVoutput_uploader.h"
#endif
#include "liveLogs.h"
#include "logGap.h"
#include "sdDelete.h"
#include "monotonic.h"
 
    // The integrator Service is created at startup to synchronize the 
    // integration log with the datalog, including [re]creating.
    // When the log catches up to the datalog, the datalog Service
    // takes over with direct calls to create new entries at the
    // same time as datalog records, eliminating race conditions. 

#ifdef IOTAWATT_XFER
#define INT_DIRECTORY_F LIVE_INTEGRATIONS_F
#else
const char intDirectory_P[] PROGMEM = IOTA_INTEGRATIONS_DIR;
#define INT_DIRECTORY_F FPSTR(intDirectory_P)
#endif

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
    if((!timeValid || (SdMedia::blocked && _state != initialize_s)) && _state != end_s) return 1000;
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
    delete _log;
    delete[] _name;
    delete _oldRec;
    delete _newRec;
};

uint32_t integrator::lastErrorAge() const {
    return _lastError ? uint32_t(monotonicMillis() / 1000 + 1) - _lastError : UINT32_MAX;
}

// SdFat cannot distinguish a transient read error from a dead sector.
// Give the same operation six short retries, then warn once and probe at
// increasing intervals up to five minutes. Only real progress resets this.
uint32_t integrator::ioFailed(bool nonFinite, bool alreadyLogged){
    _lastError = monotonicMillis() / 1000 + 1;
    _rebuilt = false;
    if(_goodAppendsNeeded) _goodAppendsNeeded = recoveryAppends;
    else if(_ioFailures == 6){
        if(!alreadyLogged){
            if(nonFinite) log("%s: persistent non-finite integration sums, backing off", _id);
            else log("%s: persistent integration log I/O failure, backing off", _id);
        }
        _goodAppendsNeeded = recoveryAppends;
    }
    uint32_t delay = _ioFailures < 9 ? 1u << _ioFailures : 300u;
    if(_ioFailures < UINT32_MAX) ++_ioFailures;
    return UTCtime() + delay;
}

// Fail before opening a truncated path if a String allocation fails.
static bool integrationPath(String& path, const char* name){
#ifdef IOTAWATT_LAB
    if(strchr(name, '/') || strchr(name, '\\')) return false;
#elif defined(IOTAWATT_XFER)
    if(Xfer::imported && (strchr(name, '/') || strchr(name, '\\'))) return false;
#endif
    return path.concat(INT_DIRECTORY_F) && path.concat(name) && path.concat(F(".log"));
}

uint32_t integrator::handle_initialize_s(){
    trace(T_integrator,10);

    if(!Current_log.isOpen() || !Current_log.lastKey()){
        return UTCtime() + 5;
    }

    if(!_starting) log("%s: Started", _id);
    _starting = true;

    // Keep the known tail across read retries. Reopening and recovering
    // the file is only necessary when we don't already have a handle.
    if(!_log || !_log->isOpen()){
        _baseline = -1;
        String filepath;
        if(!integrationPath(filepath, _name)) return ioFailed();
        if(!_log) _log = new IotaLog(sizeof(intRecord), 5, 366, 32);
        if(int rc = _log->begin(filepath.c_str(), &_quarantined)){
            // A failed scan closed the file. Keep its consecutive-open
            // count across service ticks, not a stale SD handle.
            if(rc == IotaLog::IO_ERROR) return ioFailed();
            delete _log;
            _log = nullptr;
            return ioFailed();
        }
    }
    trace(T_integrator,10);

    intRecord start;
    start.UNIXtime = _log->lastKey();
    if(start.UNIXtime){
        // Only walk past an unreadable record once we know the true tail
        // AND can prove an earlier baseline exists. A card outage is not a gap.
        const int32_t tail = _log->lastSerial();
        bool nonFinite = false;
        auto load = [&](int32_t serial){
            if(_log->readSerial((IotaLogRecord*)&start, serial)) return false;
            nonFinite = !isfinite(start.sumNegative) || !isfinite(start.sumNet);
            return !nonFinite;
        };
        if(_baseline < 0) _baseline = tail;
        if(!load(_baseline)){
            uint32_t retry = ioFailed(nonFinite);
            if(_ioFailures <= 6) return retry;
            intRecord probe;
            probe.UNIXtime = _log->firstKey();
            if(!_log->isOpen() || _log->readKey((IotaLogRecord*)&probe)){
                // Both ends failed. Drop a potentially stale mount handle;
                // initialization has not written anything to this file.
                _log->end();
                return retry;
            }
            if(probe.serial >= _baseline){
                _baseline = -1;
                return retry;
            }
            --_baseline;
            return 10; // one candidate per tick
        }
        // The card may have recovered while we walked back. Prefer the
        // actual tail; a failed or non-finite reread must not spoil start.
        if(_baseline != tail){
            intRecord earlier = start;
            if(!load(tail)){
                start = earlier;
                if(nonFinite) log("%s: non-finite integration tail at serial %d, totals resume from serial %d", _id, tail, _baseline);
                else log("%s: unreadable integration tail at serial %d, totals resume from serial %d", _id, tail, _baseline);
            }
        }
        start.UNIXtime = _log->lastKey();
        log("%s: Last log entry %s", _id, localDateString(start.UNIXtime).c_str());
    }
    else {
        uint32_t first = Current_log.firstKey();
        uint32_t last = Current_log.lastKey();
        start.UNIXtime = last - first > 86400 ? last - 86400 : first;
        if(!_quarantined) log("%s: New log starting %s", _id, localDateString(start.UNIXtime).c_str());
    }
    _ioFailures = 0;
    _intRec = start;
    if(SdMedia::blocked){
        if(PVoutput) PVoutput->invalidateBase();
        _synchronized = true; // serve the existing tail, never catch up on read-only media
        return 0;
    }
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
            if(!readBoundary(key)) return readFailed(key);
        }

        if(_newRec->UNIXtime < _intRec.UNIXtime + _interval){
            uint32_t key = _intRec.UNIXtime + _interval;
            if(!readBoundary(key)) return readFailed(key);
        }

        _readRetry.success(_id, _newRec->UNIXtime);
        uint32_t carryTo = 0;
        // A replacement or wrapped Current may start beyond the integration tail.
        // Otherwise require adjacent samples: readNext can cross damaged slots.
        const uint32_t from = _firstBoundary ? _intRec.UNIXtime : _oldRec->UNIXtime;
        const uint32_t gap = _newRec->UNIXtime > from ? _newRec->UNIXtime - from : 0;
        if(gap >= 86400 && from && (_firstBoundary || _newRec->serial - _oldRec->serial == 1)){
            if(_firstBoundary && !Current_log.isOpen()) return UTCtime() + 5;
            if(gap >= longGapSeconds ? waitForLogClock(_newRec->serial) : _newRec->UNIXtime > UTCtime())
                return UTCtime() + 5;
            // Without a predecessor the first sample is a baseline, not a delta.
            // Otherwise carry up to (but not over) the first countable interval.
            if(_firstBoundary) carryTo = _newRec->UNIXtime;
            else if(_log->lastKey() && _newRec->UNIXtime > _intRec.UNIXtime + _interval)
                carryTo = _newRec->UNIXtime - _interval;
        }
        if(!append(_oldRec, _newRec, carryTo)) return ioFailed();

        if(int32_t((micros() + 2500u) - bingoTime) >= 0){
            return 10;
        }
    }
    
    delete _oldRec;
    _oldRec = nullptr;
    delete _newRec;
    _newRec = nullptr;
    if(_quarantined){
        _rebuilt = true;
        _quarantined = false;
    }
    // A rebuilt log can have a different origin. Discard cached daily totals
    // even if the entire rebuild happened between two uploader ticks.
    if(PVoutput) PVoutput->invalidateBase();
    _synchronized = true;
    return 0;
}

// Leave the same boundary pending on failure, including the last good serial.
bool integrator::readBoundary(uint32_t key){
    if(!_newRec->UNIXtime){
        _newRec->UNIXtime = key;
        // The cursor may already be inside a gap. Classify it by the actual samples.
        if(Current_log.readKey(_newRec, true)){
            _newRec->UNIXtime = 0;
            return false;
        }
        // Keep this evidence with the pending sample if the ring turns while waiting.
        _firstBoundary = _log->lastKey() && _intRec.UNIXtime < _newRec->UNIXtime && Current_log.isOpen() &&
                         _newRec->serial == Current_log.firstSerial() && _newRec->UNIXtime == Current_log.firstKey();
        _skipStart = false;
    }
    else {
        _oldRec->serial = _newRec->serial;
        if(Current_log.readNext(_oldRec)) return false;
        _firstBoundary = false;
        IotaLogRecord *swapRec = _oldRec;
        _oldRec = _newRec;
        _newRec = swapRec;
    }
    return true;
}

uint32_t integrator::readFailed(uint32_t key){
    if(uint32_t wait = _readRetry.delaySeconds(key)) return UTCtime() + wait;
    bool local = _readRetry.canSkip(Current_log, UTCtime());
    if(local){
        // The card could have come back between the failure and the tail
        // health check. Confirm the same boundary before committing a gap.
        if(readBoundary(key)) return 1;
        _readRetry.skip(_id, key);
        if(!append(nullptr, nullptr)) return ioFailed();
        _skipStart = key == _intRec.UNIXtime; // don't use a failed end as the next baseline
    }
    delete _oldRec;
    delete _newRec;
    _oldRec = _newRec = nullptr;
    return local ? 1 : _readRetry.retryAt;
}

// The cursor and sums are one transaction. Carry the previous totals
// through gaps, counting the delta only at the next actual sample.
bool integrator::append(IotaLogRecord* oldRecord, IotaLogRecord* newRecord, uint32_t carryTo){
    intRecord next = _intRec;
    next.UNIXtime = carryTo ? carryTo : next.UNIXtime + _interval;
    if(oldRecord && oldRecord->UNIXtime && newRecord->UNIXtime == next.UNIXtime){
        double value = _script->integrateWh(oldRecord, newRecord);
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
    if(int rc = _log->write((IotaLogRecord*)&next)){
        // Catch-up counts its own failures. A live write hands off immediately.
        if(_synchronized) ioFailed();
        if(rc == IotaLog::CLOSED){
            _synchronized = false; // newLogEntry() starts the service
            remount();
        }
        return false;
    }
    _ioFailures = 0;
    if(_goodAppendsNeeded && !--_goodAppendsNeeded) log("%s: integration log recovered", _id);
    _intRec = next;
    return true;
}

// The catch-up service has exited by the time dataLog takes over. Restart
// it on a failed live write, before accepting any more direct updates.
void integrator::newLogEntry(IotaLogRecord* oldRecord, IotaLogRecord* newRecord){
    if(!_synchronized || SdMedia::blocked) return;
    if(newRecord->UNIXtime == _intRec.UNIXtime + _interval && append(oldRecord, newRecord)) return;
    _synchronized = false;
    NewService(integrator_dispatch, T_integrator, this);
}

IotaLog* integrator::get_log(){
    return _log;
}

integrator::ResetResult integrator::resetLog(){
    // A stalled open or append is resettable. Never rotate a replacement
    // again while it is being built, even if its own writes are failing.
    if(_state == end_s || _quarantined || _rebuilt || (!_synchronized && !_ioFailures) ||
       !timeValid || !Current_log.isOpen() || !Current_log.lastKey()) return resetBusy;
    String path;
    if(!integrationPath(path, _name) || !sdUnique(path, _log)){
        log("%s: integration reset failed: unsafe or unreadable file chain", _name);
        return resetFailed;
    }

    // Closing invalidates the live writer even on error. Reopen through
    // initialize_s on either outcome, reusing a queued backoff service.
    bool closed = !_log || _log->closeForRotation();
    delete _log;
    _log = nullptr;
    delete _oldRec;
    delete _newRec;
    _oldRec = _newRec = nullptr;
    _readRetry.reset();
    _gap = _skipStart = false;
    _cache1 = _cache2 = intRecord();
    _state = initialize_s;
    if(_synchronized) NewService(integrator_dispatch, T_integrator, this);
    _synchronized = false;
    if(!closed || !IotaLog::saveDamaged(path.c_str(), true)){
        if(!closed) log("%s: integration reset failed: could not close log", _name);
        else log("%s: integration reset failed: backup rename failed", _name);
        ioFailed(false, true); // Keep backoff without a second message at the threshold.
        return resetFailed;
    }
    _quarantined = true;
    _ioFailures = _goodAppendsNeeded = 0;
    return resetStarted;
}

// Never carry an integration cursor, cached sum or pending append across
// a remount. Catch up from this card's actual durable integration tail.
void integrator::remount(){
    if(_state == end_s) return;
    if(_log) _log->detachMedia(false);
    delete _log;
    _log = nullptr;
    delete _oldRec;
    delete _newRec;
    _oldRec = _newRec = nullptr;
    _readRetry.reset();
    _gap = _skipStart = _starting = false;
    _intRec = _cache1 = _cache2 = intRecord();
    _state = initialize_s;
    if(_synchronized) NewService(integrator_dispatch, T_integrator, this);
    _synchronized = false;
}

void integrator::end(bool removeLog){
    // A queued service may outlive this configuration by five minutes.
    // Relinquish the path now, before another integration can reuse it.
    if(_state == end_s) return;
    if(_log && !removeLog) _log->detachMedia(true);
    bool closed = !_log || _log->closeForRotation();
    String filepath;
    if(removeLog && closed && integrationPath(filepath, _name) && sdRemove(filepath))
        log("%s: Integration log %s deleted.", _id, _name);
    delete _log;
    _log = nullptr;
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

// Publish the cache key only with its sums, never on a failed read.
bool integrator::load(intRecord* slot, uint32_t key){
    if(slot->UNIXtime == key) return true;
    intRecord rec;
    rec.UNIXtime = key;
    if(_log->readKey((IotaLogRecord*)&rec)) return false;
    *slot = rec;
    return true;
}

double integrator::run(IotaLogRecord *oldRecord, IotaLogRecord *newRecord, units Units, char method){
    trace(T_integrator, 0);
    // Live watts come from the stats sample even when the log is in the future.
    if(!oldRecord && Units == Watts){
        if(!timeValid || !_script || _state == end_s) return NAN;
    }
    else if(!_synchronized || newRecord->UNIXtime < _log->firstKey()) return NAN;

    if(Units == WhTotal){
        uint32_t key = newRecord->UNIXtime;
        // Keep the previous endpoint for the power calculation in the same row.
        if(key > _log->lastKey()) return NAN;
        if(newInt->UNIXtime != key) std::swap(oldInt, newInt);
        if(!load(newInt, key)) return NAN;
        if(method == '+') return newInt->sumPositive;
        if(method == '-') return newInt->sumNegative;
        return newInt->sumPositive + newInt->sumNegative;
    }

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

    // /query keeps the requested time between writes. A shared clamp is
    // valid, but the web sample can be newer than the log on a read-only card.
    const uint32_t last = _log->lastKey();
    if(newRecord->UNIXtime > last && logLastKey() > last) return NAN;
    if(!load(oldInt, MAX(oldRecord->UNIXtime, _log->firstKey())) ||
       !load(newInt, MIN(newRecord->UNIXtime, last))) return NAN;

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
