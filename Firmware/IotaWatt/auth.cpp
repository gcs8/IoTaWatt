#ifdef IOTAWATT_HOST_TEST
#include "host_auth_deps.h"             // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#include <libb64/cencode.h>
#include "detail/mimetable.h"
#endif
#include "auth.h"
#include "settings.h"
#include "authMarker.h"

static bool authUnavailable = false;
enum authLoad : uint8_t { authLoaded, authDamaged, authLost, authUnreadable, authSlotUnreadable, authNoSD };
static authLoad authLogged = authLoaded;
static bool authRetrying(){ return authLogged == authUnreadable || authLogged == authSlotUnreadable; }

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
  bool    localRead = false;               // "Unrestricted LAN access" and the caller is on our subnet
} authRequest;

void authRequestReset(){
  authRequest.decided = false;
  authRequest.who = authWhoNobody;
  authRequest.stale = false;
  authRequest.localRead = false;
}
#ifdef IOTAWATT_HOST_TEST
static const bool authHostResetHooked = (hostRequestReset = authRequestReset, true);   // server.reset() ends a request
#endif

static PGM_P authMethodNameP(HTTPMethod method){       // as the hash has always named them
  switch(method){
    case HTTP_POST:   return PSTR("POST");
    case HTTP_PUT:    return PSTR("PUT");
    case HTTP_DELETE: return PSTR("DELETE");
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
  authRequest.localRead = localAccess && ((subnetMask & localIP) == (subnetMask & remoteIP));
  if( ! adminH1 || ! authorization.length()) return;       // no passwords (auth() allows), or no login
  if(authDebug) Serial.printf_P(PSTR("Auth: header %s\n"), authorization.c_str());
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
    return;
  }
  session->lastUsed = UTCtime();
  session->authenticated = true;        // kept over unanswered challenges when sessions run out (S21)
  authRequest.who = who;
}

bool authDecided(){
  return authRequest.decided;
}

        // Is this request allowed at this level? Decides first if nothing has yet (the router's
        // fallback when the hook couldn't). No admin password: everything is open. "Unrestricted LAN
        // access" opens the user level (reads) only, never the admin level (S37). A user login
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
  if(level == authUser) return authRequest.localRead || authRequest.who != authWhoNobody;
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
  if(authDebug) Serial.printf_P(PSTR("Auth: challenge %s\n"), authHeader);
  return String(authHeader);
}

