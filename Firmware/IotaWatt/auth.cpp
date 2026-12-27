#ifdef IOTAWATT_HOST_TEST
#include "host_auth_deps.h"             // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#include <libb64/cencode.h>
#include "detail/mimetable.h"
#endif
#include "auth.h"
#include "settings.h"
#include "authMirror.h"
#include <Crypto.h>

static bool authUnavailable = false;
enum authLoad : uint8_t { authLoaded, authDamaged, authLost, authUnreadable, authLegacyUnreadable, authSlotUnreadable,
                          authNoSD, authFlashUnreadable, authFlashFallback, authPending };
static authLoad authLogged = authLoaded;
// The newest committed generation verified since boot. A retry that can
// no longer read that record must not install an older one instead.
static uint32_t authSeen = 0;
static bool sdUnreadable(){
  return authLogged == authUnreadable || authLogged == authLegacyUnreadable || authLogged == authSlotUnreadable;
}
static bool authRetrying(){
  return sdUnreadable() || authLogged == authFlashUnreadable || authLogged == authFlashFallback || authLogged == authPending;
}

static const char AUTH_HEADER[] PROGMEM = "Authorization";
static bool       authDebug = false;

/*****************************************************************************************************
 * S37: one login decision per request, made before any work and reused by every later check.
 *
 * authDecide() looks at the request's Authorization header once and records who it is: nobody, the
 * user, or the admin (and whether the right password came with an old nonce: B105's stale). auth(level)
 * then only compares that with the level the path needs. The decision is made either by the server's
 * request hook (webServer.cpp, core 3: before any body is read) or, failing that, by the first check
 * of the request. A Digest login can be verified only once per request (a second check would be a
 * replay and fail), which is why every check must reuse the first one's result.
 *
 * The decision belongs to one request: authRequestReset() clears it before each server.handleClient()
 * call (Loop.cpp; both cores serve at most one request per call) and again in the request hook (core 3).
 ****************************************************************************************************/

enum authWho {authWhoNobody, authWhoUser, authWhoAdmin};
static struct {
  bool    decided   = false;
  authWho who       = authWhoNobody;       // whose Digest login was verified
  bool    stale     = false;               // B105: the right password, an old nonce or nc
  bool    publicRead = false;              // open, or lan and on our subnet
  bool    bearer = false;                  // only the metrics route may use it
  bool    renew = false;                   // stale, and the admin's: ask even where reading is open
} authRequest;

void authRequestReset(){
  authRequest.decided = false;
  authRequest.who = authWhoNobody;
  authRequest.stale = false;
  authRequest.publicRead = false;
  authRequest.bearer = false;
  authRequest.renew = false;
}
#ifdef IOTAWATT_HOST_TEST
static const bool authHostResetHooked = (hostRequestReset = authRequestReset, true);   // server.reset() ends a request
#endif

static PGM_P authMethodNameP(HTTPMethod method){       // as the hash has always named them
  switch(method){
    case HTTP_POST:   return PSTR("POST");
    case HTTP_PUT:    return PSTR("PUT");
    case HTTP_DELETE: return PSTR("DELETE");
    case HTTP_HEAD:   return PSTR("HEAD");
    default:          return PSTR("GET");
  }
}

        // Verify the request's Digest login, if any, and record who it is. Every check of the login
        // happens here, in this order: Digest, the fields present, qop=auth, this path and realm (S26),
        // a known user with a password (S1), the password, then the nonce and nc (B105: a right password
        // with an old nonce is "stale", so the browser retries without asking).

struct AuthSpan {
  const char* ptr = nullptr;
  size_t len = 0;
  bool empty() const { return len == 0; }
  bool equals(const char* s, size_t n) const { return len == n && memcmp(ptr, s, n) == 0; }
  bool equals(const char* s) const { return s && equals(s, strlen(s)); }
};

static void md5AddBytes(MD5Builder& md5, const char* data, size_t len){
  while(len){
    uint16_t chunk = len > 0xFFFF ? 0xFFFF : uint16_t(len);
    md5.add(reinterpret_cast<const uint8_t*>(data), chunk);
    data += chunk;
    len -= chunk;
  }
}

