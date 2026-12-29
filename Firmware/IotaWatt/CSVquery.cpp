#ifdef IOTAWATT_HOST_TEST
#ifdef IOTAWATT_HOST_WEB
#include "host_web_deps.h"              // host unit tests: web server suite
#else
#include "host_query_deps.h"            // host unit tests (Firmware/test/shim)
#endif
#include "CSVquery.h"
#else
#include "IotaWatt.h"
#endif
#include "unixSeconds.h"
#include "civilTime.h"

CSVquery::CSVquery()
    :_oldRec(nullptr)
    ,_newRec(nullptr)
    ,_begin(0)
    ,_end(0)
    ,_limit(1000)
    ,_format(formatJson)
    ,_query(none)
    ,_header(false)
    ,_highRes(false)
    ,_integrations(false)
    ,_firstLine(true)
    ,_lastLine(false)
    ,_missingSkip(false)
    ,_missingZero(false)
    ,_timeOnly(false)
    ,_columns(nullptr)
    {}

CSVquery::~CSVquery(){
    trace(T_CSVquery,1,0);
    delete _oldRec;
    delete _newRec;
    trace(T_CSVquery,1,2);
    while(_columns){                      // S33: one at a time (~column freed the rest recursively)
        column* col = _columns;
        _columns = col->next;
        col->next = nullptr;
        delete col;
    }
    trace(T_CSVquery,1,3);
}

bool CSVquery::FieldBuffer::reserve(size_t n){
    if(failed) return false;
    if(n <= capacity) return true;
    if(n > UINT16_MAX){ failed = true; return false; }
    auto next = new (std::nothrow) char[n];
    if(!next){ failed = true; return false; }
    if(used) memcpy(next, data.get(), used);
    data.reset(next);
    capacity = n;
    return true;
}

void CSVquery::FieldBuffer::write(const uint8_t* s, size_t n){
    if(!reserve(used+n)) return;
    memcpy(data.get()+used, s, n);
    used += n;
}

void CSVquery::FieldBuffer::print(const __FlashStringHelper* s){
    auto p = reinterpret_cast<const char*>(s);
    size_t n = strlen_P(p);
    if(!reserve(used+n)) return;
    memcpy_P(data.get()+used, p, n);
    used += n;
}

void CSVquery::FieldBuffer::printf_P(const char* format, ...){
    if(failed) return;
    va_list args;
    va_start(args, format);
    int n = vsnprintf_P(data.get()+used, capacity-used, format, args);
    va_end(args);
    if(n < 0){ failed = true; return; }
    if(size_t(n) >= size_t(capacity-used)){
        if(!reserve(used+n+1)) return;
        va_start(args, format);
        failed = vsnprintf_P(data.get()+used, capacity-used, format, args) != n;
        va_end(args);
    }
    used += n;
}

#define QUERY_MAX_COLUMNS 64              // S33: far more than any graph or integration asks for

bool CSVquery::setup(uint32_t start){
    _startMs = start;
    trace(T_CSVquery,10);

                // query - show=series

    if(server.hasArg(F("show"))){
        if(strcasecmp_P(server.arg(F("show")).c_str(), PSTR("series")) == 0){
            _format = formatJson;
            _query = show;
            if(!_buffer.reserve(64)){ _unavailable = true; return false; }
            _buffer.print(F("{\"series\":["));
            _output = outputs->first();
            return true;
        }
        return false;
    }

                // query - select=[  ]

    if( ! server.hasArg(F("select"))) return false;
    if( ! (server.hasArg(F("begin")) && server.hasArg(F("end")) && server.hasArg(F("group")) )){
        _failReason = F("Missing begin, end or group.");
        return false;
    }
    if( ! (parseRange() && parseGroup() && parseOptions() && parseColumns())) return false;

    if(!_buffer.reserve(_header ? 64 : 24)){ _unavailable = true; return false; }
    trace(T_CSVquery,19);
    if(_header){
        _labels = true;
        _field = _columns;
        if(_format == formatJson) _buffer.printf_P(PSTR("{\"range\":[%u,%u],\"labels\":["), _begin, _end);
    } else if(_format == formatJson) _buffer.print('[');
    skipToData();
    _oldRec = new (std::nothrow) IotaLogRecord;
    if(_oldRec) _newRec = new (std::nothrow) IotaLogRecord;
    if(!_newRec){ _unavailable = true; return false; }
    // Verify both edges by serial. A key read can silently return a predecessor.
    uint32_t tail = History_log.lastKey(), first = Current_log.firstKey();
    if(!_timeOnly && tail && tail < first && _begin < first && _end > tail && History_log.isOpen()){
        if(!Current_log.isOpen() || History_log.hadReadError() || Current_log.hadReadError() ||
           History_log.readSerial(_oldRec, History_log.lastSerial()) ||
           Current_log.readSerial(_newRec, Current_log.firstSerial()) || _newRec->UNIXtime != first){
            _unavailable = true; return false;
        }
        _gapAfter = tail;
        constexpr size_t offset = offsetof(IotaLogRecord, logHours);
        _discontinuous = memcmp((uint8_t*)_oldRec + offset, (uint8_t*)_newRec + offset, sizeof(IotaLogRecord) - offset);
    }
    _newValid = readEndpoint(_newRec, _begin);
    if(expired()){ _timedOut = true; return false; }
    // A one-row client (notably Home Assistant) can still get a retryable
    // HTTP error. Keep both reads for readResult; never re-read after the 200.
    uint32_t end = nextGroup(_begin, _groupUnits, _groupMult);
    if(_begin < _end && (_limit == 1 || end == _end)){
        // The web handler can run just before the next datalog dispatch.
        uint32_t last = logLastKey();
        uint32_t now = UTCtime();
        uint32_t required = MIN(end, now);
        bool stalled = !_timeOnly && required > last && required - last > 2 * Current_log.interval();
        if(stalled || !_newValid || !readEndpoint(_oldRec, end)){
            _unavailable = true;
            return false;
        }
        _prefetched = true;
    }
    trace(T_CSVquery,20);
    _query = select;
    return true;
}

