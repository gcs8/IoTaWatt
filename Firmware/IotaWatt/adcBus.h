#pragma once

#if F_CPU > 80000000L
// At 160 MHz the shorter housekeeping time leaves less buffer headroom.
// The hot loop clocks just 19 bits per conversion, not the 24-bit
// reference read. At 2 MHz that alone cannot bound a 45 Hz cycle to
// 1000 pairs. Space successive I and V starts by at least 12 us, counting
// the transfer and housekeeping, never catching up after a preemption.
class AdcCadence {
  static constexpr uint32_t interval = 12 * (F_CPU / 1000000);
  uint32_t last = ESP.getCycleCount() - interval;
public:
  inline void start(){
    uint32_t now;
    do { now = ESP.getCycleCount(); } while(uint32_t(now - last) < interval);
    last = now;
  }
};
#endif

// SDFS and sampling are synchronous clients on the same cooperative loop.
// No yield, SD/log call or callback touching CS inside an ADC transaction.
// Check CS as well as BUSY: a selected card can be between commands. Core
// 3.1.2 beginTransaction itself spins on BUSY and supplies no exclusion.
class AdcBus {
  static constexpr unsigned selects = (1u << pin_CS_ADC0) | (1u << pin_CS_ADC1);
  static constexpr unsigned all = selects | (1u << pin_CS_SDcard);
  bool acquired;
public:
  static bool idle(){ return (GPO & all) == all && !(SPI1CMD & SPIBUSY); }
  AdcBus() : acquired(idle()) {
    if(acquired) SPI.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));
    else ++spiSkips;
  }
  explicit operator bool() const { return acquired; }
  ~AdcBus(){
    if(acquired){
      // Even an early exit (lost crossing, full buffer) can have a read in flight.
      finish(selects);
      SPI.endTransaction();
    }
  }

  // Normal transfers take <=12 us. A stalled SPI clock must not hang
  // either CPU. Recheck BUSY if interrupted between the poll and deadline.
  static inline __attribute__((always_inline)) bool finish(unsigned cs){
#if F_CPU > 80000000L
    constexpr uint32_t timeout = 100 * (F_CPU / 1000000);
    const uint32_t start = ESP.getCycleCount();
    while(SPI1CMD & SPIBUSY){
      if(uint32_t(ESP.getCycleCount() - start) >= timeout && (SPI1CMD & SPIBUSY)){
#else
    unsigned left = 2000;
    while(SPI1CMD & SPIBUSY){
      if(!--left){
#endif
        GPOS = cs;
        SPI1CMD = 0; // abort our command before handing the bus back to SD
        ++spiSkips;
        return false;
      }
    }
    GPOS = cs;
    return true;
  }

  // Same 24 bits as transferBytes, without its unbounded waits.
  int read(uint8_t addr) const {
#ifdef IOTAWATT_BENCH
    if(addr == 8) return 3103; // 2.5 V reference at 3.3 V full scale
#endif
    unsigned cs = 1u << ADC_selectPin[addr >> 3];
    GPOC = cs;
    SPI1U1 = (SPI1U1 & ~((SPIMMOSI << SPILMOSI) | (SPIMMISO << SPILMISO)))
           | (23 << SPILMOSI) | (23 << SPILMISO);
    SPI1W0 = 0x18 | (addr & 7);
    SPI1CMD |= SPIBUSY;
    if(!finish(cs)) return -1;
    const uint32_t data = SPI1W0;
    return word((data >> 8) & 0x3F, (data >> 16) & 0xFF) >> (14 - ADC_BITS);
  }
};
