#pragma once
#include <memory>
#include "webGuard.h"

// Single-write coalesced HTTP stream with TCP_NODELAY. Chunked replies
// fit headers, framing and payload in 1024 B. Large file bodies can use
// a full MSS per write; their Content-Length header is sent separately.
// Allocates the coalescing buffer transiently on the heap only when
// ESP.getMaxFreeBlockSize() leaves comfortable headroom above WEB_GUARD_MIN_HEAP;
// otherwise falls back to main's 256 B stack buffer with zero heap spend.
// The core's sendContent() ignores short writes; WebStream owns framing
// through the last byte so only a complete response can end with a zero chunk.
class WebStream {
  static constexpr size_t heapCap = 1024;
  // The pinned lwIP build has TCP_SND_BUF = 2 * TCP_MSS. With 1024 B
  // writes, part() waits for an ACK with 872 B of send space still free.
  static constexpr size_t fileCap = 1460;
  static constexpr size_t stackCap = 256;
  static constexpr uint32_t heapHeadroom = 2048; // headroom above WEB_GUARD_MIN_HEAP after alloc
  static constexpr size_t prefixReserve = 6;   // up to "ffff\r\n"
  static constexpr size_t trailerReserve = 7;  // "\r\n0\r\n\r\n"
  static constexpr size_t maxHeaderStage = 512;

  std::unique_ptr<uint8_t[]> heapBuf;
  uint8_t stackBuf[stackCap];
  uint8_t* buf = stackBuf;
  size_t bufCap = stackCap;
  unsigned long savedTimeout = server.client().getTimeout();
  bool savedNoDelay = server.client().getNoDelay();
  bool chunked = false;
  size_t pendingHeader = 0;

  // A whole-response limit, when requested, also bounds the last frame and close.
  uint32_t streamStart = 0, streamLimit = 0;
  uint32_t frameBudget(uint32_t now) const {
    if(!streamLimit) return budget;
    uint32_t elapsed = now - streamStart;
    if(elapsed >= streamLimit) return 0;
    uint32_t left = streamLimit - elapsed;
    return left < budget ? left : budget;
  }

  bool part(const void* data, size_t len, bool final = false){
#ifdef IOTAWATT_BENCH
    extern bool benchSink(const void*, size_t, bool);
    if(benchSink(data, len, final)) return true;
#else
    (void)final;
#endif
    uint32_t start = millis();
    const uint32_t limit = frameBudget(start);
    auto expired = [&]{ return uint32_t(millis() - start) >= limit; };
    auto& client = server.client();
    // WiFiClient's timeout restarts on progress. Wait for room for the
    // entire part first, then give write only the remaining budget.
    while(client.connected() && client.availableForWrite() < int(len) && !expired()) delay(1);
    uint32_t elapsed = millis() - start;
    if(!client.connected() || elapsed >= limit) return abort(expired());
    client.setTimeout(limit - elapsed);
    if(client.write((const uint8_t*)data, len) != len || !client.connected() || expired()) return abort(expired());
    return true;
  }

protected:
  void limitDuration(uint32_t ms){ streamStart = millis(); streamLimit = ms; }
  bool failed = false;
  size_t used = 0;

public:
  static constexpr uint32_t budget = 3000;
  static constexpr size_t maxFrameBytes = heapCap;
  bool stalled = false;

  WebStream() = default;
  WebStream(uint32_t start, uint32_t limit): streamStart(start), streamLimit(limit) {}
  bool expired() const { return frameBudget(millis()) == 0; }
  WebStream(const WebStream&) = delete;
  WebStream& operator=(const WebStream&) = delete;
  ~WebStream(){
    auto& client = server.client();
    client.setNoDelay(savedNoDelay);
    client.setTimeout(savedTimeout);
  }

  bool ok() const { return !failed; }

  bool abort(bool timeout = false){
    stalled |= timeout;
    failed = true;
    pendingHeader = 0;
    used = 0;
    server.client().stop(1); // no default multi-second ACK wait
    return false;
  }

