#pragma once

// Interleaved 12-bit readings, with V leading I by half a sample.
// Fill once before timing. Start just before a positive-going crossing.
class BenchAdc {
  static constexpr unsigned pairs = 640;
  struct Pair { uint16_t v, i; };
  static inline Pair* wave;
  unsigned index = pairs - 32;
public:
  static void init(){
    wave = new Pair[pairs];
    for(unsigned i = 0; i < pairs; ++i){
      double t = 2 * PI * i / pairs;
      double lag = t + PI / pairs - 0.31;
      wave[i].v = 2047 + lround(1000 * sin(t) + 16 * sin(3*t));
      wave[i].i = 2047 + lround(360 * sin(lag) + 42 * sin(3*lag));
    }
  }
  explicit operator bool() const { return true; }
  int read(uint8_t) const { return wave[index].v; }
  int current(bool voltageOnly) const { return voltageOnly ? wave[index].v : wave[index].i; }
  int voltage(){
    if(++index == pairs) index = 0;
    return wave[index].v;
  }
};
