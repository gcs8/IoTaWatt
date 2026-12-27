#pragma once
#include <SHA256.h>

struct authSession {
    authSession*    next;
    IPAddress       IP;
    uint32_t        lastUsed;
    uint32_t        nc[4];
    uint8_t         nonce[16];
    bool            authenticated;      // a login with this nonce succeeded
    authSession()
        :next(nullptr)
        ,lastUsed(0)
        ,nc{0,0,0,0}
        ,authenticated(false)
        {}
    ~authSession(){}
};

enum authLevel {authAdmin, authUser, authNone, authOpenMetrics, authMetrics};

enum class ReadMode : uint8_t { Login, Lan, Open };
enum class AuthSource : uint8_t { None, SDCard, Flash };
struct AuthOptions {
  ReadMode mode = ReadMode::Login;
  bool token = false;
  uint8_t hash[16]{}; // first 128 bits of SHA-256 of a random 128-bit token
};
inline AuthOptions authOptions;
inline AuthSource authSource = AuthSource::None;
inline uint32_t authRevision; // a credential reload cancels an in-flight /edit

inline void metricsHash(const char* token, uint8_t* hash){
  SHA256 sha;
  sha.update(token,32);
  sha.finalize(hash,16);
}

bool auth(authLevel);                 // is this request allowed at this level? (decided once per request, S37)
void requestAuth();                   // answer 401 with a challenge
void authRequestReset();              // S37: a new request starts; nothing is decided yet
void authDecide(const char* method, const String& path, const String& authorization, uint32_t remoteIP);
bool authDecided();
bool authLocalRead();                 // admitted by the LAN rule, not by a Digest login
String authChallenge();               // the WWW-Authenticate value for a 401
String extractParam(String& authReq,const String& param,const char delimit = '"');
authSession* newAuthSession();
authSession* getAuthSession(const char* nonce, const char* nc);
void  purgeAuthSessions();
void  getNonce(uint8_t* nonce);
String calcH1(const char* username, const char* realm, const char* password);
bool authSavePwds(bool* mirrorFailed = nullptr);
void authLoadPwds();

// The stale Digest challenge has 49 bytes left for the quoted realm.
// Reject unsafe bytes rather than changing the name the hashes were made with.
inline bool usableRealm(const char* name, size_t size){
  if(!size || size > 49) return false;
  for(size_t i = 0; i < size; ++i){
    unsigned char c = name[i];
    if(c < 32 || c == 127 || c == '"' || c == '\\') return false;
  }
  return true;
}
bool authNeedsRealm();              // the password record has no Digest realm, or couldn't be read yet
void authNameLoaded(char* name, bool primary); // for such a record: takes the name, saves it only if from the card's current config
void authPublishLegacy();
void authRetryAfterMount(bool newMount = false); // periodic retry vs. explicit mount transition
void authNoCard();                  // boot without a mounted card
void authConsole();                 // USB serial "auth clear": see README, locked credentials
int authCount();
