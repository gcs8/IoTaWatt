#pragma once
#include "theme.h"
// One synchronous server, one pending head. Consume each lwIP span once:
// peekBytes() on core 3.1.2 cannot see past the first pbuf. Leave the body
// and any pipelined request in the socket. The head is borrowed from the heap
// for at most the 2 s wait plus parsing, and returned before a handler runs.
namespace HttpInput {
struct Head {
  static constexpr size_t First = 4608; // a 4096-byte select plus the rest of its request line
  static constexpr size_t Max = 2*First; // Digest repeats the address in uri=
  char* bytes = nullptr;
  uint32_t start;
  uint16_t wire = 0, used = 0, line = 0, pos = 0, room = 0;
  bool cookie = false, cr = false;
  uint8_t match = 0; // how much of "sf_theme=" this cookie has matched, see crumb()

  void reset(){
    free(bytes);
    bytes = nullptr;
    wire = used = line = pos = room = 0;
    cookie = cr = false;
  }
  bool grow(){ // a poll fits the first step
    size_t want = room ? (room*2 < Max ? room*2 : Max) : 1024;
    auto more = static_cast<char*>(realloc(bytes,want));
    if(!more) return false;
    bytes = more;
    room = want;
    return true;
  }
  size_t available() const { return used-pos; }
  const char* data() const { return bytes+pos; }
  bool readLine(String& text){
    if(!available()) return false;
    auto end = static_cast<const char*>(memchr(data(),'\r',available()));
    if(!end) return false;
    // The core copies each line several times. Never hold what it has read:
    // shrink after a long line, and give the last line's buffer back.
    if(end==data()) text = String();
    text.remove(0);
    if(end!=data() && !text.concat(data(),end-data())) return false;
    pos = end-bytes+2;
    if(pos == used) reset(); // the core runs a whole upload inside its parser
    else if(pos >= 1024){
      used -= pos;
      memmove(bytes,bytes+pos,used);
      pos = 0;
      if(auto less = static_cast<char*>(realloc(bytes,used))) bytes = less;
      room = used;
    }
    return true;
  }

  int put(char c){
    if(used == (line ? Max : First)) return line ? 400 : 414;
    if(used == room && !grow()) return 503;
    bytes[used++] = c;
    return 0;
  }
  // Theme::cookieId() reads one cookie. Keep the first sf_theme and drop the
  // rest. One byte more than the longest name is enough to see where it ends.
  int crumb(char c){
    enum { Value = 9, Skip, Done };
    const char* name = PSTR("sf_theme=");
    if(match == Done) return 0;
    if(match == Value){
      if(c == ';'){ match = Done; return 0; }
      if(used-line == 8+9+sizeof Theme::device-1) match = Done;
      return put(c);
    }
    if(match < Value && c == char(pgm_read_byte(name+match))){
      ++match;
      return put(c);
    }
    used = line+8;
    match = c!=';' && (match || (c!=' ' && c!='\t')) ? Skip : 0;
    return 0;
  }

  // 0: wait, 1: complete, otherwise a terminal HTTP error. Drain all
  // buffered lines together, even on a busy 50 Hz sampling turn (#118),
  // and before the deadline: a late visit must not drop a complete head.
  // 2 s allows for one lost packet.
  template<class Client> int poll(Client& client){
    if(!wire) start = millis();
    while(size_t n = client.peekAvailable()){
      const char* p = client.peekBuffer();
      for(size_t i=0; i<n; ++i){
        char c = p[i];
        // String::trim() drops more controls than webTrimRange() does. Allow none.
        const bool control = (uint8_t(c) < 32 && c!='\t' && c!='\r' && c!='\n') || c==127;
        if(++wire > 16384 || control || cr != (c=='\n')) return 400;
        cr = c=='\r';
        if(cookie){
          if(c!='\n'){
            if(int code = c=='\r' ? 0 : crumb(c)) return code;
            continue;
          }
          cookie = false;
          if(int code = put('\r')) return code;
        }
        if(int code = put(c)) return code;
        // Don't spend RAM on browser cookies. The core skips one character
        // after a colon without looking at it.
        if(line && used-line==7 && !strncasecmp_P(bytes+line,PSTR("Cookie:"),7)){
          if(int code = put(' ')) return code;
          cookie = true;
          match = 0;
        } else if(c=='\n'){
          if(used-line==2){
            client.peekConsume(i+1);
            return line ? 1 : 400;
          }
          if(line && !memchr(bytes+line,':',used-line)) return 400;
          line = used;
        }
      }
      client.peekConsume(n);
    }
    return uint32_t(millis()-start) >= 2000 ? 408 : 0;
  }
};
inline Head head;

// Also used by direct hook callers which still have the head on the socket.
template<class Client> const char* data(Client& c){ return head.available() ? head.data() : c.peekBuffer(); }
template<class Client> size_t size(Client& c){ return head.available() ? head.available() : c.peekAvailable(); }

template<class Client> void refuse(Client& client, int code){
  if(code != 408){
    auto msg = code == 414 ? PSTR("HTTP/1.1 414 URI Too Long\r\nConnection: close\r\nContent-Length: 0\r\n\r\n")
             : code == 503 ? PSTR("HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n")
                           : PSTR("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    char response[80];
    size_t n = strlen_P(msg);
    memcpy_P(response,msg,n);
    client.write(response,n);
  }
  // A close with unread bytes can discard the reply. Never wait for more.
  for(unsigned i=0; i<64 && client.peekAvailable(); ++i) client.peekConsume(client.peekAvailable());
}

// Every body read has a length budget and an absolute deadline. Never
// restart a Stream timeout for each byte or missing delimiter.
template<class Client> struct Form {
  Client& client;
  uint32_t left;
  // Allow 10 s plus the time at 1.3 KB/s. A firmware image over weak Wi-Fi
  // gets the ten minutes that dataLogWDTFeed() holds the watchdog off (B147).
  const uint32_t limit = left < 786432 ? 10000 + left/4*3 : 600000;
  const uint32_t start = millis();
  int next(){
    if(!left || uint32_t(millis()-start) >= limit) return -1;
    --left;
    int c = client.read();
    if(c >= 0) return c;
    uint32_t idle = millis();
    for(;;){
      if(client.available()) return client.read(); // first: a closed peer can leave data behind
      if(!client.connected() || uint32_t(millis()-idle)>=30000 || uint32_t(millis()-start)>=limit) return -1;
      yield();
    }
  }
  bool readAll(String& data){
    if(!data.reserve(left)) return false;
    while(left){ // next() watches the clock whenever this has to wait
      size_t n = client.peekAvailable();
      if(n > left) n = left;
      if(n){
        if(!data.concat(client.peekBuffer(),n)) return false;
        client.peekConsume(n);
        left -= n;
      } else {
        int c = next();
        if(c < 0) return false;
        char ch = c;
        if(!data.concat(&ch,1)) return false;
      }
    }
    return true;
  }
  // A field value may hold bare LFs (a pasted PEM key). Framing may not.
  bool readLine(String& text, bool value = false){
    text.remove(0);
    while(left){
      int c = next();
      if(c=='\r') return next()=='\n';
      if(c<=0 || (c=='\n' && !value) || text.length()>=(value ? 4096 : 1024)) return false;
      char ch = c;
      if(!text.concat(&ch,1)) return false;
    }
    return text.endsWith(F("--")); // browsers may omit the last CRLF
  }
};
} // namespace HttpInput
