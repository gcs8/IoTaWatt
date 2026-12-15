#pragma once
#include "settings.h"
#include "monotonic.h"
#include <libb64/cdecode.h>
#ifdef IOTAWATT_HOST_TEST
#include "host_update.h"
#else
#include <Updater.h>
#include <BearSSLHelpers.h>
#include "buildId.h"
#include <releasePublicKey.h>
#endif

namespace OTA {
using Intent = Boot::UpdateIntent;
constexpr uint32_t MaxBytes = 1044464 + 516; // board limit plus RSA-4096 and length
// Cache only display metadata alongside the RAM-only window deadline.
// Installations always load the saved policy and PEM from disk.
struct Summary {
  uint64_t unsignedUntil = 0;
  uint8_t fingerprint[32]{};
  Intent::Mode saved = Intent::Signed;
  bool alsoRelease = false, valid = false;
  bool window() const { return unsignedUntil && monotonicMillis() < unsignedUntil; }
};
inline Summary summary;

// Core 3.1.2 StackThunk.cpp aborts (not an allocation error return) if
// the BearSSL verifier cannot reserve its 6200-byte DRAM stack.
// Check the largest block at the call site, including allocator overhead.
inline bool stackAvailable(){ return ESP.getMaxFreeBlockSize() >= 7168; }

inline const char* name(Intent::Mode mode){
  return mode == Intent::Signed ? "signed" : mode == Intent::Pinned ? "pinned" : "unsigned";
}

inline void expire(){
  if(summary.unsignedUntil && !summary.window()){
    summary.unsignedUntil = 0;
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
    return true;
  }
};

inline void refresh(){
  summary.valid = false;
  Policy policy;
  if(!hasSD || !policy.load()) return;
  if(policy.mode == Intent::Pinned){
    BearSSL::PublicKey key;
    if(!parseKey(policy.pem,key,summary.fingerprint)) return;
  }
  summary.saved = policy.mode;
  summary.alsoRelease = policy.alsoRelease;
  summary.valid = true;
}

inline void status(JsonObject root){
  if(!hasSD || !summary.valid){
    root[F("update_mode")] = F("locked");
    return;
  }
  bool window = summary.window();
  auto mode = window ? Intent::Unsigned : summary.saved;
  root[F("update_mode")] = name(mode);
  root[F("update_release_key")] = pgm_read_byte(releasePublicKey) != 0;
  root[F("update_persistent_unsigned")] = mode == Intent::Unsigned && !window;
  if(mode == Intent::Unsigned) root[F("update_warning")] = F("Firmware signatures not required");
  if(window) root[F("update_window")] = true;
  if(summary.saved == Intent::Pinned){
    root[F("update_pin")] = bin2hex(summary.fingerprint,32);
    root[F("update_also_release")] = summary.alsoRelease;
  }
}

template<class Out>
inline void emitStatus(Out& out){
  if(!hasSD || !summary.valid){
    out.field(F("update_mode"), F("locked"));
    return;
  }
  bool window = summary.window();
  auto mode = window ? Intent::Unsigned : summary.saved;
  out.field(F("update_mode"), name(mode));
  out.field(F("update_release_key"), pgm_read_byte(releasePublicKey) != 0);
  out.field(F("update_persistent_unsigned"), mode == Intent::Unsigned && !window);
  if(mode == Intent::Unsigned) out.field(F("update_warning"), F("Firmware signatures not required"));
  if(window) out.field(F("update_window"), true);
  if(summary.saved == Intent::Pinned){
    char hex[65];
    bin2hex(summary.fingerprint, 32, hex);
    out.field(F("update_pin"), hex);
    out.field(F("update_also_release"), summary.alsoRelease);
  }
}

// Called only after admin Digest + custom header. A temporary override never
// writes the card. Even a reboot during the window restores the saved mode.
inline int change(const String& mode, String pem, bool alsoRelease, bool persist, bool confirmed){
  // Even a failed publication can have reached disk. Re-read after closing
  // every handle, never inside the /status polling path.
  struct RefreshOnExit { ~RefreshOnExit(){ refresh(); } } refreshOnExit;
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
      if(previous.mode == Intent::Unsigned) return 409;
      summary.unsignedUntil = monotonicMillis() + 15*Boot::Progress::minute;
      log("Update: unsigned enabled for 15 minutes");
      return 200;
    }
    if(!summary.window() || !confirmed) return 409;
    record = 'U';
  } else return 400;
  Settings::Slots slots(Settings::Trust);
  if(!slots.save(record)) return 503;
  summary.unsignedUntil = 0;
  log("Update: saved mode=%s pin=%s also_release=%u", mode.c_str(),fingerprint.c_str(),record[0]=='B');
  return 200;
}
}