void authDecide(const char* method, const String& path, const String& authorization, uint32_t remoteIP){
  authRequestReset();
  authRequest.decided = true;
  authRequest.publicRead = authOptions.mode == ReadMode::Open ||
    (authOptions.mode == ReadMode::Lan && subnetMask && (subnetMask & localIP) == (subnetMask & remoteIP));
  if( ! adminH1 || ! authorization.length()) return;       // no passwords (auth() allows), or no login
  if(authOptions.token && authorization.length() == 39 && path == F("/metrics") &&
     !strcmp_P(method,PSTR("GET")) && !memcmp_P(authorization.c_str(),PSTR("Bearer "),7)){
    uint8_t hash[16];
    metricsHash(authorization.c_str()+7, hash);
    authRequest.bearer = secure_compare(hash, authOptions.hash, sizeof hash);
    return;
  }
  const char* authPtr = authorization.c_str();
  const size_t authLen = authorization.length();
  if(authLen < 7 || memcmp_P(authPtr, PSTR("Digest "), 7) != 0) return;

  AuthSpan _username, _realm, _nonce, _uri, _response, _nc, _cnonce, _qop;
  const char* req = authPtr + 7;
  const size_t reqLen = authLen - 7;
  size_t pos = 0;
  while(pos < reqLen){
    while(pos < reqLen && (req[pos] == ' ' || req[pos] == '\t' || req[pos] == ',')) ++pos;
    if(pos >= reqLen) break;
    size_t keyStart = pos;
    while(pos < reqLen && req[pos] != '=' && req[pos] != ',') ++pos;
    if(pos >= reqLen || req[pos] != '='){
      if(pos < reqLen) ++pos;
      continue;
    }
    size_t keyEnd = pos;
    while(keyEnd > keyStart && (req[keyEnd - 1] == ' ' || req[keyEnd - 1] == '\t')) --keyEnd;
    size_t keyLen = keyEnd - keyStart;
    ++pos;                                                   // skip '='
    while(pos < reqLen && (req[pos] == ' ' || req[pos] == '\t')) ++pos;
    AuthSpan val;
    if(pos < reqLen && req[pos] == '"'){
      ++pos;
      size_t valStart = pos;
      while(pos < reqLen && req[pos] != '"') ++pos;
      if(pos >= reqLen) return;                              // malformed: unclosed quote
      val = {req + valStart, pos - valStart};
      ++pos;                                                 // skip closing '"'
    } else {
      size_t valStart = pos;
      while(pos < reqLen && req[pos] != ',') ++pos;
      size_t valEnd = pos;
      while(valEnd > valStart && (req[valEnd - 1] == ' ' || req[valEnd - 1] == '\t')) --valEnd;
      val = {req + valStart, valEnd - valStart};
    }
    const char* key = req + keyStart;
    if(keyLen == 8 && memcmp_P(key, PSTR("username"), 8) == 0 && _username.empty()) _username = val;
    else if(keyLen == 5 && memcmp_P(key, PSTR("realm"), 5) == 0 && _realm.empty()) _realm = val;
    else if(keyLen == 5 && memcmp_P(key, PSTR("nonce"), 5) == 0 && _nonce.empty()) _nonce = val;
    else if(keyLen == 3 && memcmp_P(key, PSTR("uri"), 3) == 0 && _uri.empty()) _uri = val;
    else if(keyLen == 8 && memcmp_P(key, PSTR("response"), 8) == 0 && _response.empty()) _response = val;
    else if(keyLen == 2 && memcmp_P(key, PSTR("nc"), 2) == 0 && _nc.empty()) _nc = val;
    else if(keyLen == 6 && memcmp_P(key, PSTR("cnonce"), 6) == 0 && _cnonce.empty()) _cnonce = val;
    else if(keyLen == 3 && memcmp_P(key, PSTR("qop"), 3) == 0 && _qop.empty()) _qop = val;
  }
  if(_realm.empty() || _nonce.empty() || _uri.empty() || _response.empty() || _cnonce.empty()) {
    if(authDebug) Serial.printf_P(PSTR("Auth: required parameters missing.\n"));
    return;
  }

        // S26: qop=auth only (RFC 2617; the server always offers it): then the hash covers nc and cnonce,
        // and a captured response can't be replayed with new nc values. The response must be for this
        // request's path (the uri's part before '?') and this device's realm.

  if(_qop.len != 4 || memcmp_P(_qop.ptr, PSTR("auth"), 4) != 0) return;
  const char* qmark = static_cast<const char*>(memchr(_uri.ptr, '?', _uri.len));
  const size_t uriPathLen = qmark ? size_t(qmark - _uri.ptr) : _uri.len;
  if(uriPathLen != path.length() || memcmp(_uri.ptr, path.c_str(), uriPathLen) != 0) return;
  if(!_realm.equals(deviceName)) return;

  char h1Hex[33];
  authWho who;
  if(_username.len == 5 && memcmp_P(_username.ptr, PSTR("admin"), 5) == 0){
    bin2hex(adminH1, 16, h1Hex);
    who = authWhoAdmin;
  }
  else if(_username.len == 4 && memcmp_P(_username.ptr, PSTR("user"), 4) == 0 && userH1){
    bin2hex(userH1, 16, h1Hex);
    who = authWhoUser;
  }
  else {
    return;                             // unknown user, or "user" with no user password set (S1)
  }

  MD5Builder md5;
  uint8_t digest[16];
  char h2Hex[33];
  char expectedHex[33];
  md5.begin();
  md5AddBytes(md5, method, strlen(method));
  md5AddBytes(md5, ":", 1);
  md5AddBytes(md5, _uri.ptr, _uri.len);
  md5.calculate();
  md5.getBytes(digest);
  bin2hex(digest, 16, h2Hex);

  const char colon = ':';
  char authLit[7];
  strcpy_P(authLit, PSTR(":auth:"));
  md5.begin();
  md5AddBytes(md5, h1Hex, 32);
  md5AddBytes(md5, &colon, 1);
  md5AddBytes(md5, _nonce.ptr, _nonce.len);
  md5AddBytes(md5, &colon, 1);
  md5AddBytes(md5, _nc.ptr, _nc.len);
  md5AddBytes(md5, &colon, 1);
  md5AddBytes(md5, _cnonce.ptr, _cnonce.len);
  md5AddBytes(md5, authLit, 6);
  md5AddBytes(md5, h2Hex, 32);
  md5.calculate();
  md5.getBytes(digest);
  bin2hex(digest, 16, expectedHex);

  if(_response.len != 32) return;
  uint8_t diff = 0;
  for(size_t i = 0; i < 32; ++i) diff |= uint8_t(_response.ptr[i] ^ expectedHex[i]);
  if(diff){
    return;                             // wrong password: a plain 401, and the browser asks
  }

  authSession* session = nullptr;
  if(_nonce.len == 32 && _nc.len > 0 && _nc.len <= 16){
    char nonceBuf[33];
    char ncBuf[17];
    memcpy(nonceBuf, _nonce.ptr, 32);
    nonceBuf[32] = '\0';
    memcpy(ncBuf, _nc.ptr, _nc.len);
    ncBuf[_nc.len] = '\0';
    session = getAuthSession(nonceBuf, ncBuf);
  }
  if(! session){
    if(authDebug) Serial.printf_P(PSTR("Auth: no active auth session (stale).\n"));
    authRequest.stale = true;
    authRequest.renew = who == authWhoAdmin;
    return;
  }
  session->lastUsed = UTCtime();
  session->authenticated = true;        // kept over unanswered challenges when sessions run out (S21)
  authRequest.who = who;
}

