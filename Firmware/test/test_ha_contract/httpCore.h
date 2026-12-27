// Compile the pinned handleClient and parser against a segmented receive queue.
// The real hook and /edit see the same unread bytes. Never use a live socket.
#define DBGWS(...)
#define HTTP_MAX_POST_WAIT 5000
#define HTTP_MAX_SEND_WAIT 5000
#define HTTP_MAX_DATA_WAIT 5000
#define HTTP_MAX_DATA_AVAILABLE_WAIT 30
#define HTTP_MAX_CLOSE_WAIT 2000
#define HTTP_UPLOAD_BUFLEN 2048
#define CONTENT_LENGTH_NOT_SET size_t(-2)
namespace mime {
enum type {txt};
struct Entry { char mimeType[12]; };
static const Entry mimeTable[] = {{"text/plain"}};
static String getContentType(const String&){ return {}; }
}
struct S2Stream { String& s; explicit S2Stream(String& x):s(x){} };
struct Client {
  HostClient* s = nullptr;
  std::string* deferred = nullptr;
  operator bool() const { return s; }
  bool connected(){ return s->connected(); }
  int available(){
    if(!s->available() && !deferred->empty()){
      hostMillis += 1000; // curl waits for 100 Continue before sending anyway
      s->received.swap(*deferred);
    }
    return s->available();
  }
  const char* peekBuffer(){ return s->peekBuffer(); }
  size_t peekAvailable(){ return std::min(size_t(37),s->peekAvailable()); }
  void peekConsume(size_t n){ s->peekConsume(n); }
  void setTimeout(unsigned n){ s->setTimeout(n); }
  void stop(){ s->stop(); }
  int read(){
    if(!available()) return -1;
    int c = uint8_t(*peekBuffer()); peekConsume(1); return c;
  }
  size_t write(const char* p,size_t n){ return s->write(p,n); }
  size_t sendSize(S2Stream&,size_t,int){ return 0; } // its timeout restarts on every byte: never use it
  void flush(){}
};
struct Link {
  using ClientType = Client;
  bool offered = false;
  std::string deferred;
  Client accept(){ if(offered) return {}; offered = true; return {&server.client(),&deferred}; }
  bool hasClient(){ return false; }
  bool waiting = false; // another connection has sent its request
  bool hasClientData(){ return waiting; }
  bool hasMaxPendingClients(){ return false; }
};
namespace esp8266webserver {
enum HTTPClientStatus { HC_NONE, HC_WAIT_READ, HC_WAIT_CLOSE };
template<class ServerType> struct ESP8266WebServerTemplate {
  using ClientType = Client;
  enum ClientFuture { CLIENT_REQUEST_CAN_CONTINUE, CLIENT_REQUEST_IS_HANDLED, CLIENT_MUST_STOP, CLIENT_IS_GIVEN };
  ServerType _server;
  ClientType _currentClient;
  HTTPClientStatus _currentStatus = HC_NONE;
  uint32_t _statusChange = 0;
  size_t _contentLength = 0;
  unsigned routed = 0, hooks = 0;
  struct RequestArgument { String key,value; };
  struct RequestHandlerType {
    bool canHandle(HTTPMethod,const String& u){ return u=="/update/upload"; }
    bool canUpload(const String&){ return true; }
    std::string bytes;
    HTTPUploadStatus last = UPLOAD_FILE_START;
    void upload(ESP8266WebServerTemplate&,const String&,HTTPUpload& u){
      TEST_ASSERT_NULL(HttpInput::head.bytes);
      last = u.status;
      if(last == UPLOAD_FILE_WRITE) bytes.append((char*)u.buf,u.currentSize);
    }
    RequestHandlerType* next(){ return nullptr; }
  } handler, *_firstHandler=&handler, *_currentHandler=nullptr;
  // The core adds the first two to those Setup.cpp collects.
  RequestArgument _currentHeaders[11] = {{"Authorization",{}},{"If-None-Match",{}},{"X-configSHA256",{}},{"Origin",{}},
    {"Cookie",{}},{"Accept-Encoding",{}},{"X-IotaWatt-Request",{}},{"Sec-Fetch-Site",{}},{"X-IotaWatt-Update",{}},
    {"Referer",{}},{"Host",{}}};
  int _headerKeysCount = 11, _currentVersion = 0;
  String _currentUri,_hostHeader;
  bool _chunked=false, _keepAlive=false;
  HTTPMethod _currentMethod=HTTP_GET;
  RequestArgument *_currentArgs=nullptr, *_postArgs=nullptr;
  int _currentArgCount=0, _currentArgsHavePlain=0, _postArgsLen=0;
  std::unique_ptr<HTTPUpload> _currentUpload;
  ~ESP8266WebServerTemplate(){ delete[] _currentArgs; delete[] _postArgs; }
  std::function<ClientFuture(const String&,const String&,Client*,String(*)(const String&))> _hook =
    [this](const String& m,const String& u,Client* c,auto){
      ++hooks;
      server._uri = u.str();
      auto result = webRequestHook(m,u,c->s,nullptr);
      return result==ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE ? CLIENT_REQUEST_CAN_CONTINUE :
             result==ESP8266WebServer::CLIENT_REQUEST_IS_HANDLED ? CLIENT_REQUEST_IS_HANDLED : CLIENT_MUST_STOP;
    };
  bool answer = false; // run the real router on what was parsed
  void _handleRequest(){
    ++routed;
    TEST_ASSERT_NULL(HttpInput::head.bytes); // the handler gets the heap
    if(!answer) return;
    server._method = _currentMethod;
    for(auto& h : _currentHeaders) if(h.value.length()) server.reqHeaders[h.key.str()] = h.value.str();
    for(int i=0; i<_currentArgCount; ++i) server.argv[_currentArgs[i].key.str()] = _currentArgs[i].value.str();
    // The parser has set it for this request. A handler can only change it for this one.
    server._keepAlive = _keepAlive;
    handleRequest();
    _keepAlive = server._keepAlive;
  }
  void feed(const std::string& data){ server.client().received += data; handleClient(); }
  bool hasArg(const String&){return false;}
  String arg(const String&){return {};}
  void handleClient();
  ClientFuture _parseRequest(ClientType&);
  bool _collectHeader(const char*,const char*);
  void _parseArguments(const String&);
  int _parseArgumentsPrivate(const String&,std::function<void(String&,String&,const String&,int,int,int,int)>);
  void _uploadWriteByte(uint8_t);
  int _uploadReadByte(ClientType&);
  bool _parseForm(ClientType&,const String&,uint32_t);
  static String urlDecode(const String&);
  bool _parseFormUploadAborted();
};
#include "core_handle.inc"
}
#include "core_parse.inc"
using Web = esp8266webserver::ESP8266WebServerTemplate<Link>;

// Like #118, let the real scheduler spend the rest of each cycle on a
// service. The request line, Cookie and final CRLF span separate visits.
namespace MeterLoop {
static Web server;
static serviceBlock* serviceQueue;
void AddService(serviceBlock*);
static uint32_t lastCrossUs;
static bool sampling;
static void samplePower(int,int){ hostMicros += 22000; lastCrossUs = micros(); hostMicros += 1000; }
static void setLedState(){}
static void authConsole(){}
static void wifiPortalPoll(){}
static void wifiRefreshName(){}
static bool updateConfig(){ return false; }
static uint64_t millisAtUTCTime(uint32_t){ return 0; }
#define IotaWatt_h
#include "Loop.cpp"
#undef IotaWatt_h
}

