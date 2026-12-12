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
template<class Reader>
static String summarize(Reader& file, int depth, bool raw){
    int     level = -1;
    char    delim[20];
    char    _char;
    bool    string = false;
    bool    escape = false;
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
            else if(isspace(c)){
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
        if(level < depth) JsonOut.print(_char);
        if(level < 0){
            while(file.available()){
                int tail = file.read();
                if(tail < 0 || !isspace(tail)) return String();
            }
            return JsonOut.readString();
        }
    }
    return String();
}

String JsonSummary(File file, int depth){ return summarize(file, depth, false); }

// The memory reader records raw spans: validate them before applying any
// section, then terminate them in place instead of holding a second copy.
String configSummary(const String& text){
    struct Reader {
        const String& text;
        unsigned pos = 0;
        bool available() const { return pos < text.length(); }
        int read(){ return (unsigned char)text[pos++]; }
        unsigned position() const { return pos; }
    } reader{text};
    return summarize(reader, 1, true);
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
