#pragma once
// Opt-in SD import. Included by webServer.cpp after the request/auth helpers.
#include "liveLogs.h"
#ifndef IOTAWATT_HOST_TEST
#include "serviceBlock.h"
#include <bearssl/bearssl_hash.h>
#endif
#ifdef IOTAWATT_LAB
#include "lab.h"
bool Lab::scratch;
#endif
namespace Xfer {
constexpr uint32_t Record = 256, Sector = 512, MaxBody = 8u * 1024 * 1024;
static_assert(sizeof(IotaLogRecord) == Record, "check transfer alignment");
constexpr unsigned Current = 0, History = 1, Test = 2;
static const char* path(unsigned slot){
  return slot == Current ? IMPORT_CURRENT : slot == History ? IMPORT_HISTORY : IMPORT_DIR "/test.bin";
}

// An absent or empty selector picks the old pair. A one-byte file selects the
// imported pair. No old log is renamed, unlinked or opened by this code. Both
// staged files must already be closed, synced and SD-readback verified before
// changing the selector.
bool imported;
static bool sealed;
struct Cursor {
  uint32_t checked = 0, sector = 0;
  fspos_t wpos{}, rpos{};
};
static Cursor slots[3];
static const char choice[] = IMPORT_DIR "/active";
static bool readSelector(){
  imported = sealed = false;
  for(auto& slot : slots) slot = Cursor{};
  // SD.exists() folds read errors into "missing". Open each component
  // relative to its parent so a directory I/O error fails the mount.
  SdMedia::Fat a, b;
  SdMedia::Fat *parent = &a, *child = &b;
  if(!parent->open("/",O_RDONLY)) return false;
  for(const char* name : {"iotawatt","xfer","active"}){
    bool dir = parent->isDir();
    bool found = dir && child->open(parent,name,O_RDONLY);
    bool ok = dir && !parent->getError();
    if(!parent->close() || !ok){
      if(found) child->close();
      return false;
    }
    if(!found) return true;
    std::swap(parent,child);
  }
  SdMedia::Fat& f = *parent;
  uint32_t n = f.fileSize();
  uint8_t value;
  bool ok = !f.isDir() && (n == 0 || (n == 1 && f.read(&value,1) == 1 && value == 1));
  if(!f.close() || !ok) return false;
  imported = sealed = n == 1;
  return true;
}
#ifdef IOTAWATT_LAB
bool prepareScratch(){
  if(!SdMedia::exists(LAB_DIR)){
    // Recovery may inspect a blank card, but only Publish can create files.
    if(SdMedia::stage == SdMedia::Selector) return true;
    if(!SdMedia::mkdir(LAB_DIR)) return false;
  }
  SdMedia::Fat dir;
  if(!dir.open(LAB_DIR, O_RDONLY)) return false;
  bool directory = dir.isDir();
  Lab::scratch = dir.close() && directory;
  return Lab::scratch;
}
#endif
static bool selectorError;
bool boot(){
  const bool ok = readSelector();
  if(!ok && !selectorError) log("SD mount blocked: invalid or unreadable " IMPORT_DIR "/active");
  selectorError = !ok;
#ifdef IOTAWATT_LAB
  Lab::scratch = false;
  return ok && prepareScratch();
#else
  return ok;
#endif
}
static bool ensureDir(){
  return SdMedia::exists(IMPORT_DIR) || SdMedia::mkdir(IMPORT_DIR);
}
// SD.exists() cannot distinguish a missing entry from a failed lookup.
// Require a clean directory read before accepting absence.
static bool absent(const char* name){
  SdMedia::Fat dir, entry;
  if(!dir.open(IMPORT_DIR,O_RDONLY)) return false;
  bool missing = dir.isDir() && !entry.open(&dir,name,O_RDONLY) && !dir.getError();
  if(entry) entry.close();
  return dir.close() && missing;
}
static int activate(){
  if(sealed) return 409;
  SdMedia::Fat f;
  for(unsigned i : {Current, History}){
    if(!slots[i].checked || !sdUnique(path(i)) || !f.open(path(i), O_RDONLY)) return 409;
    bool match = f.fileSize() == slots[i].checked && f.firstSector() == slots[i].sector;
    if(!f.close()) return 500;
    if(!match) return 409;
  }
  // Never resume totals from another import. Keep any old integration
  // directory intact for the operator to move off the card.
  if(!absent("integrations")) return 409;
  // Only a fresh receipt lets openCurrent infer a shifted upstream map.
  // The import is not live yet; never touch the original pair's receipt.
  if(!sdRemove(IMPORT_RECEIPT) || !absent("config.log")) return 500;
  // Even an unacknowledged write might have committed on the card. Freeze
  // both files first; only boot() may decide which pair can be written.
  sealed = true;
  if(!ensureDir() || !f.open(choice, O_RDWR | O_CREAT)) return 500;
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
// No SD work or socket handoff until the current server request is authorized.
// Digest consumes a nonce count, so decide exactly once, while the server still
// owns the peer (including when generating a challenge).
static int admit(const String& method, const String& url, const webHeaders& h, uint32_t peer){
  if(!h.complete || h.length > 1024 || h.ambiguous || h.chunked ||
     url.length() > 64 || url.length() != strlen(url.c_str()) || !url.startsWith(F("/xfer/")) ||
     !(method == F("PUT") || method == F("GET") || method == F("POST"))) return 400;
  if(!adminH1) return 403; // unlike Files, never allow passwordless transfers
  authDecide(method.c_str(),url,h.authorization,peer);
  if(!auth(authAdmin)) return 401;
  if(!h.confirmed) return 403;
  return webGuardCheck(webGuard,webHeavy,ESP.getFreeHeap(),millis(),peer,true,
                       ESP.getMaxFreeBlockSize()) == webGuardOK ? 0 : 503;
}

struct Transfer {
  SdMedia::Fat file;
#ifdef IOTAWATT_HOST_TEST
  SHA256 hash;
#else
  br_sha256_context hash; // already linked by the ESP8266 core
#endif
  String expected;
  fspos_t startPos{};
  unsigned slot = Test;
  bool writing = false, writeStarted = false;
  uint32_t offset = 0, left = 0, size = 0;
  uint32_t maxWrite = 0, writeUs = 0, readUs = 0, hashUs = 0, syncUs = 0;
  char digest[65]{};

  // 0 = continue asynchronously. Every terminal result goes through close().
  int begin(const String& method, const String& url, uint32_t length){
    writing = method == F("PUT");
    if(!writing && length) return 400;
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
      return sdRemove(path(slot)) ? 200 : 500;
    }
    const bool status = !*p && method == F("GET");
    if(!status){
      if(*p++ != '/' || !decimal(p,offset)) return 400;
      if(writing) left = length;
      else if(method != F("GET") || *p++ != '/' || !decimal(p,left)) return 400;
      if(*p || !left || left > MaxBody || (left | offset) % Record || offset > INT32_MAX - left) return 400;
    }
    if(!ensureDir()) return 500;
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
    // Pick the closest cached cursor (write or read) at or before offset.
    const fspos_t* best = nullptr;
    for(const fspos_t* cand : {&c.wpos, &c.rpos}){
      if(cand->position && cand->position <= offset && (!best || cand->position > best->position)) best = cand;
    }
    if(best){
      file.fsetpos(best);
      if(file.curPosition() != best->position) return 500;
    }
    if(!writing || expected.length()){
#ifdef IOTAWATT_HOST_TEST
      hash.reset();
#else
      br_sha256_init(&hash);
#endif
    }
    return 0;
  }
  int advance(){
    // Bound a cold walk even on a fragmented multi-GB chain. Each successful
    // seek is progress, not idle time.
    uint32_t goal = min(offset,file.curPosition() + 65536u);
    return file.seekSet(goal) && file.curPosition() == goal ? 0 : 500;
  }
  void updateHash(const uint8_t* buf, uint32_t count){
    uint32_t start = micros();
#ifdef IOTAWATT_HOST_TEST
    hash.update(buf,count);
#else
    br_sha256_update(&hash,buf,count);
#endif
    hashUs += micros()-start;
  }
  void formatDigest(){
    uint8_t bytes[32];
#ifdef IOTAWATT_HOST_TEST
    hash.finalize(bytes,sizeof bytes);
#else
    br_sha256_out(&hash,bytes);
#endif
    for(unsigned i=0; i<sizeof bytes; ++i){
      digest[2*i] = "0123456789abcdef"[bytes[i]>>4];
      digest[2*i+1] = "0123456789abcdef"[bytes[i]&15];
    }
    digest[64] = 0;
  }
  int block(uint8_t* buf, uint32_t count){
    if(!count || count % Record || count > left || file.curPosition() != offset) return 500;
    if(writing){
      // Save the pre-PUT cursor as well as EOF for interleaved readback.
      if(!writeStarted){
        file.fgetpos(&startPos);
        writeStarted = true;
      }
      uint32_t start = micros();
      if(file.write(buf,count) != count) return 500;
      uint32_t took = micros()-start;
      writeUs += took;
      maxWrite = max(maxWrite,took);
    } else {
      uint32_t rStart = micros();
      if(file.read(buf,count) != int(count)) return 500;
      readUs += micros() - rStart;
    }
    offset += count;
    left -= count;
    return file.curPosition() == offset ? 0 : 500;
  }
  // Sync and close get their own turn on a live sampler. A successful close
  // must never mask an earlier sync failure.
  int complete(){
    if(left || file.curPosition() != offset) return 500;
    if(writing){
      uint32_t start = micros();
      if(file.fileSize() != offset || !file.sync()) return 500;
      syncUs = micros()-start;
      size = offset;
    }
    if(!writing || expected.length()){
      formatDigest();
      if(expected.length() && expected != digest) return 422;
    }
    return 200;
  }
  int close(int code, uint32_t start){
    if(file.stale()) return 500;
    if(!file) return code;
    auto& c = slots[slot];
    if(code == 200 && offset && !left){
      if(writing){
        file.fgetpos(&c.wpos);
        c.rpos = startPos;
      } else {
        file.fgetpos(&c.rpos);
        if(expected.length() && start == c.checked) c.checked = offset;
      }
      c.sector = file.firstSector();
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

// Copy header and body separately. Core 3's WiFiClient treats CLOSE_WAIT as
// CLOSED even when the peer only shut down its write side. Use the same
// PCB as the station ingress check, without replacing any core callbacks.
static void reply(WiFiClient& client, int code, const char* body = "{}\n"){
  String challenge;
  if(code == 401){
    challenge = F("WWW-Authenticate: ");
    challenge += authChallenge();
    challenge += F("\r\n");
  } else if(code == 503) challenge = F("Retry-After: 1\r\n");
  // Include room for the full 127-byte Digest challenge from authChallenge().
  char response[272];
  unsigned length = strlen(body);
  int n = snprintf_P(response,sizeof response,
    PSTR("HTTP/1.1 %d %s\r\n%sConnection: close\r\nCache-Control: no-store\r\n"
         "Content-Type: application/json\r\nContent-Length: %u\r\n\r\n"),
    code,code == 200 ? "OK" : "Error",challenge.c_str(),length);
  bool sent = false;
  if(n > 0 && size_t(n) < sizeof response){
#ifdef IOTAWATT_HOST_TEST
    sent = client.write(response,n) == size_t(n) && client.write(body,length) == length;
#else
    auto pcb = WebConnection::pcb(client);
    sent = pcb && (pcb->state == ESTABLISHED || pcb->state == CLOSE_WAIT) &&
       tcp_write(pcb,response,n,TCP_WRITE_FLAG_COPY | TCP_WRITE_FLAG_MORE) == ERR_OK &&
       tcp_write(pcb,body,length,TCP_WRITE_FLAG_COPY) == ERR_OK && tcp_output(pcb) == ERR_OK;
#endif
  }
  // A graceful stop could flush a queued 200 header without its body.
  if(!sent){ client.abort(); return; }
  // Do not wait for a body or a slow peer's ACK on rejection.
  for(unsigned i=0; i<8 && client.peekAvailable(); ++i) client.peekConsume(client.peekAvailable());
  client.stop(1);
}

struct Session {
  const uint32_t owner = SdMedia::generation;
  WiFiClient client;
  String method, url;
  Transfer tx;
  uint32_t length = 0, start = 0, progress = millis(), low = ESP.getFreeHeap();
  uint8_t buf[4096];
  uint32_t count = 0, used = 0, processed = 0;
  enum Phase { Open, Data, Hash, Write, Sync } phase = Open;

  // One phase per deadline check, including open, seek, hash and sync.
  // In particular, a long read never buys an unconditional hash or write.
  int step(bool quiet, bool& moved){
    low = min(low,ESP.getFreeHeap());
    if(millis()-progress >= 5000) return 408;
    moved = true;
    if(phase == Open){
      int code = tx.begin(method,url,length);
      start = tx.offset;
      phase = Data;
      return code;
    }
    if(phase == Sync) return tx.complete();
    if(phase == Hash || phase == Write){
      // A voltage probe may have succeeded since this buffer was filled.
      uint32_t n = quiet ? count-processed : min(count-processed,Sector);
      if(phase == Hash) tx.updateHash(buf+processed,n);
      else if(int code = tx.block(buf+processed,n)) return code;
      processed += n;
      if(processed == count){
        processed = used = 0;
        phase = phase == Hash && tx.writing ? Write : tx.left ? Data : Sync;
      }
      return 0;
    }
    if(tx.file.curPosition() < tx.offset) return tx.advance();
    // A half sector first (or last) preserves the SD fast path in between.
    if(!used){
      uint32_t cap = quiet ? sizeof buf : Sector;
      count = tx.offset % Sector ? Record : tx.left < Sector ? tx.left : min(tx.left,cap) / Sector * Sector;
    }
    if(!tx.writing){
      phase = Hash;
      return tx.block(buf,count);
    }
    if(!client.available()){
      moved = false;
      return client.connected() ? 0 : 408;
    }
    int n = client.read(buf+used,count-used);
    if(n <= 0) return 408;
    used += n;
    if(used == count) phase = tx.expected.length() ? Hash : Write;
    return 0;
  }
  void finish(int code){
    code = tx.close(code,start);
    if(code != 200) return reply(client,code);
    char body[288];
    int n = snprintf_P(body,sizeof body,
      PSTR("{\"size\":%u,\"sha256\":\"%s\",\"heap\":%u,\"maxWriteUs\":%u,\"writeUs\":%u,"
           "\"readUs\":%u,\"hashUs\":%u,\"syncUs\":%u,\"sealed\":%u,\"active\":%u}\n"),
      tx.size,tx.digest,low,tx.maxWrite,tx.writeUs,tx.readUs,tx.hashUs,tx.syncUs,
      unsigned(sealed),unsigned(imported));
    if(n <= 0 || size_t(n) >= sizeof body) return reply(client,500);
    reply(client,200,body);
  }
};
static std::unique_ptr<Session> session;
bool busy(){ return bool(session); }
bool probing(){ return busy() && noSignal(); }

static int take(const String& method, const String& url, WiFiClient& client){
#ifdef IOTAWATT_LAB
  return 409; // even a test/status probe can change the imported directory sector
#endif
  uint32_t peer = uint32_t(client.remoteIP());
  if(busy() || !hasSD || !SdMedia::canWrite() || !validConfig ||
     webGuardCheck(webGuard,webHeavy,ESP.getFreeHeap(),millis(),peer,false,
                   ESP.getMaxFreeBlockSize()) != webGuardOK) return 503;
  // Lab clients must send the request line and headers together. Never wait
  // inside the hook or park a second socket for an incomplete header block.
  auto h = webPeekHeaders(client.peekBuffer(),min(client.peekAvailable(),size_t(1024)));
  int code = admit(method,url,h,peer);
  if(code) return code;
  if(ESP.getFreeHeap() < sizeof(Session)+WEB_GUARD_HEAVY_HEAP ||
     ESP.getMaxFreeBlockSize() < sizeof(Session)) return 503;
  std::unique_ptr<Session> s(new(std::nothrow) Session);
  if(!s) return 503;
  s->method = method;
  s->url = url;
  s->tx.expected = h.expected;
  if(s->method.length() != method.length() || s->url.length() != url.length() ||
     s->tx.expected.length() != h.expected.length()) return 503;
  s->length = h.contentLength;
  client.peekConsume(h.length);
  s->client = client;
  session = std::move(s);
  return 0;
}

void poll(uint32_t deadline, const serviceBlock* queue){
  if(!session) return;
  if(!SdMedia::current(session->owner)){
    session->client.stop();
    session.reset(); // including sessions admitted before opening their file
    return;
  }
  const bool quiet = noSignal();
  const uint32_t start = micros();
  const uint32_t budget = quiet ? 16000 : 1200;
  while(micros()-start < budget && int32_t(deadline-micros()) > (quiet ? 2000 : 1500) &&
        !(queue && queue->scheduleTime <= monotonicMillis())){
    bool moved = false;
    int code = session->step(quiet,moved);
    if(code){
      session->finish(code);
      session.reset();
      return;
    }
    if(!moved) return;
    session->progress = millis(); // including a partial read into the current block
    // Give the core a chance to advertise the newly freed RX window before
    // blocking on SPI. Keep even a continuously readable socket cooperative.
    yield();
  }
}
} // namespace Xfer