static void test_split_poll(){
  server.reset(); Boot::ledger = {}; ESP.freeHeap = 40000;
  adminH1 = new uint8_t[16];
  String h1 = calcH1("admin",deviceName,"fixture");
  hex2bin(adminH1,h1.c_str(),16);
  requestAuth();
  auto challenge = server.sentHeaders["WWW-Authenticate"];
  String nonce(challenge.substr(challenge.find("nonce=\"")+7,32));
  auto md5 = [](String s){ MD5Builder m; m.begin(); m.add(s); m.calculate(); return m.toString(); };
  String response = md5(h1+":"+nonce+":00000001:client:auth:"+md5("GET:/status?wifi=yes"));
  std::string fields = "a\r\n";
  for(int i=0;i<24;++i) fields += "X-Hint: value\r\n";
  fields += "Authorization: Digest username=\"admin\", realm=\"IotaWatt\", nonce=\"" + nonce.str() +
    "\", uri=\"/status?wifi=yes\", response=\"" + response.str() + "\", cnonce=\"client\", nc=00000001, qop=auth\r\n\r";
  server.reset();
  auto& web = MeterLoop::server;
  auto saved = frequency; frequency = 50; bingoTime = 0;
  unsigned services = 0;
  MeterLoop::NewService([&](serviceBlock*){
    hostMicros = bingoTime;
    return ++services<5 ? 1u : 0u;
  },T_datalog,nullptr);
  for(std::string packet : std::vector<std::string>{"GET /sta","tus?wifi=yes HTTP/1.1\r\nCookie: "+std::string(6000,'c'),"",fields,"\n"}){
    TEST_ASSERT_EQUAL(0,web.hooks);
    server.client().received += packet;
    auto tick = micros();
    MeterLoop::loop();
    hostMillis += (micros()-tick)/1000;
  }
  frequency = saved;
  TEST_ASSERT_EQUAL(5,services);
  TEST_ASSERT_EQUAL(5,MeterLoop::sampleAttempts);
  TEST_ASSERT_EQUAL(1,web.routed);
  TEST_ASSERT_TRUE(auth(authAdmin));
  TEST_ASSERT_EQUAL_STRING("wifi",web._currentArgs[0].key.c_str());
  web.feed("GET /status HTTP/1.0\r\n\r\n");
  TEST_ASSERT_EQUAL(2,web.routed);
  TEST_ASSERT_FALSE(web._keepAlive);
  TEST_ASSERT_FALSE(auth(authAdmin));
  delete[] adminH1; adminH1 = nullptr;
}

// Set a password and sign one request with it.
static std::string login(const std::string& method,const std::string& uri){
  String h1 = calcH1("admin",deviceName,"fixture");
  if(!adminH1) adminH1 = new uint8_t[16];
  hex2bin(adminH1,h1.c_str(),16);
  server.reset(); requestAuth();
  auto challenge = server.sentHeaders["WWW-Authenticate"];
  String nonce(challenge.substr(challenge.find("nonce=\"")+7,32));
  auto md5 = [](String s){ MD5Builder m; m.begin(); m.add(s); m.calculate(); return m.toString(); };
  String response = md5(h1+":"+nonce+":00000001:client:auth:"+md5(String((method+":"+uri).c_str())));
  return "Authorization: Digest username=\"admin\", realm=\"IotaWatt\", nonce=\""+nonce.str()+"\", uri=\""+uri+
    "\", response=\""+response.str()+"\", cnonce=\"client\", nc=00000001, qop=auth\r\n";
}
static void logout(){ delete[] adminH1; adminH1 = nullptr; }

// A connection can be accepted well before its request arrives over Wi-Fi.
// The core gave it 30 ms once another client had data, then closed it unanswered.
static void test_late_request_beside_another(){
  for(bool other : {false,true}){
    server.reset(); Web w;
    w._server.waiting = other;
    w._currentClient = Client{&server.client(),nullptr};
    std::string none; w._currentClient.deferred = &none;
    w._currentStatus = esp8266webserver::HC_WAIT_READ;
    w._statusChange = millis();
    hostMillis += 500; w.feed("");
    TEST_ASSERT_EQUAL(esp8266webserver::HC_WAIT_READ,w._currentStatus);
    w.feed("GET /status HTTP/1.1\r\n\r\n");
    TEST_ASSERT_EQUAL(1,w.routed);
  }
  // One that never sends anything makes way for the others.
  for(bool other : {false,true}){
    server.reset(); Web idle; std::string none;
    idle._server.waiting = other;
    idle._currentClient = Client{&server.client(),&none};
    idle._currentStatus = esp8266webserver::HC_WAIT_READ;
    idle._statusChange = millis();
    hostMillis += 501; idle.feed("");
    TEST_ASSERT_EQUAL(other ? esp8266webserver::HC_NONE : esp8266webserver::HC_WAIT_READ,idle._currentStatus);
    TEST_ASSERT_EQUAL(0,idle.routed);
  }
}

static void test_absolute_header_wait(){
  server.reset(); Web w;
  hostMillisOffset = UINT32_MAX-millis()-200;
  w.feed("GET /");
  hostMillis += 1999; w.feed(" HTTP/1.1\r\n");
  TEST_ASSERT_FALSE(server.client().stopped);
  hostMillis++; w.feed("");
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_EQUAL(0,w.hooks);
  server.reset(); Web late; // the rest was already there when the loop came back
  late.feed("GET /");
  hostMillis += 5000; late.feed("status HTTP/1.1\r\n\r\n");
  TEST_ASSERT_EQUAL(1,late.routed);
  hostMillisOffset = 0;
}

static void test_head_memory(){
  auto& head = HttpInput::head;
  server.reset(); Web w;
  TEST_ASSERT_NULL(head.bytes);
  w.feed("GET /status HTTP/1.1\r\n");
  TEST_ASSERT_EQUAL(1024,head.room);
  w.feed("\r\n");
  TEST_ASSERT_EQUAL(1,w.routed);
  // Digest repeats the whole address in its uri.
  std::string uri = "/query?select="+std::string(4096,'a');
  w.feed("GET "+uri+" HTTP/1.1\r\nHost: m\r\nAuthorization: Digest uri=\""+uri+"\"\r\n");
  TEST_ASSERT_EQUAL(9216,head.room);
  w.feed("\r\n");
  TEST_ASSERT_EQUAL(2,w.routed);
  TEST_ASSERT_EQUAL(4096,w._currentArgs[0].value.length());
  // Of all this, hold no more than what the core has yet to read.
  server.reset();
  std::string none;
  Client c{&server.client(),&none};
  server.client().received = "GET "+uri+" HTTP/1.1\r\nAuthorization: "+uri+"\r\nHost: m\r\n\r\n";
  TEST_ASSERT_EQUAL(1,head.poll(c));
  String text;
  TEST_ASSERT_TRUE(head.readLine(text));
  TEST_ASSERT_LESS_THAN(4200,head.room);
  TEST_ASSERT_TRUE(head.readLine(text));
  TEST_ASSERT_EQUAL_STRING(("Authorization: "+uri).c_str(),text.c_str());
  TEST_ASSERT_EQUAL(11,head.room);
  TEST_ASSERT_TRUE(head.readLine(text));
  TEST_ASSERT_EQUAL_STRING("Host: m",text.c_str());
  TEST_ASSERT_TRUE(head.readLine(text));
  TEST_ASSERT_NULL(head.bytes);
  server.reset(); Web longest;
  longest.feed("GET /query?select="+std::string(4700,'a')+" HTTP/1.1\r\n\r\n");
  TEST_ASSERT_TRUE(server.client().written.find(" 414 ")!=std::string::npos);
  server.reset(); Web gone;
  gone.feed("GET /");
  TEST_ASSERT_NOT_NULL(head.bytes);
  server.client().gone = true;
  gone.feed("");
  TEST_ASSERT_NULL(head.bytes);
  server.reset(); Web full;
  headNoRAM = true;
  full.feed("GET /status HTTP/1.1\r\n\r\n");
  headNoRAM = false;
  TEST_ASSERT_TRUE(server.client().written.find(" 503 ")!=std::string::npos);
  TEST_ASSERT_EQUAL(0,full.routed);
  TEST_ASSERT_NULL(head.bytes);
}

