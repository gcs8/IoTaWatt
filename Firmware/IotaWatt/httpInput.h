#pragma once
// One synchronous server, one pending head. Consume each lwIP span once:
// peekBytes() on core 3.1.2 cannot see past the first pbuf. Leave the body
// and any pipelined request in the socket. The head is borrowed from the heap
// for at most the 500 ms wait plus parsing, and returned before a handler runs.
namespace HttpInput {
struct Head {
  static constexpr size_t Max = 4608; // a 4096-byte select plus request framing and headers
  char* bytes = nullptr;
  uint32_t start;
  uint16_t wire = 0, used = 0, line = 0, pos = 0, room = 0;
  bool cookie = false, cr = false;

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
    text.remove(0);
    if(end!=data() && !text.concat(data(),end-data())) return false;
    pos = end-bytes+2;
    if(pos == used) reset(); // the core runs a whole upload inside its parser
    return true;
  }

  // 0: wait, 1: complete, otherwise a terminal HTTP error. Drain all
  // buffered lines together, even on a busy 50 Hz sampling turn (#118).
  template<class Client> int poll(Client& client){
    if(!wire) start = millis();
    if(uint32_t(millis()-start) >= 500) return 408;
    while(size_t n = client.peekAvailable()){
      const char* p = client.peekBuffer();
      for(size_t i=0; i<n; ++i){
        char c = p[i];
        if(++wire > 16384 || !c || cr != (c=='\n')) return 400;
        cr = c=='\r';
        if(cookie){
          if(c=='\n') cookie = false;
          continue;
        }
        if(used == Max) return line ? 400 : 414;
        if(used == room && !grow()) return 503;
        bytes[used++] = c;
        // No handler collects Cookie. Don't spend RAM on browser cookies.
        if(line && used-line==7 && !strncasecmp_P(bytes+line,PSTR("Cookie:"),7)){
          used = line;
          cookie = true;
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
    return 0;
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

// Multipart reads have a length budget and an absolute deadline, including
// file data. Never restart a Stream timeout for each missing delimiter.
template<class Client> struct Form {
  Client& client;
  uint32_t left;
  // A firmware image over weak Wi-Fi can need minutes. Stay under the
  // 300 s supervisor; nothing smaller has a reason to take that long.
  const uint32_t limit = left > 65536 ? 240000 : 60000;
  const uint32_t start = millis();
  int next(){
    if(!left || uint32_t(millis()-start) >= limit) return -1;
    --left;
    int c = client.read();
    if(c >= 0) return c;
    uint32_t idle = millis();
    while(client.connected() && uint32_t(millis()-idle)<5000 && uint32_t(millis()-start)<limit){
      if(client.available()) return client.read();
      yield();
    }
    return -1;
  }
  bool readLine(String& text){
    text.remove(0);
    while(left){
      int c = next();
      if(c=='\r') return next()=='\n';
      if(c<=0 || c=='\n' || text.length()>=1024) return false;
      char ch = c;
      if(!text.concat(&ch,1)) return false;
    }
    return text.endsWith(F("--")); // browsers may omit the last CRLF
  }
};
} // namespace HttpInput