bool authLocalRead(){
  return authRequest.publicRead && authOptions.mode == ReadMode::Lan && authRequest.who == authWhoNobody;
}

bool authDecided(){
  return authRequest.decided;
}

        // Is this request allowed at this level? Decides first if nothing has yet (the router's
        // fallback when the hook couldn't). No admin password: everything is open. The read mode
        // opens only the user level, never the admin level (S37). A user login
        // reaches the user level; the admin login both.

bool auth(authLevel level){
  if( ! authRequest.decided){
    char methodBuf[8];
    strcpy_P(methodBuf, authMethodNameP(server.method()));
    authDecide(methodBuf, server.uri(), server.header(FPSTR(AUTH_HEADER)),
               (uint32_t)server.client().remoteIP());
  }
  if(level == authNone) return true;
  if(authUnavailable) return false;
  if(level == authOpenMetrics) return true;
  if(!adminH1) return true;
  if(level == authMetrics && authRequest.bearer) return true;
  if(level == authUser && authRequest.renew) return false;
  if(level == authUser || level == authMetrics) return authRequest.publicRead || authRequest.who != authWhoNobody;
  return authRequest.who == authWhoAdmin;
}

        // The WWW-Authenticate value for a 401: a new session's nonce, stale=true when the request's
        // password was right but its nonce or nc wasn't (B105).

String authChallenge(){
  char authHeader[128];
  char nonceHex[33];
  authSession* session = newAuthSession();
  bin2hex(session->nonce, 16, nonceHex);
  if(authRequest.stale){
    snprintf_P(authHeader, sizeof(authHeader), PSTR("Digest realm=\"%s\",qop=\"auth\",nonce=\"%s\",stale=true"), deviceName, nonceHex);
  } else {
    snprintf_P(authHeader, sizeof(authHeader), PSTR("Digest realm=\"%s\",qop=\"auth\",nonce=\"%s\""), deviceName, nonceHex);
  }
  return String(authHeader);
}

void requestAuth() {
  server.sendHeader(String(F("WWW-Authenticate")), authChallenge());
  server.send(401, F("text/html"), F("IoTaWatt-Login"));
}

        // extract a parameter from authorization header String

String extractParam(String& authReq, const String& param, const char delimit){
  int _begin = authReq.indexOf(param);
  if (_begin == -1) return "";
  _begin = _begin + param.length();
  char delim = authReq[_begin];
  if(delim == '\"'){
    _begin++;
  } else {
    delim = ',';
  }
  int _end = authReq.indexOf(delim, _begin);
  if(_end == -1 && delim == ','){
    _end = authReq.length();
  }  
  String result = authReq.substring(_begin, _end);
  return result;
}

        // Create a new authorization session

#define AUTH_SESSIONS_MAX 8                 // each challenge allocates one: bound them

