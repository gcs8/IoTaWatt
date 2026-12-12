#pragma once

#ifdef IOTAWATT_HOST_TEST
#ifdef IOTAWATT_HOST_WEB
#include "host_web_deps.h"              // host unit tests: web server suite
#else
#include "host_query_deps.h"            // host unit tests (Firmware/test/shim)
#endif
#include "host_xbuf.h"
#else
#include "IotaWatt.h"
#endif

class  CSVquery {

    public:
        CSVquery();
        ~CSVquery();
        bool    setup();
        size_t  readResult(uint8_t* buf, int len);
        bool    isJson();
        bool    timedOut(){return _timedOut;}   // caller must abort the transfer (output is incomplete)
        bool    unavailable(){return _unavailable;}
        String  failReason();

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
        xbuf            _buffer;                // work buffer to build response lines
        String          _failReason;            // Error message from constructor

        uint32_t    _begin;                     // Beginning time - UTC
        uint32_t    _end;                       // Ending time - UTC
        int32_t     _limit;                     // Output limit in lines, -1 is nolimit  
        uint32_t    _groupMult;                 // Group unit muliplier as in 7d
        tUnits      _groupUnits;                // Basic group time unit
        tformat     _timeFormat;                // Time output format
        format      _format;                    // Output format (Json or CSV)
        struct tm*  _tm;                        // -> external tm struct
        query       _query;                     // Type of query 
        bool        _header;                    // True if header = yes
        bool        _highRes;
        bool        _integrations;              // Period and Group should work with integrations
        bool        _firstLine;                 // True when no lines have been generated
        bool        _lastLine;                  // True when last line has been generated
        uint32_t    _startMs;                   // millis() when the select started (time budget)
        bool        _timedOut = false;          // Headerless JSON hit the time budget: no marker possible
        bool        _unavailable = false;       // fail before headers, or abort a bad stream
        bool        _newValid = false;
        bool        _prefetched = false;
        uint8_t     _badGroups = 0;
        bool        _missingSkip;               // Omit output line when no data
        uint32_t    _skipped = 0;           // S34: groups skipped in a row (missing=skip)
        bool        _missingZero;               // Produce zero values when no data
        bool        _timeOnly;                  // Query is for time only, no data needed    

        struct column {                         // Output column descriptor - built lifo then made fifo    
                    column* next;               // -> next in chain
                    char    source;             // Data source 'T'=time, 'I'=input, 'O'=output
                    union   {
                        units   unit;           // Units to produce
                        tformat timeFormat;     // Format of Time column
                    };
                    int8_t  decimals;           // Overide decimal positions    
                    bool    timeLocal;          // output local time if source=='T'
                    Script* script;             // -> Script
                    int32_t input;              // input number if source=='I'
                    column()
                        :next(nullptr)
                        ,source(' ')
                        ,unit(Watts)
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
        bool        readEndpoint(IotaLogRecord* record, uint32_t key);
        void        printValue(const double value, const int8_t decimals);
        time_t      nextGroup(time_t time, tUnits units, int32_t mult);
        time_t      parseTimeArg(const String& timeArg);
        int         parseInt(char** ptr);

};
