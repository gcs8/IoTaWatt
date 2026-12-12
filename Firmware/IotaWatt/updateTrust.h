#pragma once
#include "settings.h"
#include "monotonic.h"
#include <libb64/cdecode.h>
#ifdef IOTAWATT_HOST_TEST
#include "host_update.h"
#else
#include <Updater.h>
#include <WiFiClientSecureBearSSL.h>
#include "buildId.h"
#include "release_key_placeholder.h"
#endif

namespace OTA {
using Intent = Boot::UpdateIntent;
constexpr uint32_t MaxBytes = 1044464 + 516; // board limit plus RSA-4096 and length
inline uint64_t unsignedUntil;

// Core 3.1.2 StackThunk.cpp aborts (not an allocation error return) if
// either BearSSL constructor cannot reserve its 6200-byte DRAM stack.
// Check the largest block at the call site, including client overhead.
inline bool stackAvailable(){ return ESP.getMaxFreeBlockSize() >= 7168; }

inline const char* name(Intent::Mode mode){
  return mode == Intent::Signed ? "signed" : mode == Intent::Pinned ? "pinned" : "unsigned";
}

inline void expire(){
  if(unsignedUntil && monotonicMillis() >= unsignedUntil){
    unsignedUntil = 0;
    log("Update: unsigned window expired; restored saved policy");
  }
}

// SPKI only. Fingerprint the same DER bytes BearSSL parses, not the PEM wrapping.
inline bool parseKey(const String& pem, BearSSL::PublicKey& key, uint8_t* fingerprint){
  const String start = F("-----BEGIN PUBLIC KEY-----"), end = F("-----END PUBLIC KEY-----");
  if(!start.length() || !end.length() || !pem.startsWith(start) || !pem.endsWith(end) ||
     pem.length() > Settings::AuthMax - 1 || pem.length() <= start.length()+end.length()) return false;
  size_t n = pem.length() - start.length() - end.length();
  const char* body = pem.c_str()+start.length();
  for(size_t i=0; i<n; ++i){
    char c = body[i];
    if(!isalnum((unsigned char)c) && c!='+' && c!='/' && c!='=' && c!='\r' && c!='\n') return false;
  }
  std::unique_ptr<uint8_t[]> der(new(std::nothrow) uint8_t[n+1]);
  if(!der) return false;
  int len = base64_decode_chars(body, n, (char*)der.get());
  if(len < 260 || !key.parse(der.get(),len) || !key.isRSA()) return false;
  const auto& rsa = *key.getRSA();
  if(rsa.nlen < 256 || rsa.nlen > 512 || !(rsa.n[0]&128) || !(rsa.n[rsa.nlen-1]&1) ||
     rsa.elen != 3 || rsa.e[0] != 1 || rsa.e[1] || rsa.e[2] != 1) return false;
  SHA256 sha;
  sha.update(der.get(),len);
  sha.finalize(fingerprint,32);
  return true;
}

struct Policy {
  Intent::Mode mode = Intent::Signed;
  String pem;
  bool alsoRelease = false;
  bool temporary = false;

  bool load(){
    Settings::Slots slots(Settings::Trust);
    auto pick = Settings::decide(slots.slot(0),slots.slot(1),false,false);
    if(slots.ioError || pick == Settings::Choice::Locked) return false;
    if(pick != Settings::Choice::Fresh){
      if(!slots.read(slots.newest(),pem)) return false;
      char tag = pem[0];
      pem.remove(0,1);
      if(tag == 'P' || tag == 'B'){
        if(!pem.length()) return false;
        mode = Intent::Pinned;
        alsoRelease = tag == 'B';
      } else if(tag == 'U' && !pem.length()) mode = Intent::Unsigned;
      else if(tag != 'S' || pem.length()) return false;
    }
    expire();
    if(unsignedUntil){
      temporary = true;
      mode = Intent::Unsigned;
    }
    return true;
  }
};

inline void status(JsonObject root){
  Policy policy;
  if(!hasSD || !policy.load()){
    root[F("update_mode")] = F("locked");
    return;
  }
  root[F("update_mode")] = name(policy.mode);
  root[F("update_release_key")] = pgm_read_byte(releasePublicKey) != 0;
  root[F("update_persistent_unsigned")] = policy.mode == Intent::Unsigned && !policy.temporary;
  if(policy.mode == Intent::Unsigned) root[F("update_warning")] = F("Firmware signatures not required");
  if(policy.temporary) root[F("update_window")] = true;
  if(policy.pem.length() && (!server.args() || server.hasArg(F("update")))){
    uint8_t digest[32];
    BearSSL::PublicKey key;
    if(parseKey(policy.pem,key,digest)) root[F("update_pin")] = bin2hex(digest,32);
    else root[F("update_mode")] = F("locked");
    root[F("update_also_release")] = policy.alsoRelease;
  }
}

// Called only after admin Digest + custom header. A temporary override never
// writes the card. Even a reboot during the window restores the saved mode.
inline int change(const String& mode, String pem, bool alsoRelease, bool persist, bool confirmed){
  Policy previous;
  if(!previous.load()) return 503;
  String record, fingerprint;
  if(mode == F("signed")) record = 'S';
  else if(mode == F("pinned")){
    pem.trim();
    BearSSL::PublicKey key;
    uint8_t digest[32];
    if(!parseKey(pem,key,digest)) return 400;
    fingerprint = bin2hex(digest,32);
    record = alsoRelease ? 'B' : 'P';
    if(!record.concat(pem.c_str(),pem.length())) return 503;
  } else if(mode == F("unsigned")){
    if(!persist){
      if(previous.mode == Intent::Unsigned && !previous.temporary) return 409;
      unsignedUntil = monotonicMillis() + 15*Boot::Progress::minute;
      log("Update: unsigned enabled for 15 minutes");
      return 200;
    }
    if(!previous.temporary || !confirmed) return 409;
    record = 'U';
  } else return 400;
  Settings::Slots slots(Settings::Trust);
  if(!slots.save(record)) return 503;
  unsignedUntil = 0;
  log("Update: saved mode=%s pin=%s also_release=%u", mode.c_str(),fingerprint.c_str(),record[0]=='B');
  return 200;
}
}