authSession* newAuthSession(){
  purgeAuthSessions();
  if(authCount() >= AUTH_SESSIONS_MAX){             // reuse the least recently used one, preferring
    authSession* oldest = nullptr;                    // a challenge nobody answered (S21: a flood of new
    for(authSession* s = authSessions; s; s = s->next){   // challenges mustn't log everyone out)
      if( ! oldest || (oldest->authenticated && ! s->authenticated) ||
          (oldest->authenticated == s->authenticated && s->lastUsed < oldest->lastUsed)) oldest = s;
    }
    oldest->authenticated = false;
    oldest->IP = server.client().remoteIP();
    oldest->lastUsed = UTCtime();
    memset(oldest->nc, 0, sizeof(oldest->nc));
    getNonce(oldest->nonce);
    return oldest;
  }
  authSession* session = (authSession*) &authSessions;
  while(session->next){
      // if(session->next->IP == server.client().remoteIP() && 
      //     session->next->nc[3] == 0 ){
      //     authSession* oldSession = session->next;
      //     session->next = oldSession->next;
      //     delete oldSession;
      // } else {
          session = session->next;
      // }
  }
  session->next = new authSession;
  session = session->next;
  session->IP = server.client().remoteIP();
  session->lastUsed = UTCtime();
  getNonce(session->nonce);
    return session;
}

        // Get existing authorization session if it exists.
        // Note: Several browsers, while sending unique nc with each auth header,
        // do not always send in increasing order.  Observed issue with Firefox and
        // Chrome. Seems to be caused by requests arriving in different order than
        // created. By keeping last 4 nc, we allow an auth whose nonce is greater
        // than the oldest of the last 4 and not equal to any of the last 4.

authSession* getAuthSession(const char* nonce, const char* nc){
    if(!authSessions || strlen(nonce) != 32 || strlen(nc) == 0) return nullptr;
    purgeAuthSessions();
    uint8_t _nonce[16];
    uint32_t _nc;
    hex2bin(_nonce, nonce, 16);
    _nc = strtol(nc, nullptr, 16);
    authSession* session = authSessions;
    while(session){
        if(memcmp(session->nonce, _nonce, 16) == 0 && _nc > session->nc[0]){
          if(_nc == session->nc[1] || _nc == session->nc[2] || _nc == session->nc[3]){
            return nullptr;
          }
          session->nc[0] = session->nc[1];
          session->nc[1] = session->nc[2];
          session->nc[2] = session->nc[3];
          session->nc[3] = _nc;
          return session;
        }
        session = session->next;
    }
    return nullptr;
}

void  purgeAuthSessions(){
    authSession* session = (authSession*)&authSessions;
    while(session->next){
        if((session->next->lastUsed + 600) < UTCtime()){
            authSession* expSession = session->next;
            session->next = expSession->next;
            delete expSession;
        } else {
            session = session->next;
        }
    }
}

void  getNonce(uint8_t* nonce){
    uint32_t* word = (uint32_t*)nonce;
    word[0] = RANDOM_REG32;
    word[1] = RANDOM_REG32;
    word[2] = RANDOM_REG32;
    word[3] = RANDOM_REG32;
}  

String calcH1(const char* username, const char* realm, const char* password){
  MD5Builder md5;
  md5.begin();
  md5.add(username);
  md5.add(":");
  md5.add(realm);
  md5.add(":");
  md5.add(password);
  md5.calculate();
  return md5.toString();
}

static char* authRealm = nullptr;
// Two facts, and a save is owed while both hold. realmMissing: the installed
// hashes were stored without a realm. nameKnown: deviceName came from this
// card's primary config, and no record has settled the name since. A failed
// read clears the first and keeps the second, so the next good read binds.
static bool realmMissing = false, nameKnown = false;
static bool realmOwed(){ return realmMissing && nameKnown; }
bool authNeedsRealm(){ return realmMissing || authUnavailable; }

// The "auth configured" marker follows the first committed record, never
// precedes it: a reset in between boots the new record and sets it then.
// write() is a no-op when an intact Set is already last; a damaged last
// record (which reads as set) is replaced by a clean one.
static void authMarkConfigured(){
  if(!AuthMarker::write(true)) log("Auth: could not record configured state in flash.");
}

// Keep the old payload for login/lan. Mode 2 means open. An optional
// colon and 32 hex digits hold the metrics verifier, never the token.
static bool encodePasswords(String& data){
  size_t expected = 9;
  if(!adminH1) data = F("disabled\n");
  else {
    const char* realm = deviceName ? deviceName : "";
    if(strchr(realm, '\n')) return false;
    expected = 7 + strlen(realm) + (userH1 ? 64 : 32);
    data = F("realm:");
    data += realm;
    data += '\n';
    data += bin2hex(adminH1,16);
    if(userH1) data += bin2hex(userH1,16);
  }
  if(authOptions.mode != ReadMode::Login){ data += char(authOptions.mode); ++expected; }
  if(authOptions.token && adminH1){
    data += ':';
    data += bin2hex(authOptions.hash,16);
    expected += 33;
  }
  return data.length() == expected && expected <= Settings::AuthMax;
}

