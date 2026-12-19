// Arduino's Print, as much of it as the real xbuf and the PVOutput uploader use.
#pragma once
#include <cstdarg>
#include <cstdio>
#include <string>
#include <type_traits>
#include "host_string.h"
class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t) = 0;
  virtual size_t write(const uint8_t* buf, size_t len){ size_t n = 0; while(len--) n += write(*buf++); return n; }
  size_t print(const char* s){ return s ? write((const uint8_t*)s, strlen(s)) : 0; }
  size_t print(char c){ return write(uint8_t(c)); }
  size_t print(const String& s){ return write((const uint8_t*)s.c_str(), s.length()); }
  template<class T, class = typename std::enable_if<std::is_integral<T>::value>::type>
  size_t print(T v){ std::string t = std::to_string(v); return print(t.c_str()); }
  size_t print(double v, int digits = 2){ char b[40]; snprintf(b, sizeof b, "%.*f", digits, v); return print(b); }
  size_t printf(const char* format, ...) __attribute__((format(printf, 2, 3))){
    va_list a; va_start(a, format); size_t n = vprint(format, a); va_end(a); return n;
  }
  size_t printf_P(const char* format, ...) __attribute__((format(printf, 2, 3))){
    va_list a; va_start(a, format); size_t n = vprint(format, a); va_end(a); return n;
  }
 private:
  size_t vprint(const char* format, va_list a){
    va_list b; va_copy(b, a);
    int n = vsnprintf(nullptr, 0, format, b);
    va_end(b);
    if(n <= 0) return 0;
    std::string s(size_t(n) + 1, 0);
    vsnprintf(&s[0], s.size(), format, a);
    return write((const uint8_t*)s.data(), size_t(n));
  }
};
