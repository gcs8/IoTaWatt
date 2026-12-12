// Host test stand-ins for release-file handling (releaseFile.cpp): the signing public key (set by the
// test), MD5Builder (a real MD5, host_md5.h), deleteRecursive on the in-memory SD, and the real Crypto
// library's SHA256/Ed25519.
#pragma once
#include "host_iotawatt.h"
#include "jsonSplit.cpp"
#include <SHA256.h>
#include <Ed25519.h>

inline uint8_t publicKey[32];
#define IOTA_UPDATE_KEY_PATH "/iotawatt/update.key"
inline bool localUpdatesAllowed = false;
inline void hex2bin(uint8_t* out, const char* hex, int len) {
  auto v = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (int i = 0; i < len; i++) out[i] = (uint8_t)(v(hex[2 * i]) << 4 | v(hex[2 * i + 1]));
}

#include "host_md5.h"

inline void deleteRecursive(String path) {
  // The stand-in filesystem is flat: remove the file and anything below "path/".
  SD.remove(path.c_str());
  std::string p = path.str(); if (p.empty() || p[0] != '/') p = "/" + p;
  SD.removePrefix((p + "/").c_str());
  SD.rmdir(p.c_str());                                  // as the device's: the directory itself goes too
}
