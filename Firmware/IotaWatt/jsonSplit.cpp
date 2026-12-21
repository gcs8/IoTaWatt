#include "sdMedia.h"
// Split JSON into sections to avoid retaining a full document tree on the device.
#ifdef IOTAWATT_HOST_TEST
#include "host_iotawatt.h"           // host unit tests (Firmware/test/shim)
#include "host_xbuf.h"
#include "jsonUtil.h"
#else
#include "IotaWatt.h"
#endif

/**************************************************************************************************
 * JsonSummary, JsonDetail
 * 
 * The config file can be too big to parse into Json dynamically.
 * JsonSummary produces a summary json file to the depth specified. Objects or arrays at greater 
 * depth are represented by a JsonArray with the position and condensed (no whitespace) length.
 * JsonDetail will return the condensed object or array in a char*.
 * ************************************************************************************************/
// The initial slash was consumed. Respect the logical payload end, not
// the unused tail of a slot. A line comment can end at EOF; a block cannot.
template<class Reader>
static bool skipComment(Reader& file){
    if(!file.available()) return false;
    int kind = file.read();
    if(kind != '/' && kind != '*') return false;
    int prev = 0;
    while(file.available()){
        int c = file.read();
        if(c <= 0) return false;
        if(kind == '/' ? c == '\n' : prev == '*' && c == '/') return true;
        prev = c;
    }
    return kind == '/';
}

template<class Reader>
static String summarize(Reader& file, int depth, bool raw){
    int     level = -1;
    char    delim[20];
    char    _char;
    bool    string = false;
    bool    escape = false;
    bool    gap = false;           // raw: whitespace or a comment since the last token byte
    int     varBeg = 0;
    int     varLen = 0;
    xbuf    JsonOut;
    
    while(file.available()){
        int c = file.read();
        if(c <= 0) return String();
        _char = c;
        if(escape){
          varLen++;
          escape = false;
        }
        else {
            varLen++;
            if(string){
                if(_char == '\"'){
                    string = false;
                }
                else if(_char == '\\'){
                    escape = true;
                }
            }
            else if(raw && c == '/'){
                if(!skipComment(file)) return String();
                gap = true;
                continue;
            }
            else if(isspace(c)){
                gap = raw;
                varLen--;
                continue;
            } 
            else if(_char == '\"'){
                string = true;
            }
            else if(_char == '{'){
                if(level + 1 >= (int)sizeof(delim)) return String();    // nested too deep: not a usable file
                delim[++level] = '}';
                if(level == depth){
                    varBeg = file.position()-1;
                    varLen = 0;
                }
            }
            else if(_char == '['){
                if(level + 1 >= (int)sizeof(delim)) return String();
                delim[++level] = ']';
                if(level == depth){
                    varBeg = file.position()-1;
                    varLen = 0;
                }
            }
            else if(level >= 0 && _char == delim[level]){         // was delim[-1] before any opening bracket
                level--;
                if(level == depth - 1){
                    JsonOut.printf_P(PSTR("[%d,%d"), varBeg, raw ? int(file.position()) - varBeg : varLen+1);
                    _char = ']';
                }
            }
        }
        // Never join adjacent tokens: "1 2" must not become "12".
        if(level < depth){
            if(gap) JsonOut.print(' ');
            JsonOut.print(_char);
        }
        gap = false;
        if(level < 0){
            while(file.available()){
                int tail = file.read();
                if(tail == '/'){
                    if(!skipComment(file)) return String();
                } else if(tail < 0 || !isspace(tail)) return String();
            }
            return JsonOut.readString();
        }
    }
    return String();
}

String JsonSummary(File file, int depth){ return summarize(file, depth, false); }

// Limit the parser to the published payload (never the unused slot tail).
// Locations are absolute file offsets so callers can seek one section at a time.
String configSummary(SdMedia::Stream file, size_t end){
    struct Reader {
        SdMedia::Stream& file;
        size_t end;
        bool available() const { return file.position() < end; }
        int read(){ return file.read(); }
        unsigned position() const { return file.position(); }
    } reader{file,end};
    return summarize(reader, 1, true);
}

