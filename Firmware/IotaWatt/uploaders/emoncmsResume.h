#pragma once
// P0-6: the newest input time in Emoncms' /input/get?node= reply, read as it arrives.
//
// The reply lists every input on the node, with its description and process list, not only the
// outputs IoTaWatt posts, so its size has no useful bound: 60 plain inputs are already 4.7 KB. The
// transport holds at most HTTP_DEFAULT_RX_LIMIT unread bytes, so the uploader feeds each segment here
// from the request's onData() and keeps only this state. The rules are the ones the whole-reply parse
// used: each "time" key's value is a decimal UNIX time or null, followed by ',' or '}'; an object
// value is an input named "time"; anything else (a string, a sign, an 11th digit, a cut-off value)
// makes the reply invalid, so the uploader asks again rather than resume from a wrong cursor.
// Include after Arduino.h (PROGMEM, pgm_read_byte): IotaWatt.h, or host_uploader_deps.h on the host.
#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include "unixSeconds.h"

static const char emoncmsTimeKey[] PROGMEM = "\"time\"";                 // flash: static RAM is the heap
static const char emoncmsNoNode[] PROGMEM = "\"Node does not exist\"";
static const char emoncmsNull[] PROGMEM = "null";

class EmoncmsResumeScan {
  public:
    void reset(){ *this = EmoncmsResumeScan(); }
    void feed(const char* text, size_t length){ while(length--) step(*text++); }
    bool finish() const { return _state == Key || _state == Colon; }     // whole reply valid
    uint32_t latest() const { return _latest; }                          // newest time, 0 if none
    bool nodeMissing() const { return _prefix == sizeof(emoncmsNoNode) - 1; }  // "Node does not exist"

  private:
    enum : uint8_t { Key, Colon, Value, Null, Digits, After, Bad } _state = Key;
    uint8_t _match = 0;             // characters of emoncmsTimeKey (Key) or emoncmsNull (Null) matched
    uint8_t _prefix = 0;            // leading characters of emoncmsNoNode matched; 0xFF once it can't be
    uint8_t _digits = 0;
    char _digit[10];
    uint32_t _stamp = 0;
    uint32_t _latest = 0;

    void step(char c){
        if(_prefix < sizeof(emoncmsNoNode) - 1) _prefix = c == (char)pgm_read_byte(emoncmsNoNode + _prefix) ? _prefix + 1 : 0xFF;
        bool space = isspace((unsigned char)c);
        switch(_state){
            case Key: break;
            case Colon:
                if(space) return;
                if(c == ':'){ _state = Value; return; }
                _state = Key;               // the key's text, not a key: keep looking from here
                break;
            case Value:
                if(space) return;
                if(c == '{'){ _state = Key; return; }       // an input named "time"
                if(c == 'n'){ _state = Null; _match = 1; return; }
                if(c >= '0' && c <= '9'){ _state = Digits; _digits = 0; break; }
                _state = Bad;
                return;
            case Null:
                if(c != (char)pgm_read_byte(emoncmsNull + _match)){ _state = Bad; return; }
                if(++_match == 4){ _stamp = 0; _state = After; }
                return;
            case Digits: break;
            case After: break;
            case Bad: return;
        }
        if(_state == Digits){
            if(c >= '0' && c <= '9'){
                if(_digits == sizeof _digit){ _state = Bad; return; }
                _digit[_digits++] = c;
                return;
            }
            if(!parseUnixSeconds(_digit, _digits, _stamp)){ _state = Bad; return; }
            _state = After;
        }
        if(_state == After){
            if(space) return;
            if(c != ',' && c != '}'){ _state = Bad; return; }
            if(_stamp > _latest) _latest = _stamp;
            _state = Key;
            _match = 0;
            return;
        }
        if(c == (char)pgm_read_byte(emoncmsTimeKey + _match)){     // _state == Key
            if(++_match == sizeof(emoncmsTimeKey) - 1){ _state = Colon; _match = 0; }
        }
        else _match = c == '"' ? 1 : 0;
    }
};
