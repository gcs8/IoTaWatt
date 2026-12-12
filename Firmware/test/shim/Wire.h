#pragma once
// PCF8523 register window, including the model probe and short transfers.
struct TwoWire {
  uint8_t reg[32] = {}, addr, pos;
  bool first, shortRead = false, nack = false;
  void begin(int, int){}
  void setClockStretchLimit(int){}
  void beginTransmission(uint8_t a){ addr = a; first = true; }
  size_t write(uint8_t b){
    if(first){ pos = b; first = false; }
    else { reg[pos] = pos == 16 ? b & 7 : b; pos++; }
    return 1;
  }
  size_t write(const uint8_t* p, size_t n){ for(size_t i=0; i<n; ++i) write(p[i]); return n; }
  int endTransmission(){ return nack || addr != 0x68; }
  int requestFrom(uint8_t, uint8_t n){ return n - shortRead; }
  int read(){ return reg[pos++]; }
};
inline TwoWire Wire;
