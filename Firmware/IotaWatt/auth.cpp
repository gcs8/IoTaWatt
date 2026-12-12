#ifdef IOTAWATT_HOST_TEST
#include "host_auth_deps.h"             // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#include <libb64/cencode.h>
#include "detail/mimetable.h"
#endif
#include "auth.h"
#include "settings.h"

static bool authUnavailable = false;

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

static const char* authMethodName(HTTPMethod method){       // as the hash has always named them
  switch(method){
    case HTTP_POST:   return "POST";
    case HTTP_PUT:    return "PUT";
    case HTTP_DELETE: return "DELETE";
    default:          return "GET";
  }
}

        // Verify the request's Digest login, if any, and record who it is. Every check of the login
        // happens here, in this order: Digest, the fields present, qop=auth, this path and realm (S26),
        // a known user with a password (S1), the password, then the nonce and nc (B105: a right password
        // with an old nonce is "stale", so the browser retries without asking).

void authDecide(const char* method, const String& path, const String& authorization, uint32_t remoteIP){
  authRequestReset();
  authRequest.decided = true;
  authRequest.localRead = localAccess && ((subnetMask & localIP) == (subnetMask & remoteIP));
  if( ! adminH1 || ! authorization.length()) return;       // no passwords (auth() allows), or no login
  if(authDebug) Serial.printf_P(PSTR("Auth: header %s\n"), authorization.c_str());
  if( ! authorization.startsWith(F("Digest "))) return;

  String authReq = authorization.substring(7);
  String _username = extractParam(authReq, F("username="));
  String _realm    = extractParam(authReq, F("realm="));
  String _nonce    = extractParam(authReq, F("nonce="));
  String _uri      = extractParam(authReq, F("uri="));
  String _response = extractParam(authReq, F("response="));
  String _nc       = extractParam(authReq, F("nc="));
  String _cnonce   = extractParam(authReq, F("cnonce="));
  String _qop      = extractParam(authReq, F("qop="));
  if((!_realm.length()) || (!_nonce.length()) || (!_uri.length()) || (!_response.length()) || (!_cnonce.length())) {
    if(authDebug) Serial.printf_P(PSTR("Auth: required parameters missing.\n"));
    return;
  }

        // S26: qop=auth only (RFC 2617; the server always offers it): then the hash covers nc and cnonce,
        // and a captured response can't be replayed with new nc values. The response must be for this
        // request's path (the uri's part before '?') and this device's realm.

  if( ! _qop.equals("auth")) return;
  String _path = _uri;
  int query = _path.indexOf('?');
  if(query >= 0) _path = _path.substring(0, query);
  if( ! _path.equals(path) || ! _realm.equals(deviceName)) return;

  String _H1;
  authWho who;
  if(_username.equals("admin")){
    _H1 = bin2hex(adminH1, 16);
    who = authWhoAdmin;
  }
  else if(_username.equals("user") && userH1){
    _H1 = bin2hex(userH1, 16);
    who = authWhoUser;
  }
  else {
    return;                             // unknown user, or "user" with no user password set (S1)
  }

  MD5Builder md5;
  md5.begin();
  md5.add(String(method) + ':' + _uri);
  md5.calculate();
  String _H2 = md5.toString();
  md5.begin();
  md5.add(_H1 + ':' + _nonce + ':' + _nc + ':' + _cnonce + F(":auth:") + _H2);
  md5.calculate();
  if(_response != md5.toString()){
    return;                             // wrong password: a plain 401, and the browser asks
  }

  authSession* session = getAuthSession(_nonce.c_str(), _nc.c_str());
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
    authDecide(authMethodName(server.method()), server.uri(), server.header(FPSTR(AUTH_HEADER)),
               (uint32_t)server.client().remoteIP());
  }
  if(level == authNone) return true;
  if(authUnavailable) return false;
  if(!adminH1) return true;
  if(level == authUser) return authRequest.localRead || authRequest.who != authWhoNobody;
  return authRequest.who == authWhoAdmin;
}

        // The WWW-Authenticate value for a 401: a new session's nonce, stale=true when the request's
        // password was right but its nonce or nc wasn't (B105).