// A connected peer that sends one byte every `gap` ms, watched by the clock.
struct SlowPeer {
  uint32_t gap, sent = 0, begun = millis(), taken = 0;
  bool due(){ return uint32_t(millis()-begun) >= (taken+1)*gap; }
  bool connected(){ return true; }
  int available(){ if(!due()) hostMillis += 100; return due(); }
  size_t peekAvailable(){ return due(); }
  const char* peekBuffer(){ return "x"; }
  void peekConsume(size_t n){ taken += n; }
  int read(){ if(!due()) return -1; ++taken; return 'x'; }
};

// Its last byte and its close arrive together, just after a read found nothing.
struct LeavingPeer {
  bool arrived = false, taken = false;
  bool connected(){ return !arrived; }
  int available(){ return arrived && !taken; }
  size_t peekAvailable(){ return 0; }
  const char* peekBuffer(){ return ""; }
  void peekConsume(size_t){}
  int read(){
    if(!arrived){ arrived = true; return -1; }
    if(taken) return -1;
    taken = true;
    return 'x';
  }
};

// An image over weak Wi-Fi may take minutes (268 s once). A small body may not,
// however it is dripped, and a pause alone must not end an upload.
static void test_body_deadline(){
  server.reset();
  std::string none;
  Client c{&server.client(),&none};
  for(uint32_t size : {819200u,1000u}){
    const uint32_t limit = size > 65536 ? 600000 : 10750;
    HttpInput::Form<Client> form{c,size};
    server.client().received = "ab";
    hostMillis += limit/2;
    TEST_ASSERT_EQUAL('a',form.next());
    hostMillis += limit-limit/2-1;
    TEST_ASSERT_EQUAL('b',form.next());
    hostMillis += 1;
    server.client().received = "c";
    TEST_ASSERT_EQUAL(-1,form.next());
  }
  SlowPeer paused{29000};
  HttpInput::Form<SlowPeer> upload{paused,819200};
  TEST_ASSERT_EQUAL('x',upload.next());
  SlowPeer silent{31000};
  HttpInput::Form<SlowPeer> lost{silent,819200};
  TEST_ASSERT_EQUAL(-1,lost.next());
  SlowPeer drip{4500};
  auto begun = millis();
  String body;
  TEST_ASSERT_FALSE((HttpInput::Form<SlowPeer>{drip,1000}.readAll(body)));
  TEST_ASSERT_LESS_THAN(11000,millis()-begun);
  SlowPeer steady{5};
  body = String();
  TEST_ASSERT_TRUE((HttpInput::Form<SlowPeer>{steady,1000}.readAll(body)));
  TEST_ASSERT_EQUAL(1000,body.length());
  LeavingPeer leaving;
  body = String();
  TEST_ASSERT_TRUE((HttpInput::Form<LeavingPeer>{leaving,1}.readAll(body)));
  TEST_ASSERT_EQUAL_STRING("x",body.c_str());
}

static int status(const std::string& request){
  server.reset(); Web w;
  w.feed(request);
  auto& reply = server.client().written;
  return w.routed ? 200 : reply.size() > 12 ? atoi(reply.c_str()+9) : 0;
}
static void test_head_grammar(){
  const std::string get = "GET /status HTTP/1.1\r\n", form = "POST /wifi HTTP/1.1\r\n",
    encoded = "Content-Type: application/x-www-form-urlencoded\r\n", multi = "Content-Type: multipart/form-data; boundary=b\r\n";
  TEST_ASSERT_EQUAL(200,status(get+"X-Name: Gar\xc3\xa7on\tx\r\n\r\n"));
  for(auto bad : {std::string(1,'\0'),std::string("\v"),std::string("\f"),std::string("\x7f"),std::string("\n"),std::string("\r")})
    TEST_ASSERT_EQUAL(400,status(get+"X-Name: a"+bad+"b\r\n\r\n"));
  TEST_ASSERT_EQUAL(200,status("GET /status?=x&a=1 HTTP/1.1\r\n\r\n")); // no name: the core never got past it
  TEST_ASSERT_EQUAL(200,status(form+encoded+"Content-Length: 0\r\n\r\n"));
  TEST_ASSERT_EQUAL(200,status(form+encoded+"\r\n"));
  TEST_ASSERT_EQUAL(400,status(form+encoded+"Content-Length: 3\r\nContent-Length: 4\r\n\r\na=b"));
  TEST_ASSERT_EQUAL(400,status(form+multi+encoded+"Content-Length: 3\r\n\r\na=b"));
  for(std::string coding : {"chunked","CHUNKED","gzip"}){
    TEST_ASSERT_EQUAL(413,status(form+"Transfer-Encoding: "+coding+"\r\n\r\n"));
    TEST_ASSERT_EQUAL(400,status(form+encoded+"Transfer-Encoding: "+coding+"\r\nContent-Length: 3\r\n\r\na=b"));
  }
}

