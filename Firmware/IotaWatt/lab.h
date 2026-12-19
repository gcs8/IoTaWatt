#pragma once
#ifdef IOTAWATT_LAB
#include <stdint.h>

namespace Lab {
  // Latched only on a successful selector read and scratch directory open.
  extern bool scratch;
  bool readOnly();
  void setReadOnly(bool on);
  int writeRTC(bool restore, uint32_t epoch);
}
#endif
