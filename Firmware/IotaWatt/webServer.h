#ifndef webServer_h
#define webServer_h
#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "auth.h"
#include <libb64/cdecode.h>

extern const char txtPlain_P[];
extern const char appJson_P[];
extern const char txtJson_P[];

 typedef std::function<void(void)> genericHandler;

void webStartStation();
bool webSetupNetwork();
void webCloseSetupNetwork();
void webPollSetupNetwork();
void handleRequest();
bool authenticate(authLevel);
authLevel webLevel(const String& uri, HTTPMethod method);   // S37: the login level a request needs
authLevel sdLevel(const String& path);
struct webHeaders { bool complete = false; size_t length = 0; String authorization; uint32_t contentLength = 0;
                    bool chunked = false, multipart = false, encoded = false, badLength = false;
                    uint8_t sender = 0;
#ifdef IOTAWATT_XFER
                    bool confirmed = false, ambiguous = false;
                    String expected;
#endif
};
webHeaders webPeekHeaders(const char* block, size_t len);
void webCloseRefused(WiFiClient& client);   // S37: drop what arrived, then close
enum webEarlyAction { webEarlyContinue, webEarlyRefuse, webEarlyTooLarge, webEarlyBadForm, webEarlyNoPassword };
webEarlyAction webEarlyCheck(const char* method, const String& path, const char* block, size_t len,
                             uint32_t remoteIP, size_t& headerLength);
#ifdef CORE_3_0
bool webPollEdit();
bool webPollDownload();
ESP8266WebServer::ClientFuture webRequestHook(const String& method, const String& url, WiFiClient* client,
                                              ESP8266WebServer::ContentTypeFunction);
#endif
void returnOK();
void returnFail(String msg, int code=500);
bool webNotModified(const char* tag, const char* type, size_t length);
bool loadFromSdCard(String path);
bool loadFromSpiffs(String path, String dataType);
void handleFileUpload();
void handleUploadDone();
void handleSpiffsUpload();
void handleDelete();
void handleCreate();
void printDirectory();
void handleNotFound();
void handleStatus();
void handleVcal();
void handleCommand();
void handleGetFeedList();
void handleGetFeedData();
void sendMsgFile(SdMedia::Stream dataFile, int32_t relPos);
void handlePasswords();
void handleQuery();
void handleWifiChange();
void handleWifiScan();
void handleDSTtest();
void handleUpdateUpload();
void handleUpdateUploadDone();
void handleUpdateMode();
void handleUpdateSD();
void webUpdateBegin();

#endif
