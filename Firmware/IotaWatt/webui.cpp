#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "webui.h"

#ifdef IOTAWATT_EMBED_WEBUI

const webuiFile* webuiFind(const char* path){
  if( ! path) return nullptr;
  if(*path == '/') path++;
  for(int i=0; i<WEBUI_COUNT; i++){
    const char* name = reinterpret_cast<const char*>(pgm_read_ptr(&webuiFiles[i].name));
    if(strcasecmp_P(path, name) == 0) return &webuiFiles[i];
  }
  return nullptr;
}

        // Embedded unless the SD override is on and the SD has the file (and the request didn't ask
        // for the embedded copy). tables.txt always prefers the card: setConfig() reads the phase
        // curves there, so the models a setup page offers must be the ones the meter applies.
        // Recovery and its client library never get here: Theme::dispatch() answers for them.

bool webuiUseEmbedded(const char* path, bool sdFileExists, bool forceEmbedded){
  const webuiFile* file = webuiFind(path);
  if( ! file) return false;
  if(file == webuiFiles + WEBUI_TABLES) return ! sdFileExists;
  return forceEmbedded || ! webuiFromSD || ! sdFileExists;
}

bool webuiServe(const char* path, const char* dataType){
  const webuiFile* file = webuiFind(path);
  if( ! file) return false;
  webuiFile entry;
  memcpy_P(&entry, file, sizeof entry);
  if(file == webuiFiles + WEBUI_RECOVERY){
    server.sendHeader(F("Content-Security-Policy"), F(WEBUI_RECOVERY_CSP));
    server.sendHeader(F("X-Content-Type-Options"), F("nosniff"));
  }
  server.sendHeader(F("Content-Encoding"), F("gzip"));
  server.sendHeader(F("Vary"), F("Accept-Encoding"));
  server.sendHeader(F("Cache-Control"), F("no-cache"));
  char tag[sizeof(WEBUI_ID) + 8];
  snprintf_P(tag, sizeof tag, PSTR("\"" WEBUI_ID "-%u\""), unsigned(file - webuiFiles));
  if(webNotModified(tag, dataType, entry.gzLen)) return true;
  server.send_P(200, dataType, (PGM_P)entry.gz, entry.gzLen);
  return true;
}

#endif
