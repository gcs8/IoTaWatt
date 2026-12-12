#pragma once
// Device boundary only: real handlers, trust storage, image parsing and
// verification policy, with OpenSSL in place of Xtensa BearSSL primitives.
#include <fstream>
#include <filesystem>
#define IOTAWATT_BUILD_UTC 1700000000u
#define strncmp_P strncmp
#define strncasecmp_P strncasecmp
inline char releasePublicKey[1024];
inline std::string hostHTTPS, hostCopy;
inline unsigned hostBegins;
inline bool corruptFlash;
inline unsigned flashDelay;

struct UpdaterHashClass {
  virtual void add(const void*,uint32_t) = 0;
  virtual const void* hash() = 0;
};
struct UpdaterVerifyClass {
  virtual uint32_t length() = 0;
  virtual bool verify(UpdaterHashClass*,const void*,uint32_t) = 0;
};
namespace BearSSL {
struct HashSHA256 : UpdaterHashClass {
  SHA256 sha;
  uint8_t digest[32];
  void add(const void* data,uint32_t len) override { sha.update(data,len); }
  void end(){ sha.finalize(digest,32); }
  const void* hash() override { return digest; }
};
struct PublicKey {
  std::string der;
  // OpenSSL-generated test keys are 2048-bit SPKI with exponent 65537.
  struct RSA { size_t nlen, elen; const char *n, *e; } rsa{};
  bool parse(const uint8_t* data,size_t len){
    if(len != 294) return false;
    der.assign((const char*)data,len);
    rsa = {256,3,der.data()+33,der.data()+291};
    return true;
  }
  bool isRSA(){ return !der.empty(); }
  RSA* getRSA(){ return &rsa; }
};
struct SigningVerifier {
  PublicKey* key;
  explicit SigningVerifier(PublicKey* p): key(p) {}
  bool verify(UpdaterHashClass* hash,const void* sig,uint32_t len){
    if(len != key->rsa.nlen) return false;
    std::ofstream("verify.der",std::ios::binary) << key->der;
    std::ofstream("digest",std::ios::binary).write((const char*)hash->hash(),32);
    std::ofstream("sig",std::ios::binary).write((const char*)sig,len);
    return system("openssl pkeyutl -verify -pubin -inkey verify.der -keyform DER -in digest "
                  "-sigfile sig -pkeyopt digest:sha256 >/dev/null 2>&1") == 0;
  }
};
struct WiFiClientSecure {
  bool pinned = false;
  void setKnownKey(PublicKey* k){ pinned = k->isRSA(); }
  void setBufferSizes(int,int){}
  bool connect(const char*,int port){ return pinned && port == 443; }
  void print(const String&){}
  bool connected(){ return !hostHTTPS.empty(); }
  int available(){ return hostHTTPS.size(); }
  int read(){ int c = hostHTTPS[0]; hostHTTPS.erase(0,1); return c; }
  int read(uint8_t* buf,size_t n){
    n = hostHTTPS.copy((char*)buf,n);
    hostHTTPS.erase(0,n);
    return n;
  }
};
}

// Model core 3.1.2 Updater::end(false). The only observable eboot effect
// is a copy command for the verified bytes; never replace flash in-process.
struct UpdaterClass {
  BearSSL::HashSHA256* hash;
  UpdaterVerifyClass* verifier;
  std::string stage;
  size_t size;
  void installSignature(BearSSL::HashSHA256* h,UpdaterVerifyClass* v){ hash=h; verifier=v; }
  bool begin(size_t n){ ++hostBegins; size=n; return true; }
  size_t write(uint8_t* data,size_t n){ stage.append((char*)data,n); return n; }
  bool end(bool force){
    if(force || size != stage.size()) return false;
    uint32_t len = verifier->length();
    if(len){
      uint32_t trailer;
      memcpy(&trailer,stage.data()+size-4,4);
      if(trailer != len || size < len+4) return false;
      size -= len+4;
    }
    if(corruptFlash) stage[10] ^= 1;
    hostMillis += flashDelay;
    for(size_t at=0; at<size; at+=128) hash->add(stage.data()+at,MIN(128,size-at));
    hash->end();
    if(!verifier->verify(hash,stage.data()+size,len)) return false;
    hostCopy = stage.substr(0,size);
    return true;
  }
};