String authChallenge(){
  char authHeader[128];
  authSession* session = newAuthSession();
  snprintf_P(authHeader, sizeof(authHeader), PSTR("Digest realm=\"%s\",qop=\"auth\",nonce=\"%s\"%s"), deviceName,
             bin2hex(session->nonce,16).c_str(), authRequest.stale ? ",stale=true" : "");
  if(authDebug) Serial.printf_P(PSTR("Auth: challenge %s\n"), authHeader);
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

char* authRealm = nullptr;

// Sticky evidence for first saves and legacy cards (which have no .prev).
// A deliberate reset is an explicit committed record, never a missing file.
static bool markProtected(){
  String marker(F(IOTA_AUTH_PATH ".set"));
  if(SD.exists(marker)) return true;
  FatFile out;
  return out.open(marker.c_str(), O_RDWR | O_CREAT | O_EXCL) && Settings::finish(out);
}

bool authSavePwds(){
  String path(F(IOTA_AUTH_PATH));
  if(!adminH1) return Settings::replace(path, "disabled\n", 9);
  const char* realm = deviceName ? deviceName : "";
  if(strchr(realm, '\n')) return false;
  String data = String(F("realm:")) + realm + '\n' + bin2hex(adminH1,16);
  if(userH1) data += bin2hex(userH1,16);
  if(localAccess) data += char(1);
  size_t expected = 7 + strlen(realm) + (userH1 ? 64 : 32) + localAccess;
  return expected <= 1024 && data.length() == expected &&
         Settings::stage(path, (const uint8_t*)data.c_str(), expected) &&
         markProtected() && Settings::publish(path);
}

// SD.exists() also returns false on an I/O error. Only grant first-boot
// access after a clean directory lookup, including the parent directory.
static bool noPasswordHistory(){
  FatFile root, dir, entry;
  if(!root.open("/", O_RDONLY)) return false;
  if(!dir.open(&root, "iotawatt", O_RDONLY)) return !root.getError();
  if(!dir.isDir()) return false;
  for(const char* name : {"auth.txt", "auth.txt.set", "auth.txt.prev", "auth.txt.tmp"}){
    if(entry.open(&dir, name, O_RDONLY) || dir.getError()) return false;
  }
  return true;
}

static bool readPasswords(){
  String path(F(IOTA_AUTH_PATH));
  bool interrupted = !SD.exists(path) && SD.exists(F(IOTA_AUTH_PATH ".tmp"));
  // Don't resurrect a revoked password (or an earlier reset) just because
  // the current file was lost. Only roll back an interrupted rotation.
  if(interrupted && SD.exists(F(IOTA_AUTH_PATH ".prev"))){
    File prev = SD.open(F(IOTA_AUTH_PATH ".prev"));
    if(!prev || prev.size() < 32) return false;
    prev.close();
    Settings::recover(path);
  }
  File file = SD.open(path, FILE_READ);
  if(!file){
    return !interrupted && noPasswordHistory();
  }
  if(file.isDirectory() || !file.size() || file.size() > 1024) return false;
  String contents = file.readString();
  if(contents.length() != file.size() || strlen(contents.c_str()) != file.size()) return false;
  file.close();
  if(contents == F("disabled\n")) return !interrupted;
  int start = 0;
  if(contents.startsWith(F("realm:"))){
    start = contents.indexOf('\n') + 1;
    if(!start) return false;
  }
  int n = contents.length() - start;
  bool lan = n && contents[start+n-1] == 1;
  if(lan) --n;
  if(n != 32 && n != 64) return false;
  for(int i=0; i<n; ++i) if(!isxdigit((unsigned char)contents[start+i])) return false;
  if(!markProtected()) log("Auth: cannot persist password marker.");
  if(start) authRealm = charstar(contents.substring(6, start-1).c_str());
  adminH1 = new uint8_t[16];
  hex2bin(adminH1, contents.c_str()+start, 16);
  if(n == 64){
    userH1 = new uint8_t[16];
    hex2bin(userH1, contents.c_str()+start+32, 16);
  }
  localAccess = lan;
  return true;
}

void authLoadPwds(){
  delete[] adminH1;
  adminH1 = nullptr;
  delete[] userH1;
  userH1 = nullptr;
  delete[] authRealm;
  authRealm = nullptr;
  localAccess = false;
  authUnavailable = !readPasswords();
  if(authUnavailable) log("Auth: credentials unavailable, access locked. Repair SD offline.");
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