// Keep group boundaries independent of the result buffer. Before the oldest
// sample, explicitly read the first record rather than trusting OUT_OF_RANGE.
bool CSVquery::readEndpoint(IotaLogRecord* record, uint32_t key){
    record->UNIXtime = key;
    // For group=all starting in the gap, setup left Current's first record in _newRec.
    if(_timeOnly || (_gapAfter && key > _gapAfter && key < Current_log.firstKey())) return true;
    // Read the actual newest sample, not an OUT_OF_RANGE result buffer.
    uint32_t last = logLastKey();
    if(last && key > last) record->UNIXtime = last;
    uint32_t requested = record->UNIXtime;
    int rc = logReadKey(record);
    if(rc == IotaLog::OK && record->UNIXtime != requested) _roundedKey = key;
    if(rc == IotaLog::OUT_OF_RANGE && key < logFirstKey() && !expired()){
        record->UNIXtime = logFirstKey();
        rc = logReadKey(record);
    }
    bool valid = rc == IotaLog::OK && record->UNIXtime != 0;
    if(_gapAfter && requested == Current_log.lastKey() && record->serial != Current_log.lastSerial()) valid = false;
    record->UNIXtime = key;
    return valid;
}

// A rounded endpoint is a successful read, not a bad sector. Both adjacent
// subminute rows are empty, even the one that crosses the minute boundary.
double CSVquery::rowHours() const {
    uint32_t start = _oldRec->UNIXtime, end = _newRec->UNIXtime;
    if(_gapAfter && start < Current_log.firstKey() && end > _gapAfter){
        if(end < Current_log.firstKey()) return start < _gapAfter ? NAN : 0;
        if(start <= _gapAfter && _discontinuous) return NAN;
        if(start > _gapAfter && !_all) return end > Current_log.firstKey() ? NAN : 0;
    }
    if(end - start < 60 && (_roundedKey == start || _roundedKey == end)) return 0;
    return _newRec->logHours - _oldRec->logHours;
}

        // S34: with missing=skip, groups before the first record (history or current log) write nothing. For groups
        // of fixed length (seconds, minutes, hours), move begin forward over whole groups to the one that
        // holds the first record, instead of reading through years of them (the output is the same).

void    CSVquery::skipToData(){
    if( ! _missingSkip || _groupUnits > tUnitsHours || _groupMult <= 0) return;
    uint32_t first = logFirstKey();      // the history log's, when it's older
    if(first == 0 || _begin >= first) return;
    uint32_t length = _groupMult * (_groupUnits == tUnitsSeconds ? 1 : _groupUnits == tUnitsMinutes ? 60 : 3600);
    uint32_t target = first < _end ? first : _end;
    _begin += ((target - _begin) / length) * length;
}

        // begin and end, rounded inward to whole log intervals.

bool    CSVquery::parseRange(){
    _begin = parseTimeArg(server.arg(F("begin")));
    if(_begin % Current_log.interval()){
        uint32_t advance = Current_log.interval() - (_begin % Current_log.interval());
        // Five divides UINT32_MAX. Other log intervals need this guard.
        if(advance > UINT32_MAX - _begin) return false;
        _begin += advance;
    }
    _end = parseTimeArg(server.arg(F("end")));
    if(_end % Current_log.interval()){
        _end -= _end % Current_log.interval();
    }
    trace(T_CSVquery,10);
    return ! (_end == 0 || _begin == 0 || _end < _begin);
}

        // resolution (used by group=auto) and group: auto, all, or a count with a unit suffix
        // (a bare count is seconds and must be a multiple of 5).

