#pragma once
#include "updateTrust.h"

namespace OTA {
// Updater calls add() on the inactive FLASH readback, not the SD input.
// Collect the build stamp there too, so a second SD read cannot swap the
// image or downgrade metadata after a check. Core 3 elf2bin places the
// length and CRC at 0x1010. Zero both words for CRC as elf2bin does.
class ImageHash : public BearSSL::HashSHA256 {
  uint32_t offset = 0, crc = ~0u, size = 0, expected = 0;
  uint32_t word = 0, last = 0;
  unsigned stamp = 0;
  bool bad = false;
public:
  Intent record{};
  void add(const void* data, uint32_t length) override {
    BearSSL::HashSHA256::add(data,length);
    auto bytes = static_cast<const uint8_t*>(data);
    for(uint32_t i=0; i<length; ++i, ++offset){
      uint8_t c = bytes[i];
      if((offset == 0 || offset == 4096) && c != 0xe9) bad = true;
      word = (word >> 8) | (uint32_t(c)<<24);
      if(offset == 0x1013) size = word;
      if(offset == 0x1017) expected = word;
      if((offset & 3) == 3){
        if(last == 0x31545749 && word == 0x21444942){
          if(stamp) bad = true;
          stamp = offset+1;
        }
        if(stamp && offset == stamp+3) record.epoch = word;
        last = word;
      }
      if(stamp && offset >= stamp+4 && offset < stamp+16) record.build[offset-stamp-4] = c;
      if(offset < 0x1010 || offset >= 0x1018) crc ^= uint32_t(c)<<24;
      for(int bit=0; bit<8; ++bit) crc = (crc<<1) ^ ((crc>>31) ? 0x04c11db7u : 0);
    }
    if(!(offset & 16383)) yield();
  }
  bool complete(bool allowUnstamped){
    if(bad || offset != size || crc != expected) return false;
    // A third-party core image has no build order. Only an explicit
    // unsigned install with downgrade permission can take it. Log its
    // SHA-256 prefix instead of accepting an identity from the request.
    if(!stamp && allowUnstamped){
      String prefix = bin2hex(static_cast<const uint8_t*>(hash()),4);
      if(prefix.length()!=8) return false;
      memcpy(record.build,prefix.c_str(),8);
      return true;
    }
    if(!stamp || offset < stamp+16 || !record.epoch || !record.build[0] || record.build[11]) return false;
    for(char c : record.build) if(c && c!='+' && c!='-' && !isalnum((unsigned char)c)) return false;
    return true;
  }
};

class Verify : public UpdaterVerifyClass {
  Policy& policy;
  bool temporary;
  ImageHash& image;
  uint32_t signature;
  bool older;

  bool matches(const String& pem, const void* sig){
    BearSSL::PublicKey key;
    if(!parseKey(pem,key,image.record.fingerprint)) return false;
    if(!stackAvailable()){ failure = 503; return false; }
    BearSSL::SigningVerifier verifier(&key);
    return verifier.verify(&image,sig,signature);
  }
public:
  int failure = 400;
  Verify(Policy& p, ImageHash& h, uint32_t len, bool downgrade, bool window)
    : policy(p), temporary(window), image(h), signature(len), older(downgrade) {}
  uint32_t length() override { return signature; }
  bool verify(UpdaterHashClass*, const void* sig, uint32_t len) override {
    if(!image.complete(policy.mode == Intent::Unsigned) || signature != len) return false;
    if(policy.mode != Intent::Unsigned){
      if(!sig || !len) return false;
      bool ok = policy.mode == Intent::Pinned && matches(policy.pem,sig);
      if(!ok && (policy.mode == Intent::Signed || policy.alsoRelease)){
        String release(FPSTR(releasePublicKey));
        release.trim();
        ok = matches(release,sig);
      }
      if(!ok) return false;
    }
    if(!older && image.record.epoch < IOTAWATT_BUILD_UTC){ failure = 409; return false; }
    // A slow transfer or flash must not extend temporary authorization.
    return !temporary || summary.window();
  }
};

inline int install(SdMedia::Stream& file, Intent::Source source, bool older, Intent& result, String& error){
  Policy policy;
  if(!policy.load()){
    summary.valid = false; // show locked immediately without reading SD on the next poll
    return 503;
  }
  const bool temporary = summary.window();
  if(temporary) policy.mode = Intent::Unsigned;
  size_t size = file.size();
  uint8_t header[3];
  uint32_t payload = 0;
  if(size < 0x1020 || size > MaxBytes || !file.seek(0) ||
     file.read(header,sizeof header) != sizeof header || header[0] != 0xe9 ||
     !file.seek(0x1000) || file.read() != 0xe9 || !file.seek(0x1010) ||
     file.read((uint8_t*)&payload,4) != 4 || payload < 0x1020 || payload > 1044464 ||
     size < payload || !file.seek(0)) return 400;
  // An unsigned policy permits bare images as well as signed ones. Updater
  // checks the little-endian trailer length before calling our verifier.
  uint32_t signature = 0;
  if(size != payload){
    if(size-payload < 260 || size-payload > 516) return 400;
    signature = size-payload-4;
  } else if(policy.mode != Intent::Unsigned) return 400;

  // The core changes byte 2 to the running mode while writing flash.
  // Reject before begin(), rather than reporting a bad CRC or signature.
  int mode = header[2];
  int device = ESP.getFlashChipMode();
  if(mode != device){
    error = String(F("image flash mode ")) + String(mode) + F(", device ") + String(device) + F("; build with ") +
            (device == 2 ? F("dio") : device == 0 ? F("qio") : device == 1 ? F("qout") : F("dout"));
    return 400;
  }
  if(policy.mode != Intent::Unsigned && !stackAvailable()) return 503;

  ImageHash image;
  Verify verifier(policy,image,signature,older,temporary);
  UpdaterClass update;
  update.installSignature(&image,&verifier);
  if(!update.begin(size)) return 503;
  for(size_t left=size; left; ){
    uint8_t buf[256];
    size_t n = MIN(left,sizeof buf);
    if(file.read(buf,n) != (int)n || update.write(buf,n) != n){
      update.end(false); // incomplete: release the core buffer, never force completion
      return 500;
    }
    left -= n;
    dataLogWDTFeed();
  }
  // The core only queues ACTION_COPY_RAW after verify() and _verifyEnd().
  if(!update.end(false)) return verifier.failure;
  result = image.record;
  result.source = source;
  result.mode = policy.mode;
  Boot::planUpdate(result);
  char srcBuf[8], keyBuf[65];
  strcpy_P(srcBuf, source == Intent::Upload ? PSTR("upload") : PSTR("sd"));
  if(result.mode == Intent::Unsigned) strcpy_P(keyBuf, PSTR("unsigned"));
  else bin2hex(result.fingerprint, 32, keyBuf);
  log("Update: source=%s mode=%s key=%s build=%u:%s",
      srcBuf, name(result.mode), keyBuf, (unsigned)result.epoch, result.build);
  return 200;
}
}