static std::string post(const std::string& path,const std::string& body,const std::string& extra=""){
  return "POST "+path+" HTTP/1.1\r\n"+extra+"Content-Type: multipart/form-data; boundary=b\r\nContent-Length: "+
         std::to_string(body.size())+"\r\n\r\n"+body;
}
static void test_form_framing(){
  // A split length must be present at the early login decision, not
  // discovered by the core after an unauthenticated body read.
  server.reset(); Web split;
  adminH1 = new uint8_t[16]{};
  split.feed("POST /wifi HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=b\r\n");
  TEST_ASSERT_EQUAL(0,split.hooks);
  split.feed("Content-Length: 8\r\n\r\n");
  TEST_ASSERT_TRUE(server.client().written.find(" 401 ")!=std::string::npos);
  delete[] adminH1; adminH1 = nullptr;
  for(std::string length : {"","Content-Length: 0\r\n","Content-Length: 1x\r\n","Content-Length: 4294967296\r\n"}){
    server.reset(); Web w;
    w.feed("POST /wifi HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=b\r\n"+length+"\r\n");
    TEST_ASSERT_TRUE(server.client().written.find(" 400 ")!=std::string::npos);
    TEST_ASSERT_EQUAL(0,w.routed);
  }
  server.reset(); Web w;
  server.client().gone = true;
  auto truncated = post("/wifi","--b\r\nContent-Disposition: form-data; name=\"ssid\"\r\n\r\nname\r\n--b--\r\n");
  w.feed(truncated.substr(0,truncated.size()-7));
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_EQUAL(0,w.routed);
  TEST_ASSERT_NULL(w._postArgs);
  for(size_t size : {70u,71u}){ // RFC 2046 allows 70, and so does the core's stack buffer now
    std::string b(size,'b');
    std::string body = "--"+b+"\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\nv\r\n--"+b+"--\r\n";
    TEST_ASSERT_EQUAL(size > 70 ? 400 : 200,status("POST /wifi HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=\""+b+
      "\"\r\nContent-Length: "+std::to_string(body.size())+"\r\n\r\n"+body));
  }
  server.reset(); Web key; // a pasted PEM keeps its line feeds
  key.feed(post("/update/mode","--b\r\nContent-Disposition: form-data; name=\"pem\"\r\n\r\none\ntwo\n\r\n--b--\r\n"));
  TEST_ASSERT_EQUAL(1,key.routed);
  TEST_ASSERT_EQUAL_STRING("one\ntwo\n",key._currentArgs[0].value.c_str());
  // The file is whole, the form around it is not.
  const std::string part = "--b\r\nContent-Disposition: form-data; name=\"f\"; filename=\"x\"\r\n\r\n{}\r\n--b";
  // Without a password the answer is no, before any wait for the body.
  TEST_ASSERT_EQUAL(423,status("POST /update/upload HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=b\r\nContent-Length: 800000\r\n\r\n"));
  const std::string raw = server.client().written, locked = "HTTP/1.1 423 Locked\r\n";
  const size_t end = raw.find("\r\n\r\n"), length = raw.find("\r\nContent-Length: ");
  TEST_ASSERT_EQUAL_STRING(locked.c_str(),raw.substr(0,locked.size()).c_str());
  TEST_ASSERT_TRUE(end != std::string::npos && length < end);
  TEST_ASSERT_EQUAL(raw.size()-end-4,atoi(raw.c_str()+length+18));
  auto signature = login("POST","/update/upload");
  server.reset(); Web cut;
  cut.feed(post("/update/upload",part,signature));
  TEST_ASSERT_EQUAL_STRING("{}",cut.handler.bytes.c_str());
  TEST_ASSERT_EQUAL(UPLOAD_FILE_ABORTED,cut.handler.last);
  TEST_ASSERT_EQUAL(0,cut.routed);
  // A bad form must not report an earlier request's upload as aborted.
  signature = login("POST","/update/upload");
  server.reset(); Web twice;
  twice.feed(post("/update/upload",part+"--\r\n",signature));
  TEST_ASSERT_EQUAL(1,twice.routed);
  twice.feed("POST /update/upload HTTP/1.1\r\n"+login("POST","/update/upload")+
    "Content-Type: multipart/form-data; boundary="+std::string(71,'b')+"\r\nContent-Length: 8\r\n\r\n--------");
  TEST_ASSERT_TRUE(server.client().written.find(" 400 ")!=std::string::npos);
  TEST_ASSERT_EQUAL(UPLOAD_FILE_END,twice.handler.last);
  signature = login("POST","/update/upload");
  TEST_ASSERT_EQUAL(413,status("POST /update/upload HTTP/1.1\r\n"+signature+
    "Content-Type: multipart/form-data; boundary=b\r\nContent-Length: "+std::to_string(OTA::MaxBytes+4097)+"\r\n\r\n"));
  logout();
}
static void test_argument_budget(){
  std::string q = "a";
  for(int i=1;i<32;++i) q += ";a";
  server.reset(); Web w;
  w.feed("GET /status?"+q+" HTTP/1.1\r\n\r\n");
  TEST_ASSERT_EQUAL(32,w._currentArgCount);
  w.feed("GET /status?"+q+"&b HTTP/1.1\r\n\r\n");
  TEST_ASSERT_EQUAL(1,w.routed);
  TEST_ASSERT_TRUE(server.client().written.find(" 414 ")!=std::string::npos);
  server.reset(); Web valid;
  valid.feed("POST /wifi HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 7\r\n\r\na=b&c=d");
  TEST_ASSERT_EQUAL(2,valid._currentArgCount);
  TEST_ASSERT_EQUAL_STRING("d",valid._currentArgs[1].value.c_str());
  // A body ends at its length. What follows is the next request.
  valid.feed("POST /wifi HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 3\r\n\r\na=bGET /status?z=1 HTTP/1.1\r\n\r\n");
  TEST_ASSERT_EQUAL(2,valid.routed);
  TEST_ASSERT_EQUAL_STRING("b",valid._currentArgs[0].value.c_str());
  valid.feed("");
  TEST_ASSERT_EQUAL(3,valid.routed);
  TEST_ASSERT_EQUAL_STRING("z",valid._currentArgs[0].key.c_str());
  // Field values share 4,096 bytes.
  for(size_t size : {4000u,4200u}) for(bool lines : {false,true}){
    std::string value(size,'v');
    if(lines) for(size_t i=100;i<size;i+=100) value.replace(i,2,"\r\n");
    TEST_ASSERT_EQUAL(size > 4096 ? 400 : 200,status(post("/wifi","--b\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\n"+value+"\r\n--b--\r\n")));
  }
  for(bool multi : {false,true}){
    server.reset(); Web form;
    form.feed(multi ? post("/wifi?"+q,"--b\r\nContent-Disposition: form-data; name=\"ssid\"\r\n\r\nname\r\n--b--\r\n") :
      "POST /wifi?"+q+" HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 3\r\n\r\na=b");
    TEST_ASSERT_TRUE(server.client().written.find(" 400 ")!=std::string::npos);
    TEST_ASSERT_EQUAL(0,form.routed);
  }
}
static void test_core_uploads(){
  SD.reset(); webGuard = {}; hasSD = true;
  for(std::string name : {"firmware.bin","/keep.txt","/config+1.txt"}){
    server.reset(); Web w;
    std::string body = "--b\r\nContent-Disposition: form-data; name=\"data\"; filename=\""+name+
      "\"\r\nContent-Type: application/octet-stream\r\n\r\n{}\r\n--b--\r\n";
    bool update = name=="firmware.bin";
    auto request = post(update ? "/update/upload" : "/edit",body,"Expect: 100-continue\r\nX-IotaWatt-Request: 1\r\nX-configSHA256: "+
      base64encode(configSHA256,32).str()+"\r\n"+(update ? login("POST","/update/upload") : ""));
    if(update){
      w._server.deferred = body;
      request.resize(request.size()-body.size());
    }
    auto started = millis();
    w.feed(request);
    if(update){
      TEST_ASSERT_EQUAL(1000,millis()-started);
      TEST_ASSERT_EQUAL(UPLOAD_FILE_END,w.handler.last);
      TEST_ASSERT_EQUAL_STRING("{}",w.handler.bytes.c_str());
      TEST_ASSERT_EQUAL(1,w.routed);
      logout();
    } else {
      TEST_ASSERT_TRUE(server.responses.empty()); // parked, for the loop to drive
      bingoTime = micros()+1000000; // no sample due
      for(int i=0; webPollEdit(); ++i) TEST_ASSERT_LESS_THAN(10,i);
      TEST_ASSERT_EQUAL(1,server.responses.size());
      TEST_ASSERT_EQUAL(200,server.responses.front().code);
      if(name=="/keep.txt") TEST_ASSERT_EQUAL(2,SD.data(name.c_str())->size);
      else TEST_ASSERT_TRUE(getNewConfig);
    }
  }
}

// An /edit request without its head's last line, and the body to follow it.
static const std::string editFile = [](){
  std::string s;
  for(int i=0; i<5000; ++i) s += char('a'+i%26);
  return s;
}();
static const std::string editBody = "--b\r\nContent-Disposition: form-data; name=\"data\"; filename=\"/keep.txt\"\r\n\r\n"+editFile+"\r\n--b--\r\n";
static std::string editFields(const std::string& signature){
  auto s = post("/edit",editBody,signature);
  return s.substr(0,s.size()-editBody.size()-2);
}