  bool begin(const char* type, bool allowHeapFrame = true, size_t length = CONTENT_LENGTH_UNKNOWN, bool window = false){
    String header;
    chunked = server.streamHeader(header, type, length);
    if(!header.endsWith(F("\r\n\r\n"))) return abort();
    if(window){
      char expected[36];
      snprintf_P(expected,sizeof expected,PSTR("\r\nContent-Length: %u\r\n"),unsigned(length));
      if(!strstr(header.c_str(),expected)) return abort();
    }
    const size_t block = allowHeapFrame ? ESP.getMaxFreeBlockSize() : 0;
    constexpr size_t reserve = WEB_GUARD_MIN_HEAP + heapHeadroom;
    const bool largeFile = length != CONTENT_LENGTH_UNKNOWN && length > heapCap;
    const size_t cap = largeFile && block >= reserve + fileCap ? fileCap : heapCap;
    if(block >= reserve + cap){
      heapBuf.reset(new (std::nothrow) uint8_t[cap]);
      if(heapBuf){
        buf = heapBuf.get();
        bufCap = cap;
      }
    }
    server.client().setNoDelay(true);
    const size_t hLen = header.length();
    // Fixed-length downloads can retry the header just like a body frame.
    if(window && hLen <= bufCap){
      memcpy(buf,header.c_str(),hLen);
      used = hLen;
      return true;
    }
    const size_t overhead = chunked ? (prefixReserve + trailerReserve + 16) : 16;
    if(length == CONTENT_LENGTH_UNKNOWN && heapBuf && hLen <= maxHeaderStage && hLen + overhead <= bufCap){
      memcpy(buf, header.c_str(), hLen);
      pendingHeader = hLen;
      return true;
    }
    return part(header.c_str(), hLen, false);
  }

  size_t payloadOffset() const {
    return pendingHeader + (chunked ? prefixReserve : 0);
  }

  uint8_t* payloadBuf(){
    return buf + payloadOffset();
  }

  size_t payloadCap() const {
    return bufCap - payloadOffset() - (chunked ? trailerReserve : 0);
  }

  // Send `len` payload bytes already placed at payloadBuf() as a single write.
  // When `final` is true, appends the terminating zero chunk (HTTP/1.1) or
  // closes cleanly after writing (HTTP/1.0).
  bool sendPayload(size_t len, bool final = false){
    if(failed) return false;
    const size_t hLen = pendingHeader;
    if(!chunked){
      const size_t total = hLen + len;
      pendingHeader = 0;
      if(total && !part(buf, total, final)) return false;
      if(final){
        uint32_t left = frameBudget(millis());
        if(!left) return abort(true);
        server.client().stop(left);
      }
      return true;
    }
    if(!len){
      pendingHeader = 0;
      if(!final) return hLen ? part(buf, hLen, false) : true;
      memcpy(buf + hLen, "0\r\n\r\n", 5);
      return part(buf, hLen + 5, true);
    }
    char pfx[12];
    int pLen = snprintf_P(pfx, sizeof pfx, PSTR("%x\r\n"), unsigned(len));
    if(pLen <= 0 || size_t(pLen) > prefixReserve) return abort();
    const size_t gap = prefixReserve - size_t(pLen);
    if(hLen && gap) memmove(buf + gap, buf, hLen);
    memcpy(buf + gap + hLen, pfx, size_t(pLen));
    size_t tailPos = hLen + prefixReserve + len;
    buf[tailPos++] = '\r';
    buf[tailPos++] = '\n';
    if(final){
      memcpy(buf + tailPos, "0\r\n\r\n", 5);
      tailPos += 5;
    }
    pendingHeader = 0;
    return part(buf + gap, tailPos - gap, final);
  }

  bool flush(){
    if(failed) return false;
    if(!used) return true;
    size_t n = used;
    used = 0;
    if(!sendPayload(n, false)) return false;
    yield();
    return true;
  }

  size_t write(uint8_t ch){
    if(failed) return 0;
    size_t cap = payloadCap();
    payloadBuf()[used++] = ch;
    if(used == cap) flush();
    return failed ? 0 : 1;
  }

  size_t write(const uint8_t* data, size_t n){
    if(failed) return 0;
    size_t written = 0;
    while(written < n && !failed){
      size_t cap = payloadCap();
      size_t space = cap - used;
      size_t take = n - written;
      if(take > space) take = space;
      memcpy(payloadBuf() + used, data + written, take);
      used += take;
      written += take;
      if(used == cap) flush();
    }
    return written;
  }

  size_t write(const char* data, size_t n){
    return write(reinterpret_cast<const uint8_t*>(data), n);
  }

  void finish(){
    if(failed) return;
    size_t n = used;
    used = 0;
    sendPayload(n, true);
  }
};
