#pragma once
#include <stdint.h>

// Keep both filenames and both old chains intact. An import selects one
// directory for the whole boot, never two independent FAT renames.
#define IMPORT_DIR "/iotawatt/xfer"
#define IMPORT_CURRENT IMPORT_DIR "/iotalog.log"
#define IMPORT_HISTORY IMPORT_DIR "/histlog.log"
#define IMPORT_RECEIPT IMPORT_DIR "/config.log"
#define IMPORT_INTEGRATIONS IMPORT_DIR "/integrations/"
#ifdef IOTAWATT_XFER
struct serviceBlock;
namespace Xfer {
  extern bool imported;
  bool boot();
  bool busy();
  bool probing();
  void poll(uint32_t deadline, const serviceBlock* queue);
}
#ifdef IOTAWATT_LAB
// This image has no runtime path back to either real pair. Keep the
// selector for transfer sealing, never for choosing the logger's files.
namespace Xfer { bool prepareScratch(); }
#define LAB_DIR "/iotawatt/lab"
#define LIVE_INTEGRATIONS_F F(LAB_DIR "/integrations/")
#define LIVE_CURRENT LAB_DIR "/iotalog.log"
#define LIVE_HISTORY LAB_DIR "/histlog.log"
#define LIVE_CURRENT_F F(LIVE_CURRENT)
#define LIVE_HISTORY_F F(LIVE_HISTORY)
#else
#define LIVE_INTEGRATIONS_F (Xfer::imported ? F(IMPORT_INTEGRATIONS) : F(IOTA_INTEGRATIONS_DIR))
#define LIVE_CURRENT (Xfer::imported ? IMPORT_CURRENT : IOTA_CURRENT_LOG_PATH)
#define LIVE_HISTORY (Xfer::imported ? IMPORT_HISTORY : IOTA_HISTORY_LOG_PATH)
#define LIVE_CURRENT_F (Xfer::imported ? F(IMPORT_CURRENT) : F(IOTA_CURRENT_LOG_PATH))
#define LIVE_HISTORY_F (Xfer::imported ? F(IMPORT_HISTORY) : F(IOTA_HISTORY_LOG_PATH))
#endif
#else
#ifdef IOTAWATT_LAB
#error "Lab requires the transfer selector"
#endif
#define LIVE_INTEGRATIONS_F F(IOTA_INTEGRATIONS_DIR)
#define LIVE_CURRENT IOTA_CURRENT_LOG_PATH
#define LIVE_HISTORY IOTA_HISTORY_LOG_PATH
#define LIVE_CURRENT_F F(IOTA_CURRENT_LOG_PATH)
#define LIVE_HISTORY_F F(IOTA_HISTORY_LOG_PATH)
#endif