static authLoad installPasswords(const String& contents, bool legacy);
static void refreshMirror(AuthMirror::Pair& mirror, const String& data, uint32_t gen);

// repair: the background save of a name, never over a record it didn't load.
// The owner's own change is not held back.
static bool savePasswords(bool* mirrorFailed, bool repair){
  if(!hasSD || SdMedia::blocked || authUnavailable) return false;
  String data;
  if(!encodePasswords(data)) return false;
  Settings::Slots slots(Settings::Auth);
  AuthMirror::Pair mirror;
  if(mirror.readError()) return false;
  uint32_t sdGen = slots.newest() < 0 ? 0 : slots.slot(slots.newest()).generation;
  if(repair && (sdGen > authSeen || mirror.generation() > authSeen)){
    // Take over the newer record once a usable pair is read whole. Until
    // then keep the login that works now.
    if(sdGen >= mirror.generation() &&
       Settings::decide(slots.slot(0), slots.slot(1), false, false) != Settings::Choice::Locked &&
       slots.read(slots.newest(),data) && installPasswords(data,false) == authLoaded){
      authSource = AuthSource::SDCard;
      refreshMirror(mirror,data,sdGen);
      nameKnown = realmMissing;         // this device wrote it, so the name is the current one
    }
    return false;
  }
  uint32_t previous = MAX(sdGen ? sdGen : 1u, MAX(mirror.generation(), authSeen));
  if(previous == UINT32_MAX || !slots.begin()) return false;
  if(!slots.append((const uint8_t*)data.c_str(),data.length())){ slots.abandon(); return false; }
  if(!slots.finish() || !mirror.prepare(data,previous+1) || !slots.publish(previous)) return false;
  authSeen = previous+1;
  realmMissing = nameKnown = false;
  authMarkConfigured();
  authSource = AuthSource::SDCard;
  authLogged = authLoaded; // retire any SD fallback retry
  // The SD commit is durable. Never put the old password back in RAM
  // on a late flash failure. Tell the caller to retry with the new one.
  const bool failed = !mirror.sync(data,previous+1,true);
  if(mirrorFailed) *mirrorFailed = failed;
  if(failed) log("Auth: SD saved but flash mirror failed. Keep the card installed.");
  return true;
}
bool authSavePwds(bool* mirrorFailed){ return savePasswords(mirrorFailed, false); }

// SD.exists() conflates missing files with I/O errors. Only a clean
// directory lookup can establish the absence of legacy credentials.
static bool noLegacyPassword(){
  SdMedia::Fat root, dir, entry;
  char name[10];
  strcpy_P(name, PSTR("iotawatt"));
  if(!root.open("/", O_RDONLY)) return false;
  if(!dir.open(&root, name, O_RDONLY)) return !root.getError();
  strcpy_P(name, PSTR("auth.txt"));
  return dir.isDir() && !entry.open(&dir, name, O_RDONLY) && !dir.getError();
}

static authLoad readSD(String& contents, uint32_t& gen, bool mirrored){
  using Settings::Choice;
  using Settings::State;
  Settings::Slots slots(Settings::Auth);
  SdMedia::Stream file = SdMedia::open(F(IOTA_AUTH_PATH), FILE_READ);
  // A lookup error counts as a legacy file: it can only lead to a lock.
  bool legacy = file || !noLegacyPassword();
  Choice choice = Settings::decide(slots.slot(0), slots.slot(1), mirrored || AuthMarker::isSet(), legacy);
  // Report the newest CRC-verified generation even when the pair is
  // unusable or its payload cannot be loaded: an older copy must not win.
  gen = MAX(slots.slot(0).generation, slots.slot(1).generation);
  // Keep evidence of a real file across subsequent lookup failures. A
  // failed lookup alone says nothing about whether a password was set.
  const authLoad lookupFailure = sdUnreadable() ? authLogged : authUnreadable;
  switch(choice){
    case Choice::Locked:
      for(int i : {0,1}) if(slots.slot(i).state == State::Damaged) return authDamaged;
      if(slots.ioError){
        for(int i : {0,1}){
          State state = slots.slot(i).state;
          if(state == State::Valid || state == State::Unreadable) return authSlotUnreadable;
        }
        return lookupFailure;
      }
      return authLost;
    case Choice::Fresh:
      // A vanished auth.txt that we actually opened is evidence of loss.
      if(authLogged == authLegacyUnreadable) return authDamaged;
      return authLogged == authSlotUnreadable ? authLost : authLoaded;
    case Choice::A: case Choice::B:
      // decide() picks the newest valid slot, the generation reported above.
      if(!slots.read(choice == Choice::A ? 0 : 1, contents))
        return slots.ioError ? authSlotUnreadable : authDamaged;
      return authLoaded;
    case Choice::Migrate:
      // Never revive a stale auth.txt if the previously seen slots disappear.
      if(authLogged == authSlotUnreadable) return authLost;
      if(!file) return lookupFailure;
      if(file.isDirectory() || !file.size() || file.size() > Settings::AuthMax) return authDamaged;
      contents = file.readString();
      if(contents.length() != file.size()) return authLegacyUnreadable;
      file.close();
      break;
  }
  return authLoaded;
}