// The real loop, a busy service and the real parser: a head in five pieces
// over 1.9 s, whose last one also brings the start of the body.
static void test_edit_handover(){
  SD.reset(); webGuard = {}; hasSD = true;
  auto fields = editFields(login("POST","/edit"));
  server.reset();
  auto& web = MeterLoop::server;
  web._server.offered = false; web._currentStatus = esp8266webserver::HC_NONE; web._currentClient = {};
  web.hooks = web.routed = 0;
  auto& c = server.client();
  c.span = 1460;
  auto saved = frequency; frequency = 50; bingoTime = 0;
  bool more = true;
  MeterLoop::NewService([&](serviceBlock*){ hostMicros = bingoTime; return more ? 1u : 0u; },T_datalog,nullptr);
  auto visit = [&](const std::string& data){
    c.received += data;
    auto tick = micros();
    MeterLoop::loop();
    hostMillis += (micros()-tick)/1000;
  };
  auto start = millis();
  const size_t line = fields.find('\n')+1;
  visit(fields.substr(0,8));
  visit(fields.substr(8,line-8)+"Cookie: "+std::string(3000,'c'));
  visit(std::string(3000,'c')+"\r\n");
  hostMillis = hostMillis+1900-uint32_t(millis()-start);
  visit(fields.substr(line));
  TEST_ASSERT_EQUAL(0,web.hooks);
  TEST_ASSERT_NOT_NULL(HttpInput::head.bytes);
  visit("\r\n"+editBody.substr(0,100));
  TEST_ASSERT_EQUAL(1,web.hooks);
  TEST_ASSERT_NULL(HttpInput::head.bytes); // handed over whole, in that visit
  TEST_ASSERT_EQUAL_STRING(editBody.substr(0,100).c_str(),c.received.c_str());
  TEST_ASSERT_TRUE(server.responses.empty());
  // An upload in progress neither borrows the head buffer nor lets the
  // parser see its body. Each visit still samples.
  auto samples = MeterLoop::sampleAttempts;
  unsigned visits = 0;
  c.received += editBody.substr(100);
  while(!c.stopped){
    TEST_ASSERT_LESS_THAN(50,++visits);
    visit("");
    TEST_ASSERT_NULL(HttpInput::head.bytes);
  }
  more = false; visit("");
  frequency = saved;
  TEST_ASSERT_EQUAL(visits+1,MeterLoop::sampleAttempts-samples);
  TEST_ASSERT_EQUAL(1,web.hooks);
  TEST_ASSERT_EQUAL(0,web.routed);
  TEST_ASSERT_EQUAL(1,server.responses.size());
  TEST_ASSERT_EQUAL(200,server.responses.front().code);
  auto kept = SD.data("/keep.txt");
  std::string stored(kept->size,0);
  kept->readAt(0,(uint8_t*)&stored[0],stored.size());
  TEST_ASSERT_TRUE(stored == editFile);
}

// Cancelled in the first visit after the hand-over, with the start of the
// body waiting. Nothing is written, and the next request is served.
static void test_edit_cancelled_at_handover(){
  enum { Peer, Password, Card, Late, NoLogin, Cases };
  bingoTime = micros()+1000000;
  server.reset(); Web refused; // a refusal in the middle of the head stays one
  refused.feed(post("/edit",editBody,"Transfer-Encoding: chunked\r\n"));
  TEST_ASSERT_TRUE(webPollEdit());
  TEST_ASSERT_FALSE(webPollEdit());
  TEST_ASSERT_EQUAL(400,server.responses.at(0).code);
  for(int why=0; why<Cases; ++why){
    SD.reset(); webGuard = {}; hasSD = true;
    auto fields = editFields(login("POST",why==NoLogin ? "/other" : "/edit"));
    server.reset(); Web w;
    auto& c = server.client();
    w.feed(fields.substr(0,40));
    w.feed(fields.substr(40)+"\r\n"+editBody.substr(0,100));
    TEST_ASSERT_NULL(HttpInput::head.bytes);
    TEST_ASSERT_EQUAL(100,c.received.size());
    TEST_ASSERT_FALSE(c.stopped);
    if(why==Peer) c.gone = true;
    if(why==Password) ++authRevision;
    if(why==Late || why==NoLogin) hostMillis += 9700;
    if(why==Card){
      TEST_ASSERT_TRUE(webPollEdit()); // names the file: from here a card change counts
      SdMedia::advanceGeneration();
      SD.reset();
    }
    TEST_ASSERT_TRUE(webPollEdit());
    TEST_ASSERT_FALSE(webPollEdit());
    TEST_ASSERT_TRUE(c.stopped && c.received.empty());
    TEST_ASSERT_FALSE(SD.exists("/keep.txt") || SD.exists("/keep.txt.part"));
    TEST_ASSERT_EQUAL(why!=Peer,server.responses.size());
    if(why!=Peer) TEST_ASSERT_EQUAL(why==NoLogin ? 401 : 503,server.responses.front().code);
    TEST_ASSERT_EQUAL(0,w.routed);
    logout();
    TEST_ASSERT_EQUAL(200,status("GET /status HTTP/1.1\r\n\r\n"));
  }
}

// One request through the real parser and router, in pieces of 700 bytes.
static int answer(const std::string& head, bool small = true){
  webGuard = {}; server.reset(); ESP.freeHeap = 40000;
  Web w; w.answer = true;
  for(size_t i=0; i<head.size(); i+=700){
    w.feed(head.substr(i,700));
    if(small && i+700 < head.size()) TEST_ASSERT_EQUAL(1024,HttpInput::head.room);
  }
  TEST_ASSERT_EQUAL(1,w.routed);
  TEST_ASSERT_EQUAL(1,server.responses.size());
  return server.responses.front().code;
}
// The browser sends this POST without a body, curl may add an empty one.
static void test_core_remove(){
  SD.reset(); Boot::ledger = {}; hasSD = true;
  for(std::string length : {"","Content-Length: 0\r\n"}) for(bool post : {true,false}){
    const std::string method = post ? "POST" : "DELETE", path = post ? "/api/v1/remove" : "/edit",
      line = method+" "+path+"?path=%2Fold%20one.txt HTTP/1.1\r\nHost: m\r\nX-IotaWatt-Request: 1\r\n"+length;
    SD.create("/old one.txt")->size = 2;
    login(method,path);
    TEST_ASSERT_EQUAL(401,answer(line+"\r\n"));
    TEST_ASSERT_TRUE(SD.exists("/old one.txt"));
    TEST_ASSERT_EQUAL(200,answer(line+login(method,path)+"\r\n"));
    TEST_ASSERT_FALSE(SD.exists("/old one.txt"));
    logout();
    TEST_ASSERT_EQUAL(400,answer(line+"\r\n"));
  }
  // A body is refused before it is read. Its fields never name a file.
  for(std::string type : {"application/x-www-form-urlencoded","text/plain","multipart/form-data; boundary=b"}){
    SD.create("/a.txt")->size = 2;
    const std::string head = "POST /api/v1/remove?path=/a.txt HTTP/1.1\r\nHost: m\r\nX-IotaWatt-Request: 1\r\nContent-Type: "+type+"\r\n";
    TEST_ASSERT_EQUAL(400,status(head+"Content-Length: 11\r\n\r\npath=/a.txt"));
    TEST_ASSERT_EQUAL(400,status(head+"Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n"));
    TEST_ASSERT_TRUE(SD.exists("/a.txt"));
  }
  // The built-in file manager sets the header twice, a browser joins them.
  TEST_ASSERT_EQUAL(200,answer("POST /api/v1/remove?path=/a.txt HTTP/1.1\r\nHost: m\r\nX-IotaWatt-Request: 1, 1\r\n\r\n"));
  TEST_ASSERT_FALSE(SD.exists("/a.txt"));
}
// The core decodes arguments, not the address. The end of a name must be the same for the checks and the card.
static void test_encoded_names(){
  SD.reset(); Boot::ledger = {}; hasSD = true; webuiFromSD = false;
  auto put = [](const char* name){ auto f = SD.create(name); f->writeAt(0,(const uint8_t*)name,strlen(name)); f->size = strlen(name); };
  const std::string own = " HTTP/1.1\r\nHost: m\r\nX-IotaWatt-Request: 1\r\n\r\n";
  put(IOTA_HISTORY_LOG_PATH); put("/a.bin");
  for(std::string request : {"POST /api/v1/remove?path=/iotawatt/histlog.log%00x","DELETE /edit?path=/iotawatt/histlog.log%00","PUT /edit?path=/config.txt%00x","GET /list?dir=/%00x"})
    TEST_ASSERT_EQUAL_MESSAGE(400,answer(request+own),request.c_str());
  TEST_ASSERT_TRUE(SD.exists(IOTA_HISTORY_LOG_PATH));
  TEST_ASSERT_FALSE(SD.exists("/config.txt"));
  // In an address it names no route, and is refused as a file.
  TEST_ASSERT_EQUAL(400,answer("POST /auth%00 HTTP/1.1\r\nHost: m\r\nOrigin: http://evil.example\r\nContent-Length: 0\r\n\r\n"));
  TEST_ASSERT_EQUAL(400,answer("GET /a.bin%00.txt"+own));

  for(auto name : {"/backup/my a.txt","/backup/a+b.txt","/backup/5%.txt","/backup/50%25.txt"}) put(name);
  const std::vector<std::pair<std::string,std::string>> names{{"/backup/my%20a.txt","/backup/my a.txt"},{"/backup/a%2Bb.txt","/backup/a+b.txt"},{"/backup/a+b.txt","/backup/a+b.txt"},
    {"/backup/5%25.txt","/backup/5%.txt"},{"/backup/5%.txt","/backup/5%.txt"},{"/backup/50%2525.txt","/backup/50%25.txt"},{"/%62ackup%2Fmy%20a.txt","/backup/my a.txt"}};
  for(auto& name : names){
    const std::string line = "GET "+name.first+" HTTP/1.1\r\nHost: m\r\n", sign = login("GET",name.first);
    TEST_ASSERT_EQUAL_MESSAGE(200,answer(line+sign+"\r\n"),name.first.c_str());
    TEST_ASSERT_EQUAL_STRING(name.second.c_str(),server.content.c_str());
    // However it is written, open reading doesn't include it.
    authOptions.mode = ReadMode::Open;
    TEST_ASSERT_EQUAL_MESSAGE(401,answer(line+"\r\n"),name.first.c_str());
    authOptions = {};
    logout();
  }
}