bool    CSVquery::parseGroup(){
    if(server.hasArg(F("resolution"))){
        const String& arg = server.arg(F("resolution"));
        if(strcasecmp_P(arg.c_str(), PSTR("low")) == 0) _highRes = false;
        else if(strcasecmp_P(arg.c_str(), PSTR("high")) == 0) _highRes = true;
        else {
            _failReason = F("Invalid resolution");
            return false;
        }
    }

    trace(T_CSVquery,10);
    const String& group = server.arg(F("group"));
    if(group.length() > 12) return false;
    if(strcmp_P(group.c_str(), PSTR("auto")) == 0){
        static const uint16_t intervals[] PROGMEM = {5, 10, 15, 20, 30, 60, 120, 300, 600, 1200, 1800, 3600, 7200, 14400, 21600, 28800};
        uint32_t rawInterval = (_end - _begin) / (_highRes ? 800 : 400);
        _groupMult = 86400;
        for(size_t i = 0; i < sizeof(intervals) / sizeof(intervals[0]); ++i){
            uint16_t interval = pgm_read_word(&intervals[i]);
            if(rawInterval <= interval){
                _groupMult = interval;
                break;
            }
        }
        // History only has minute records, even if the range ends in Current.
        // A read-only card can have History alone.
        const uint32_t first = Current_log.firstKey();
        if(_groupMult < 60 && (!first || _begin < first)) _groupMult = 60;
        _groupUnits = tUnitsSeconds;
    } else if(strcmp_P(group.c_str(), PSTR("all")) == 0){
        _all = true;
        _coverage = server.hasArg(F("coverage")) && !strcmp_P(server.arg(F("coverage")).c_str(), PSTR("yes"));
        _groupMult = _end - _begin;
        _groupUnits = tUnitsSeconds;
    } else {
        static const char suffixes[] PROGMEM = "smhdwMy";      // in tUnits order
        _groupMult = MAX(1, group.toInt());
        char last = group.length() ? group[group.length() - 1] : 0;
        int unit = -1;
        for(int i = 0; i < 7 && unit < 0; i++){
            if(pgm_read_byte(suffixes + i) == last) unit = i;
        }
        if(_groupMult > INT32_MAX || (unit == tUnitsMinutes && _groupMult > INT32_MAX/60) ||
           (unit == tUnitsHours && _groupMult > INT32_MAX/3600) ||
           (unit >= tUnitsDays && _groupMult > 1000000)) return false;
        if(unit == tUnitsSeconds && _groupMult % 5 != 0){       // B120: 1s..4s gave an unterminated array
            _failReason = F("Invalid group");
            return false;
        }
        if(unit >= 0) _groupUnits = (tUnits)unit;
        else if(_groupMult > 0 && _groupMult % 5 == 0) _groupUnits = tUnitsSeconds;
        else {
            _failReason = F("Invalid group");
            return false;
        }
    }
    if((_begin % 60 == 0) && (_end % 60 == 0) && (_groupUnits != tUnitsSeconds || _groupMult % 60 == 0)){
        _integrations = true;
    }
    else if(_groupUnits == tUnitsSeconds && _begin >= Current_log.firstKey()){
        _integrations = true;
    }
    return true;
}

        // missing, header, format and limit.

bool    CSVquery::parseOptions(){
    if(server.hasArg(F("missing"))){
        const String& arg = server.arg(F("missing"));
        _missingSkip = strcasecmp_P(arg.c_str(), PSTR("skip")) == 0;
        _missingZero = strcasecmp_P(arg.c_str(), PSTR("zero")) == 0;
    }
    if(server.hasArg(F("header"))){
        const String& arg = server.arg(F("header"));
        if(strcasecmp_P(arg.c_str(), PSTR("yes")) == 0) _header = true;
        if(strcasecmp_P(arg.c_str(), PSTR("no")) == 0) _header = false;
    }
    if(server.hasArg(F("format"))){
        const String& arg = server.arg(F("format"));
        if(strcasecmp_P(arg.c_str(), PSTR("json")) == 0) _format = formatJson;
        else if(strcasecmp_P(arg.c_str(), PSTR("CSV")) == 0) _format = formatCSV;
        else {
            _failReason = F("Invalid format");
            return false;
        }
    }
    if(server.hasArg(F("limit"))){
        const String& arg = server.arg(F("limit"));
        if (strcasecmp_P(arg.c_str(), PSTR("none")) == 0) {
            _limit = -1;
        }
        else {
            _limit = arg.toInt();
            if(_limit == 0){
                _failReason = F("Invalid limit");
                return false;
            }
        }
    }
    trace(T_CSVquery,10);
    return true;
}

