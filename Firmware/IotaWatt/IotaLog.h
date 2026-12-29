/*
  IotaLog.h - Library for IotaLog SD log files
  Created by Bob Lemaire, May 2016
*/

#ifndef IotaLog_h
#define IotaLog_h
#include "SPI.h"
#include "sdMedia.h"
#ifdef IOTAWATT_BENCH
#include "../bench/ramFile.h"
#endif

#define IOTALOG_PREFORMAT_RECORDS 24

// Boot-local, shared by all logs. Count failed file operations where they
// happen. Count failed retries separately, but not callers propagating errors.
namespace LogIO {
  enum Op : uint8_t { Open, Seek, Read, Write, Sync, Close, Rename, None };
  inline uint32_t errors[None] = {};
  inline Op last = None;
  // A read does not redeem a failed write (or vice versa). Never let a
  // burst inside one call, a quiet night, or failed CMD10 retries trigger
  // the operation threshold. CID has its own time-based policy.
  struct Streak { uint32_t last; uint8_t count; };
  inline Streak streak[None];
  inline void reset(){ for(auto& s : streak) s = {}; }

  inline bool check(Op op, bool ok){
    // A bad sector in a backlog can fail every LogReadRetry attempt.
    // A seek failure on the writer is covered by the pending watchdog.
    if(op != Read && op != Seek && SdMedia::ready() && !SdSlice::active){
      auto& s = streak[op];
      if(ok) s.count = 0;
      else {
        uint32_t now = millis();
        if(!s.count || now - s.last > 65000) s = {now,1};
        else if(now - s.last >= 1000){
          s.last = now;
          if(++s.count >= 3 && !SdMedia::failing) SdMedia::ioFault = true;
        }
      }
    }
    if(!ok){
      last = op;
      if(errors[op] != UINT32_MAX) ++errors[op];
    }
    return ok;
  }
}

/*******************************************************************************************************
********************************************************************************************************
Class IotaLog
Maintains a log of fixed length, consecutive entries.
All entries must be written with increasing keys.
Entries are read by key value.
When reading by key, the entry with the requested or next lower key is returned with the requested key.
********************************************************************************************************
********************************************************************************************************/
struct IotaLogRecord {
      uint32_t UNIXtime;        // Time period represented by this record
      int32_t serial;           // record number in file
      double logHours;          // Total hours of monitoring logged to date in this log
      union {
        struct {                // import/export log record (total size 32 bytes)
          double Import;
          double Export;
        };
        struct {                // Full datalog record (total size 256 bytes)
          double accum1[15];
          double accum2[15];
        };
      };
      IotaLogRecord() : UNIXtime(0), serial(0), logHours(0), accum1{}, accum2{} {}
    };

class IotaLog
{
  public:
    enum Result { OK = 0, OUT_OF_RANGE = 1, CLOSED = 2, IO_ERROR = 3, CORRUPT = 4 };

	IotaLog(size_t recordSize = 256, int interval=5, int days = 365, int preformat=IOTALOG_PREFORMAT_RECORDS)
      :_degraded(false), _resync(false), _partial(false), _ackRecovered(false), _verifyAck(false)
      ,_firstPending(false), _upstream(false), _waiting(false), _ring(false), _unread(false)
      ,_path(0)
      ,_interval(interval)
      ,_recordSize(recordSize)
      ,_physicalSize(0)
      ,_firstKey(0)
      ,_firstSerial(0)
      ,_lastKey(0)
      ,_lastSerial(-1)
      ,_preformat(preformat)
    {
    _cacheKey = new uint32_t[_cacheSize];
    _cacheSerial = new int32_t[_cacheSize];
    setDays(days);
    _next = _logs;
    _logs = this;
  }
  IotaLog(const IotaLog&) = delete;
  IotaLog& operator=(const IotaLog&) = delete;
	
	~IotaLog(){
    end();
    auto link = &_logs;
    while(*link != this) link = &(*link)->_next;
    *link = _next;
    delete[] _path;
    delete[] _cacheKey;
    delete[] _cacheSerial;
  }
	      
