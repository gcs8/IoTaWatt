#pragma once
// Opt-in SD import. Included by webServer.cpp after the request/auth helpers.
#include "liveLogs.h"
namespace Xfer {
constexpr uint32_t Sector = 512, MaxBody = 1024 * 1024;
constexpr unsigned Current = 0, History = 1, Test = 2;
static const char* path(unsigned slot){
  return slot == Current ? IMPORT_CURRENT : slot == History ? IMPORT_HISTORY : IMPORT_DIR "/test.bin";
}

// An empty file selects the old pair. A one-byte file selects the new pair.
// No old log is renamed, unlinked or opened by this code. Both staged files
// must already be closed, synced and verified before changing the selector.
bool imported;
static bool sealed;
struct Cursor {
  uint32_t checked = 0, sector = 0;
  fspos_t pos{};
};
static Cursor slots[3];
static const char choice[] = IMPORT_DIR "/active";
bool boot(){
  if(!SD.exists(IMPORT_DIR) && !SD.mkdir(IMPORT_DIR)) return false;
  FatFile f;
  if(!f.open(choice, O_RDWR | O_CREAT)) return false;
  uint32_t n = f.fileSize();
  bool ok = !f.isDir() && n <= 1;
  if(!f.close() || !ok) return false;
  imported = sealed = n == 1;
  for(auto& slot : slots) slot = Cursor{};
  return true;
}
static int activate(){
  if(sealed) return 409;
  FatFile f;
  for(unsigned i : {Current, History}){
    if(!slots[i].checked || !sdUnique(path(i)) || !f.open(path(i), O_RDONLY)) return 409;
    bool match = f.fileSize() == slots[i].checked && f.firstSector() == slots[i].sector;
    if(!f.close()) return 500;
    if(!match) return 409;
  }
  // Even an unacknowledged write might have committed on the card. Freeze
  // both files first; only boot() may decide which pair can be written.
  sealed = true;
  if(!f.open(choice, O_RDWR)) return 500;
  const uint8_t one = 1;
  bool ok = !f.isDir() && !f.fileSize() && f.write(&one,1) == 1 && f.sync();
  return f.close() && ok ? 200 : 500;
}

static bool decimal(const char*& p, uint32_t& n){
  n = 0;
  if(*p < '0' || *p > '9') return false;
  while(*p >= '0' && *p <= '9'){
    unsigned digit = *p++ - '0';
    if(n > (INT32_MAX - digit) / 10u) return false;
    n = n * 10 + digit;
  }
  return true;
}
struct Transfer {
  FatFile file;
  SHA256 hash;
  String expected;
  unsigned slot = Test;
  bool writing = false;
  uint32_t offset = 0, left = 0, size = 0, maxWrite = 0, writeUs = 0, syncUs = 0;
  char digest[65]{};