// The core owns the decoded argument. Split only the current element in
// scratch space, never copy or repeatedly move the remaining selector.
bool CSVquery::parseColumns(){
    const String& array = server.arg(F("select"));
    if(array.length() > 4096 || !array.length() || array[0] != '[' || array[array.length() - 1] != ']'){
        _failReason = F("Invalid select array");
        return false;
    }
    column** tail = &_columns;
    int columns = 0;
    const char* p = array.c_str() + 1;
    const char* end = array.c_str() + array.length() - 1;
    while(p < end){
        const char* start = p;
        while(p < end && *p != ',') ++p;
        size_t n = p - start;
        if(p < end) ++p;
        if(!n || *start == '.') continue;
        char element[129];
        if(n >= sizeof element || memchr(start, 0, n)) return false;
        memcpy(element, start, n);
        element[n] = 0;
        if(++columns > QUERY_MAX_COLUMNS){
            _failReason = F("Too many columns selected");
            return false;
        }
        column* col = new (std::nothrow) column;
        if(!col){ _unavailable = true; return false; }
        *tail = col;                                // linked before parsing, so ~CSVquery frees it on failure
        tail = &col->next;
        if( ! parseColumn(element, col)) return false;
        trace(T_CSVquery,17);
    }
    if( ! _columns){
        _failReason = F("No series selected");
        return false;
    }
    if(_columns->next == nullptr && _columns->source == 'T'){
        _timeOnly = true;
    }
    return true;
}

        // One element: the series (time, an input or an output) and its methods (time format;
        // units, which also set the decimals; dN for N decimals).

bool CSVquery::parseColumn(char* element, column* col){
    char* name = strsep(&element, ".");
    if(!strcasecmp_P(name, PSTR("time"))){
        col->source = 'T';
        col->timeFormat = iso;
        col->timeLocal = true;
    }
    if(col->source == ' '){
        trace(T_CSVquery,14);
        for(int j=0; j<maxInputs; j++){
            if(inputChannel[j]->isActive() && !strcmp(name, inputChannel[j]->_name)){
                col->source = 'I';
                col->unit = inputChannel[j]->_type == channelTypeVoltage ? Volts : Watts;
                col->input = inputChannel[j]->_channel;
                break;
            }
        }
    }
    if(col->source == ' '){
        trace(T_CSVquery,16);
        for(Script* script = outputs->first(); script; script = script->next()){
            if(!strcmp(name, script->name())){
                col->source = 'O';
                col->unit = script->unit();
                if(col->unit != Volts && col->unit != Watts) col->decimals = script->precision();
                col->script = script;
                break;
            }
        }
    }
    if(col->source == ' '){
        _failReason = String(F("Invalid series: ")) + name;
        return false;
    }

    struct unitMethod { char name[6]; units unit; int8_t decimals; };
    static const unitMethod unitMethods[] PROGMEM = {
        {"volts", Volts, 1}, {"watts", Watts, 1}, {"wh", Wh, 0}, {"amps", Amps, 1}, {"va", VA, 1},
        {"hz", Hz, 2}, {"pf", PF, 1}, {"var", VAR, 1}, {"varh", VARh, 0}
    };
    while(element){
        char* method = strsep(&element, ".");
        if(!method || !*method) continue;          // newlib: NULL, not "", after a trailing dot
        for(char* p = method; *p; ++p) *p = tolower((unsigned char)*p);

        if(col->source == 'T'){
            if(!strcmp_P(method, PSTR("local"))) col->timeLocal = true;
            else if(!strcmp_P(method, PSTR("utc"))) col->timeLocal = false;
            else if(!strcmp_P(method, PSTR("iso"))) col->timeFormat = iso;
            else if(!strcmp_P(method, PSTR("unix"))) col->timeFormat = unix;
            else {
                _failReason = String(F("invalid time method: ")) + method;
                return false;
            }
            continue;
        }
        bool found = false;
        for(const unitMethod& entry : unitMethods){
            unitMethod m;
            memcpy_P(&m, &entry, sizeof m);
            if(!strcmp(method, m.name)){
                col->unit = m.unit;
                col->decimals = m.decimals;
                found = true;
                break;
            }
        }
        if(found) continue;
        if(*method == 'd'){
            if(strlen(method) != 2 || method[1] < '0' || method[1] > '9') return false;
            col->decimals = method[1] - '0';
            continue;
        }
        _failReason = String(F("Invalid series method: ")) + method;
        return false;
    }
    return true;
}

bool    CSVquery::isJson(){
    return _format == formatJson;
}

String  CSVquery::failReason(){
    return _failReason.length() ? _failReason : String(F("unspecified"));
}

