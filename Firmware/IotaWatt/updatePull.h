#pragma once
#include "updateTrust.h"

namespace OTA {
// A small, pinned HTTPS client for a direct binary URL. No redirects,
// credentials, decompression, chunking or unbounded header allocations.
inline bool pull(String url, String tlsKey, File& out, uint32_t& length){
  if(!url.startsWith(F("https://")) || url.length()>768) return false;
  for(unsigned i=8; i<url.length(); ++i){
    char c = url[i];
    if(c <= ' ' || c > '~' || c == '#' || c == '@' || c == '\\') return false;
  }
  int slash = url.indexOf('/',8);
  if(slash <= 8 || slash > 261) return false;
  String host = url.substring(8,slash);
  if(!host.length()) return false;
  for(unsigned i=0; i<host.length(); ++i){
    char c = host[i];
    if(!isalnum((unsigned char)c) && c!='.' && c!='-') return false;
  }
  // Authenticate the server even during an unsigned window. This key
  // authorizes transport only and never participates in image verification.
  tlsKey.trim();
  BearSSL::PublicKey key;
  uint8_t digest[32];
  if(!parseKey(tlsKey,key,digest) || !stackAvailable()) return false;
  BearSSL::WiFiClientSecure client;
  client.setKnownKey(&key);
  client.setBufferSizes(4096,1024);
  if(!client.connect(host.c_str(),443)) return false;
  client.print(F("GET "));
  client.print(url.c_str()+slash);
  client.print(F(" HTTP/1.0\r\nHost: "));
  client.print(host);
  client.print(F("\r\nConnection: close\r\n\r\n"));
  uint32_t start = millis(), last = start;
  char line[256];
  size_t used = 0, headers = 0;
  bool status = false, body = false;
  uint32_t received = 0;
  length = 0;
  while(millis()-start < 300000 && millis()-last < 10000){
    if(!client.available()){
      if(!client.connected()) return false;
      yield();
      continue;
    }
    if(body){
      int n = client.read((uint8_t*)line, MIN(length-received,sizeof line));
      if(n <= 0 || out.write((uint8_t*)line,n) != (size_t)n) return false;
      received += n;
      if(received == length) return true;
      dataLogWDTFeed();
    } else {
      int c = client.read();
      if(c <= 0 || ++headers > 8192 || used >= sizeof line-1) return false;
      if(c != '\n') line[used++] = c;
      else {
        if(!used || line[used-1] != '\r') return false;
        line[used-1] = 0;
        used = 0;
        if(!status){
          if(strncmp_P(line,PSTR("HTTP/1.0 200 "),13) && strncmp_P(line,PSTR("HTTP/1.1 200 "),13)) return false;
          status = true;
        } else if(!line[0]){
          if(!length) return false;
          body = true;
        } else if(!strncasecmp_P(line,PSTR("Content-Length:"),15)){
          if(length) return false;
          char* p = line+15;
          while(*p == ' ') ++p;
          while(*p){
            if(!isdigit((unsigned char)*p)) return false;
            length = length*10 + (*p++-'0');
            if(length > MaxBytes) return false;
          }
          if(!length) return false;
        } else if(!strncasecmp_P(line,PSTR("Transfer-Encoding:"),18)) return false;
      }
    }
    last = millis();
  }
  return false;
}
}