    // Not Repair: nothing else has this log's totals. Set it aside only if it's damaged for an hour.
    enum OpenPolicy { Repair, PreserveBaseline, RequireTail };
    int begin(const char* path, bool* quarantined = nullptr, OpenPolicy policy = Repair);
    int begin(const __FlashStringHelper* path, bool* quarantined = nullptr, OpenPolicy policy = Repair);
    // prior: the record written before, to repair a sector they share. CLOSED:
    // the sector can't be read or repaired. begin() decides what to do.
    int write (IotaLogRecord* /* pointer to record to be written*/, const IotaLogRecord* prior = nullptr);
    bool closed() const { return !IotaFile; }       // by write(), or never opened
    bool waiting() const { return _waiting; }       // begin() counts scans of a file it can't read
    int readKey(IotaLogRecord* callerRecord, bool keepSampleTime = false);
    int readSerial(IotaLogRecord* callerRecord, int32_t serial); 
    int readNext(IotaLogRecord* /* pointer to caller's buffer */);
    int end();
    // isOpen() also tests logical health. Even a degraded reader may own a handle.
    bool closeForRotation(){ return SdMedia::ready() && (!IotaFile || end() == OK); }
    // Loop context only. A successful write inside a preallocated extent
    // may still be in SdFat's sector cache, including an integration log.
    static bool syncAll(){
      bool ok = true;
      for(auto p = _logs; p; p = p->_next){
        if(p->IotaFile && !LogIO::check(LogIO::Sync, p->IotaFile.sync())) ok = false;
      }
      return ok && SdMedia::phase != SdMedia::Stopped;
    }
    // Drop RAM coordinates without touching either volume or counting an
    // intentional stale release as a close error. Keep the configured size.
    void detachMedia(bool replacement){
#ifndef IOTAWATT_BENCH
      IotaFile = SdMedia::Fat();
#endif
      invalidate();
      if(_index) _index->claimed = false;
      _index = nullptr;
      _degraded = _resync = _partial = _ackRecovered = _verifyAck = _firstPending = false;
      _firstKey = _firstSerial = _firstGood = _lastKey = _syncedKey = 0;
      if(_capacity) _ring = true;
      _serialBase = _capacity = _physicalSize = _lost = 0;
      _lastSerial = _retryFirst = -1;
      if(replacement){
        _upstream = _ring = _waiting = false;
        _openFailures = _damaged = damagedHistory = 0;
        setDays(_interval == 5 ? 365 : 3652);
      }
    }
    static void maintenance();
    static bool upstreamCard();
    static bool retireCurrent();
    void upstreamUpgrade(){ _upstream = true; }
    static bool quarantine(const char* path, const char* backup);
    static bool saveDamaged(const char* path, bool operatorReset = false);
    static inline bool baselineRenameFailed;
    static inline uint32_t damagedHistory;  // When the newest one on the card was set aside, or 0
    // Also cover integrations and readers in degraded/recovery states.
    static bool ownsSector(uint32_t sector, const IotaLog* except){
      for(auto p = _logs; p; p = p->_next){
        if(p != except && p->IotaFile && p->IotaFile.firstSector() == sector) return true;
      }
      return false;
    }

#ifdef IOTAWATT_HOST_TEST
    // Successful readAt: logical FAT steps (upper bound on flagged contiguous
    // files), not sector fetches. Counters wrap and never drive correctness.
    struct SeekStats {
      uint32_t lastLinks = 0, restores = 0, slices = 0;
    };
    const SeekStats& seekStats() const { return _stats; }
#endif
    
    boolean  isOpen();
    uint32_t firstKey();
    int32_t  firstSerial();
    uint32_t lastKey();
    // Conservative watermark: never claim a cached append as durable.
    uint32_t durableKey() const { return IotaFile ? _syncedKey : 0; }
    int32_t  lastSerial();
    uint32_t ringCapacity() const { return _capacity; } // zero until the first wrap
    uint32_t fileSize();
    // A failed scan clears logical bounds, not evidence of stored bytes.
    bool hasStoredBytes() const { return _physicalSize != 0; }
    bool hadReadError() const { return _unread; }
    uint32_t interval();
    uint32_t setDays(uint32_t); 
	 	      

  protected:
        
#ifdef IOTAWATT_BENCH
    BenchFile IotaFile;
  public:
    void benchFile(uint8_t* data, size_t capacity){
      IotaFile.attach(data, capacity);
      _clusterBytes = 4096;
      _preformat = 0;
      IotaFile.fgetpos(&_origin);
      memset(_cacheKey, 0, _cacheSize * sizeof(*_cacheKey));
      memset(_cacheSerial, 0, _cacheSize * sizeof(*_cacheSerial));
    }
  protected:
#else
    SdMedia::Fat  IotaFile;                     // File::flush() discards SdFat's sync result
#endif
    // Pack the flags so the serial origin costs no extra static RAM.
    bool     _degraded : 1;
    bool     _resync : 1;
    bool     _partial : 1;              // Known short overwrite of the oldest slot
    bool     _ackRecovered : 1;         // A reader may reconcile before the writer retries
    bool     _verifyAck : 1;            // A different write intervened before the retry
    bool     _firstPending : 1;         // Writer is still crossing a leading gap
    bool     _upstream : 1;             // One boot, consumed by begin()
    bool     _waiting : 1;
    bool     _ring : 1;                 // This file has wrapped, as far as this boot knows
    bool     _unread : 1;               // A read failed since the last recover()