// Who may not read a file hears that first, however the slash is written, and the card stays untouched.
static void test_login_before_the_card(){
  SD.reset(); Boot::ledger = {}; hasSD = true; webuiFromSD = false;
  SD.create("/backup/a.txt")->size = 1; SD.create("/iotawatt/iotamsgs.txt")->size = 1; SD.create("/iotawatt/auth.a")->size = 1;
  login("GET","/"); authOptions.mode = ReadMode::Open;
  for(std::string uri : {"/iotawatt%2Fauth.a","/recovery%2Fx","/backup%2Fa.txt","/iotawatt%2Fiotamsgs.txt?textpos=0"})
    TEST_ASSERT_EQUAL_MESSAGE(401,answer("GET "+uri+" HTTP/1.1\r\nHost: m\r\n\r\n"),uri.c_str());
  authOptions = {}; logout();
  for(std::string uri : {"/%","/%a","/a%2"}) TEST_ASSERT_EQUAL_MESSAGE(404,answer("GET "+uri+" HTTP/1.1\r\nHost: m\r\n\r\n"),uri.c_str());
}

static void test_head_requests(){
  SD.reset(); Boot::ledger = {}; hasSD = true; webuiFromSD = false;
  auto f = SD.create("/backup/a.txt"); f->writeAt(0,(const uint8_t*)"0123456789",10); f->size = 10;
  for(std::string uri : {"/recovery","/backup/a.txt","/backup/a.txt?download=true","/backup/a.txt?textpos=0"}){
    TEST_ASSERT_EQUAL_MESSAGE(200,answer("HEAD "+uri+" HTTP/1.1\r\nHost: m\r\nAccept-Encoding: gzip\r\n"+login("HEAD",uri)+"\r\n"),uri.c_str());
    TEST_ASSERT_GREATER_THAN(9,server.contentLength);
    TEST_ASSERT_EQUAL_MESSAGE(0,server.responses[0].body.size()+server.content.size(),uri.c_str());
    TEST_ASSERT_EQUAL(401,answer("HEAD "+uri+" HTTP/1.1\r\nHost: m\r\n"+login("GET",uri)+"\r\n"));
    logout();
  }
}

// The name is part of the login. One that doesn't fit the challenge would lock everybody out.
static void test_password_needs_a_usable_name(){
  auto set = [](const char* json){
    server.reset(); server.argv["plain"] = base64encode((const uint8_t*)json,strlen(json)).c_str();
    handlePasswords();
    return server.responses.at(0).code;
  };
  char* name = deviceName;
  const std::string longest(49,'n'), over(50,'n');
  for(const char* n : {"Kitchen \"main\"","back\\slash",over.c_str(),longest.c_str()}){
    SD.reset(); hostFlashReset(); authSeen = 0; authOptions = {};
    deviceName = const_cast<char*>(n);
    const bool good = n == longest.c_str();
    TEST_ASSERT_EQUAL_MESSAGE(good ? 200 : 400,set(R"({"newadmin":"fixture"})"),n);
    TEST_ASSERT_EQUAL(good,adminH1 != nullptr);
    TEST_ASSERT_EQUAL(200,set(good ? R"({"oldadmin":"fixture","newadmin":""})" : R"({"newadmin":""})"));
  }
  // A login that works with a longer name stays manageable.
  deviceName = const_cast<char*>(over.c_str());
  adminH1 = new uint8_t[16]; hex2bin(adminH1,calcH1("admin",deviceName,"fixture").c_str(),16);
  TEST_ASSERT_EQUAL(200,set(R"({"oldadmin":"fixture","newadmin":"other"})"));
  deviceName = name; logout(); authOptions = {};
}
static const std::string bigCookie = "other="+std::string(6000,'x');