void CSVquery::formatISO8601(uint32_t epoch, char out[20]){
    uint32_t rem = epoch;
    uint32_t days = rem / 86400u;
    rem -= days * 86400u;
    uint32_t hh = rem / 3600u;
    rem -= hh * 3600u;
    uint32_t mm = rem / 60u;
    uint32_t ss = rem - mm * 60u;

    Civil::Date date = Civil::fromDays(days);
    uint32_t y = date.year, m = date.month, d = date.day;

    auto put2 = [](char* p, uint32_t v){
        uint32_t q = v / 10u;
        p[0] = char('0' + q);
        p[1] = char('0' + (v - q * 10u));
    };
    uint32_t yHi = y / 100u;
    put2(out + 0, yHi);
    put2(out + 2, y - yHi * 100u);
    out[4] = '-';
    put2(out + 5, m);
    out[7] = '-';
    put2(out + 8, d);
    out[10] = 'T';
    put2(out + 11, hh);
    out[13] = ':';
    put2(out + 14, mm);
    out[16] = ':';
    put2(out + 17, ss);
    out[19] = '\0';
}

//*****************************************************************************************
//                  Stream one label or result cell before moving to the next
//*****************************************************************************************
void CSVquery::buildField(){
    column* col = _field;
    _field = col->next;
    if(col != _columns){
        if(_format == formatJson) _buffer.print(',');
        else _buffer.print(F(", "));
    }
    if(_labels){
        if(_format == formatJson) _buffer.print('"');
        if(col->source == 'T') _buffer.print(F("Time"));
        else if(col->source == 'I') _buffer.print(inputChannel[col->input]->_name);
        else _buffer.print(col->script->name());
        if(_format == formatJson) _buffer.print('"');
        if(!_field){
            _labels = false;
            if(_format == formatJson) _buffer.print(F("],\r\n\"data\":["));
            else _buffer.print(F("\r\n"));
        }
        return;
    }
    bool valid = _rowValid;
    double elapsedHours = valid ? rowHours() : 0;
    if(col->source == 'T'){
        uint32_t epoch = col->timeLocal ? UTC2Local(_oldRec->UNIXtime) : _oldRec->UNIXtime;
        if(col->timeFormat == unix){
            _buffer.print(epoch);
        }
        else {
            trace(T_CSVquery,62);
            char out[22];
            if(_format == formatJson){
                out[0] = '"';
                formatISO8601(epoch, out + 1);
                out[20] = '"';
                _buffer.write(reinterpret_cast<const uint8_t*>(out), 21);
            } else {
                formatISO8601(epoch, out);
                _buffer.write(reinterpret_cast<const uint8_t*>(out), 19);
            }
        }
    }

    else if(!valid || elapsedHours <= 0 || !isfinite(elapsedHours)){
        trace(T_CSVquery,63);
        if(valid && _missingZero && elapsedHours == 0){
            _buffer.print('0');
        }
        else {
            _buffer.print(F("null"));
        }
    }

    else {
        trace(T_CSVquery,64);
        uint32_t start = _oldRec->UNIXtime; // Scripts need the counter's time, not the row label.
        if(_gapAfter && start > _gapAfter && start < Current_log.firstKey()) _oldRec->UNIXtime = Current_log.firstKey();
        double value = col->source == 'I'
            ? Script::runInput(col->input, _oldRec, _newRec, col->unit)
            : col->script->run(_oldRec, _newRec, col->unit);
        _oldRec->UNIXtime = start;
        trace(T_CSVquery,65);
        printValue(value, col->decimals);
    }

    if(!_field && _format == formatJson) _buffer.print(']');
}

void CSVquery::printValue(const double value, const int8_t decimals){
    if(!isfinite(value)){
        _buffer.print(F("null"));
        return;
    }
    char str[40];
    int len = snprintf_P(str, sizeof(str), PSTR("%#.*f"), decimals, value);
    if(len < 0 || len >= (int)sizeof(str)){     // too long to trim safely: print it whole
        _buffer.printf_P(PSTR("%.*f"), decimals, value);
        return;
    }
    while(str[--len] == '0');
    if(str[len] == '.') --len;
    str[len+1] = 0;
    _buffer.print(str);
}

