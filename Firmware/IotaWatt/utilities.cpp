#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"         // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "sdDelete.h"

/**************************************************************************************************
 * Case insensitive string compare.  Works just like strcmp() just case insensitive 
 * ************************************************************************************************/
int strcmp_ci(const char* str1, const char* str2){
    const char* char1 = str1;
    const char* char2 = str2;
    while(*char1 || *char2){
        if(*(char1++) != *(char2++)){
            if(toupper(*(char1-1)) > toupper(*(char2-1))) return +1;
            if(toupper(*(char1-1)) < toupper(*(char2-1))) return -1;
        }
    }
    return 0;
}

/**************************************************************************************************
 * allocate a char* array, copy the argument data to it, and return the pointer. 
 * ************************************************************************************************/
char* charstar(const __FlashStringHelper * str1, const char *str2){
  int len1 = strlen_P((PGM_P)str1);
  int len2 = str2 ? strlen(str2) : 0;
  char* ptr = new char[len1 + len2 +1];
  strcpy_P(ptr, (PGM_P)str1);
  if(str2){
      strcpy(ptr + len1, str2);
  }  
  return ptr;
}

char* charstar(const char* str1, const char *str2){
  int len1 = str1 ? strlen(str1) : 0;
  int len2 = str2 ? strlen(str2) : 0;
  if(len1 + len2){
    char* ptr = new char[len1 + len2 +1];
    if(str1){
        strcpy(ptr, str1);
    }
    if(str2){
        strcpy(ptr + len1, str2);
    }  
    return ptr;
  }
  return nullptr;
}

char* charstar(String str){
  return charstar(str.c_str());
}

char* charstar(const char str){
  char* ptr = new char[2];
  ptr[0] = str;
  ptr[1] = 0;
  return ptr;
}

/**************************************************************************************************
 * Convert the input to a hex string (stack buffer or String wrapper).
 * ************************************************************************************************/

void bin2hex(const uint8_t* in, size_t len, char* out){
  for(size_t i = 0; i < len; ++i){
    uint8_t b = in[i];
    uint8_t hi = b >> 4;
    uint8_t lo = b & 0x0f;
    out[i * 2]     = char(hi < 10 ? '0' + hi : 'a' + (hi - 10));
    out[i * 2 + 1] = char(lo < 10 ? '0' + lo : 'a' + (lo - 10));
  }
  out[len * 2] = '\0';
}

String bin2hex(const uint8_t* in, size_t len){
  String out;
  if(!len) return out;
  char tmp[65];
  if(len <= 32){
    bin2hex(in, len, tmp);
    out.concat(tmp, len * 2);
    return out;
  }
  for(size_t i = 0; i < len; i += 32){
    size_t n = len - i;
    if(n > 32) n = 32;
    bin2hex(in + i, n, tmp);
    if(!out.concat(tmp, n * 2)) return String();
  }
  return out;
}

static inline uint8_t hexNibble(char c){
  if(c >= '0' && c <= '9') return uint8_t(c - '0');
  if(c >= 'a' && c <= 'f') return uint8_t(c - 'a' + 10);
  if(c >= 'A' && c <= 'F') return uint8_t(c - 'A' + 10);
  return 0;
}

void hex2bin(uint8_t* out, const char* in, size_t len){
  for(size_t i = 0; i < len; ++i){
    uint8_t hi = hexNibble(in[i * 2]);
    uint8_t lo = hexNibble(in[i * 2 + 1]);
    out[i] = uint8_t((unsigned(hi) << 4) | unsigned(lo));
  }
}

/**************************************************************************************************
 * Convert the contents of an xbuf to base64
 * ************************************************************************************************/
void base64encode(xbuf* buf){ 
  trace(T_base64,10);  
  char* base64codes = new char[72];
  if( ! base64codes){
      trace(T_base64,11);
  }
  strcpy_P(base64codes, base64codes_P);
  size_t supply = buf->available();
  uint8_t in[3];
  uint8_t out[4];
  trace(T_base64,14,supply);
  while(supply >= 3){
    buf->read(in,3);
    out[0] = (uint8_t) base64codes[in[0]>>2];
    out[1] = (uint8_t) base64codes[(in[0]<<4 | in[1]>>4) & 0x3f];
    out[2] = (uint8_t) base64codes[(in[1]<<2 | in[2]>>6) & 0x3f];
    out[3] = (uint8_t) base64codes[in[2] & 0x3f];
    buf->write(out, 4);
    supply -= 3;
  }
  trace(T_base64,15,supply);
  if(supply > 0){
    in[0] = in[1] = in[2] = 0;
    buf->read(in,supply);
    out[0] = (uint8_t) base64codes[in[0]>>2];
    out[1] = (uint8_t) base64codes[(in[0]<<4 | in[1]>>4) & 0x3f];
    out[2] = (uint8_t) base64codes[(in[1]<<2 | in[2]>>6) & 0x3f];
    out[3] = (uint8_t) base64codes[in[2] & 0x3f];
    if(supply == 1) {
      out[2] = out[3] = (uint8_t) '=';
    }
    else if(supply == 2){
      out[3] = (uint8_t) '=';
    }
    buf->write(out, 4);
  }
  trace(T_base64,16);
  delete[] base64codes;
}

String base64encode(const uint8_t* in, size_t len){
  trace(T_base64,0,len);
  if(len <= 0){
     trace(T_base64,1);
     return String("");
  }
  xbuf work(128);
  work.write(in, len);
  trace(T_base64,3,len);
  base64encode(&work);
  trace(T_base64,4);
  String result = work.readString(work.available());
  return result;
}