void requestAuth() {
  server.sendHeader(String(F("WWW-Authenticate")), authChallenge());
  // /status is itself protected. Keep the challenge and disclose only the
  // retry state, never the authenticated status payload, while locked.
  if(authRetrying() && server.method() == HTTP_GET && server.uri() == F("/status"))
    server.send(401, F("application/json"), F("{\"auth\":\"retrying\"}"));
  else server.send(401, F("text/html"), F("IoTaWatt-Login"));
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

char* authRealm = nullptr;

// The "auth configured" marker follows the first committed record, never
// precedes it: a reset in between boots the new record and sets it then.
// write() is a no-op when an intact Set is already last; a damaged last
// record (which reads as set) is replaced by a clean one.
static void authMarkConfigured(){
  if(!AuthMarker::write(true)) log("Auth: could not record configured state in flash.");
}

bool authSavePwds(){
  Settings::Slots slots(Settings::Auth);
  bool saved;
  if(!adminH1) saved = slots.save(F("disabled\n"));
  else {
    const char* realm = deviceName ? deviceName : "";
    if(strchr(realm, '\n')) return false;
    String data = String(F("realm:")) + realm + '\n' + bin2hex(adminH1,16);
    if(userH1) data += bin2hex(userH1,16);
    if(localAccess) data += char(1);
    size_t expected = 7 + strlen(realm) + (userH1 ? 64 : 32) + localAccess;
    saved = data.length() == expected && slots.save(data);
  }
  if(saved) authMarkConfigured();
  return saved;
}

// SD.exists() conflates missing files with I/O errors. Only a clean
// directory lookup can establish the absence of legacy credentials.
static bool noLegacyPassword(){
  FatFile root, dir, entry;
  char name[10];
  strcpy_P(name, PSTR("iotawatt"));
  if(!root.open("/", O_RDONLY)) return false;
  if(!dir.open(&root, name, O_RDONLY)) return !root.getError();
  strcpy_P(name, PSTR("auth.txt"));
  return dir.isDir() && !entry.open(&dir, name, O_RDONLY) && !dir.getError();
}

static authLoad readPasswords(){
  using Settings::Choice;
  using Settings::State;
  Settings::Slots slots(Settings::Auth);
  File file = SD.open(F(IOTA_AUTH_PATH), FILE_READ);
  // A lookup error counts as a legacy file: it can only lead to a lock.
  bool legacy = file || !noLegacyPassword();
  Choice choice = Settings::decide(slots.slot(0), slots.slot(1), AuthMarker::isSet(), legacy);
  String contents;
  switch(choice){
    case Choice::Locked:
      for(int i : {0,1}) if(slots.slot(i).state == State::Damaged) return authDamaged;
      if(slots.ioError){
        for(int i : {0,1}){
          State state = slots.slot(i).state;
          if(state == State::Valid || state == State::Unreadable) return authSlotUnreadable;
        }
        return authLogged == authSlotUnreadable ? authSlotUnreadable : authUnreadable;
      }
      return authLost;
    // A retry must recover a password, never infer permission to open.
    case Choice::Fresh: return authRetrying() ? authLost : authLoaded;
    case Choice::A: case Choice::B:
      if(!slots.read(choice == Choice::A ? 0 : 1, contents))
        return slots.ioError ? authSlotUnreadable : authDamaged;
      authMarkConfigured();                       // self-heal: a record exists
      if(contents == F("disabled\n")) return authRetrying() ? authLost : authLoaded;
      break;
    case Choice::Migrate:
      // Never revive a stale auth.txt if the previously seen slots disappear.
      if(authLogged == authSlotUnreadable) return authLost;
      if(!file) return authUnreadable;
      if(file.isDirectory() || !file.size() || file.size() > Settings::AuthMax) return authDamaged;
      contents = file.readString();
      if(contents.length() != file.size()) return authUnreadable;
      file.close();
      break;
  }
  if(strlen(contents.c_str()) != contents.length()) return authDamaged;
  int start = 0;
  if(contents.startsWith(F("realm:"))){
    start = contents.indexOf('\n') + 1;
    if(!start) return authDamaged;
  }
  int n = contents.length() - start;
  bool lan = n && contents[start+n-1] == 1;
  if(lan) --n;
  if(n != 32 && n != 64) return authDamaged;
  for(int i=0; i<n; ++i) if(!isxdigit((unsigned char)contents[start+i])) return authDamaged;
  if(choice == Choice::Migrate){
    if(slots.save(contents)) authMarkConfigured();
    else log("Auth: using legacy credentials read-only.");
  }
  if(start) authRealm = charstar(contents.substring(6, start-1).c_str());
  adminH1 = new uint8_t[16];
  hex2bin(adminH1, contents.c_str()+start, 16);
  if(n == 64){
    userH1 = new uint8_t[16];
    hex2bin(userH1, contents.c_str()+start+32, 16);
  }
  localAccess = lan;
  return authLoaded;
}

void authRetryAfterMount(){
  if(hasSD && authRetrying()) authLoadPwds();
}

// Allocate a service only while locked on I/O. Loop treats values >1000
// as wall-clock seconds, so wait in monotonic slices even before time sync.
static void scheduleAuthRetry(){
  static bool queued = false;
  if(queued) return;
  queued = true;
  NewService([last = millis(), wait = 5000u](serviceBlock*) mutable -> uint32_t {
    if(authRetrying()){
      uint32_t elapsed = millis() - last;
      if(elapsed < wait) return constrain(wait - elapsed, 2u, 1000u);
      authRetryAfterMount();
      if(authRetrying()){
        last = millis();
        wait = wait == 5000 ? 30000 : 300000;
        return 1000;
      }
    }
    queued = false;
    return 0;
  });
}

void authLoadPwds(){
  delete[] adminH1;
  adminH1 = nullptr;
  delete[] userH1;
  userH1 = nullptr;
  delete[] authRealm;
  authRealm = nullptr;
  localAccess = false;
  authLoad result = readPasswords();
  bool retry = authRetrying();
  authUnavailable = result != authLoaded;
  if(result == authLogged) return;
  authLogged = result;
  if(authRetrying()){
    scheduleAuthRetry();
    if(!retry) log("Auth: credentials unreadable, access locked. Retrying.");
  }
  if(result == authDamaged) log("Auth: credential file damaged or missing, access locked. See README: locked credentials.");
  if(result == authLost) log("Auth: a password was set but its record is gone, access locked. See README: locked credentials.");
  // B144: config may already have changed the Digest realm during the outage.
  if(result == authLoaded && retry && authRealm && authRealm[0] && strcmp(authRealm, deviceName)){
    delete[] deviceName;
    deviceName = charstar(authRealm);
    wifiRefreshName();
  }
}

// No card at boot: the credentials are unknown until it mounts (authLoadPwds then
// decides). A unit that never had a password stays open, as before.
void authNoCard(){
  if(!AuthMarker::isSet()) return;
  authUnavailable = true;
  if(authLogged == authNoSD) return;
  authLogged = authNoSD;
  log("Auth: no SD card and a password was set on this unit, access locked.");
}

        // USB serial console (physical access only): the exact line "auth clear" clears the
        // flash "auth configured" marker and reloads. It is refused while a committed record
        // is on the card (the marker would only come straight back), so it can reopen only a
        // unit whose credential files are gone. See README: locked credentials.

static void authClearMarker(){
  if(hasSD){
    Settings::Slots slots(Settings::Auth);
    for(int i : {0,1}) if(slots.slot(i).state == Settings::State::Valid){
      Serial.println(F("auth marker kept: a credential record is on the SD card"));
      log("Auth: serial clear refused: a credential record is on the SD card.");
      return;
    }
  }
  bool cleared = AuthMarker::write(false);
  if(cleared) log("Auth: configured marker cleared from the serial console.");
  else log("Auth: could not clear the configured marker.");
  Serial.println(cleared ? F("auth marker cleared") : F("auth marker NOT cleared"));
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