// A filter that skips values in ArduinoJson also skips validation of their
// escapes and numbers. Instead walk the containers without building a tree,
// and pass scalar tokens to ArduinoJson. One lookahead, bounded nesting.
namespace {
struct SectionReader {
    SdMedia::Stream& file;
    size_t end;
    int c;
    void advance(){ c = file.position() < end ? file.read() : -1; }
    bool space(){
        while(c >= 0){
            if(isspace(c)){ advance(); continue; }
            if(c != '/') return true;
            advance();
            if(c == '/'){
                while(c >= 0 && c != '\n') advance();
            } else if(c == '*'){
                advance();
                do {
                    if(c < 0) return false;
                    int prev = c; advance();
                    if(prev == '*' && c == '/') break;
                } while(true);
                advance();
            } else return false;
        }
        return false;
    }
    bool quoted(){
        if(c != '"') return false;
        advance();
        while(c != '"'){
            if(c < 32) return false;
            if(c == '\\'){
                advance();
                if(c == 'u'){
                    for(int i=0;i<4;++i){ advance(); if(c < 0 || !isxdigit(c)) return false; }
                } else if(c <= 0 || !strchr("\"\\/bfnrt", c)) return false;
            }
            advance();
        }
        advance();
        return true;
    }
    // Keep the token buffer and JsonDocument out of every recursive frame.
    __attribute__((noinline)) bool scalar(){
        if(c == '"') return quoted();
        // A root value can parse successfully with trailing junk. Frame it
        // so ArduinoJson must consume the entire scalar before the ']'.
        char token[66] = {'['}; unsigned n=1;
        while(c > 0 && !isspace(c) && c != ',' && c != ']' && c != '}' && c != '/'){
            if(n == sizeof(token)-2) return false;
            token[n++] = c; advance();
        }
        token[n++] = ']';
        token[n] = 0;
        JsonDocument value;
        return n > 2 && !deserializeJson(value, token) && value.size() == 1;
    }
    bool container(unsigned depth){
        if(depth >= ARDUINOJSON_DEFAULT_NESTING_LIMIT) return false;
        bool object = c == '{';
        int close = object ? '}' : ']';
        advance();
        if(!space()) return false;
        if(c != close){
            for(;;){
                if(object){
                    if(!quoted() || !space() || c != ':') return false;
                    advance(); if(!space()) return false;
                }
                if(c == '{' || c == '['){ if(!container(depth+1)) return false; }
                else if(!scalar()) return false;
                if(!space()) return false;
                if(c == close) break;
                if(c != ',') return false;
                advance(); if(!space()) return false;
            }
        }
        advance();
        return true;
    }
};
}

bool validSection(SdMedia::Stream file, size_t start, size_t n, bool array, bool object){
    if(!file.seek(start)) return false;
    SectionReader reader{file, start+n, -1};
    reader.advance();
    if((reader.c != '[' && reader.c != '{') || (array && reader.c != '[') || (object && reader.c != '{')) return false;
    return reader.container(0) && file.position() == start+n && reader.c == -1;
}

char*  JsonDetail(File file, JsonArray locator){
    bool    string = false;
    bool    escape = false;
    int segLen = jInt<int>(locator[1]);
    if(segLen < 2 || (unsigned)segLen > file.size() || !file.seek(jInt<int>(locator[0]))) return nullptr;
    char* out = new(std::nothrow) char[segLen+1];
    if(!out) return nullptr;
    for(int i=0; i<segLen;){
        int c = file.read();
        if(c <= 0){ delete[] out; return nullptr; }
        char _char = c;
        if( ! string && isspace(c)) continue;
        if(escape){
            escape = false;
        }
        else if(string){
            if(_char == '\"'){
                string = false;
            }
            else if(_char == '\\'){
                escape = true;
            }
        }
        else if(_char == '\"'){
            string = true;
        }
        out [i++] = _char;
    }
    out[segLen] = 0;
    return out;
}