  // 0 = continue asynchronously. A terminal result always goes through
  // close(), including disconnects, short transfers and rejected offsets.
  int begin(const String& method, const String& url, const webHeaders& h, uint32_t peer){
    if(!h.complete || h.ambiguous || h.chunked || url.length() != strlen(url.c_str()) ||
       !url.startsWith(F("/xfer/"))) return 400;
    authDecide(method.c_str(), url, h.authorization, peer);
    if(!auth(authAdmin)) return 401;
    if(!h.confirmed) return 403;
    if(webGuardCheck(webGuard, webHeavy, ESP.getFreeHeap(), millis(), peer, true,
                     ESP.getMaxFreeBlockSize()) != webGuardOK) return 503;
    writing = method == F("PUT");
    if(!writing && h.contentLength) return 400;
    if(method == F("POST") && url == F("/xfer/activate")) return activate();
    const char* p = url.c_str() + 6;
    if(!strncmp_P(p,PSTR("current"),7)){ slot = Current; p += 7; }
    else if(!strncmp_P(p,PSTR("history"),7)){ slot = History; p += 7; }
    else if(!strncmp_P(p,PSTR("test"),4)){ slot = Test; p += 4; }
    else return 404;
    if(sealed && slot != Test) return 409;
    auto& c = slots[slot];
    if(method == F("POST") && !strcmp_P(p,PSTR("/discard"))){
      c = Cursor{};
      return sdCanRemove(path(slot)) && SD.remove(path(slot)) ? 200 : 500;
    }
    const bool status = !*p && method == F("GET");
    if(!status){
      if(*p++ != '/' || !decimal(p,offset)) return 400;
      if(writing) left = h.contentLength;
      else if(method != F("GET") || *p++ != '/' || !decimal(p,left)) return 400;
      if(*p || !left || left > MaxBody || (left | offset) % Sector || offset > INT32_MAX - left) return 400;
    }
    // Exclusive creation prevents a failed lookup from truncating a file.
    // A status probe can create the empty slot, never a hole.
    if(!file.open(path(slot), O_RDWR)){
      if((!status && (!writing || offset)) || !file.open(path(slot), O_RDWR | O_CREAT | O_EXCL)) return 500;
      c = Cursor{};
    }
    if(file.isDir()) return 409;
    size = file.fileSize();
    if(status) return 200;
    if(writing ? offset != size : offset + left > size) return 409;
    if(!sdUnique(path(slot))) return 409;
    if(c.sector != file.firstSector()) c = Cursor{};
    if(c.pos.position && c.pos.position <= offset){
      file.fsetpos(&c.pos);
      if(file.curPosition() != c.pos.position) return 500;
    }
    if(!writing){
      expected = h.expected;
      if(expected.length() != h.expected.length()) return 503;
      hash.reset();
    }
    return 0;
  }
  int advance(){
    // Don't walk a multi-GB FAT chain in a single loop on a cold resume.
    uint32_t goal = min(offset, file.curPosition() + 65536u);
    return goal <= file.curPosition() || (file.seekSet(goal) && file.curPosition() == goal) ? 0 : 500;
  }
  int block(uint8_t* buf, uint32_t count){
    if(!count || count % Sector || count > left || file.curPosition() != offset) return 500;
    if(writing){
      uint32_t start = micros();
      if(file.write(buf,count) != count) return 500;
      uint32_t took = micros()-start;
      writeUs += took;
      maxWrite = max(maxWrite,took);
    } else {
      if(file.read(buf,count) != int(count)) return 500;
      hash.update(buf,count);
    }
    offset += count;
    left -= count;
    if(file.curPosition() != offset) return 500;
    if(left) return 0;
    if(writing){
      uint32_t start = micros();
      if(file.fileSize() != offset || !file.sync()) return 500;
      syncUs = micros()-start;
      size = offset;
    } else {
      uint8_t bytes[32];
      hash.finalize(bytes,sizeof bytes);
      for(unsigned i=0; i<sizeof bytes; ++i){
        digest[2*i] = "0123456789abcdef"[bytes[i]>>4];
        digest[2*i+1] = "0123456789abcdef"[bytes[i]&15];
      }
      if(expected.length() && expected != digest) return 422;
    }
    return 200;
  }
  int close(int code, uint32_t start){
    if(!file) return code;
    auto& c = slots[slot];
    if(code == 200 && offset && !left){
      file.fgetpos(&c.pos);
      c.sector = file.firstSector();
      if(!writing && expected.length() && start == c.checked) c.checked = offset;
    }
    if(!file.close()) code = 500;
    if(code == 500 || code == 422) c = Cursor{};
    return code;
  }
};

static bool noSignal(){
  for(int i = 0; i < maxInputs; ++i){
    if(inputChannel[i]->isActive() && inputChannel[i]->_sampleFault != NoVoltage) return false;
  }
  return true;
}

#ifndef IOTAWATT_HOST_TEST
// The server gives up the socket after the request line. No nested calls
// to handleClient(), no whole-body Strings, and no blocking readBytes().
struct Session {
  WiFiClient client;
  String method, url;
  Transfer tx;
  uint32_t started = millis(), progress = started, start = 0, low = ESP.getFreeHeap();
  bool headers = true;
  size_t used = 0;
  static constexpr size_t HeaderLimit = 1024;
  uint8_t buf[2048]; // same budget as multipart, reused for headers and sector I/O
  uint32_t count = 0;

