// Host test stand-ins for auth.cpp (Digest login and its sessions): the fake web server, a real MD5
// (host_md5.h), the network globals and a deterministic RANDOM_REG32.
#pragma once
#define IOTAWATT_HOST_AUTH
#include "host_web_deps.h"
#include "host_md5.h"
#include "auth.h"

inline void wifiRefreshName() {}
inline authSession* authSessions = nullptr;
inline uint32_t     localIP = 0;
inline uint32_t     subnetMask = 0;
inline uint32_t hostRandom(){ static uint32_t x = 0x1234567; x = x * 1103515245u + 12345u; return x; }
#define RANDOM_REG32 hostRandom()