static bool hexDigits(const char* p, size_t n){
  while(n--) if(!isxdigit((unsigned char)*p++)) return false;
  return true;
}

static void clearPasswords(){
  ++authRevision;
  delete[] adminH1;
  adminH1 = nullptr;
  delete[] userH1;
  userH1 = nullptr;
  delete[] authRealm;
  authRealm = nullptr;
  realmMissing = false;
  authOptions = {};
  authSource = AuthSource::None;
}

// Keep the live policy until validation and every allocation succeed.
static authLoad installPasswords(const String& contents, bool legacy){
  if(!contents.length() || strlen(contents.c_str()) != contents.length()) return authDamaged;
  const char* bytes = contents.c_str();
  size_t n = contents.length();
  AuthOptions options;
  if(!legacy && n >= 33 && bytes[n-33] == ':'){
    if(!hexDigits(bytes+n-32,32)) return authDamaged;
    hex2bin(options.hash,bytes+n-32,16);
    options.token = true;
    n -= 33;
  }
  if(n && (bytes[n-1] == 1 || (!legacy && bytes[n-1] == 2))) options.mode = ReadMode(bytes[--n]);
  if(!legacy && !options.token && n == 9 && !memcmp_P(bytes,PSTR("disabled\n"),9)){
    if(authLogged == authSlotUnreadable) return authLost;
    clearPasswords();
    authOptions = options;
    return authLoaded;
  }
  size_t start = 0;
  if(contents.startsWith(F("realm:"))){
    start = contents.indexOf('\n') + 1;
    if(!start || start > n) return authDamaged;
  }
  n -= start;
  if((n != 32 && n != 64) || !hexDigits(bytes+start,n)) return authDamaged;
  std::unique_ptr<uint8_t[]> admin(new (std::nothrow) uint8_t[16]);
  std::unique_ptr<uint8_t[]> user(n == 64 ? new (std::nothrow) uint8_t[16] : nullptr);
  std::unique_ptr<char[]> realm(start > 7 ? new (std::nothrow) char[start-6] : nullptr);
  if(!admin || (n == 64 && !user) || (start > 7 && !realm)) return authSlotUnreadable;
  if(realm){ memcpy(realm.get(),bytes+6,start-7); realm[start-7] = 0; }
  hex2bin(admin.get(),bytes+start,16);
  if(user) hex2bin(user.get(),bytes+start+32,16);
  clearPasswords();
  realmMissing = !realm;
  authRealm = realm.release();
  adminH1 = admin.release();
  userH1 = user.release();
  authOptions = options;
  return authLoaded;
}

static uint32_t fallbackGen = 0;

// The one rule for choosing credentials: only a record of exactly this
// generation may be installed. It is the newest generation verified
// anywhere: either SD slot (even when decide() cannot use the pair or its
// payload cannot be loaded), either flash slot, a staged flash record, or
// an earlier attempt since boot. If that record cannot be loaded, lock
// and retry. A readable SD pair at or above the committed flash copy
// settles a stage: its publication never completed there.
static uint32_t maxSeen(const AuthMirror::Pair& mirror, uint32_t sdGen, bool settled){
  authSeen = MAX(authSeen, MAX(sdGen, mirror.generation()));
  return settled ? authSeen : MAX(authSeen, mirror.stagedGeneration());
}

// The newest record is unavailable: never report success or a fallback.
static authLoad locked(authLoad result){
  return result == authLoaded || result == authNoSD || result == authFlashFallback ? authFlashUnreadable : result;
}

static void refreshMirror(AuthMirror::Pair& mirror, const String& data, uint32_t gen){
  authMarkConfigured();
  authSeen = MAX(authSeen, gen);
  if(!mirror.sync(data,gen)) log("Auth: could not refresh flash mirror.");
  else if(mirror.changed()) log("Auth: flash copy synced (gen %u).", unsigned(gen));
}

// A periodic probe is not a boot. Keep the working flash copy while it is
// still the newest verified generation, whatever else failed.
static authLoad recheckSD(){
  String data;
  uint32_t gen = 0;
  authLoad result = readSD(data,gen,true);
  AuthMirror::Pair mirror;
  const uint32_t newest = maxSeen(mirror,gen,result == authLoaded && gen >= mirror.generation());
  if(!mirror.readError() && result == authLoaded && gen == newest){
    result = installPasswords(data,false);
    if(result == authLoaded){
      authSource = AuthSource::SDCard;
      refreshMirror(mirror,data,gen);
      return authLoaded;
    }
  }
  if(newest == fallbackGen) return authFlashFallback;
  clearPasswords();
  return locked(result);
}