    uint8_t  _cacheWrap = 0;
    uint8_t  _openFailures = 0;             // Failed scans of a file on a working card
    uint16_t _tailAt = 0;                   // Where the last thorough one ended: serial, low half
    uint8_t  _lost = 0;                     // Given up, not cleared: slots after the newest record
    uint8_t  _damaged = 0;                  // Scans that found damage while nothing else had the totals
    char*    _path;                         // file pathname
    uint16_t _interval;	                    // Posting interval to log. Currently tested only using 5.
    uint16_t _recordSize;      	  		      // Size of a log record
    uint32_t _physicalSize;                 // Physical file size in bytes
    uint32_t _capacity = 0;                 // Fixed ring slots; zero until the first wrap
    uint32_t _syncedKey = 0;
    uint32_t _maxFileSize;				        	// Maximum filesize in bytes
    uint32_t _firstKey;                     // Key of first logical record
    int32_t  _firstSerial;                  // Serial of...
    uint32_t _lastKey;                      // Key of last logical record
    int32_t  _lastSerial;                   // Serial of...
    int32_t  _firstGood = 0;                // First readable serial, or next slot to inspect
    uint32_t _preformat;                    // Number of records to preformat (or 0)

    uint32_t _serialBase = 0;               // Fixed origin of an imported Current log
    int32_t   _retryFirst = -1;             // First unreadable serial before _firstGood
    static constexpr uint32_t _cacheSize = 10;
    uint32_t  _lastRetryMs = 0;
    uint32_t* _cacheKey;
    int32_t*  _cacheSerial;
  
    uint32_t position(uint32_t serial, uint32_t capacity) const {
      serial -= _serialBase;
      return (capacity ? serial % capacity : serial) * _recordSize;
    }
    // Slots up to a ring's end. A file can be longer than today's setting.
    uint32_t wrapAt(uint32_t capacity) const {
      return capacity ? capacity : max(_maxFileSize, _physicalSize) / _recordSize;
    }
    int firstValid(uint32_t first, uint32_t last, uint32_t capacity, struct LogHeader& rec,
                   uint32_t minKey, uint32_t maxKey, uint32_t limit, int32_t* firstIO = nullptr,
                   bool live = false);
    void retryFirst();
    int recover();
    int scan();
    int clearLost();
    bool replace(uint32_t start, const uint8_t* data);
    int rewrite(const IotaLogRecord& rec, uint32_t pos, const IotaLogRecord* prior);
    int openCurrent();
    int importCurrent(int ordinary);
    int readThrough(IotaLogRecord* rec, int32_t serial, int step);
    bool readAt(uint32_t pos, void* data, uint16_t size);
    int readRecord(IotaLogRecord* rec, int32_t serial);
    int publish(IotaLogRecord* callerRecord, const IotaLogRecord& rec);

  private:
    static inline IotaLog* _logs = nullptr;
    IotaLog* _next;
    int reconcile();
    void invalidate();
    bool seekTo(uint32_t pos);
    void remember();
    int ioError();

    // Two full-size tables in BSS. Optional, heap-created 32-byte integration
    // logs keep a smaller private index, not another 512 bytes each.
    static constexpr uint32_t smallSlots = 16, fullSlots = 128;
    uint32_t _small[smallSlots];
    struct DatalogIndex {
      bool claimed;
      uint32_t extra[fullSlots - smallSlots];
    };
    static DatalogIndex _tables[2];
    DatalogIndex* _index = nullptr;
    uint32_t& checkpoint(uint32_t i){
      return i < smallSlots ? _small[i] : _index->extra[i - smallSlots];
    }
    uint32_t slotCount() const { return _index ? fullSlots : smallSlots; }
    uint32_t _stride = 0, _clusterBytes = 0;
    bool _cursorTrusted = false;
#ifdef IOTAWATT_HOST_TEST
    SeekStats _stats;
#endif
    bool _writerSaved = false;
    // The checkpoint count fits beside the two cursor flags on device.
    static_assert(fullSlots <= UINT16_MAX, "checkpoint count must fit");
    uint16_t _count = 0;
    fspos_t _origin;  // zero cursor observed when opening this handle
};

#endif
