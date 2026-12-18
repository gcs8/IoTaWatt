#include "IotaWatt.h"
#include "remoteLog.h"

namespace RemoteLog {
// Lowercase literals live in flash. Fold ASCII only, without changing MSG.
static bool contains(const char* text, PGM_P word){
  for(; *text; ++text){
    unsigned i = 0;
    while(char expected = pgm_read_byte(word+i)){
      char c = text[i];
      if(c >= 'A' && c <= 'Z') c += 'a'-'A';
      if(c != expected) break;
      ++i;
    }
    if(!pgm_read_byte(word+i)) return true;
  }
  return false;
}

// Local0: existing log calls have no explicit level. Map common diagnostics
// and leave everything else informational. Classify only the bounded MSG.
static char severity(const char* text){
  if(contains(text,PSTR("failed")) || contains(text,PSTR("error")) ||
     contains(text,PSTR("fault")) || contains(text,PSTR("failure")) ||
     contains(text,PSTR("unavailable")) || contains(text,PSTR("damaged"))) return '1'; // 131
  if(contains(text,PSTR("restart")) || contains(text,PSTR("fallback")) ||
     contains(text,PSTR("timeout")) || contains(text,PSTR("invalid"))) return '2'; // 132
  return '4'; // 134
}

bool Sender::send(){
  credit -= cost;
  if(!WiFi.isConnected() || ESP.getMaxFreeBlockSize() < 4096) return false;
  // Never connect or pin a netif/local address: udp_sendto routes afresh
  // after a station reconnect. Reuse the PCB until the target changes.
  if(!pcb){
    pcb.reset(udp_new());
    if(!pcb || ESP.getMaxFreeBlockSize() < 4096) return false;
  }
  pbuf* p = pbuf_alloc(PBUF_TRANSPORT,used,PBUF_RAM);
  if(!p) return false;
  ip_addr_t dest;
  const auto& ip = target.ip;
  IP_ADDR4(&dest,ip[0],ip[1],ip[2],ip[3]);
  bool ok = pbuf_take(p,packet.get(),used) == ERR_OK && udp_sendto(pcb.get(),p,&dest,target.port) == ERR_OK;
  pbuf_free(p);
  if(!ok) return false;
  ++sent;
  return true;
}

// Milliseconds of credit: one packet per 100 ms, burst 20. Unsigned
// subtraction survives millis() wrap; clamp before adding.
bool Sender::beginLine(){
  uint32_t now = millis(), elapsed = now-last;
  last = now;
  credit = elapsed >= burst-credit ? burst : credit+elapsed;
  if(credit < cost || !WiFi.isConnected() || ESP.getMaxFreeBlockSize() < 4096) return false;
  if(!packet) packet.reset(new(std::nothrow) char[limit+1]);
  if(!packet) return false;

  char* out = packet.get();
  uint32_t utc = timeValid ? UTCtime() : 0;
  if(utc >= 946684800u){
    DateTime t(utc);
    header = snprintf_P(out,limit+1,PSTR("<134>1 %04d-%02d-%02dT%02d:%02d:%02dZ "),
                        t.year(),t.month(),t.day(),t.hour(),t.minute(),t.second());
  } else {
    strcpy_P(out,PSTR("<134>1 - "));
    header = strlen(out);
  }
  const char* name = deviceName && *deviceName ? deviceName : "-";
  for(unsigned i=0; i<255 && name[i]; ++i)
    out[header++] = name[i] > ' ' && name[i] <= '~' ? name[i] : '_';
  strcpy_P(out+header,PSTR(" steadfast - - - "));
  header += strlen(out+header);
  used = header;
  return true;
}

void Sender::append(const uint8_t* data, size_t length, bool final){
  if(!target.port) return;
  if(!header && !discard) discard = !beginLine();
  if(header){
    for(size_t i=0; i<length && used<limit; ++i){
      uint8_t c = data[i];
      if(c != '\r' && c != '\n') packet[used++] = c < ' ' ? ' ' : c;
    }
  }
  if(!final) return;
  if(header){
    // A full datagram can end partway through a UTF-8 character, even
    // when the logger split it across writes. Keep exact fits intact.
    if(used == limit){
      size_t start = used-1;
      while(start > header && used-start < 4 && (packet[start] & 0xc0) == 0x80) --start;
      uint8_t lead = packet[start];
      unsigned width = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
      if(used-start < width) used = start;
    }
    packet[used] = 0;
    packet[3] = severity(packet.get()+header);
  }
  if(!header || !send()){
    ++dropped;
    ++pending;
  } else if(pending && credit >= cost){
    // A real message always gets the first token. Never log recursively.
    packet[3] = '2';
    used = header + snprintf_P(packet.get()+header,limit+1-header,PSTR("%u lines dropped"),pending);
    if(send()) pending = 0;
    else ++dropped;
  }
  discard = false;
  header = used = 0;
}
}
