#pragma once
#include <ESP8266mDNS.h>
#include <ESP8266LLMNR.h>
#include <DNSServer.h>

// Core 3 starts in forced modem sleep. Like WiFi.mode(), but don't wait up
// to a second for the asynchronous mode change. Poll getMode() instead.
extern "C" char* wifi_station_hostname; // same SDK buffer as ESP8266WiFiGeneric::mode
static void radioMode(uint8_t mode){
  char hostname[33];
  memcpy(hostname, wifi_station_hostname, sizeof hostname);
  if(mode && wifi_fpm_get_sleep_type() != NONE_SLEEP_T){
    wifi_fpm_do_wakeup();
    wifi_fpm_close();
  }
  ETS_UART_INTR_DISABLE();
  wifi_set_opmode_current(mode);
  ETS_UART_INTR_ENABLE();
  memcpy(wifi_station_hostname, hostname, sizeof hostname);
}

#include "wifiGateway.h"