/**************************************************************************************************
 *     Date/Time conversions between unixtime and YYYYMMDD format                                                                 *  
 * ************************************************************************************************/

/**************************************************************************************************
 *     Unixtime() - Convert year,month,day [,hour [,min [,sec]]] to Unixtime                                                                 *  
 * ************************************************************************************************/
static const uint16_t kMonth2Date[13] PROGMEM = {0,31,59,90,120,151,181,212,243,273,304,334,365};
static const uint16_t kMonth2LeapDate[13] PROGMEM = {0,31,60,91,121,152,182,213,244,274,305,335,366};

uint32_t Unixtime(int year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute, uint8_t second){
    // P0-6: month 0 read kMonth2Date[-1]; day 0 gave the previous day (a garbled PVOutput date).
    if(year < 1970 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59 ) return 0;
    uint32_t unixdays = (year-1970) * 365 + ((year-1969)/4);
    unixdays += pgm_read_word(&kMonth2Date[month-1]) + (day-1) + ((year % 4 == 0 && month > 2) ? 1 : 0);
    return unixdays * 86400 + hour * 3600 + minute * 60 + second;
}

/**************************************************************************************************
 *     datef(unixtime, format) Generate formatted date/time string.                                                               *  
 * ************************************************************************************************/
String datef(uint32_t unixtime, const char* format){
    char defaultFmt[18];
    if(!format){
        strcpy_P(defaultFmt, PSTR("MM/DD/YY hh:mm:ss"));
        format = defaultFmt;
    }
    char formatChar[7];
    strcpy_P(formatChar, PSTR("YMDhms"));
    int value[6];                                           // YMDHMS
    uint32_t daytime = unixtime % 86400;                    // Get time of day
    value[3] = daytime / 3600;                              // Extract hour
    value[4] = (daytime % 3600) / 60;                       // Extract minute
    value[5] = daytime % 60;                                // extract second
    unixtime /= 86400;                                      // Convert from seconds to days
    unixtime += 365;                                        // Relative to 1969 - start of quadrenial ending with leap year       
    value[0] = 4 * (unixtime / 1461) + 1969;                // Absolute year at end of last whole quadrenial
    unixtime = unixtime % 1461;                             // Days after last whole quadrenial (-1)
    int month = 0;
    if(unixtime < 1095){                                    // Ends in one of first three non-leapyears
        value[0] += unixtime / 365;                             // Add whole years
        unixtime = unixtime % 365;                          // Days in last year (-1)
        while(unixtime >= pgm_read_word(&kMonth2Date[++month]));              // Lookup month
        value[2] = unixtime - pgm_read_word(&kMonth2Date[month-1]) + 1;      // Compute residual days
    } else {                                                // Ends in leap year
        value[0] += 3;                                      // Count three good years    
        unixtime -= 1095;                                   // Days in last year (-1)    
        while(unixtime >= pgm_read_word(&kMonth2LeapDate[++month]));          // Lookup month in leapyear
        value[2] = unixtime - pgm_read_word(&kMonth2LeapDate[month-1]) + 1;  // Compute residual days
    }
    value[1] = month;

        // Construct output string

    char str[30];
    char* out = str;
    const char* in = format;
    while(*in){
        if(const char* f = strchr(formatChar, *in)){
            int ndx = f - formatChar;
            int len = 0;
            while(*in == *(in+1+len++));
            if(len == 1){
                out += sprintf_P(out, PSTR("%d"), value[ndx] % 100);
            }
            else if(len == 2){
                out += sprintf_P(out, PSTR("%02d"), value[ndx] % 100);
            } 
            else {
                out += sprintf_P(out, PSTR("%0*d"), len, value[ndx]);
            }
            in += len;
        } else {
            *(out++) = *(in++);
        }
    }
    *out = 0;
    return String(str);
}

String localDateString(uint32_t UNIXtime){
    return datef(UTC2Local(UNIXtime));
}

uint32_t YYYYMMDD2Unixtime(const char* YYYYMMDD){
    int year, month, day;
    char fmt[10];
    strcpy_P(fmt, PSTR("%4d%2d%2d"));
    if(sscanf(YYYYMMDD, fmt, &year, &month, &day) == 3){
        return Unixtime(year, month, day);
    }
    return 0; 
}

int32_t HHMMSS2daytime(const char* HHMMSS, const char* format){
    int hour(0), minute(0), second(0);
    char defaultFmt[12];
    if(!format){
        strcpy_P(defaultFmt, PSTR("%2d:%2d:%2d"));
        format = defaultFmt;
    }
    if(sscanf(HHMMSS, format, &hour, &minute, &second)){
        return hour * 3600 + minute * 60 + second;
    }
    return -1;
}

int32_t parseSemanticVersion(const char * ver){
    if(! ver){
        return -1;
    }
    char * ptr;
    long result = strtol(ver, &ptr, 10) << 16;
    if(*ptr == '.' || *ptr == '_'){
        long node = strtol(++ptr, &ptr, 10);
        result += node << 8;
        if(*ptr == '.' || *ptr == '_'){
            long node = strtol(++ptr, &ptr, 10);
            result += node;
        }
    }
    return result;
}

String   displaySemanticVersion(int32_t ver){
    if(ver < 0){
        return F("invalid");
    }
    uint8_t *node = (uint8_t *)&ver;  // little endian
    String result(node[2]);             
    result += '.';
    result += node[1];
    result += '.';
    result += node[0];
    return result;
}