//*****************************************************************************************
//                  readResult
//*****************************************************************************************
size_t  CSVquery::readResult(uint8_t* buf, int len){

    trace(T_CSVquery,20);
    switch (_query){

        default:
        case none: {
            return 0;
        }

        case show:
        case select: {

                    // Loop to fill caller buf
                    // Order is important to avoid boundary conditions.

            trace(T_CSVquery,40);
            int written = 0;
            while(true){
                trace(T_CSVquery,41);
                if(_buffer.failed){ _unavailable = true; return 0; }
                if((_query == show || (_field && !_labels)) && expired()){
                    _timedOut = true;
                    return written;
                }

                    // Transfer _buffer to caller buffer

                if(_buffer.available()){
                    trace(T_CSVquery,42);
                    int supply = _buffer.available();
                    int demand = len - written;
                    if(demand < supply){
                        supply = demand;
                    }
                    _buffer.read(buf+written, supply);
                    written += supply;
                    if(written == len){
                        trace(T_CSVquery,43);
                        return written;
                    }
                }

                    // If ended, just return zero 
                
                else if(_field) buildField();
                else if(_lastLine){
                    trace(T_CSVquery,44);
                    return written;
                }

                else if(_query == show){
                    const char* name;
                    PGM_P unitP;
                    if(_input < maxInputs){
                        auto* ch = inputChannel[_input++];
                        if(!ch->isActive()) continue;
                        name = ch->_name;
                        if(ch->_type == channelTypeVoltage) unitP = PSTR("Volts");
                        else if(ch->_type == channelTypePower) unitP = PSTR("Watts");
                        else continue;
                    } else if(_output){
                        name = _output->name();
                        unitP = reinterpret_cast<PGM_P>(_output->getUnits_P());
                        _output = _output->next();
                    } else {
                        _buffer.print(F("]}"));
                        _lastLine = true;
                        continue;
                    }
                    if(!_firstLine) _buffer.print(',');
                    _firstLine = false;
                    char unit[6];
                    strcpy_P(unit, unitP);
                    _buffer.printf_P(PSTR("{\"name\":\"%s\",\"unit\":\"%s\"}"), name, unit);
                }

                    // If at end of range, or limit reached
                    // Finish output stream and break.

                    // Leave room for a final frame. A peer can stall even on
                    // the continuation marker; WebStream enforces the hard cap.
                else if(_newRec->UNIXtime >= _end || _limit == 0 || rowDeadlineReached()){
                    trace(T_CSVquery,45);
                    bool timeUp = _newRec->UNIXtime < _end && _limit != 0;
                    if(timeUp && _format == formatJson && ! _header){
                        _timedOut = true;               // a bare array can't carry a marker: fail the transfer
                        _lastLine = true;
                        return written;
                    }
                    if(_format == formatJson){
                        _buffer.print(']');
                    }
                    if(_newRec->UNIXtime < _end){
                        if(_format == formatCSV){
                            if(timeUp){
                                _buffer.printf_P(PSTR("\r\nLimit exceeded at %u (time limit)"), unsigned(_newRec->UNIXtime));   // same prefix as the row limit
                            } else {
                                _buffer.printf_P(PSTR("\r\nLimit exceeded at %u"), unsigned(_newRec->UNIXtime));
                            }
                        }
                        else if(_header){
                            _buffer.printf_P(PSTR(",\"limit\":%u"), unsigned(_newRec->UNIXtime));
                            if(timeUp) _buffer.print(F(",\"timeout\":true"));
                        }
                    }
                    if(_format == formatJson && _header){
                        if(_coverage){
                            // group=all prefetched both endpoints before sending the header.
                            // A rounded History key does not describe the requested span.
                            _buffer.print(F(",\"measuredSeconds\":"));
                            column* data = _columns;
                            while(data && data->source == 'T') data = data->next;
                            double seconds = _rowValid ? rowHours() * 3600 : -1;
                            if(data && !_roundedKey && seconds >= 0 && seconds <= UINT32_MAX){
                                _buffer.print(uint32_t(seconds + 0.5));
                            } else _buffer.print(F("null"));
                        }
                        _buffer.print('}');
                    }
                    _lastLine = true;
                }

                    // Process next group

                else {
                    trace(T_CSVquery,50);

                        // Age the log record
                    
                    IotaLogRecord* swapRec = _oldRec;
                    _oldRec = _newRec;
                    _newRec = swapRec;

                        // Read group end record

                    bool oldValid = _newValid;
                    trace(T_CSVquery,51);
                    _newValid = _prefetched || readEndpoint(_newRec, nextGroup(_oldRec->UNIXtime, _groupUnits, _groupMult));
                    _prefetched = false;
                    // A lost boundary invalidates both adjacent groups. Allow
                    // that pair to recover, but stop on a third bad group.
                    bool valid = oldValid && _newValid;
                    _rowValid = valid;
                    if(valid) _badGroups = 0;
                    else if(++_badGroups >= 3){
                        _unavailable = true;
                        _lastLine = true;
                    }

                        // Belt and suspenders,
                        // Make sure we are moving forward.

                    if(_newRec->UNIXtime <= _oldRec->UNIXtime){
                        trace(T_CSVquery,52);
                        _lastLine = true;
                    }

                        // If there is data or not skipping missing data, 
                        // Generate a line.             

                    double hours = valid ? rowHours() : 0;
                    if(_timeOnly || !valid || !_missingSkip || hours != 0){
                        _skipped = 0;
                        trace(T_CSVquery,53);    
                        if( ! _firstLine){
                            if(_format == formatJson){
                                _buffer.print(',');
                            }
                            if(_format == formatCSV){
                                _buffer.print("\r\n");
                            }
                        }

                        if(_format == formatJson){
                            _buffer.print('[');
                        }
                        trace(T_CSVquery,54);    
                        _field = _columns;
                        if(_limit > 0) --_limit;
                        _firstLine = false;
                    }
                    else if(++_skipped % 256 == 0){
                        yield();                // S34: skipping years of empty groups writes nothing for a long time
                    }
                }
            }
        }
    }
}