  int step(){
    low = min(low, ESP.getFreeHeap());
    if(millis()-started >= 90000 || millis()-progress >= 5000 || !client.connected()) return 408;
    if(headers){
      while(client.available() && used < HeaderLimit){
        int ch = client.read();
        if(ch < 0) break;
        buf[used++] = ch;
        if(used >= 4 && !memcmp(buf+used-4,"\r\n\r\n",4)){
          auto h = webPeekHeaders(reinterpret_cast<const char*>(buf),used);
          used = 0;
          headers = false;
          int code = tx.begin(method,url,h,(uint32_t)client.remoteIP());
          start = tx.offset;
          return code;
        }
      }
      return used == HeaderLimit ? 400 : 0;
    }
    if(tx.file.curPosition() < tx.offset){
      progress = millis();
      return tx.advance();
    }
    // Use multi-sector SD commands only when there is no signal to sample.
    if(!used) count = min(tx.left, noSignal() ? uint32_t(sizeof buf) : Sector);
    if(tx.writing){
      if(!client.available()) return 0;
      int n = client.read(buf+used,count-used);
      if(n <= 0) return 408;
      used += n;
      if(used != count) return 0;
      used = 0;
    }
    progress = millis();
    return tx.block(buf,count);
  }
  void finish(int code){
    code = tx.close(code,start);
    if(!client.connected()) return;
    if(code == 401){
      client.print(F("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: "));
      client.print(authChallenge());
    } else {
      client.printf_P(PSTR("HTTP/1.1 %d %s"),code,code == 200 ? "OK" : "Error");
    }
    client.print(F("\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: application/json\r\n\r\n"));
    if(code == 200){
      client.printf_P(PSTR("{\"size\":%u,\"sha256\":\"%s\",\"heap\":%u,\"maxWriteUs\":%u,\"writeUs\":%u,\"syncUs\":%u,\"sealed\":%u,\"active\":%u}\n"),
                      tx.size,tx.digest,low,tx.maxWrite,tx.writeUs,tx.syncUs,unsigned(sealed),unsigned(imported));
    } else client.print(F("{}\n"));
    webCloseRefused(client);
  }
};
static std::unique_ptr<Session> session;
bool busy(){ return bool(session); }
bool probing(){ return busy() && !session->headers && session->tx.left && noSignal(); }
bool take(const String& method, const String& url, WiFiClient& client){
  if(busy() || url.length() > 64 || method.length() > 4 ||
     ESP.getFreeHeap() < WEB_GUARD_HEAVY_HEAP || ESP.getMaxFreeBlockSize() < WEB_GUARD_MIN_BLOCK) return false;
  std::unique_ptr<Session> s(new(std::nothrow) Session);
  if(!s || !s->url.concat(url.c_str()) || !s->method.concat(method.c_str()) ||
     s->url.length() != url.length() || s->method.length() != method.length()) return false;
  s->client = client;
  session = std::move(s);
  return true;
}
void poll(){
  // Drain a burst when the next sample is still distant. Always give the
  // dispatcher a turn, even with a continuously readable TCP socket.
  uint32_t start = micros();
  int code;
  do {
    uint32_t before = session->tx.left;
    code = session->step();
    if(code || before == session->tx.left) break;
  } while(micros()-start < 1200 && int32_t(bingoTime-micros()) > 800);
  if(!code) return;
  session->finish(code);
  session.reset();
  authRequestReset();
}
#endif
} // namespace Xfer
