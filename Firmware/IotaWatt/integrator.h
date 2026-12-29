#ifndef INTEGRATOR_H
#define INTEGRATOR_H

#include "IotaScript.h"
#include "logReadRetry.h"
class Script;

class integrator {

    public:
        integrator() :  _name(0),
                        _id(0),
                        _script(0),
                        _interval(5),
                        _synchronized(false),
                        _log(0),
                        _oldRec(0),
                        _newRec(0),
                        _serviceStarted(false),
                        _state(initialize_s){};

        ~integrator();
       
        bool config(Script* script);
        auto health() const {
            if(_ioFailures) return F("backoff");
            if(_quarantined) return F("quarantined");
            return !_synchronized || _goodAppendsNeeded ? F("recovering") : F("ok");
        }
        uint32_t failures() const { return _ioFailures; }
        uint32_t lastErrorAge() const; // UINT32_MAX until the first error
        enum ResetResult { resetStarted, resetBusy, resetFailed };
        ResetResult resetLog();
        uint32_t dispatch(struct serviceBlock *serviceBlock);
        double run(IotaLogRecord *oldRecord, IotaLogRecord *newRecord, units Units, char method);
        void newLogEntry(IotaLogRecord *oldRecord, IotaLogRecord *newRecord);
        IotaLog* get_log();
        void end(bool removeLog = true);
        void remount();

    protected:
        char *_name;                    // Name of the integration
        char *_id;                      // ID used in messages
        Script *_script;                // --> integration Script
        int _interval;                  // aggregation interval
        bool _synchronized;             // integration log is up to date with datalog
        IotaLog *_log;                  // integration log
        IotaLogRecord *_oldRec;         // datalog records used during synchronization
        IotaLogRecord *_newRec;
        bool _serviceStarted;           // its service exists: config() starts it once

        struct intRecord {
            uint32_t UNIXtime;          // Time period represented by this record
            int32_t serial;             // record number in file
            double sumPositive;         // Sum of positive intervals (import)
            double sumNegative;         // Sum of the negative intervals (export)
            double sumNet;                 // Superfluous but need to fill to factor of blocksize (32)
            intRecord() : UNIXtime(0), serial(0), sumPositive(0), sumNegative(0), sumNet(0){}; 
        } _intRec;

        intRecord _cache1, _cache2;     // The integration log cache reduces reads during queries
        intRecord *oldInt = &_cache1;
        intRecord *newInt = &_cache2;
        bool load(intRecord* slot, uint32_t key);

        enum states {
            initialize_s,
            integrate_s,
            end_s
        } _state;

        LogReadRetry _readRetry;
        int32_t _baseline = -1;
        bool _gap = false;
        bool _starting = false;
        bool _skipStart = false;
        bool _firstBoundary = false; // _newRec was the verified start of Current
        bool _quarantined = false;       // backup made, replacement not synchronized yet
        bool _rebuilt = false;           // reject late duplicates until a new fault
        uint32_t _lastError = 0;         // monotonic seconds + 1, zero means never
        uint32_t _ioFailures = 0;        // integration file only, independent of Current reads
        uint8_t _goodAppendsNeeded = 0;  // nonzero while a persistent warning is active
        static constexpr uint8_t recoveryAppends = 6;
        uint32_t ioFailed(bool nonFinite = false, bool alreadyLogged = false);
        bool readBoundary(uint32_t key);
        uint32_t readFailed(uint32_t key);
        bool append(IotaLogRecord* oldRecord, IotaLogRecord* newRecord, uint32_t carryTo = 0);
        uint32_t handle_initialize_s();
        uint32_t handle_integrate_s();
        uint32_t handle_end_s();
};

#endif