// Bind deferred legacy migration to this candidate. Never reread and
// potentially replace the verified login policy after the CID decision.
static String legacyPayload;
static uint32_t legacyOwner;
static authLoad readPasswords(bool card){
  AuthMirror::Pair mirror;
  // An unread sector could be the newest one, even with no marker.
  // A verified slot still counts when its peer cannot be read: never let a
  // later attempt install anything older than what was already verified.
  if(mirror.readError()){
    authSeen = MAX(authSeen, mirror.generation());
    return sdUnreadable() ? authLogged : authFlashUnreadable;
  }
  const uint32_t flashGen = mirror.generation();
  // Losing the mount during an SD retry cannot establish a fresh unit.
  if(!card && !flashGen && sdUnreadable()) return authLogged;
  uint32_t gen = 0;
  String data;
  authLoad result = card ? readSD(data,gen,flashGen != 0) :
    (AuthMarker::isSet() ? authNoSD : authLoaded);
  if(!authRetrying() && gen && flashGen && (gen != flashGen || (result == authLoaded && !mirror.current(data,gen))))
    log("Auth: SD and flash differ (generations %u and %u).", unsigned(gen), unsigned(flashGen));
  const uint32_t newest = maxSeen(mirror,gen,card && result == authLoaded && gen >= flashGen);
  bool refused = false;
  // Generation 0 is a legacy auth.txt, possible only with nothing newer.
  if(result == authLoaded && gen == newest && (gen || data.length())){
    result = installPasswords(data,!gen);
    // Only a damaged SD payload may defer to the flash copy of it.
    refused = result != authDamaged;
    if(result == authLoaded){
      authSource = AuthSource::SDCard;
      if(!gen){
        if(SdMedia::stage != SdMedia::Idle){
          legacyOwner = SdMedia::generation;
          legacyPayload = std::move(data);
          return authLoaded;
        }
        Settings::Slots slots(Settings::Auth);
        if(!slots.save(data)){
          log("Auth: using legacy credentials read-only.");
          return authLoaded;
        }
        gen = slots.slot(slots.newest()).generation;
      }
      refreshMirror(mirror,data,gen);
      return authLoaded;
    }
  }
  if(!newest) return result;   // no record anywhere: fresh, or the SD verdict
  if(flashGen == newest && !refused){
    String flash;
    // Only the SD path above parses legacy records.
    if(!mirror.read(flash) || installPasswords(flash,false) != authLoaded) return authFlashUnreadable;
    authSource = AuthSource::Flash;
    fallbackGen = flashGen;
    if(card && result != authLoaded)
      log("Auth: SD credentials damaged, missing or unreadable. Using flash, retrying SD.");
    return card ? authFlashFallback : authLoaded;
  }
  if(!card && mirror.pending()) return authPending;
  return locked(result);
}

void authPublishLegacy(){
  if(!legacyPayload.length()) return;
  String data = std::move(legacyPayload);
  if(!hasSD || SdMedia::stage != SdMedia::Idle || !SdMedia::current(legacyOwner) || authSeen) return;
  Settings::Slots slots(Settings::Auth);
  AuthMirror::Pair mirror;
  if(mirror.readError() || slots.hasRecord || !slots.save(data)){
    log("Auth: using legacy credentials read-only.");
    return;
  }
  refreshMirror(mirror,data,slots.slot(slots.newest()).generation);
}

// Save the record with its name once both are known. Retry only the write,
// never reload a working login just because the card was read-only.
static void scheduleAuthRetry();
static void saveRealm(){
  if(!realmOwed()) return;
  if(!authRetrying() && SdMedia::canWrite()) savePasswords(nullptr, true);
  if(realmOwed()) scheduleAuthRetry();
}
// Only the card's own current config may name a record for good. An older
// copy can hold the name from before a rename: use it for this run only.
void authNameLoaded(char* name, bool primary){
  if(!name) return;
  delete[] deviceName;
  deviceName = name;
  nameKnown = primary;
  if(!primary) log("Auth: device name %s is from a fallback config, not saved.", deviceName);
  saveRealm();
}

void authRetryAfterMount(bool newMount){
  if(newMount){
    authRequestReset();
    legacyPayload = String();
    // A different authority may have the same realm. Discard its peer's
    // outstanding challenges but never clear the verified generation floor.
    while(authSessions){
      auto old = authSessions;
      authSessions = old->next;
      delete old;
    }
    // A same-card remount skips Configure. A replacement must supply its own name.
    if(!SdMedia::attached) nameKnown = false;
  } else if(SdMedia::stage != SdMedia::Idle) return;
  if(newMount || authRetrying()){
    if(hasSD) authLoadPwds();
    else if(authLogged != authFlashFallback) authNoCard();
  }
  saveRealm();
}

