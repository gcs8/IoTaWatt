#pragma once
// Device boundary only: real handlers, trust storage, image parsing and
// verification policy, with OpenSSL in place of Xtensa BearSSL primitives.
#include <fstream>
#include <filesystem>
#define IOTAWATT_BUILD_UTC 1700000000u
inline char releasePublicKey[1024];
inline std::string hostCopy;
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
  void begin(){ sha.reset(); }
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

}

// The host has only an inactive staging area and a copy-command recorder.
struct UpdaterClass {
  BearSSL::HashSHA256* _hash;
  UpdaterVerifyClass* _verify;
  std::string stage;
  size_t _size;
  void installSignature(BearSSL::HashSHA256* h,UpdaterVerifyClass* v){ _hash=h; _verify=v; }
  bool begin(size_t n){ ++hostBegins; _size=n; return true; }
  size_t write(uint8_t* data,size_t n){
    stage.append((char*)data,n);
    if(stage.size()==_size){
      if(corruptFlash) stage[10] ^= 1;
      hostMillis += flashDelay;
    }
    return n;
  }
#ifdef IOTA_CORE_TEST
  enum { U_FLASH, U_FS, ACTION_COPY_RAW, UPDATE_ERROR_NO_DATA, UPDATE_ERROR_SIGN,
         UPDATE_ERROR_OOM, UPDATE_ERROR_MD5 };
  struct eboot_command { unsigned action; size_t args[3]; };
  void eboot_command_write(const eboot_command* cmd){
    if(cmd->action!=ACTION_COPY_RAW || cmd->args[0]!=_startAddress || cmd->args[1] ||
       cmd->args[2]>stage.size()) abort();
    hostCopy = stage.substr(0,cmd->args[2]);
  }
  struct Flash {
    std::string& bytes;
    void flashRead(uint32_t addr,void* dst,size_t n){
      if(bytes.copy((char*)dst,n,addr)!=n) abort();
    }
  } ESP{stage};
  unsigned _command=U_FLASH, _startAddress=0, _bufferLen=0;
  bool failed=false;
  size_t progress(){ return stage.size(); }
  bool isFinished(){ return progress()==_size; }
  bool hasError(){ return failed; }
  void _setError(int){ failed=true; }
  void _reset(){ stage.clear(); }
  bool _verifyEnd(){ return (uint8_t)stage.at(0)==0xe9; }
  void _writeBuffer(){ abort(); } // no buffered tail, no forced completion
  String _target_md5;
  struct { void calculate(){ abort(); } String toString(){ abort(); } } _md5;
  bool end(bool);
};
#include <core_end.inc>
#else
  // Standalone native builds without the ESP8266 SDK.
  bool end(bool force){
    if(force || _size != stage.size()) return false;
    uint32_t len = _verify->length();
    if(len){
      uint32_t trailer;
      memcpy(&trailer,stage.data()+_size-4,4);
      if(trailer != len || _size < len+4) return false;
      _size -= len+4;
    }
    _hash->begin();
    for(size_t at=0; at<_size; at+=128) _hash->add(stage.data()+at,MIN(128,_size-at));
    _hash->end();
    if(!_verify->verify(_hash,stage.data()+_size,len)) return false;
    hostCopy = stage.substr(0,_size);
    return true;
  }
};
#endif
