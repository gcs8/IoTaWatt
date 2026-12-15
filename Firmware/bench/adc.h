#pragma once
#include "adcBus.h"

// Interleaved 12-bit readings, with V leading I by half a sample.
// Fill once before timing. Start just before a positive-going crossing.
class BenchAdc {
  static constexpr unsigned pairs = 640;
  struct Pair { uint16_t v, i; };
  static inline Pair* wave;
  unsigned index = pairs - 32;
#if F_CPU > 80000000L
  AdcCadence cadence;
#endif
  uint32_t epoch = micros(), started = 0;
  void waitForFifo(){
    // MOSI and MISO overlap. SPI1U1 stores bit count minus one.
    constexpr uint32_t clocks = (ADC_BITS + 7) * (F_CPU / 2000000);
    while(uint32_t(ESP.getCycleCount() - started) < clocks) {}
  }
public:
  static inline unsigned hz; // zero selects the original CPU-only playback
  void start(){
    if(!hz) return;
#if F_CPU > 80000000L
    cadence.start();
#endif
    started = ESP.getCycleCount();
  }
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
  int current(bool voltageOnly){
    if(hz) waitForFifo();
    return voltageOnly ? wave[index].v : wave[index].i;
  }
  int voltage(){
    if(hz){
      waitForFifo();
      // Advance with wall time, so an interrupt drops samples instead of
      // slowing the source. The integer phase resets on each acquisition.
      uint32_t phase = (uint32_t(micros() - epoch) * hz) % 1000000;
      index = (pairs - 32 + phase * pairs / 1000000) % pairs;
    } else if(++index == pairs) index = 0;
    return wave[index].v;
  }
};
