#pragma once
#include <memory>

#ifdef IOTAWATT_HOST_TEST
#ifdef IOTAWATT_HOST_WEB
#include "host_web_deps.h"              // host unit tests: web server suite
#else
#include "host_query_deps.h"            // host unit tests (Firmware/test/shim)
#endif
#else
#include "IotaWatt.h"
#endif

class  CSVquery {

    public:
        CSVquery();
        ~CSVquery();
        static constexpr uint32_t budgetMs = 10000;
        bool    setup(uint32_t start = millis());
        // Allow for the in-flight frame and the final continuation frame.
        void    frameTime(uint32_t ms){ if(ms > _frameMs) _frameMs = ms; }
        bool    expired() const { return uint32_t(millis()-_startMs) >= budgetMs; }
        bool    rowDeadlineReached() const { return uint32_t(millis()-_startMs) >= budgetMs - 2u*_frameMs; }
        size_t  readResult(uint8_t* buf, int len);
        bool    isJson();
        bool    timedOut(){return _timedOut;}   // caller must abort the transfer (output is incomplete)
        bool    unavailable(){return _unavailable;}
        bool    bufferFailed() const { return _buffer.failed; }
        String  failReason();
        static void formatISO8601(uint32_t epoch, char out[20]);

    private:

        enum        query  {none,               // No valid query setup
                            show,               // Query is show series
                            select};            // Query is select series

        enum        tUnits {tUnitsSeconds,      // time units 
                            tUnitsMinutes,
                            tUnitsHours,
                            tUnitsDays,
                            tUnitsWeeks,
                            tUnitsMonths,
                            tUnitsYears};

        enum        format {formatJson,         // Output format
                            formatCSV}; 

        enum        tformat {iso,
                             unix};

        IotaLogRecord*  _oldRec;                // -> aged logRecord
        IotaLogRecord*  _newRec;                // -> new logRecord
        // xbuf allocates a throwing segment even for the first byte. Stage
        // only one field, reusing the same checked allocation across rows.
        struct FieldBuffer {
            std::unique_ptr<char[]> data;
            uint16_t capacity = 0, used = 0, offset = 0;
            bool failed = false;
            bool reserve(size_t n);
            void print(char c){ if(reserve(used+1)) data[used++] = c; }
            void print(uint32_t n){ printf_P(PSTR("%u"), unsigned(n)); }
            void print(const char* s){ write(reinterpret_cast<const uint8_t*>(s), strlen(s)); }
            void print(const __FlashStringHelper* s);
            void write(const uint8_t* s, size_t n);
            void printf_P(const char* format, ...) __attribute__((format(printf,2,3)));
            size_t available() const { return used-offset; }
            void read(uint8_t* out, size_t n){
                memcpy(out, data.get()+offset, n);
                offset += n;
                if(offset == used) offset = used = 0;
            }
        } _buffer;
        String          _failReason;            // Error message from constructor

        uint32_t    _begin;                     // Beginning time - UTC
        uint32_t    _end;                       // Ending time - UTC
        int32_t     _limit;                     // Output limit in lines, -1 is nolimit  
        uint32_t    _groupMult;                 // Group unit muliplier as in 7d
        tUnits      _groupUnits;                // Basic group time unit
        format      _format;                    // Output format (Json or CSV)
        struct tm*  _tm;                        // -> external tm struct
        query       _query;                     // Type of query 
        bool        _header;                    // True if header = yes
        uint32_t    _gapAfter = 0;              // Verified History tail before Current
        bool        _discontinuous = false, _all = false;
        bool        _coverage = false;          // Opt-in elapsed seconds for a single total
        bool        _highRes;
        bool        _integrations;              // Period and Group should work with integrations
        bool        _firstLine;                 // True when no lines have been generated
        bool        _lastLine;                  // True when last line has been generated
        uint32_t    _startMs;
        uint16_t    _frameMs = 100;
        bool        _timedOut = false;          // Headerless JSON hit the time budget: no marker possible
        bool        _unavailable = false;       // fail before headers, or abort a bad stream
        uint32_t    _roundedKey = 0;            // last endpoint rounded down by History
        bool        _newValid = false;
        bool        _prefetched = false;
        uint8_t     _badGroups = 0;
        bool        _missingSkip;               // Omit output line when no data
        uint32_t    _skipped = 0;           // S34: groups skipped in a row (missing=skip)
        bool        _missingZero;               // Produce zero values when no data
        bool        _timeOnly;                  // Query is for time only, no data needed    

        struct column {                         // Output column descriptor - built lifo then made fifo    
                    column* next;               // -> next in chain
                    union   {
                        units   unit;           // Units to produce
                        tformat timeFormat;     // Format of Time column
                    };
                    char    source;             // 'T'=time, 'I'=input, 'O'=output
                    int8_t  decimals;           // Overide decimal positions    
                    bool    timeLocal;          // output local time if source=='T'
                    Script* script;             // -> Script
                    int32_t input;              // input number if source=='I'
                    column()
                        :next(nullptr)
                        ,unit(Watts)
                        ,source(' ')
                        ,decimals(1)
                        ,timeLocal(true)
                        ,script(nullptr)
                        ,input(0)
                        {}
                    };

        column*     _columns;                   // List head

                // Private functions

        bool        parseRange();               // setup() helpers for select=
        bool        parseGroup();
        bool        parseOptions();
        bool        parseColumns();
        void        skipToData();
        bool        parseColumn(char* element, column* col);
        column*     _field = nullptr;           // next label or cell, across chunk boundaries
        bool        _labels = false;
        bool        _rowValid = false;
        int         _input = 0;
        Script*     _output = nullptr;
        void        buildField();
        double      rowHours() const;
        bool        readEndpoint(IotaLogRecord* record, uint32_t key);
        void        printValue(const double value, const int8_t decimals);
        uint32_t    nextGroup(uint32_t time, tUnits units, uint32_t mult);
        uint32_t    parseTimeArg(const String& timeArg);
        int         parseInt(char** ptr);

};
