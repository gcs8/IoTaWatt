// Host test stand-in for Arduino String: std::string with the subset of the Arduino API the firmware uses.
#pragma once
#include <string>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cctype>

// The device's newlib returns NULL for an empty last piece ("a." gives "a",
// then NULL). glibc returns "" there, which hid a NULL read in /query.
inline char* deviceStrsep(char** source, const char* delimiters){
  char* start = *source;
  if(!start) return nullptr;
  if(!*start) return *source = nullptr;
  char* end = start + strcspn(start, delimiters);
  *source = *end ? end + 1 : nullptr;
  *end = 0;
  return start;
}
#define strsep deviceStrsep

class String {
 public:
  bool isEmpty() const { return _s.empty(); }
  void clear(){ _s.clear(); }
  void replace(const char* from, const char* to){
    size_t i = 0;
    while((i = _s.find(from,i)) != std::string::npos){ _s.replace(i,strlen(from),to); i += strlen(to); }
  }
  // Refuse the nth text that doesn't fit into the object itself (11 bytes on the ESP8266). Then a
  // new String is empty, and one that should grow stays as it was.
  static inline int failBuild = -1;
  static bool room(size_t n){ return n <= 11 || failBuild < 0 || failBuild-- != 0; }
  String() {}
  String(const String& o) : _s(room(o._s.size()) ? o._s : std::string()) {}
  String(String&&) = default;
  String& operator=(const String&) = default;
  String& operator=(String&&) = default;
  bool reserve(size_t n) { _s.reserve(n); return true; }    // xbuf (the vendored uploader transport)
  String(const char* s) : _s(s && room(strlen(s)) ? s : "") {}
  String(const class __FlashStringHelper* s) : String(reinterpret_cast<const char*>(s)) {}   // FPSTR(): flash is plain memory on the host
  String(const std::string& s) : _s(s) {}
  String(char c) : _s(1, c) {}
  String(int v) : _s(std::to_string(v)) {}
  String(unsigned int v) : _s(std::to_string(v)) {}
  String(long v) : _s(std::to_string(v)) {}
  String(unsigned long v) : _s(std::to_string(v)) {}
  String(double v, unsigned char decimals = 2) { char b[64]; snprintf(b, sizeof b, "%.*f", decimals, v); _s = b; }
  const char* c_str() const { return _s.c_str(); }
  unsigned int length() const { return _s.size(); }
  char charAt(unsigned int i) const { return i < _s.size() ? _s[i] : 0; }
  char operator[](unsigned int i) const { return charAt(i); }
  void setCharAt(unsigned int i, char c) { if (i < _s.size()) _s[i] = c; }
  char& operator[](unsigned int i) {             // as the ESP8266 core: past the end -> a throwaway char
    static char dummy_writable_char; if (i >= _s.size()) { dummy_writable_char = 0; return dummy_writable_char; } return _s[i];
  }
  int indexOf(char c, unsigned int from = 0) const { auto p = _s.find(c, from); return p == std::string::npos ? -1 : (int)p; }
  int indexOf(const String& t, unsigned int from = 0) const { auto p = _s.find(t._s, from); return p == std::string::npos ? -1 : (int)p; }
  int lastIndexOf(char c) const { auto p = _s.rfind(c); return p == std::string::npos ? -1 : (int)p; }
  int lastIndexOf(const String& t) const { auto p = _s.rfind(t._s); return p == std::string::npos ? -1 : (int)p; }
  String substring(unsigned int from) const { return from >= _s.size() ? String() : String(_s.substr(from)); }
  String substring(unsigned int from, unsigned int to) const {
    if (from > to) std::swap(from, to);
    if (from >= _s.size()) return String();
    return String(_s.substr(from, std::min<size_t>(to, _s.size()) - from));
  }
  void remove(unsigned int index) { if (index < _s.size()) _s.erase(index); }
  void remove(unsigned int index, unsigned int count) { if (index < _s.size()) _s.erase(index, count); }
  void toLowerCase() { for (auto& c : _s) c = tolower((unsigned char)c); }
  void toUpperCase() { for (auto& c : _s) c = toupper((unsigned char)c); }
  void trim() { size_t a = _s.find_first_not_of(" \t\r\n"); size_t b = _s.find_last_not_of(" \t\r\n"); _s = a == std::string::npos ? "" : _s.substr(a, b - a + 1); }
  bool equals(const String& o) const { return _s == o._s; }
  bool equalsIgnoreCase(const String& o) const { return strcasecmp(_s.c_str(), o._s.c_str()) == 0; }
  bool startsWith(const String& p) const { return _s.compare(0, p._s.size(), p._s) == 0; }
  bool endsWith(const String& p) const { return _s.size() >= p._s.size() && _s.compare(_s.size() - p._s.size(), p._s.size(), p._s) == 0; }
  long toInt() const { // ESP8266 atol saturates at signed 32-bit limits, even on an LP64 test host.
    long v = strtol(_s.c_str(), nullptr, 10);
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : int32_t(v);
  }
  float toFloat() const { return (float)atof(_s.c_str()); }
  String& operator+=(const String& o) { if(room(_s.size() + o._s.size())) _s += o._s; return *this; }
  String& operator+=(const char* o) { if(o && room(_s.size() + strlen(o))) _s += o; return *this; }
  String& operator+=(const class __FlashStringHelper* o) { return *this += reinterpret_cast<const char*>(o); }
  String& operator+=(char c) { _s += c; return *this; }
  String& operator+=(int v) { _s += std::to_string(v); return *this; }
  static inline int failConcat = -1; // simulate an Arduino String allocation refusal
  bool concat(const char* o) { return concat(o, o ? strlen(o) : 0); }
  bool concat(const class __FlashStringHelper* o) { return concat(reinterpret_cast<const char*>(o)); }
  bool concat(const char* o, unsigned int n) {
    if((failConcat >= 0 && failConcat-- == 0) || !room(_s.size() + n)) return false;
    if(o) _s.append(o, n);
    return true;
  }   // as the core's
  friend String operator+(String a, const String& b) { a += b; return a; }
  friend String operator+(String a, const char* b) { a += b; return a; }
  friend String operator+(const char* a, const String& b) { return String(a) + b; }
  bool operator==(const String& o) const { return _s == o._s; }
  bool operator==(const char* o) const { return _s == (o ? o : ""); }
  bool operator!=(const String& o) const { return _s != o._s; }
  bool operator!=(const char* o) const { return !(*this == o); }
  bool operator<(const String& o) const { return _s < o._s; }
  // ArduinoJson's String support reads and writes through these
  size_t write(uint8_t c) { _s += (char)c; return 1; }
  size_t write(const uint8_t* b, size_t n) { _s.append((const char*)b, n); return n; }
  const std::string& str() const { return _s; }
 private:
  std::string _s;
};