static void test_theme_cookie(){
  SD.reset(); Boot::ledger = {}; hasSD = true; webuiFromSD = false;
  for(auto file : {"/themes/board/theme.json","/themes/board/index.htm","/themes/a23456789-123456789-123/theme.json",
                   "/themes/a23456789-123456789-123/index.htm"}) SD.create(file)->size = 2;
  auto themed = [](const std::string& cookies){
    int code = answer("GET / HTTP/1.1\r\nHost: m\r\n"+cookies+"X-After: 1\r\n\r\n");
    return code == 302 ? server.sentHeaders["Location"] : std::to_string(code);
  };
  const std::string pick = "sf_theme=board";
  for(auto cookies : {pick, pick+"; "+bigCookie, bigCookie+"; "+pick, bigCookie+"; "+pick+"; "+bigCookie, "a=1;"+pick+";b=2",
                      "sf_them=1; sf_theme2=x; sf_sf_theme=home; \t "+pick+"; sf_theme=other", "xsf_theme=no; =; ;"+pick})
    for(std::string name : {"Cookie: ","cookie:"})
      TEST_ASSERT_EQUAL_STRING("/themes/board/",themed(name+cookies+"\r\n").c_str());
  TEST_ASSERT_EQUAL_STRING("/themes/board/",themed("Cookie: "+bigCookie+"\r\nCookie: "+pick+"\r\n").c_str());
  // The longest name fits. One more character must not be cut into a valid one.
  TEST_ASSERT_EQUAL_STRING("/themes/a23456789-123456789-123/",themed("Cookie: sf_theme=a23456789-123456789-123\r\n").c_str());
  for(auto cookies : {std::string("a=1"), bigCookie, "sf_theme="+std::string(6000,'a'), std::string("sf_theme=a23456789-123456789-1234"),
                      std::string("sf_theme=board ;a=1"), pick+std::string(30,' ')+"x", std::string("sf_theme"), std::string("sf_theme=Bad; ")+pick, std::string()})
    TEST_ASSERT_EQUAL_STRING("200",themed("Cookie: "+cookies+"\r\n").c_str());

  TEST_ASSERT_EQUAL(400,status("GET / HTTP/1.1\r\nCookie: "+std::string(16400,'x')+"\r\n\r\n")); // the limit on the wire

  // The kept cookie counts toward the limit like any other line. Wherever
  // that limit falls, the answer is 400 and the buffer never overflows.
  const std::string line = "GET / HTTP/1.1\r\n", theme = "Cookie: sf_theme=board\r\n";
  for(size_t over=0; over<=theme.size()+4; ++over){
    std::string pad = "X-Pad: "+std::string(9216-line.size()-theme.size()-2-9+over,'p')+"\r\n";
    TEST_ASSERT_EQUAL(over ? 400 : 200,status(line+pad+theme+"\r\n"));
  }

  // Nothing after the theme is kept, not even the start of the next cookie.
  {
    server.reset();
    std::string none;
    Client c{&server.client(),&none};
    server.client().received = "GET / HTTP/1.1\r\nCookie: "+pick+"; token=abcdef\r\n\r\n";
    TEST_ASSERT_EQUAL(1,HttpInput::head.poll(c));
    TEST_ASSERT_EQUAL(16+8+pick.size()+2+2,HttpInput::head.used);
    HttpInput::head.reset();
  }

  // For any cookies, cookieId() finds the same in what is kept as in the whole line.
  srand(155);
  const std::vector<std::string> parts{"sf_theme=board","; sf_theme=a1-b","sf_theme=","sf_theme","sf_","board","a1-b","B","=",";","; "," ","\t","x","c=2","0123456789"};
  unsigned chosen = 0;
  for(int i=0; i<20000; ++i){
    std::string line;
    for(int n=rand()%9; n--;) line += parts[rand()%parts.size()];
    server.reset();
    std::string none;
    Client c{&server.client(),&none};
    server.client().received = "GET / HTTP/1.1\r\nCookie: "+line+"\r\nA: b\r\n\r\n";
    TEST_ASSERT_EQUAL(1,HttpInput::head.poll(c));
    TEST_ASSERT_LESS_OR_EQUAL(16+43+8,HttpInput::head.used);
    String whole(line.c_str()), kept, text;
    while(HttpInput::head.available()){
      HttpInput::head.readLine(text);
      if(text.startsWith("Cookie: ")) kept = text.substring(8);
    }
    char a[24]{}, b[24]{};
    Theme::cookieId(whole,a); Theme::cookieId(kept,b);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(a,b,line.c_str());
    chosen += *a != 0;
  }
  TEST_ASSERT_GREATER_THAN(1000,chosen);
}

// The answer that does nothing yet: a page with a button, which can't be framed.
static bool asked(){
  const auto& r = server.responses.at(0);
  return r.code == 428 && r.type == "text/html" && r.body == confirmPage && server.sentHeaders["X-Frame-Options"] == "DENY" && !server._keepAlive;
}

// What Chromium really sends (tools/theme-dev/cross_site.mjs on main), through the parser and the router.
static void test_cross_site(){
  enum Verdict { Accepted, Asked, Refused };
#define LONG + std::string(3000,'r') +
  struct { const char *name, *method; std::string source; Verdict verdict; } cases[] = {
#include "crossSite.inc"
  };
#undef LONG
  SD.reset(); Boot::ledger = {}; hasSD = true;
  for(auto& c : cases) for(bool password : {false,true}){
    const bool get = !strcmp(c.method,"GET");
    const std::string uri = get ? "/command" : "/auth", method = c.method;
    const std::string sign = password ? login(method,uri) : "";
    // A nonsense command or an empty password form gets past the check and no further.
    int code = answer(method+" "+uri+(get ? "?rotatelogs=no" : "")+" HTTP/1.1\r\n"+c.source+sign+(get ? "" : "Content-Length: 0\r\n")+"\r\n",false);
    TEST_ASSERT_EQUAL_MESSAGE(c.verdict != Accepted,code == 428,c.name);
    TEST_ASSERT_EQUAL_MESSAGE(c.verdict == Asked,asked(),c.name);
    TEST_ASSERT_TRUE_MESSAGE(code != 401 && code != 503,c.name);
    if(!get){
      const std::string body = "--b\r\nContent-Disposition: form-data; name=\"f\"; filename=\"/a.txt\"\r\n\r\nx\r\n--b--\r\n";
      webGuard = {}; const std::string again = password ? login("POST","/edit") : "";
      server.reset(); Web w;
      w.feed(post("/edit",body,c.source+again));
      bingoTime = micros()+10000000; // no sample due
      for(int i=0; webPollEdit(); ++i) TEST_ASSERT_LESS_THAN(10,i);
      TEST_ASSERT_EQUAL_MESSAGE(1,server.responses.size(),c.name);
      TEST_ASSERT_EQUAL_MESSAGE(c.verdict ? 428 : 200,server.responses[0].code,c.name);
      TEST_ASSERT_EQUAL_MESSAGE(!c.verdict,SD.exists("/a.txt"),c.name);
      TEST_ASSERT_FALSE_MESSAGE(SD.exists("/a.txt.part"),c.name);
      SD.reset();
    }
    logout();
  }
}

// A browser's plain GET changes nothing, whatever else it says. Scripts work as before.
static void test_browser_confirms(){
  SD.reset(); Boot::ledger = {}; hasSD = true;
  Boot::begin(Boot::PowerOn,"test");
  const std::string browser = "User-Agent: Mozilla/5.0 (X11; Linux x86_64) Gecko/20100101 Firefox/146.0\r\n";
  auto get = [](const std::string& uri,const std::string& fields){ return answer("GET "+uri+" HTTP/1.1\r\nHost: m\r\n"+fields+"\r\n"); };
  ESP.restarts = 0; hostWifiSwitches.clear();
  SD.create(IOTA_CURRENT_LOG_PATH)->size = 512;
  for(auto action : {"restart=yes","restart","disconnect=yes","deletelog=both","rotatelogs=yes","safemode=exit","resetintegration=Net","x=1&restart=yes"})
    for(bool password : {false,true}) for(auto accept : {"","Accept: text/html\r\n","Accept: image/avif,*/*\r\n","Referer: http://m/\r\n","Origin: http://m\r\n"}){
      const std::string uri = std::string("/command?")+action;
      const std::string sign = password ? login("GET","/command") : "";
      get(uri,browser+accept+sign);
      TEST_ASSERT_TRUE_MESSAGE(asked(),action);
      if(password){
        TEST_ASSERT_EQUAL(401,get(uri,browser+accept)); // the login comes first
        logout();
      }
    }
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  TEST_ASSERT_TRUE(SD.exists(IOTA_CURRENT_LOG_PATH));
  // One it doesn't know, or that only reads, needs no button.
  TEST_ASSERT_EQUAL(400,get("/command?hello=1",browser));
  TEST_ASSERT_EQUAL(400,get("/command?sample=99",browser));
  // Tools that call themselves Mozilla get the 428 too, and the header gets them through.
  const std::string shell = "User-Agent: Mozilla/5.0 (Windows NT; Windows NT 10.0; en-US) WindowsPowerShell/5.1\r\n";
  get("/command?rotatelogs=no",shell);
  TEST_ASSERT_TRUE(asked());
  TEST_ASSERT_EQUAL(400,get("/command?rotatelogs=no",shell+"X-IotaWatt-Request: 1\r\n"));
  for(auto agent : {"User-Agent:Mozilla/5.0\r\n","user-agent: \t Mozilla/5.0 \r\n"}){
    get("/command?rotatelogs=no",agent);
    TEST_ASSERT_TRUE_MESSAGE(asked(),agent);
  }
  for(auto agent : {"","User-Agent:\r\n","User-Agent: curl/8.5.0\r\n","User-Agent: Python-urllib/3.12\r\n","User-Agent: Mozilla\r\n",
                    "User-Agent: HomeAssistant/2026.12.3 aiohttp/3.13 Python/3.13\r\n","User-Agent: Wget/1.21 (like Mozilla/5.0)\r\n","X-User-Agent: Mozilla/5.0\r\n"}){
    TEST_ASSERT_EQUAL_MESSAGE(400,get("/command?rotatelogs=no",agent),agent);
  }
  get("/command?restart=yes","User-Agent: curl/8.5.0\r\n"); // right after a browser's request
  TEST_ASSERT_EQUAL(1,ESP.restarts);
}

