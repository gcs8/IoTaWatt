#ifndef webGuard_h
#define webGuard_h

/*******************************************************************************************************
 * Web server overload guard
 *
 * The web server handles one request at a time, between measurement cycles. Nothing stopped a caller
 * that polls too fast (or a stuck script) from keeping it busy, or a large reply from being started
 * when the heap is nearly exhausted, which can restart the device. Before a request is handled,
 * webGuardCheck() decides whether to answer "503 Service Unavailable" with a Retry-After instead:
 *
 *  - below WEB_GUARD_MIN_HEAP: only the pressure diagnostic login and capped reply can pass;
 *  - streamed polls need a contiguous block; stats, lists and uploads also need the heavy heap floor.
 *    Rate-limited handlers take a token from the caller's bucket, which holds WEB_GUARD_BURST
 *    tokens and gains one every WEB_GUARD_REFILL_MS. Bursts (e.g. a dashboard refreshing)
 *    pass; a caller asking faster than that, sustained, is told to retry.
 *
 * Each caller (remote IP) has its own bucket, WEB_GUARD_CLIENTS of them, the least recently used one
 * reused for a new caller: a script polling too fast is refused, not Home Assistant or the web UI
 * beside it. A bucket is charged only when a request is going to be handled: the web server asks with
 * charge=false before authenticating (the heap checks apply to every request) and charges after a login
 * succeeds (B142: a Digest 401 challenge reaches no handler, so it costs nothing; Home Assistant's
 * polling authenticates every request, which used to spend the burst twice over). The small device
 * status request the menu bar makes on every page (/status?device=yes) is light.
 *
 * The logic is pure (heap and time are arguments), so it is unit tested on the host.
 ******************************************************************************************************/

#include <stdint.h>

#define WEB_GUARD_MIN_HEAP        6000      // bytes: floor for regular requests
#define WEB_GUARD_MIN_BLOCK       4096
// Reserve room for a Digest session and response headers even though the
// fixed diagnostic body lives in flash. Do not build a status stream here.
#define WEB_GUARD_DIAG_HEAP       4096
#define WEB_GUARD_DIAG_BLOCK      1024
#define WEB_GUARD_POLL_BLOCK      2048
#define WEB_GUARD_HEAVY_HEAP     10000
#define WEB_GUARD_RECOVER_MS      3000
#define WEB_GUARD_BURST             10      // heavy requests allowed back to back: one Home Assistant
                                            // poll is 7 (its connect() runs twice), so 6 covered three
#define WEB_GUARD_REFILL_MS        400      // one more heavy request allowed every this many ms
#define WEB_GUARD_CLIENTS            4      // callers tracked separately

enum webGuardCost { webLight, webPoll, webHeavy, webDiagnostic };
enum webGuardReason { webGuardOK = 0, webGuardLowHeap, webGuardTooFast };

struct WebGuardClient {
  uint32_t ip = 0;
  uint32_t creditMs = WEB_GUARD_BURST * WEB_GUARD_REFILL_MS;   // bucket in ms: a heavy request costs
  uint32_t lastMs = 0;                                         // WEB_GUARD_REFILL_MS, time adds 1 per ms
  bool     started = false;
};

struct WebGate {
  bool shed = false, low = false, sampled = false;
  uint32_t since = 0;
  void sample(bool enough, uint32_t now){
    const bool pressure = !enough;
    // One good observation breaks a pressure streak immediately, even
    // though admission waits for three good seconds before reopening.
    if(!sampled || low != pressure) since = now;
    sampled = true;
    low = pressure;
    if(low) shed = true;
    else if(now - since >= WEB_GUARD_RECOVER_MS) shed = false;
  }
};

struct WebGuard {
  WebGuardClient clients[WEB_GUARD_CLIENTS];
  uint32_t refusedHeap = 0;                         // counts since the last log line
  uint32_t refusedFast = 0;
  uint32_t lastLogMs = 0;
  bool     logged = false;
  WebGate heavy, poll, critical, ota;
  uint32_t lastSample = 0;
  static bool pollOK(uint32_t heap, uint32_t block){
    return heap >= WEB_GUARD_MIN_HEAP && block >= WEB_GUARD_POLL_BLOCK;
  }
  // Dispatch and requests share pressure evidence, not admission hysteresis.
  // An uploader dip between requests must not start a three-second poll ban.
  void observe(uint32_t heap, uint32_t block, uint32_t now){
    // Don't bridge an unobserved interval (e.g. a long synchronous handler).
    if(now - lastSample > 10000) critical.sampled = ota.sampled = false;
    lastSample = now;
    ota.sample(block >= 8192, now);
    critical.sample(pollOK(heap, block), now);
  }
  void sample(uint32_t heap, uint32_t block, uint32_t now){
    observe(heap, block, now);
    poll.sample(pollOK(heap, block), now);
    heavy.sample(heap >= WEB_GUARD_HEAVY_HEAP && block >= WEB_GUARD_MIN_BLOCK, now);
  }
};

extern WebGuard webGuard;

webGuardCost   webRequestCost(const char* uri, bool stats = false);
webGuardReason webGuardCheck(WebGuard& guard, webGuardCost cost, uint32_t freeHeap, uint32_t nowMs, uint32_t clientIP = 0, bool charge = true, uint32_t block = UINT32_MAX);
uint32_t       webGuardRetryAfter(webGuardReason reason);   // seconds, for the Retry-After header

#endif
