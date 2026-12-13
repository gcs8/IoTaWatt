#pragma once

// Shared with the native web server so tests see the same identity as the device.
#define IOTAWATT_PRODUCT "IoTaWatt Steadfast"
#ifndef IOTAWATT_VERSION
#define IOTAWATT_VERSION "26_12_00"  // YY_MM_NN, starting at 00 each month
#endif
static_assert(sizeof(IOTAWATT_VERSION) == 9, "IOTAWATT_VERSION must be 8 characters, e.g. 26_12_00");