// The page closes its own connection, not the next request's.
static void test_confirm_closes_once(){
  Boot::ledger = {}; ESP.freeHeap = 40000; ESP.restarts = 0;
  const std::string browser = "GET /command?restart=yes HTTP/1.1\r\nHost: m\r\nUser-Agent: Mozilla/5.0\r\n\r\n",
    script = "GET /command?hello=1 HTTP/1.1\r\nHost: m\r\n\r\n";
  webGuard = {}; server.reset();
  Web w; w.answer = true;
  w.feed(script);
  TEST_ASSERT_TRUE(w._keepAlive);
  w.feed(script);                                 // the same connection
  TEST_ASSERT_EQUAL(2,w.routed);
  server.responses.clear();
  w.feed(browser);
  TEST_ASSERT_TRUE(asked());
  TEST_ASSERT_FALSE(w._keepAlive);
  w.feed(script);                                 // too late for this one
  TEST_ASSERT_EQUAL(3,w.routed);
  server.reset(); w._server.offered = false; w._currentClient = {}; w._currentStatus = esp8266webserver::HC_NONE;
  for(unsigned n : {4,5}){                        // a new connection stays open
    w.feed(script);
    TEST_ASSERT_EQUAL(n,w.routed);
    TEST_ASSERT_TRUE(w._keepAlive);
  }
  TEST_ASSERT_EQUAL(0,ESP.restarts);
}

// Another site chooses the address, and through it the Referer, and can make a browser send many cookies.
// However long they are and however they arrive, the check sees the last header or the request never gets there.
static void test_check_sees_whole_head(){
  Boot::ledger = {}; ESP.freeHeap = 40000; ESP.restarts = 0;
  auto x = [](size_t n){ return std::string(n,'x'); };
  struct { const char* name; std::string query, fields; int refused; } cases[] = {
    {"query","&x="+x(4500),"",0}, {"query too long","&x="+x(4700),"",414},
    {"referer","","Referer: http://m/"+x(4000)+"\r\n",0}, {"query and referer","&x="+x(4000),"Referer: http://m/"+x(4000)+"\r\n",0},
    {"referer too long","","Referer: http://m/"+x(9300)+"\r\n",400},
    {"cookies","","Cookie: a="+x(12000)+"\r\n",0}, {"cookies too long","","Cookie: a="+x(17000)+"\r\n",400},
  };
  for(auto& c : cases) for(size_t piece : {1,536,1460,20000}) for(bool kept : {false,true}){
    webGuard = {}; server.reset();
    Web w; w.answer = true;
    if(kept){
      w.feed("GET /command?hello=1 HTTP/1.1\r\nHost: m\r\n\r\n");
      TEST_ASSERT_EQUAL(1,w.routed);
      server.responses.clear(); server.argv.clear(); server.reqHeaders.clear();
    }
    const std::string head = "GET /command?restart=yes"+c.query+" HTTP/1.1\r\nHost: m\r\n"+c.fields+"User-Agent: Mozilla/5.0\r\n\r\n";
    for(size_t i=0; i<head.size() && !server.client().stopped; i+=piece) w.feed(head.substr(i,piece));
    TEST_ASSERT_EQUAL_MESSAGE(kept+!c.refused,w.routed,c.name);
    if(c.refused) TEST_ASSERT_TRUE_MESSAGE(server.client().written.find(" "+std::to_string(c.refused)+" ") != std::string::npos,c.name);
    else TEST_ASSERT_TRUE_MESSAGE(asked(),c.name);
  }
  HttpInput::head.reset();
  TEST_ASSERT_EQUAL(0,ESP.restarts);
}

// The other headers main reads, behind a large cookie and through the real router.
static void test_other_headers(){
  SD.reset(); Boot::ledger = {}; hasSD = true; webuiFromSD = false;
  const std::string cookie = "Cookie: "+bigCookie+"; sf_theme=board\r\n";
  auto get = [&](const std::string& path,const std::string& fields){ return answer("GET "+path+" HTTP/1.1\r\n"+cookie+fields+"\r\n"); };
  TEST_ASSERT_EQUAL(200,get("/edit","Accept-Encoding: gzip, deflate\r\n"));
  auto tag = server.sentHeaders["ETag"];
  TEST_ASSERT_FALSE(tag.empty());
  TEST_ASSERT_EQUAL(304,get("/edit","If-None-Match: "+tag+"\r\n"));
  // A theme with only a compressed page needs Accept-Encoding.
  SD.create("/themes/board/theme.json")->size = 2;
  const std::string packed("\x1f\x8b\x08\0\0\0\0\0\x02\x03\xab\0\0\x83\x16\xdc\x8c\x01\0\0\0",21);
  auto page = SD.create("/themes/board/index.htm.gz");
  page->writeAt(0,(const uint8_t*)packed.data(),packed.size()); page->size = packed.size();
  TEST_ASSERT_EQUAL(302,get("/","Accept-Encoding: gzip, deflate\r\n"));
  TEST_ASSERT_EQUAL_STRING("/themes/board/",server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL(302,get("/","Accept-Encoding: identity\r\n"));
  TEST_ASSERT_EQUAL_STRING("/?ui=classic&fallback=missing:board",server.sentHeaders["Location"].c_str());
  TEST_ASSERT_EQUAL(428,get("/command?disconnect=yes","Sec-Fetch-Site: cross-site\r\n"));
  TEST_ASSERT_TRUE(get("/command?disconnect=yes","Sec-Fetch-Site: cross-site\r\nX-IotaWatt-Request: 1\r\n") != 428);
  server.reset(); Web w;
  w.feed("GET /status HTTP/1.1\r\n"+cookie+"Origin: http://192.168.4.1\r\nX-configSHA256: c2hh\r\nX-IotaWatt-Update: 1\r\n\r\n");
  TEST_ASSERT_EQUAL_STRING("http://192.168.4.1",w._currentHeaders[3].value.c_str());
  TEST_ASSERT_EQUAL_STRING("c2hh",w._currentHeaders[2].value.c_str());
  TEST_ASSERT_EQUAL_STRING("1",w._currentHeaders[8].value.c_str());
  // The metrics token is an Authorization header. It opens /metrics alone.
  metricsAccess() = MetricsAccess::User;
  login("GET","/metrics");
  const std::string token(32,'a');
  authOptions.token = true;
  metricsHash(token.c_str(),authOptions.hash);
  TEST_ASSERT_EQUAL(200,get("/metrics","Authorization: Bearer "+token+"\r\n"));
  TEST_ASSERT_EQUAL(401,get("/metrics","Authorization: Bearer "+std::string(32,'b')+"\r\n"));
  TEST_ASSERT_EQUAL(401,get("/status","Authorization: Bearer "+token+"\r\n"));
  authOptions = {};
  logout();
}