enum class CalendarUse { Relative, Exact, Group };

// Zero is already the invalid-range sentinel in parseRange. Check before
// narrowing, including for Z dates, and reject wrap in the local offset.
static uint32_t calendarSeconds(struct tm* calendar, bool local, CalendarUse use = CalendarUse::Relative){
    // Limit the incoming day/week count: newlib walks months to normalize
    // tm_mday. Other fields (e.g. hours) can still carry days into it.
    if(calendar->tm_mday < -50000 || calendar->tm_mday > 50000) return 0;
    time_t seconds = mktime(calendar);
    if(seconds < 0 || seconds > UINT32_MAX) return 0;
    uint32_t epoch = uint32_t(seconds);
    if(!local) return epoch;
    uint32_t utc = UTCtime(epoch);
    if(timezoneRule && use != CalendarUse::Relative){
        uint32_t wall = UTC2Local(utc);
        if(wall != epoch){
            if(use == CalendarUse::Exact) return 0; // nonexistent ISO time
            // The two possible offsets bracket a skipped midnight. Find the
            // transition itself, even if the jump began on the previous day.
            int64_t other = int64_t(utc) + epoch - wall;
            if(other < 0 || other > UINT32_MAX) return 0;
            uint32_t lo = MIN(utc, uint32_t(other)), hi = MAX(utc, uint32_t(other));
            while(hi - lo > 1){
                uint32_t mid = lo + (hi - lo) / 2;
                if(UTC2Local(mid) < epoch) lo = mid;
                else hi = mid;
            }
            utc = hi;
        }
    }
    uint32_t delta = utc > epoch ? utc - epoch : epoch - utc;
    return delta > 86400 ? 0 : utc;
}

uint32_t CSVquery::nextGroup(uint32_t time, tUnits units, uint32_t inc){
    time_t result;

    if(units == tUnitsSeconds){
        result = time_t(time) + inc;
        if(_missingSkip && _gapAfter && time > _gapAfter && result < Current_log.firstKey() && inc){
            result = Current_log.firstKey() - (Current_log.firstKey() - time) % inc;
        }
    }
    else if(units == tUnitsMinutes){
        result = time_t(time) + (60 * inc) - (time % 60);
    }
    else if(units == tUnitsHours){
        result = time_t(time) + (3600 * inc) - (time % 3600);
    }
    else {
        time_t local = UTC2Local(time);
        _tm = gmtime(&local);
        _tm->tm_hour = _tm->tm_min = _tm->tm_sec = 0;
        if(units == tUnitsDays){
            _tm->tm_mday += inc;
        } 
        else if(units == tUnitsWeeks){
            _tm->tm_mday += (7 * inc) - (_tm->tm_wday);
        } 
        else if(units == tUnitsMonths){
            _tm->tm_mon += inc;
            _tm->tm_mday = 1; 
        } 
        else if(units == tUnitsYears){
            _tm->tm_year += inc;
            _tm->tm_mon = 0;
            _tm->tm_mday = 1; 
        }
        result = calendarSeconds(_tm, true, CalendarUse::Group);
    }
    // A final partial group can end before the next representable boundary.
    // Never send a wrapped or stationary key to readEndpoint.
    return result > time && result < _end ? uint32_t(result) : _end;
}