// Retry I/O errors and recheck SD while running on a flash fallback. Loop treats values >1000
// as wall-clock seconds, so wait in monotonic slices even before time sync.
static void scheduleAuthRetry(){
  static bool queued = false;
  if(queued) return;
  queued = true;
  NewService([last = millis(), wait = 5000u](serviceBlock*) mutable -> uint32_t {
    if(authRetrying() || realmOwed()){
      uint32_t elapsed = millis() - last;
      if(elapsed < wait) return constrain(wait - elapsed, 2u, 1000u);
      authRetryAfterMount();
      if(authRetrying() || realmOwed()){
        last = millis();
        wait = wait == 5000 ? 30000 : 300000;
        return 1000;
      }
    }
    queued = false;
    return 0;
  });
}

static void loadPasswords(bool card){
  const bool recheck = card && authLogged == authFlashFallback;
  if(!recheck) clearPasswords();
  authLoad result = recheck ? recheckSD() : readPasswords(card);
  bool retry = authRetrying();
  authUnavailable = result != authLoaded && result != authFlashFallback;
  if(!authNeedsRealm()) nameKnown = false; // the record has a name, or no passwords
  // A late card mount, a retry or physical recovery can replace the
  // current realm. It is also needed before Wi-Fi starts without a card.
  if(authRealm && strcmp(authRealm,deviceName)){
    delete[] deviceName;
    deviceName = authRealm; // transfer the allocation, no throwing new at boot
    authRealm = nullptr;
    if(retry) wifiRefreshName();
  }
  // Report persistent failures without logging the short retries or
  // every five-minute poll. Use unsigned elapsed time across millis wrap.
  static uint32_t lastNotice;
  if(result == authLogged){
    if(retry && uint32_t(millis() - lastNotice) >= 3600000u){
      lastNotice = millis();
      if(authUnavailable) log("Auth: credential recheck failed, still locked. Retrying.");
      else log("Auth: SD recheck failed, still using flash. Retrying.");
    }
    return;
  }
  authLogged = result;
  if(authRetrying()){
    if(!retry) lastNotice = millis();
    scheduleAuthRetry();
    if(result == authPending) log("Auth: pending save, access locked. Reinsert original card or use USB auth clear to reset.");
    else if(result == authFlashUnreadable) log("Auth: cannot verify flash layout, record or pending commit, access locked. Retrying.");
    else if(authUnavailable && !retry) log("Auth: credentials unreadable, access locked. Retrying.");
  }
  if(result == authNoSD) log("Auth: no SD card and no readable flash credentials, access locked.");
  if(result == authDamaged) log("Auth: credential file damaged or missing, access locked. See README: locked credentials.");
  if(result == authLost) log("Auth: cannot verify the current credential record, access locked. See README: locked credentials.");
}

void authLoadPwds(){ loadPasswords(hasSD); }
void authNoCard(){ loadPasswords(false); }

// USB serial console (physical access only): do not clear the marker if
// a committed record exists or an SD error prevents ruling one out.
static void authClearMarker(){
  if(SdMedia::stage != SdMedia::Idle){
    Serial.println(F("auth marker kept: SD recovery in progress"));
    return;
  }
  if(hasSD){
    Settings::Slots slots(Settings::Auth);
    if(slots.ioError || slots.newest() >= 0){
      Serial.println(F("auth marker kept: credential slot valid or unreadable"));
      log("Auth: serial clear refused: credential slot valid or unreadable.");
      return;
    }
  }
  bool cleared = AuthMirror::clear() && AuthMarker::write(false);
  if(cleared) log("Auth: configured marker cleared from the serial console.");
  else log("Auth: could not clear the configured marker.");
  Serial.println(cleared ? F("auth marker cleared") : F("auth marker NOT cleared"));
  if(cleared) authSeen = 0;                     // only a completed physical recovery forgets earlier records
  authLogged = authLoaded;                      // re-evaluate and log afresh
  if(hasSD) authLoadPwds();
  else { authUnavailable = false; authNoCard(); }
}

void authConsole(){
  static const char command[] PROGMEM = "auth clear";
  static uint8_t matched = 0;                   // 0xff: this line already differs
  while(Serial.available() > 0){
    int c = Serial.read();
    if(c == '\r' || c == '\n'){
      bool exact = matched != 0xff && !pgm_read_byte(command + matched);
      matched = 0;
      if(exact) authClearMarker();
    }
    else if(matched != 0xff && pgm_read_byte(command + matched) && c == (int)pgm_read_byte(command + matched)) ++matched;
    else matched = 0xff;
  }
}

int     authCount(){
  int count = 0;
  authSession* session = (authSession*)&authSessions;
  while(session->next){
    count++;
    session = session->next;
  }
  return count;     
}

