// Fake raw lwIP for the vendored uploader transport (lib/ESPAsyncTCP, lib/asyncHTTPrequest).
// Only the lwIP boundary is fake: the library code above it is the real, patched source.
// Types and values follow lwIP 2.1 as the ESP8266 core 3.1.2 builds it (lwip2, LWIP_CALLBACK_API).
#pragma once
extern "C++" {                                   // ESPAsyncTCP includes lwIP inside extern "C"
#include <cstdint>
#include <cstddef>
#include <Arduino.h>
#define LWIP_VERSION_MAJOR 2
#define TCP_PRIO_MIN 1
#define IPADDR_TYPE_ANY 46
#define PBUF_FLAG_PUSH 0x01U
typedef int8_t err_t;
typedef uint8_t u8_t;
typedef uint16_t u16_t;
typedef uint32_t u32_t;
enum { ERR_OK = 0, ERR_MEM = -1, ERR_BUF = -2, ERR_TIMEOUT = -3, ERR_RTE = -4, ERR_INPROGRESS = -5,
       ERR_VAL = -6, ERR_WOULDBLOCK = -7, ERR_USE = -8, ERR_ALREADY = -9, ERR_ISCONN = -10,
       ERR_CONN = -11, ERR_IF = -12, ERR_ABRT = -13, ERR_RST = -14, ERR_CLSD = -15, ERR_ARG = -16 };
struct ip_addr {
  uint32_t addr;
  operator IPAddress() const { return IPAddress(addr); }
};
typedef ip_addr ip_addr_t;
inline const ip_addr ip_addr_any_type{0};
#define IP_ANY_TYPE (&ip_addr_any_type)
struct pbuf { pbuf* next; void* payload; u16_t tot_len; u16_t len; u8_t flags; };
}  // extern "C++"
