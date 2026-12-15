#pragma once
#ifndef IOTAWATT_HOST_TEST
#include <lwip/netif.h>
#include <lwip/etharp.h>
#include <user_interface.h>              // STATION_IF
#endif

// lwIP 2 calls take lwIP 2's own station interface, found the way the core
// does (ESP8266WiFiGratuitous.cpp). Never pass the SDK's eagle_lwip_getif():
// that is the closed blobs' lwIP 1.4 netif, a different struct. lwIP 2's ARP
// table is keyed by its own netif, so a lookup with the SDK's never matches,
// and etharp_request() through it hands an lwIP 2 pbuf straight to the SDK's
// linkoutput, past the glue that frees it, so every request leaked ~100 B.
static struct netif* stationNetif(){
  for(struct netif* n = netif_list; n; n = n->next)
    if(n->num == STATION_IF) return n;
  return nullptr;
}

// Use the STA interface, never the setup AP. A quiet LAN need not have any
// traffic: request resolution on a miss and inspect it on the next tick.
static bool gatewayReachable(bool request){
  auto sta = stationNetif();
  if(!sta || !netif_is_up(sta)) return false;
  const auto gw = netif_ip4_gw(sta);
  if(ip4_addr_isany(gw)) return true;    // isolated LAN without a default route
  struct eth_addr* mac;
  const ip4_addr_t* ip;
  if(etharp_find_addr(sta, gw, &mac, &ip) >= 0) return true;
  if(request) etharp_request(sta, gw);
  return false;
}
