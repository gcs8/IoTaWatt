#pragma once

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

enum authLevel {authAdmin, authUser, authNone, authOpenMetrics};

bool auth(authLevel);                 // is this request allowed at this level? (decided once per request, S37)
void requestAuth();                   // answer 401 with a challenge
void authRequestReset();              // S37: a new request starts; nothing is decided yet
void authDecide(const char* method, const String& path, const String& authorization, uint32_t remoteIP);
bool authDecided();
String authChallenge();               // the WWW-Authenticate value for a 401
String extractParam(String& authReq,const String& param,const char delimit = '"');
authSession* newAuthSession();
authSession* getAuthSession(const char* nonce, const char* nc);
void  purgeAuthSessions();
void  getNonce(uint8_t* nonce);
String calcH1(const char* username, const char* realm, const char* password);
bool authSavePwds();
extern char* authRealm;             // the device name the stored password hashes were made with (B144)
void authLoadPwds();
void authRetryAfterMount();          // retry pending I/O only, never reload a healthy or terminal state
void authNoCard();                  // boot without a mounted card
void authConsole();                 // USB serial "auth clear": see README, locked credentials
int authCount();