//*****************************************************************************************
//
//      parseTimeArg - parse and interpret time argument
//
//      Can be:
//  
//      UNIX time value in seconds (10 char) or ms (13 char).  Interpreted as local time
//
//      Date/time as YYYY [-MM [-DD [THH [:MM [:SS [Z]]]]]]
//                   Interpreted as local time unless ends with "Z"
//      
//      Relative local time expression:
//          base time [modifier [modifier....]]
//          base time is start of current:  y   year
//                                          M   month
//                                          w   week
//                                          d   day
//                                          h   hour
//                                          m   minute
//                                          s   last 5 seconds (equivalent to "now")
//
//          modifiers are:  +/- N period where:
//                                          y   years
//                                          M  months   
//                                          w   weeks
//                                          d   days
//                                          h   hours
//                                          m   minutes
//                                          s   seconds (N is mult of 5)    
//
//          examples period begin and end:
//          
//                                      begin       end
//          today                       d           s
//          last hour                   s-1h        s
//          last 12 hours               s-12h       s
//          yesterday                   d-1d        d
//          month to date               M           s
//          past two weeks              w-2w        w
//          last 6 whole months         M-6M        M
//          last 6 months               s-6m        s
//          last day of last month      M-1d        M
//
//          This method can be very powerful and honors DST.  It is also independent of
//          browser time zone, using the IoTaWatt time zone.      
//
//*****************************************************************************************
uint32_t CSVquery::parseTimeArg(const String& timeArg){
    if(timeArg.length() > 31 || timeArg.length() != strlen(timeArg.c_str())) return 0;
    char arg[32];
    strncpy(arg, timeArg.c_str(), 31);
    arg[31] = 0;
    char* ptr = arg;

        // Check for UNIXtime. 

    while(*ptr >= '0' && *ptr <= '9') ++ptr;
    size_t digits = ptr - arg;
    if(!*ptr && (digits == 10 || digits == 13)){
        uint32_t seconds;
        return parseUnixSeconds(arg, 10, seconds) ? seconds : 0;
    }
    if(digits && digits != 4) return 0;

        // Check for date

    ptr = arg;
     
    if(digits == 4){
        int year = parseInt(&ptr);
        if(year < 2000 || year > 2106) return 0;
        // Explicit dates must exist. Only relative modifiers and group
        // boundaries should roll an out-of-month day into the next month.
        struct tm date{};
        date.tm_year = year - 1900;
        date.tm_mday = 1;
        auto field = [&](char separator, int& value){
            if(*ptr != separator) return false;
            ++ptr;
            value = parseInt(&ptr);
            return true;
        };
        if(field('-', date.tm_mon)){
            if(date.tm_mon < 1 || date.tm_mon > 12) return 0;
            --date.tm_mon;
            if(field('-', date.tm_mday)){
                if(date.tm_mday < 1 || date.tm_mday > Civil::monthLength(year, date.tm_mon + 1)) return 0;
                if(field('T', date.tm_hour)){
                    if(field(':', date.tm_min)) field(':', date.tm_sec);
                    if(date.tm_hour < 0 || date.tm_hour > 24 || date.tm_min < 0 || date.tm_min > 59 ||
                       date.tm_sec < 0 || date.tm_sec > 59 || (date.tm_hour == 24 && (date.tm_min || date.tm_sec))) return 0;
                }
            }
        }
        if(!*ptr) return calendarSeconds(&date, true, CalendarUse::Exact);
        if(*ptr == 'Z' && !ptr[1]) return calendarSeconds(&date, false);
        return 0;
    }

        // Check for starting identifier

    ptr = arg;
    bool elapsed = timezoneRule && (*ptr == 's' || *ptr == 'm' || *ptr == 'h');
    const time_t now = UTCtime();
    time_t local = UTC2Local(now);
    _tm = gmtime(&local);
    _tm->tm_sec -= _tm->tm_sec % 5;
    switch (*ptr){
        default: return 0;
        case 'y': _tm->tm_mon = 0;
        case 'M': _tm->tm_mday = 1;
        case 'd': _tm->tm_hour = 0;
        case 'h': _tm->tm_min = 0;
        case 'm': _tm->tm_sec = 0;
                  break;
        case 's': break;
        case 'w': _tm->tm_mday -= _tm->tm_wday;
                  _tm->tm_hour = 0;
                  _tm->tm_min = 0;
                  _tm->tm_sec = 0;
                  break;
    }
    ptr++;
    
        // Process any modifiers

    while(*ptr != 0){
        if(*ptr == ' '){
            *ptr = '+';
        }
        if(*ptr != '-' && *ptr != '+') return 0;
        long mult = strtol(ptr, &ptr, 10);
        if(mult == 0 || mult > INT32_MAX/16 || mult < INT32_MIN/16) return 0;
        switch (*ptr){
            default: return 0;
            case 'y': elapsed = false; _tm->tm_year += mult; break;
            case 'M': elapsed = false; _tm->tm_mon += mult; break;
            case 'w': elapsed = false; _tm->tm_mday += 7 * mult; break;
            case 'd': elapsed = false; _tm->tm_mday += mult; break;
            case 'h': _tm->tm_hour += mult; break;
            case 'm': _tm->tm_min += mult; break;
            case 's': _tm->tm_sec += mult - (mult % 5); break;
        }
        ptr++;
    }
    // Round locally (including half-hour zones), but apply elapsed offsets
    // in UTC. Keep the offset at now, not the one at the target wall time:
    // a local round trip would lose the first pass through a repeated hour.
    if(elapsed) _tm->tm_min += (now - local) / 60;
    const bool date = *arg == 'd' || *arg == 'w' || *arg == 'M' || *arg == 'y';
    return calendarSeconds(_tm, !elapsed, date ? CalendarUse::Group : CalendarUse::Relative);
}

int    CSVquery::parseInt(char** ptr){
    // No signs, empty fields or narrowing of an overflowing strtoul result.
    int n = 0;
    if(**ptr < '0' || **ptr > '9') return -1;
    while(**ptr >= '0' && **ptr <= '9'){
        if(n > 999) return -1;
        n = 10 * n + *(*ptr)++ - '0';
    }
    return n;
}
