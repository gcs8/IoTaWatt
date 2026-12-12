#pragma once
#include <ESP8266mDNS.h>
#include <ESP8266LLMNR.h>
#include <DNSServer.h>
#include <lwip/etharp.h>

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

// Use the STA interface, never the setup AP. A quiet LAN need not have any
// traffic: request resolution on a miss and inspect it on the next tick.
extern "C" struct netif* eagle_lwip_getif(int);
static bool gatewayReachable(bool request){
  auto sta = eagle_lwip_getif(STATION_IF);
  if(!sta || !netif_is_up(sta)) return false;
  const auto gw = netif_ip4_gw(sta);
  if(ip4_addr_isany(gw)) return true;    // isolated LAN without a default route
  struct eth_addr* mac;
  const ip4_addr_t* ip;
  if(etharp_find_addr(sta, gw, &mac, &ip) >= 0) return true;
  if(request) etharp_request(sta, gw);
  return false;
}
