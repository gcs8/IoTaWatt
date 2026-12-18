#pragma once

// Keep both filenames and both old chains intact. An import selects one
// directory for the whole boot, never two independent FAT renames.
#define IMPORT_DIR "/iotawatt/xfer"
#define IMPORT_CURRENT IMPORT_DIR "/iotalog.log"
#define IMPORT_HISTORY IMPORT_DIR "/histlog.log"
#ifdef IOTAWATT_XFER
namespace Xfer {
  extern bool imported;
  bool boot();
  bool busy();
  bool probing();
  void poll();
}
#define LIVE_CURRENT (Xfer::imported ? IMPORT_CURRENT : IOTA_CURRENT_LOG_PATH)
#define LIVE_HISTORY (Xfer::imported ? IMPORT_HISTORY : IOTA_HISTORY_LOG_PATH)
#define LIVE_CURRENT_F (Xfer::imported ? F(IMPORT_CURRENT) : F(IOTA_CURRENT_LOG_PATH))
#define LIVE_HISTORY_F (Xfer::imported ? F(IMPORT_HISTORY) : F(IOTA_HISTORY_LOG_PATH))
#else
#define LIVE_CURRENT IOTA_CURRENT_LOG_PATH
#define LIVE_HISTORY IOTA_HISTORY_LOG_PATH
#define LIVE_CURRENT_F F(IOTA_CURRENT_LOG_PATH)
#define LIVE_HISTORY_F F(IOTA_HISTORY_LOG_PATH)
#endif
