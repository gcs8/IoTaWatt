#pragma once
// Run the real scheduler, logger, fence and recovery service over the
// pinned FAT implementation. Only the transport, CID and setup hooks are
// synthetic. Independent descriptors, not a byte-store mirror, hold the cards.
static constexpr int pin_CS_ADC0 = 0, pin_CS_ADC1 = 2, pin_CS_SDcard = 15;
static constexpr int LED_SD_INIT_FAILURE = 0, LED_BAD_CONFIG = 1;
static struct { void detach(){} } Led_timer;
static void startSDServices(bool){}
static void reportFlashFallback(bool){}
static int authLoads, configLoads;
static int authCost, configCost;
static void authRetryAfterMount(bool fresh){ if(fresh && hasSD) ++authLoads; Warp::advance(authCost); }
static bool loadConfig(bool){
  ++configLoads;
  Warp::advance(configCost);
  if(maxInputs){ inputChannel[0]->active(true); inputChannel[0]->_type = channelTypePower; }
  return true;
}
static bool webuiFromSD;
static ScriptSet* outputs;
enum class MetricsAccess { Off };
static MetricsAccess& metricsAccess(){ static MetricsAccess access; return access; }
static char** get_uploader_list(){ static char name[] = "Emoncms"; static char* names[] = {name,nullptr}; return names; }
static void delete_uploader(const char*){ if(emoncms) emoncms->end(); }
static void authPublishLegacy(){ TEST_ASSERT_EQUAL(SdMedia::Idle,SdMedia::stage); }
static void publishConfigFallback(bool){ TEST_ASSERT_EQUAL(SdMedia::Idle,SdMedia::stage); }
static void webUpdateBegin(){ TEST_ASSERT_TRUE(hasSD && SdMedia::stage == SdMedia::Idle); }
static void registerSDRoutes(){}
#include "sdUsers.h"
#include "sdMount.h"
#include "sdRecovery.h"

namespace Image {
using namespace Warp;
constexpr uint32_t epoch = 1797033600;
constexpr RealSd::Geometry geometry{32,513,Clusters,64};
struct Disk {
  int fd;
  Disk(){
    std::string name = std::string(getenv("TMPDIR") ? getenv("TMPDIR") : ".pio") + "/sd-XXXXXX";
    fd = mkstemp(name.data());
    TEST_ASSERT_TRUE(fd >= 0);
    TEST_ASSERT_EQUAL(0,unlink(name.c_str()));
    TEST_ASSERT_EQUAL(0,ftruncate(fd,off_t(32 + 2*513 + Clusters*64)*512));
    RealSd::Card format(geometry);
    for(auto& sector : format.media->sectors)
      TEST_ASSERT_EQUAL(512,pwrite(fd,sector.second.data(),512,off_t(sector.first)*512));
  }
  ~Disk(){ close(fd); }
  // All non-hole bytes of this small corpus plus free space past EOF.
  std::vector<uint8_t> bytes(){
    std::vector<uint8_t> data(1024*1024);
    TEST_ASSERT_EQUAL(data.size(),pread(fd,data.data(),data.size(),0));
    return data;
  }
};

struct Reader : HostCardHooks {
  RealSd::Card fat{geometry};
  unsigned stuck = 0, latency = 0, removes = 0;
  int swapOnWrite = -1;
  std::vector<uint32_t> attempts;
  Reader(){
    hostCard = this;
    fat.rejected = SdMedia::rejected;
    fat.canDirty = SdMedia::canDirty;
    fat.gate = [](bool write){
      auto& r = *static_cast<Reader*>(hostCard);
      if(r.latency) advance(r.latency);
      if(write && r.swapOnWrite >= 0) r.fat.image = r.swapOnWrite;
      return (write ? r.sectorGuard(true) : SdMedia::readable(&r)) && !r.silent();
    };
    SDFS.onBegin = [](SDFSConfig config){
      auto& r = *static_cast<Reader*>(hostCard);
      r.attempts.push_back(config.hz);
      if(r.absent) return false;
      SdSlice::dataClock = true; // initialization completed before the data fault
      if(r.stuck){ --r.stuck; advance(8); return false; }
      return r.fat.remount();
    };
  }
  ~Reader(){ hostCard = nullptr; SDFS.onBegin = nullptr; }
  bool absent = false;
  unsigned cidCost = 0;
  uint64_t silentUntil = 0;                        // until then it answers no command
  bool silent(){ return monotonicMillis() < silentUntil && (advance(5),true); }
  bool readCID(uint32_t* cid) override { advance(cidCost); *cid = fat.image; return !absent && !silent(); }
  void discardCache() override { fat.discardCache(); }
  bool flushed() override { return fat.flushed(); }
  bool readFailed = false;
  bool probeRead() override { fat.discardCache(); return !readFailed && fat.probeRead(); }
  bool open(HostHandle& h,const std::string& p,int flags,bool& made,HostHandle* parent) override {
    // The shim normalizes even directory-relative names with a leading slash.
    int n = parent ? fat.openAt(parent->index,p.c_str() + (p.front() == '/'),flags) : fat.open(p.c_str(),flags);
    if(parent) parent->error = fat.getError(parent->index);
    made = flags & HOST_O_EXCL;
    return bind(h,n);
  }
  bool bind(HostHandle& h, int n){
    if(n < 0) return false;
    h.card = true; h.index = n; h.dir = fat.isDir(n); h.size = fat.fileSize(n);
    h.hidden = fat.isHidden(n); h.system = fat.isSystem(n); h.readOnly = fat.isReadOnly(n);
    h.lfn = fat.isLFN(n); h.pos = fat.curPosition(n);
    return true;
  }
  size_t write(HostFileData&,HostHandle& h,uint64_t pos,const uint8_t* buf,size_t len,bool& ok) override {
    ok = fat.write(h.index,buf,len) == len;
    h.size = fat.fileSize(h.index); h.pos = fat.curPosition(h.index);
    return h.pos-pos;
  }
  int read(HostHandle& h,uint64_t,uint8_t* buf,size_t len) override {
    int n = fat.read(h.index,buf,len); h.pos = fat.curPosition(h.index); return n;
  }
  bool seek(HostHandle& h,uint64_t,uint64_t pos) override { return fat.seekSet(h.index,pos); }
  bool realDirectory() const override { return true; }
  bool next(HostHandle& parent, HostHandle& h, int flags, char* name, size_t size) override {
    int n = fat.next(parent.index,flags,name,size);
    parent.pos = fat.curPosition(parent.index);
    parent.error = fat.getError(parent.index);
    return bind(h,n);
  }
  bool unlinkFile(HostHandle& h) override { ++removes; return fat.unlinkFile(h.index); }
  bool loseAck = false;
  bool sync(HostHandle& h) override {
    if(!fat.sync(h.index)) return false;
    if(!loseAck) return true;
    loseAck = false;
    return false;
  }
  uint32_t firstSector(const HostHandle& h) override { return fat.firstSector(h.index); }
  uint32_t cursor(HostHandle& h,uint64_t) override {
    uint32_t pos, cluster; fat.fgetpos(h.index,&pos,&cluster); return cluster;
  }
  void setCursor(HostHandle& h,uint64_t p,uint32_t c) override { fat.fsetpos(h.index,p,c); }
  bool remove(const std::string& p) override { ++removes; return fat.remove(p.c_str()); }
  bool rename(const std::string& a,const std::string& b) override { return fat.rename(a.c_str(),b.c_str()); }
  bool mkdir(const std::string& p) override { return fat.mkdir(p.c_str()); }
  bool exists(const std::string& p) override { return fat.exists(p.c_str()); }
  bool rmdir(const std::string& p) override { return fat.rmdir(p.c_str()); }
  void mount(Disk& disk){
    fat.image = disk.fd;
    SdMedia::phase = SdMedia::Offline;
    TEST_ASSERT_TRUE(hasSD = mountSD());
  }
};

static void seed(Reader& r, Disk& disk, double wh){
  r.mount(disk);
  IotaLog writer;
  TEST_ASSERT_EQUAL(0,writer.begin(IOTA_CURRENT_LOG_PATH));
  IotaLogRecord data;
  data.accum1[0] = wh;
  data.UNIXtime = epoch;
  TEST_ASSERT_EQUAL(0,writer.write(&data));
  TEST_ASSERT_EQUAL(epoch,writer.durableKey());
  TEST_ASSERT_EQUAL(0,writer.end());
}

static void run(bool replacement, bool populated){
  Disk a,b;
  Reader r;
  if(populated) seed(r,b,123);
  seed(r,a,900001);
  step(epoch);
  IotaInputChannel power(0);
  IotaInputChannel* channels[] = {&power};
  integrations = new ScriptSet;
  power.active(true); power._type = channelTypePower;
  maxInputs = 1; inputChannel = channels;
  NewService(dataLog,T_datalog);
  loop();
  TEST_ASSERT_EQUAL(epoch,Current_log.durableKey());
  r.fat.readOnly = true;
  at(5000);
  TEST_ASSERT_TRUE(Boot::progress.logPending);
  const auto original = a.bytes(), other = b.bytes();
  strcpy(Theme::device, "board");
  if(replacement) r.fat.image = b.fd;
  r.fat.readOnly = false;
  if(replacement) TEST_ASSERT_FALSE(SdMedia::check(&r));
  else {
    r.absent = true;
    for(int i=0; i<=6; ++i){
      TEST_ASSERT_FALSE(SdMedia::check(&r));
      if(i != 6) advance(5000);
    }
    TEST_ASSERT_FALSE(hasSD);
    r.absent = false; // same CID after CMD0
  }
  NewService(SdRecovery::dispatch);
  const auto before = r.fat.trace.size();
  for(unsigned i=0; i<16 && !hasSD; ++i){ advance(10); loop(); }
  TEST_ASSERT_TRUE(hasSD);
  TEST_ASSERT_EQUAL_STRING(replacement ? "" : "board", Theme::device);
  TEST_ASSERT_EQUAL(1,authLoads);
  TEST_ASSERT_EQUAL(25,SdMedia::mhz);
  for(size_t i=before; i<r.fat.trace.size(); ++i) TEST_ASSERT_NOT_EQUAL('W',r.fat.trace[i].kind);
  TEST_ASSERT_TRUE(original == a.bytes() && other == b.bytes());
  for(unsigned i=0; i<240; ++i){ advance(100); loop(); }
  TEST_ASSERT_FALSE(Boot::progress.logPending);
  TEST_ASSERT_TRUE(Current_log.lastKey() >= epoch+15);
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  if(replacement) TEST_ASSERT_TRUE(original == a.bytes());
  // A new SdFat object after a reset, no surviving cache or file state.
  const auto last = Current_log.lastKey();
  SdMedia::quiesce();
  Current_log.detachMedia(false); History_log.detachMedia(false);
  retireLogServices();
  start(); Boot::begin(Boot::Software,"warp");
  TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
  Reader reboot;
  reboot.mount(replacement ? b : a);
  TEST_ASSERT_EQUAL(25000000,reboot.attempts.at(0));
  IotaLog readback;
  TEST_ASSERT_EQUAL(0,readback.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL(last,readback.lastKey());
  IotaLogRecord data;
  TEST_ASSERT_EQUAL(0,readback.readSerial(&data,0));
  if(!replacement || populated){
    TEST_ASSERT_EQUAL(epoch,data.UNIXtime);
    TEST_ASSERT_EQUAL_DOUBLE(replacement ? 123 : 900001,data.accum1[0]);
  }
  if(!replacement){
    TEST_ASSERT_EQUAL(0,readback.readSerial(&data,1));
    TEST_ASSERT_EQUAL(epoch+5,data.UNIXtime);
    TEST_ASSERT_EQUAL_DOUBLE(900006,data.accum1[0]);
  }
  TEST_ASSERT_EQUAL(0,readback.readSerial(&data,readback.lastSerial()));
  TEST_ASSERT_TRUE(replacement ? data.accum1[0] < 200 : data.accum1[0] >= 900016);
  TEST_ASSERT_EQUAL(replacement,configLoads);
  if(replacement){
    double old = 900006; // exact rejected five-second snapshot
    auto bytes = b.bytes();
    auto tag = reinterpret_cast<uint8_t*>(&old);
    TEST_ASSERT_TRUE(std::search(bytes.begin(),bytes.end(),tag,tag+sizeof old) == bytes.end());
  }
}
}
static void test_interrupted_mkdir(){
  Warp::isolated([]{
    using namespace Image;
    static Disk disk;
    static Reader r;
    r.mount(disk);
    SdMedia::Fat f;
    TEST_ASSERT_TRUE(f.open("/iotawatt",O_RDWR | O_CREAT | O_EXCL) && f.close());
    SdMedia::stage = SdMedia::Credentials;
    Settings::Slots locked(Settings::Auth);
    TEST_ASSERT_TRUE(locked.ioError && locked.slot(0).state == Settings::State::LookupError);
    TEST_ASSERT_EQUAL(0,r.removes);
    SdMedia::stage = SdMedia::Idle;
    Settings::Slots config(Settings::Config);
    TEST_ASSERT_FALSE(config.ioError);
    TEST_ASSERT_EQUAL(1,r.removes);
    Settings::Slots retry(Settings::Auth);
    TEST_ASSERT_TRUE(!retry.ioError && retry.slot(0).state == Settings::State::Missing);
  });
  Warp::isolated([]{
    using namespace Image;
    static Disk disk;
    static Reader r;
    r.mount(disk);
    for(auto dir : {"/iotawatt", "/iotawatt/integrations"}){
      SdMedia::Fat f;
      TEST_ASSERT_TRUE(f.open(dir,O_RDWR | O_CREAT | O_EXCL) && f.close());
      static IotaLog writer;
      r.readFailed = true;
      const String path = String(dir) + "/test.log";
      TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,writer.begin(path.c_str()));
      TEST_ASSERT_EQUAL(0,r.removes);
      r.readFailed = false;
      // The long name needs a second unlink write. Cut just before mkdir.
      r.fat.failWriteAfter = strchr(dir + 1, '/') ? 2 : 1;
      TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,writer.begin(path.c_str()));
      TEST_ASSERT_EQUAL(1,r.removes);
      SdMedia::quiesce();
      r.mount(disk);
      TEST_ASSERT_FALSE(SdMedia::exists(dir));
      TEST_ASSERT_EQUAL(0,writer.begin(path.c_str()));
      TEST_ASSERT_EQUAL(0,writer.end());
      r.removes = 0;
      TEST_ASSERT_TRUE(f.open(dir,O_RDONLY) && f.isDir() && f.close());
    }
  });
}
static void test_runtime_images(){
  Warp::isolated([]{ Image::run(true,true); });
  Warp::isolated([]{ Image::run(true,false); });
  Warp::isolated([]{ Image::run(false,false); });
}
static void test_stuck_and_slow(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    integrations = new ScriptSet;
    NewService(SdRecovery::dispatch);
    SdMedia::quiesce(SdMedia::Unresponsive);
    r.stuck = 1;
    TEST_ASSERT_FALSE(hasSD);
    loop(); // quiesce -> reset
    samplerHealth = {};
    loop(); // card answered but failed at 25 MHz
    TEST_ASSERT_EQUAL(2,r.attempts.size());
    TEST_ASSERT_EQUAL(25000000,r.attempts.back());
    loop();
    TEST_ASSERT_EQUAL(8,samplerHealth.maxLoopGapMs);
    r.latency = 8;
    advance(100); loop(); // delayed partition blocks at 8, then 4 MHz
    TEST_ASSERT_EQUAL(8000000,r.attempts.back());
    advance(100); loop();
    TEST_ASSERT_EQUAL(4000000,r.attempts.back());
    TEST_ASSERT_FALSE(hasSD);
    r.latency = 0;
    for(int i=0; i<29; ++i){ advance(1000); loop(); }
    TEST_ASSERT_EQUAL(4,r.attempts.size());
    for(int i=0; i<12; ++i){ advance(1000); loop(); }
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_EQUAL(4,SdMedia::mhz);
    TEST_ASSERT_EQUAL(0,ESP.restarts);
    Boot::recorded(true);
    for(int i=0; i<60; ++i){ advance(60000); Boot::recorded(true); }
    LogIO::check(LogIO::Read,false);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_EQUAL(4,SdMedia::mhz);
    for(int i=0; i<60; ++i){ advance(60000); Boot::recorded(true); }
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_EQUAL(4,SdMedia::mhz);
    TEST_ASSERT_EQUAL(4000000,SdSlice::speed);
    SdMedia::ioFault = true;
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_FALSE(hasSD);
    for(int i=0; i<10 && !hasSD; ++i) SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_EQUAL(4000000,r.attempts.back());
    Boot::begin(Boot::Software,"warp");
    TEST_ASSERT_EQUAL(2,SdMedia::rateHint);
    Boot::begin(Boot::PowerOn,"warp");
    TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
  });
}

static void test_probe_stepup_to_failed_rate(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.stuck = 1;              // 25 MHz mount fails at boot, 8 MHz succeeds
    r.mount(disk);
    TEST_ASSERT_EQUAL(2,r.attempts.size());
    TEST_ASSERT_EQUAL(8,SdMedia::mhz);
    NewService(SdRecovery::dispatch);
    Boot::recorded(true);
    for(int i=0; i<60; ++i){ advance(60000); Boot::recorded(true); }
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_EQUAL(8,SdMedia::mhz);
    TEST_ASSERT_NOT_EQUAL(25000000,SdSlice::speed);
  });
}

bool scriptedBegin(uint32_t, bool, int);
bool scriptedReady(uint64_t);
bool scriptedBusy(uint64_t);
void scriptedProgramming();
// CHECK_FLASH_PROGRAMMING=0: acceptance is immediate. The next command
// waits for programming (driver timeout or dispatch deadline, whichever first).
namespace Image {
struct Slow : Reader {
  unsigned program = 0;
  uint64_t last = 0;
  size_t seen = 0;
  uint64_t written(){
    bool wrote = fat.trace.size() != seen && fat.trace.back().kind == 'W';
    seen = fat.trace.size();
    return wrote ? last + program : 0;
  }
  bool settle(){ return scriptedReady(written()) && !SdSlice::over(); }
  unsigned polls = 0;
  bool isBusy() override { ++polls; return scriptedBusy(written()); }
  Slow(){
    TEST_ASSERT_TRUE(scriptedBegin(25000000,false,3));
    fat.gate = [](bool write){
      auto& r = *static_cast<Slow*>(hostCard);
      if(!r.settle()) return false;
      hostMicros += 500; // 0.5 ms per sector, including the directory walk
      if(r.fat.trace.size() % 2) ++hostMillis;
      bool ok = write ? r.sectorGuard(true) : SdMedia::readable(&r);
      r.last = hostMillis;
      return ok;
    };
  }
  bool readCID(uint32_t* cid) override { return settle() && Reader::readCID(cid); }
};
// Occupy every remaining slot of /iotawatt's one 32 KiB cluster.
static void fillDirectory(){
  unsigned used = 0;
  SdMedia::Fat dir, e;
  TEST_ASSERT_TRUE(dir.open("/iotawatt",O_RDONLY));
  while(e.openNext(&dir)){ used = dir.curPosition()/32; TEST_ASSERT_TRUE(e.close()); }
  TEST_ASSERT_TRUE(dir.close());
  for(;used < 1024;++used){
    char path[32];
    snprintf(path,sizeof path,"/iotawatt/F%07u.DAT",used);
    TEST_ASSERT_TRUE(e.open(path,O_RDWR|O_CREAT|O_EXCL) && e.close());
  }
}

static void slowProbe(unsigned ms, unsigned legacy = 0){
  Disk disk;
  static Slow r;
  seed(r,disk,1000);
  step(epoch);
  static IotaInputChannel power(0);
  static IotaInputChannel* channels[] = {&power};
  integrations = new ScriptSet;
  power.active(true); power._type = channelTypePower;
  maxInputs = 1; inputChannel = channels;
  NewService(dataLog,T_datalog); NewService(historyLog,T_history); NewService(SdRecovery::dispatch);
  for(int i=0;i<900;++i){ advance(100); loop(); }
  TEST_ASSERT_TRUE(SdMedia::canWrite());
  for(unsigned i=0;i<legacy;++i){
    char path[32];
    snprintf(path,sizeof path,"/iotawatt/IW%06X.TMP",i);
    SdMedia::Fat f;
    TEST_ASSERT_TRUE(f.open(path,O_RDWR|O_CREAT|O_EXCL) && f.close());
  }
  r.program = ms;
  r.fat.failWriteAfter = 0;
  const auto start = hostMillis;
  unsigned recovery = 0, peak = 0;
  for(unsigned i=0;i<(legacy ? 10000 : 3600) && !ESP.restarts;++i){
    advance(100);
    auto then = hostMillis;
    bool blocked = SdMedia::blocked;
    loop();
    if(blocked) peak = std::max(peak,unsigned(hostMillis-then));
    if(!recovery && SdMedia::remounts) recovery = (hostMillis-start)/1000;
    if(i%100==99) Boot::supervise();
  }
  if(ms > 600){
    printf("STALL %u: %u remounts after %us\n",ms,SdMedia::remounts,unsigned((hostMillis-start)/1000));
    TEST_ASSERT_EQUAL(1,ESP.restarts);
    TEST_ASSERT_EQUAL(Boot::DataStall,Boot::ledger.intent);
    return;
  }
  advance(ms);
  unsigned strays = 0;
  {
    SdMedia::Fat dir, e;
    char name[40];
    TEST_ASSERT_TRUE(dir.open("/iotawatt",O_RDONLY));
    while(e.openNext(&dir)){
      if(e.getName(name,sizeof name) && !strncmp(name,"IW",2) && strstr(name,".TMP")) ++strays;
      TEST_ASSERT_TRUE(e.close());
    }
    TEST_ASSERT_FALSE(dir.getError());
    TEST_ASSERT_TRUE(dir.close());
  }
  printf("PROBE %ums legacy=%u remounts=%u after=%us resets=%d strays=%u peak=%u\n",
         ms,legacy,SdMedia::remounts,recovery,ESP.restarts,strays,peak);
  TEST_ASSERT_EQUAL(1,SdMedia::remounts);
  TEST_ASSERT_TRUE(recovery >= 30 && recovery < 60);
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  TEST_ASSERT_EQUAL(0,strays);
  TEST_ASSERT_LESS_OR_EQUAL(65,peak);
  TEST_ASSERT_TRUE(SdMedia::canWrite());
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  SdMedia::quiesce();
  Reader reboot;
  reboot.mount(disk);
  IotaLog check;
  TEST_ASSERT_EQUAL(0,check.begin(IOTA_CURRENT_LOG_PATH));
  IotaLogRecord row;
  for(int j=0;j<=check.lastSerial();++j){
    TEST_ASSERT_EQUAL(0,check.readSerial(&row,j));
    TEST_ASSERT_EQUAL(epoch+5*j,row.UNIXtime);
  }
  printf("TOTAL %u: elapsed=%.3f wh=%.3f key=%u now=%u\n",ms,3600*row.logHours,row.accum1[0],row.UNIXtime-epoch,UTCtime()-epoch);
  TEST_ASSERT_DOUBLE_WITHIN(0.3,1000 + 3600*row.logHours,row.accum1[0]);
  TEST_ASSERT_DOUBLE_WITHIN(0.3,row.UNIXtime-epoch,3600*row.logHours);
  TEST_ASSERT_INT_WITHIN(10,UTCtime(),row.UNIXtime);
}
}
static void test_slow_probe(){
  static unsigned ms;
  for(unsigned delay : {60,100,250,500,600,700,2500}){
    ms = delay;
    Warp::isolated([]{ Image::slowProbe(ms); });
  }
}
static void test_legacy_probes(){ Warp::isolated([]{ Image::slowProbe(0,719); }); }
static void test_programming_timeout(){ Warp::isolated(scriptedProgramming); }

// O_CREAT in a full directory links a cluster, then zeroes it. The budget
// can end in between. Refuse before the first FAT update, as inconclusive.
static void test_probe_full_directory(){
  static unsigned ms;
  for(unsigned delay : {0,60}){
    ms = delay;
    Warp::isolated([]{
      using namespace Image;
      Disk a;
      static Slow r;
      seed(r,a,1000);
      fillDirectory();
      step(epoch);
      integrations = new ScriptSet;
      NewService(dataLog,T_datalog);
      SdMedia::rejected();
      NewService(SdRecovery::dispatch);
      r.program = ms;
      // Both FATs, the root, /iotawatt and the clusters it could grow into.
      const auto before = a.bytes();
      const size_t fat = geometry.reserved*512, size = geometry.fatSectors*512;
      TEST_ASSERT_EQUAL_MEMORY(&before[fat],&before[fat+size],size);
      r.fat.trace.clear();
      r.seen = 0;
      TEST_ASSERT_FALSE(SdMedia::probeWrite());
      TEST_ASSERT_TRUE(before == a.bytes());
      Boot::progress.logExpected = true;
      Boot::progress.watch(monotonicMillis());
      const auto start = hostMillis;
      for(int i=0;i<6000 && !ESP.restarts;++i){ advance(100); loop(); if(i%100==99) Boot::supervise(); }
      TEST_ASSERT_TRUE(SdMedia::probeStalled && SdMedia::servingReadOnly());
      TEST_ASSERT_TRUE(before == a.bytes());
      for(auto op : r.fat.trace) TEST_ASSERT_EQUAL('R',op.kind);
      TEST_ASSERT_EQUAL(1,ESP.restarts);
      TEST_ASSERT_EQUAL(Boot::DataStall,Boot::ledger.intent);
      TEST_ASSERT_LESS_THAN(420000,hostMillis - start);
    });
  }
}

// The logger's last sector can still be programming when the sweep runs,
// or be half full in the cache until the sweep's first read evicts it.
static void test_cleanup_busy_card(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Slow r;
    seed(r,a,1000);
    for(int i=0;i<3;++i){
      char path[32];
      snprintf(path,sizeof path,"/iotawatt/IW%06X.TMP",i);
      SdMedia::Fat f;
      TEST_ASSERT_TRUE(f.open(path,O_RDWR|O_CREAT|O_EXCL) && f.close());
    }
    SdMedia::Fat busy;
    TEST_ASSERT_TRUE(busy.open("/busy.dat",O_RDWR|O_CREAT|O_EXCL));
    uint8_t data[512]{};
    TEST_ASSERT_EQUAL(512,busy.write(data,sizeof data)); // allocate first
    TEST_ASSERT_TRUE(busy.sync() && busy.seekSet(0) && SdMedia::check(&r));
    r.program = 20000;
    TEST_ASSERT_EQUAL(512,busy.write(data,sizeof data));
    const auto failures = SdMedia::cidFailures;
    for(int i=0;i<18;++i){
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_TRUE(SdMedia::cleanupPending);
      advance(1000);
    }
    TEST_ASSERT_TRUE(r.polls >= 5 && r.polls <= 7); // neither every visit nor never
    r.program = 250;
    advance(5000);
    for(int i=0;i<30;++i){
      if(i%5 == 0) TEST_ASSERT_EQUAL(256,busy.write(data,256));
      advance(1000);
      const auto start = hostMillis;
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_LESS_OR_EQUAL(17,hostMillis - start);
    }
    TEST_ASSERT_FALSE(SdMedia::cleanupPending);
    TEST_ASSERT_EQUAL(failures,SdMedia::cidFailures); // the card always answered
    advance(1000);
    for(int i=0;i<3;++i){
      char path[32];
      snprintf(path,sizeof path,"/iotawatt/IW%06X.TMP",i);
      TEST_ASSERT_FALSE(SdMedia::exists(path));
    }
  });
}

// Padding is optional: a dozen chained programming waits are not. A card
// that keeps up still gets all of it.
static void test_padding_limit(){
  static unsigned ms;
  for(unsigned delay : {0,250}){
    ms = delay;
    Warp::isolated([]{
      using namespace Image;
      Disk a;
      static Slow r;
      seed(r,a,1000);
      auto extent = []{
        SdMedia::Fat f;
        TEST_ASSERT_TRUE(f.open(IOTA_CURRENT_LOG_PATH,O_RDONLY));
        return f.fileSize();
      };
      IotaLog log;
      TEST_ASSERT_EQUAL(0,log.begin(IOTA_CURRENT_LOG_PATH));
      IotaLogRecord row;
      row.UNIXtime = epoch;
      auto write = [&]{ row.UNIXtime += 5; TEST_ASSERT_EQUAL(0,log.write(&row)); };
      const auto size = extent();
      TEST_ASSERT_EQUAL(25*256,size);
      while(uint32_t(log.lastSerial()+1)*256 < size) write();
      TEST_ASSERT_EQUAL(size,extent());
      r.program = ms;
      const auto start = hostMillis;
      write();
      const auto took = hostMillis - start;
      TEST_ASSERT_EQUAL(0,extent() % 512); // half a sector would be written twice
      if(ms) TEST_ASSERT_LESS_THAN(3*ms+65,took);
      else TEST_ASSERT_EQUAL(2*size,extent());
    });
  }
}

static void test_probe_readonly_thrash(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    seed(r,disk,1000);
    integrations = new ScriptSet;
    r.fat.readOnly = true;
    SdMedia::Fat file;
    TEST_ASSERT_TRUE(file.open("/first.tmp",O_RDWR|O_CREAT|O_EXCL));
    TEST_ASSERT_FALSE(file.close());
    r.readFailed = true; // CID responds, but sectors cannot be read
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_FALSE(hasSD || SdMedia::servingReadOnly());
    TEST_ASSERT_EQUAL(SdMedia::Stopped,SdMedia::phase);
  });
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    Reader r;
    // Replay both DataStall resets via the real persisted ledger. Start
    // this hour at the restart cap, not in a mock post-restart loop.
    for(int i=0; i<2; ++i){
      Boot::progress.watch(monotonicMillis());
      advance(300000); Boot::supervise();
      start(); Boot::begin(Boot::Software,"warp");
    }
    TEST_ASSERT_TRUE(Boot::ledger.held(Boot::Ledger::StorageHeld));
    seed(r,a,1000);
    step(epoch);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    ScriptSet scripts;
    integrations = &scripts;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    NewService(dataLog,T_datalog);
    NewService(SdRecovery::dispatch);
    loop();
    IotaLog history(256,60,3652,0);
    TEST_ASSERT_EQUAL(0,history.begin(IOTA_HISTORY_LOG_PATH));
    IotaLogRecord minute;
    minute.UNIXtime = epoch - 60;
    minute.accum1[0] = 940;
    TEST_ASSERT_EQUAL(0,history.write(&minute));
    TEST_ASSERT_EQUAL(0,history.end());
    const auto original = a.bytes();
    r.fat.readOnly = true;   // worn-out card: mounts and reads, never writes
    serverAvailable = true;
    unsigned unavailable = 0;
    size_t mounts = r.attempts.size();
    for(int i=0;i<3600;++i){
      advance(1000); loop(); if(i%10==9) Boot::supervise();
      if(!hasSD) ++unavailable;
      if(i == 10){
        TEST_ASSERT_TRUE(Boot::progress.logPending);
        TEST_ASSERT_TRUE(SdMedia::open(IOTA_HISTORY_LOG_PATH));
      }
      if(i % 60 == 59){
        minute.UNIXtime = epoch-60;
        TEST_ASSERT_EQUAL(0,logReadKey(&minute));
        TEST_ASSERT_EQUAL_DOUBLE(940,minute.accum1[0]);
      }
    }
    TEST_ASSERT_EQUAL(2,ESP.restarts);
    TEST_ASSERT_EQUAL(mounts,r.attempts.size());
    TEST_ASSERT_EQUAL(0,authLoads);
    TEST_ASSERT_EQUAL(0,SdMedia::remounts);
    TEST_ASSERT_TRUE(Boot::ledger.held(Boot::Ledger::StorageHeld));
    TEST_ASSERT_TRUE(hasSD && SdMedia::ready());
    TEST_ASSERT_EQUAL(25,SdMedia::mhz);
    TEST_ASSERT_EQUAL(3600,server.visits);
    TEST_ASSERT_EQUAL(0,unavailable);
    TEST_ASSERT_TRUE(SdMedia::servingReadOnly());
    TEST_ASSERT_TRUE(original == a.bytes());
    TEST_ASSERT_EQUAL(0,History_log.readSerial(&minute,0));
    TEST_ASSERT_EQUAL_DOUBLE(940,minute.accum1[0]);
    TEST_ASSERT_EQUAL(epoch,Current_log.durableKey());
    TEST_ASSERT_TRUE(Boot::progress.logPending);
    auto rejects = std::count_if(r.fat.trace.begin(),r.fat.trace.end(),[](auto op){ return op.kind == 'X'; });
    TEST_ASSERT_TRUE(rejects > 1 && rejects <= 121);
    r.fat.readOnly = false;
    for(int i=0;i<5000;++i){ advance(10); loop(); }
    TEST_ASSERT_FALSE(Boot::progress.logPending || SdMedia::blocked);
    TEST_ASSERT_EQUAL(1,SdMedia::remounts);
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&minute,1));
    TEST_ASSERT_EQUAL(epoch+5,minute.UNIXtime);
    TEST_ASSERT_EQUAL_DOUBLE(1005,minute.accum1[0]);
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&minute,Current_log.lastSerial()));
    TEST_ASSERT_DOUBLE_WITHIN(0.3,4650,minute.accum1[0]);
    TEST_ASSERT_EQUAL(epoch+3650,minute.UNIXtime);
    TEST_ASSERT_EQUAL(730,Current_log.lastSerial());
    TEST_ASSERT_FALSE(Boot::ledger.held(Boot::Ledger::StorageHeld));
    SdMedia::quiesce();
    Reader reboot;
    reboot.mount(a);
    IotaLog check;
    TEST_ASSERT_EQUAL(0,check.begin(IOTA_CURRENT_LOG_PATH));
    TEST_ASSERT_EQUAL(epoch+3650,check.durableKey());
    for(int j=0;j<=730;++j){
      TEST_ASSERT_EQUAL(0,check.readSerial(&minute,j));
      TEST_ASSERT_EQUAL(epoch+5*j,minute.UNIXtime);
    }
    TEST_ASSERT_DOUBLE_WITHIN(0.3,4650,minute.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(0.3,3650,3600*minute.logHours);
  });
}

// Card accepts the directory probe but rejects log sectors.
static void test_partial_reject(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    seed(r,a,1000);
    step(epoch);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    ScriptSet scripts;
    integrations = &scripts;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    NewService(dataLog,T_datalog);
    NewService(SdRecovery::dispatch);
    loop();
    r.fat.failWriteAfter = 0; // force the first refusal, then permit directory writes
    for(int i=0;i<20;++i){ advance(1000); loop(); }
    TEST_ASSERT_TRUE(SdMedia::servingReadOnly());
    // Root, /iotawatt and its metadata precede the first rejected data sector.
    auto& ops = r.fat.trace;
    auto refused = std::find_if(ops.begin(),ops.end(),[](auto op){ return op.kind == 'X'; });
    TEST_ASSERT_TRUE(refused != ops.end());
    r.fat.rejectFrom = refused->sector;
    // One dispatch/second. Include the first 30 s probe and the reset stages.
    const int expected[] = {27,72,207,702,2517,4332,6147,7962,9777,11592,13407};
    int pubs[std::size(expected)]{};
    for(int i=0;i<4*3600;++i){
      advance(1000); loop(); if(i%10==9) Boot::supervise();
      const unsigned n = SdMedia::remounts;
      if(n && n <= std::size(pubs) && !pubs[n-1]) pubs[n-1] = i;
    }
    TEST_ASSERT_EQUAL(0,ESP.restarts);
    TEST_ASSERT_EQUAL(std::size(expected),SdMedia::remounts);
    TEST_ASSERT_EQUAL(std::size(expected),authLoads);
    for(size_t i=0;i<std::size(pubs);++i) TEST_ASSERT_INT_WITHIN(2,expected[i],pubs[i]);
  });
}

namespace Image {
// A message write can be refused before the logger's first dispatch.
static void blockedBoot(Reader& r, Disk& a){
  seed(r,a,1000);
  step(epoch);
  integrations = new ScriptSet;
  r.fat.failWriteAfter = 0;
  SdMedia::Fat file;
  TEST_ASSERT_TRUE(file.open("/first.tmp",O_RDWR|O_CREAT|O_EXCL));
  TEST_ASSERT_FALSE(file.close());
  SdRecovery::dispatch(nullptr);
  TEST_ASSERT_TRUE(SdMedia::servingReadOnly());
  r.fat.trace.clear();
}

static void swappedProbe(bool duringWrite, bool between = false){
  Disk a,b;
  static Reader r;
  seed(r,b,2000);
  blockedBoot(r,a);
  if(between){
    advance(30000); SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(SdMedia::exists("/iotawatt/IWPROBE.TMP"));
    TEST_ASSERT_FALSE(SdMedia::probing || SdMedia::canWrite());
    advance(1000);
    r.fat.trace.clear();
  }
  static const auto beforeA = a.bytes(), beforeB = b.bytes();
  // readChecked is still true from this visit: a read grant isn't a write grant.
  if(duringWrite) r.swapOnWrite = b.fd;
  else r.fat.image = b.fd;
  TEST_ASSERT_FALSE(SdMedia::probeWrite());
  TEST_ASSERT_EQUAL(SdMedia::Changed,SdMedia::recoveryCause);
  TEST_ASSERT_EQUAL(b.fd,r.fat.image);
  for(auto op : r.fat.trace) TEST_ASSERT_NOT_EQUAL('W',op.kind);
  if(!duringWrite) TEST_ASSERT_TRUE(r.fat.trace.empty()); // reject before even walking FAT
  TEST_ASSERT_TRUE(beforeA == a.bytes() && beforeB == b.bytes());
}
}

static void test_probe_card_swap(){
  Warp::isolated([]{ Image::swappedProbe(false); });
  Warp::isolated([]{ Image::swappedProbe(true); });
  Warp::isolated([]{ Image::swappedProbe(false,true); });
  Warp::isolated([]{ Image::swappedProbe(true,true); });
}

static void test_probe_ignored_write(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    blockedBoot(r,a);
    static const auto before = a.bytes();
    r.fat.ignoreWrites = true;
    unsigned removes = r.removes;
    TEST_ASSERT_FALSE(SdMedia::probeWrite());
    TEST_ASSERT_FALSE(SdMedia::probeWrite());
    TEST_ASSERT_EQUAL(removes,r.removes); // no unlink without a verified entry
    TEST_ASSERT_TRUE(std::any_of(r.fat.trace.begin(),r.fat.trace.end(),[](auto op){ return op.kind == 'W'; }));
    TEST_ASSERT_TRUE(before == a.bytes() && SdMedia::servingReadOnly());
    r.fat.ignoreWrites = false;
    TEST_ASSERT_FALSE(SdMedia::probeWrite()); // create lands
    r.fat.ignoreWrites = true;
    TEST_ASSERT_FALSE(SdMedia::probeWrite()); // ignored delete
    TEST_ASSERT_FALSE(SdMedia::probeWrite()); // still present
    TEST_ASSERT_FALSE(SdMedia::probeWrite()); // exclusive create fails
    TEST_ASSERT_FALSE(SdMedia::probeWrite()); // ignored orphan cleanup
    TEST_ASSERT_TRUE(SdMedia::servingReadOnly());
    r.fat.ignoreWrites = false;
    for(int i=0;i<4;++i) TEST_ASSERT_FALSE(SdMedia::probeWrite()); // clear, then prove a new create
    TEST_ASSERT_TRUE(SdMedia::probeWrite());
    for(auto op : r.fat.trace) if(op.kind == 'W'){
      // Both create and unlink belong to /iotawatt, never the UI root.
      TEST_ASSERT_GREATER_OR_EQUAL(geometry.reserved+2*geometry.fatSectors+geometry.sectorsPerCluster,op.sector);
    }
  });
}

static void test_probe_power_cut(){
  static int cut;
  for(cut=0;cut<=3;++cut) Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    blockedBoot(r,a);
    for(int step=0;step<cut;++step){
      advance(step ? 1000 : 30000);
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_FALSE(SdMedia::probing);
    }
    // Reset after refusal, create, unlink or confirmation. Only the
    // directory on disk survives, never a grant to finish the old probe.
    SdMedia::quiesce();
    start(); Boot::begin(Boot::PowerOn,"warp");
    Reader reboot;
    reboot.mount(a);
    TEST_ASSERT_EQUAL(cut == 1,SdMedia::exists("/iotawatt/IWPROBE.TMP"));
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_FALSE(SdMedia::exists("/iotawatt/IWPROBE.TMP"));
    TEST_ASSERT_TRUE(SdMedia::canWrite());
    SdMedia::rejected();
    TEST_ASSERT_FALSE(SdMedia::probeWrite());
    TEST_ASSERT_TRUE(SdMedia::exists("/iotawatt/IWPROBE.TMP"));
  });
}

static void test_probe_cleanup(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    seed(r,a,1000);
    for(auto name : {"/iotawatt/IWPROBE.TMP", "/iotawatt/IW0123AB.TMP", "/iotawatt/IW000002.TMP",
                     "/iotawatt/IW123456.TMP", "/iotawatt/IW12345Z.TMP", "/IW000001.TMP"}){
      auto f = SdMedia::open(name,FILE_WRITE);
      TEST_ASSERT_TRUE(f);
      if(!strcmp(name,"/iotawatt/IW123456.TMP") || !strcmp(name,"/iotawatt/IWPROBE.TMP"))
        TEST_ASSERT_EQUAL(1,f.write((const uint8_t*)"x",1));
      TEST_ASSERT_TRUE(f.close());
    }
    TEST_ASSERT_TRUE(SdMedia::mkdir("/iotawatt/IW123ABC.TMP"));
    r.mount(a);
    r.latency = 16; // one read exhausts this mount's shared sweep budget
    SdRecovery::dispatch(nullptr);
    r.latency = 0;
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(SdMedia::exists("/iotawatt/IW0123AB.TMP"));
    r.mount(a);
    for(int i=0;i<3;++i) SdRecovery::dispatch(nullptr);
    SdMedia::rejected();
    const auto keep = a.bytes();
    for(int i=0;i<4;++i) TEST_ASSERT_FALSE(SdMedia::probeWrite());
    TEST_ASSERT_TRUE(keep == a.bytes() && SdMedia::exists("/iotawatt/IWPROBE.TMP"));
    TEST_ASSERT_FALSE(SdMedia::exists("/iotawatt/IW0123AB.TMP"));
    TEST_ASSERT_FALSE(SdMedia::exists("/iotawatt/IW000002.TMP"));
    for(auto name : {"/iotawatt/IW123456.TMP", "/iotawatt/IW12345Z.TMP",
                     "/iotawatt/IW123ABC.TMP", "/IW000001.TMP"}) TEST_ASSERT_TRUE(SdMedia::exists(name));
  });
}

static void test_probe_rolling_limit(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    blockedBoot(r,a);
    // Prior successful resets can exhaust the hourly slots even after
    // durable progress has reset the exponential cooldown.
    SdRecovery::available[SdRecovery::slot] = monotonicMillis() + 35000;
    advance(30000);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD && SdMedia::servingReadOnly());
    for(auto op : r.fat.trace) TEST_ASSERT_NOT_EQUAL('W',op.kind);
    advance(5000);
    SdRecovery::dispatch(nullptr);
    for(int i=0;i<2;++i){ advance(1000); SdRecovery::dispatch(nullptr); }
    TEST_ASSERT_FALSE(hasSD);
    TEST_ASSERT_EQUAL(SdMedia::Requested,SdMedia::recoveryCause);
  });
}

static void test_blocked_baseline(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    static Reader r;
    blockedBoot(r,a);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    sampling = true;
    power.dataBucket.timeThen = millis();
    power.setPower(3600,3600);
    advance(3000);
    serviceBlock logger{};
    dataLog(&logger);
    auto cursor = StatCursor::at(0);
    advance(2000);
    SdMedia::quiesce();
    for(int i=0;i<10 && !hasSD;++i) SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    dataLog(&logger);
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    IotaLogRecord row;
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,1));
    TEST_ASSERT_EQUAL(epoch+5,row.UNIXtime);
    TEST_ASSERT_DOUBLE_WITHIN(0.01,2,3600*row.logHours);
    TEST_ASSERT_DOUBLE_WITHIN(0.01,1002,row.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(0.01,2,row.accum2[0]);
    TEST_ASSERT_DOUBLE_WITHIN(0.01,-3,cursor.first);
    TEST_ASSERT_DOUBLE_WITHIN(0.01,-3,cursor.second);
  });
}

// Reject the second half of a sector whose first half was acknowledged
// from cache. Unlike the hour test, start with both restart credits intact.
static void test_cached_pair(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    seed(r,disk,1000);
    step(epoch);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    integrations = new ScriptSet;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    NewService(dataLog,T_datalog);
    NewService(SdRecovery::dispatch);
    loop();
    for(int i=0;i<100;++i){ advance(100); loop(); }
    TEST_ASSERT_EQUAL(epoch+10,Current_log.lastKey());
    r.fat.readOnly = true;
    // Two DataStall windows: an explicit refusal must never use a restart.
    for(int i=0;i<7200;++i){ advance(100); loop(); if(i%10==9) Boot::supervise(); }
    TEST_ASSERT_EQUAL(0,ESP.restarts);
    TEST_ASSERT_FALSE(SdMedia::probeStalled);
    TEST_ASSERT_EQUAL(epoch+5,Current_log.durableKey());
    TEST_ASSERT_TRUE(Boot::progress.logPending && SdMedia::servingReadOnly());
    r.fat.readOnly = false;
    for(int i=0;i<500;++i){ advance(100); loop(); }
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    for(int j : {2,3,156}){
      IotaLogRecord rec;
      TEST_ASSERT_EQUAL(0,Current_log.readSerial(&rec,j));
      TEST_ASSERT_EQUAL(epoch+5*j,rec.UNIXtime);
      TEST_ASSERT_DOUBLE_WITHIN(0.2,1000+5*j,rec.accum1[0]);
    }
  });
}

static void test_first_snapshot(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    Reader r;
    r.mount(a);
    step(epoch);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    integrations = new ScriptSet;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    NewService(dataLog,T_datalog);
    loop();
    TEST_ASSERT_EQUAL(0,Current_log.fileSize());
    r.fat.readOnly = true;
    at(5000);
    TEST_ASSERT_TRUE(Boot::progress.logPending);
    SdMedia::quiesce();
    advance(7000); // another full interval plus a partial one in the bucket
    r.fat.readOnly = false;
    NewService(SdRecovery::dispatch);
    for(int i=0; i<40; ++i){ advance(100); loop(); }
    TEST_ASSERT_TRUE(hasSD && !Boot::progress.logPending);
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    IotaLogRecord data;
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&data,0));
    TEST_ASSERT_EQUAL(epoch+5,data.UNIXtime);
    TEST_ASSERT_EQUAL_DOUBLE(5,data.accum1[0]);
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&data,2));
    TEST_ASSERT_EQUAL(epoch+15,data.UNIXtime);
    TEST_ASSERT_DOUBLE_WITHIN(0.2,15,data.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(0.2,15,3600*data.logHours);
  });
}
static void test_landed_snapshot(){
  Warp::isolated([]{
    using namespace Image;
    Disk a;
    Reader r;
    seed(r,a,1000);
    step(epoch);
    IotaInputChannel power(0);
    IotaInputChannel* channels[] = {&power};
    integrations = new ScriptSet;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    NewService(dataLog,T_datalog);
    loop();
    for(int i=5; i<60; i+=5) at(i*1000);
    r.loseAck = true; // sync the actual image, then lose the result
    at(60000);
    TEST_ASSERT_FALSE(r.loseAck);
    TEST_ASSERT_TRUE(Boot::progress.logPending);
    SdMedia::quiesce();
    NewService(SdRecovery::dispatch);
    for(int i=0; i<160; ++i){ advance(100); loop(); }
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_FALSE(Boot::progress.logPending);
    IotaLogRecord tail;
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&tail,15));
    TEST_ASSERT_EQUAL(epoch+75,tail.UNIXtime);
    TEST_ASSERT_DOUBLE_WITHIN(0.2,1075,tail.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(0.2,75,3600*tail.logHours);
  });
}
namespace Image {
static void checkServices(){
  int current = 0, history = 0;
  for(auto head : {serviceQueue, waitingForUTC}) for(auto s=head; s; s=s->next){
    current += s->taskID == T_datalog;
    history += s->taskID == T_history;
  }
  TEST_ASSERT_EQUAL(1,current);
  TEST_ASSERT_EQUAL(1,history); // just published, before catch-up hands off to dataLog
}

static void wired(bool swap){
  Disk a,b;
  Reader r;
  const char* integration = IOTA_INTEGRATIONS_DIR "Net.log";
  if(swap){
    seed(r,b,120);
    TEST_ASSERT_TRUE(SdMedia::mkdir(IOTA_INTEGRATIONS_DIR));
    for(auto path : {integration, EMONCMS_POSITION_FILE}){
      auto f = SdMedia::open(path,FILE_WRITE);
      TEST_ASSERT_EQUAL(4,f.write((const uint8_t*)"keep",4));
      TEST_ASSERT_TRUE(f.close());
    }
  }
  seed(r,a,1000);
  step(epoch);
  IotaInputChannel power(0);
  IotaInputChannel* channels[] = {&power};
  power.active(true); power._type = channelTypePower;
  maxInputs = 1; inputChannel = channels;
  JsonDocument json;
  TEST_ASSERT_FALSE(deserializeJson(json,R"([{"name":"Net","units":"Wh","script":"@0"}])"));
  integrations = new ScriptSet(json.as<JsonArray>());
  auto instance = new integrator;
  integrations->first()->setParm(instance);
  TEST_ASSERT_TRUE(instance->config(integrations->first()));
  NewService(dataLog,T_datalog);
  NewService(historyLog,T_history);
  NewService(SdRecovery::dispatch);
  auto work = []{ for(int i=0; i<700; ++i){ advance(100); loop(); } };
  work();
  TEST_ASSERT_TRUE(synchronized);
  TEST_ASSERT_EQUAL(epoch+60,History_log.lastKey());
  TEST_ASSERT_TRUE(instance->get_log() && instance->get_log()->isOpen());
  TEST_ASSERT_EQUAL(Current_log.lastKey(),instance->get_log()->lastKey());
  if(swap){
    struct Recent : Emoncms_uploader {
      void accepted(){
        TEST_ASSERT_TRUE(_encrypt && _url);
        _state = write_s; // past the resume query, with an unsaved encrypted batch
        _lastSaved = epoch; _lastSent = epoch + 70;
      }
      void checkpoint() override {
        Emoncms_uploader::checkpoint();
        if(_lastSent) TEST_ASSERT_EQUAL(epoch,_lastSaved); // never acknowledge a private save
      }
    };
    auto recent = new Recent;
    emoncms = recent;
    TEST_ASSERT_TRUE(emoncms->config(R"({"url":"http://example.invalid","revision":1,"node":"n","userid":"1",
      "apikey":"0123456789abcdef0123456789abcdef","postInterval":10,"outputs":[{"name":"1","script":"@0"}]})"));
    recent->accepted();
  }
  for(int round=0; round<(swap ? 1 : 3); ++round){
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    auto before = (swap ? b : a).bytes();
    if(swap){ r.fat.image = b.fd; TEST_ASSERT_FALSE(SdMedia::check(&r)); }
    else SdMedia::quiesce();
    for(int i=0; i<50 && !hasSD; ++i){ advance(100); loop(); }
    TEST_ASSERT_TRUE(hasSD);
    checkServices();
    TEST_ASSERT_TRUE(before == (swap ? b : a).bytes());
    TEST_ASSERT_EQUAL(0,LogIO::errors[LogIO::Close]);
    if(!swap) TEST_ASSERT_NULL(instance->get_log());
    work();
    if(swap){
      TEST_ASSERT_NULL(emoncms);
      TEST_ASSERT_NULL(integrations->first());
      for(auto path : {integration, EMONCMS_POSITION_FILE}){
        auto f = SdMedia::open(path);
        TEST_ASSERT_EQUAL_STRING("keep",f.readString().c_str());
      }
      return;
    }
    TEST_ASSERT_TRUE(synchronized && History_log.isOpen());
    TEST_ASSERT_EQUAL(Current_log.lastKey(),instance->get_log()->lastKey());
    TEST_ASSERT_EQUAL(UTCtime()/60*60,History_log.lastKey());
    for(int i=0; i<=History_log.lastSerial(); ++i){
      IotaLogRecord minute;
      TEST_ASSERT_EQUAL(0,History_log.readSerial(&minute,i));
      TEST_ASSERT_EQUAL(epoch+60*i,minute.UNIXtime);
      TEST_ASSERT_DOUBLE_WITHIN(0.3,1000+60*i,minute.accum1[0]);
    }
  }
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  auto tail = Current_log.lastKey();
  SdMedia::quiesce();
  Reader reboot;
  reboot.mount(a);
  IotaLog sums(32,5,366,32);
  TEST_ASSERT_EQUAL(0,sums.begin(integration));
  IotaLogRecord last;
  TEST_ASSERT_EQUAL(0,sums.readSerial(&last,sums.lastSerial()));
  TEST_ASSERT_EQUAL(tail,last.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(0.3,tail-epoch,last.Export); // sumNet at byte 24
}
}
static void test_wired_remounts(){
  Warp::isolated([]{ Image::wired(false); });
  Warp::isolated([]{ Image::wired(true); });
}
static void test_io_threshold(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    integrations = new ScriptSet;
    LogReadRetry retry;
    for(int i=0; i<6; ++i){
      LogIO::check(LogIO::Read,false);
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_TRUE(hasSD);
      advance(1000 * retry.delaySeconds(epoch));
    }
    for(int i=1; i<=3; ++i){
      LogIO::check(LogIO::Sync,false);
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_EQUAL(i<3,hasSD);
      advance(5000);
    }
    for(int i=0; i<10 && !hasSD; ++i) SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_EQUAL(25,SdMedia::mhz);
    TEST_ASSERT_EQUAL(1,SdMedia::remounts);
    TEST_ASSERT_FALSE(SdMedia::quiet);
    TEST_ASSERT_TRUE(hostLog.back().find("I/O errors, same card at 25 MHz") != std::string::npos);
  });
}
// Use the real Reset dispatch, including its clock and budget, rather
// than wrapping the scripted driver in a duplicate deadline here.
int scriptedPolls();
static void test_reset_transport(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    auto mountedCard = SDFS.onBegin;
    SDFS.onBegin = [](SDFSConfig config){ return scriptedBegin(config.hz,true,3); };
    SdMedia::quiesce();
    SdRecovery::dispatch(nullptr);
    hostMicros = 0xfffff000;
    uint32_t start = micros();
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_UINT32_WITHIN(500,8000,micros()-start);
    TEST_ASSERT_TRUE(SdSlice::expired && !SdSlice::polling);
    TEST_ASSERT_EQUAL(SdMedia::Backoff,SdMedia::stage); // no answer to CMD0
    TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
    SDFS.onBegin = mountedCard;
    integrations = new ScriptSet;
    advance(30000);
    for(int i=0; i<10 && !hasSD; ++i) SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_EQUAL(25000000,r.attempts.back());
  });
  Warp::isolated([]{
    using namespace Image;
    SDFS.onBegin = [](SDFSConfig config){ return scriptedBegin(config.hz,false,99); };
    SdMedia::quiesce();
    SdRecovery::dispatch(nullptr);
    SdRecovery::dispatch(nullptr);
    at(1999);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_EQUAL(2,scriptedPolls());
    TEST_ASSERT_TRUE(SdSlice::polling);
    advance(1);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_FALSE(SdSlice::polling);
    TEST_ASSERT_EQUAL(2,scriptedPolls());
    TEST_ASSERT_EQUAL(0,SdMedia::rateHint); // ACMD41 never reached the data clock
    TEST_ASSERT_EQUAL(SdMedia::Backoff,SdMedia::stage);
  });
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    SDFS.onBegin = [](SDFSConfig config){ return scriptedBegin(config.hz,false,3); };
    SdMedia::quiesce();
    SdRecovery::dispatch(nullptr);
    for(int i=1; i<=3; ++i){
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_EQUAL(i,scriptedPolls());
      TEST_ASSERT_EQUAL(i<3,SdSlice::polling);
      advance(2);
    }
    TEST_ASSERT_EQUAL(SdMedia::Selector,SdMedia::stage);
    TEST_ASSERT_TRUE(SdSlice::dataClock);
  });
}
static void test_private_expiry(){
  Warp::isolated([]{
    using namespace Image;
    Disk a,b;
    Reader r;
    r.mount(a);
    integrations = new ScriptSet;
    r.fat.image = b.fd;
    auto before = b.bytes();
    TEST_ASSERT_FALSE(SdMedia::check(&r));
    for(auto expire : {SdMedia::Credentials,SdMedia::Configure,SdMedia::Publish}){
      for(int i=0; i<10 && SdMedia::stage != expire; ++i) SdRecovery::dispatch(nullptr);
      TEST_ASSERT_EQUAL(expire,SdMedia::stage);
      authCost = expire == SdMedia::Credentials ? 17 : 0;
      configCost = expire == SdMedia::Configure ? 65 : 0;
      r.cidCost = expire == SdMedia::Publish ? 17 : 0;
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_FALSE(hasSD);
      TEST_ASSERT_EQUAL(SdMedia::Backoff,SdMedia::stage);
      TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
      TEST_ASSERT_TRUE(before == b.bytes());
      authCost = configCost = r.cidCost = 0;
      advance(30000);
    }
  });
}
static void test_intermittent_bus(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    integrations = new ScriptSet;
    auto recover = [&](unsigned expected){
      SdMedia::quiesce(SdMedia::Unresponsive);
      for(int j=0; j<10 && !hasSD; ++j) SdRecovery::dispatch(nullptr);
      TEST_ASSERT_TRUE(hasSD);
      TEST_ASSERT_EQUAL(expected,SdMedia::mhz);
      TEST_ASSERT_EQUAL(expected * 1000000,SdSlice::speed);
      advance(60000);
    };
    recover(25);
    // An unanswered remount and eventual reinsertion are not bus evidence.
    SdMedia::quiesce(SdMedia::Unresponsive);
    r.absent = true;
    SdRecovery::dispatch(nullptr);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_EQUAL(SdMedia::Backoff,SdMedia::stage);
    r.absent = false;
    advance(30000);
    for(int j=0; j<10 && !hasSD; ++j) SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    recover(25);
    recover(25);
    recover(8);
    recover(8);
    TEST_ASSERT_EQUAL(8000000,r.attempts.back());
    TEST_ASSERT_EQUAL(6,SdMedia::remounts);
    Boot::begin(Boot::Software,"warp");
    TEST_ASSERT_EQUAL(1,SdMedia::rateHint);
    advance(3600000); // hourly slots and the last timeout have expired
    recover(8);
    recover(8);
    recover(4);
    recover(4);
    recover(4);
    recover(4); // the slowest rate: a full streak changes nothing
  });
}

// A step needs three timeouts within 15 minutes, all from the same cause.
static void test_rate_needs_a_streak(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    integrations = new ScriptSet;
    auto recover = [&](SdMedia::StopReason cause, uint32_t wait){
      SdMedia::quiesce(cause);
      for(int j=0; j<10 && !hasSD; ++j) SdRecovery::dispatch(nullptr);
      TEST_ASSERT_TRUE(hasSD);
      TEST_ASSERT_EQUAL(25,SdMedia::mhz);
      advance(wait);
    };
    for(int i=0; i<4; ++i) recover(SdMedia::Unresponsive,480000);
    advance(3600000);
    recover(SdMedia::Unresponsive,60000);
    recover(SdMedia::Unresponsive,60000);
    recover(SdMedia::IOErrors,60000);
    recover(SdMedia::Unresponsive,60000);
    recover(SdMedia::Unresponsive,60000);
    TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
  });
}

static void test_rolling_remount_limit(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    Reader r;
    r.mount(disk);
    integrations = new ScriptSet;
    for(int i=0; i<6; ++i){
      // A confirmed durable write clears exponential backoff but must
      // not buy another slot in the rolling window.
      if(i == 2) advance(30000); // after durable progress the next cooldown is 30 s, not 120
      else Boot::recorded(true);
      SdMedia::ioFault = true;
      SdRecovery::dispatch(nullptr);
      TEST_ASSERT_FALSE(hasSD);
      for(int j=0; j<10 && !hasSD; ++j) SdRecovery::dispatch(nullptr);
      TEST_ASSERT_TRUE(hasSD);
      advance(1000);
    }
    Boot::recorded(true);
    SdMedia::ioFault = true;
    advance(3600000 - monotonicMillis() - 1);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_TRUE(hasSD);
    TEST_ASSERT_EQUAL(6,authLoads);
    advance(1);
    SdRecovery::dispatch(nullptr);
    TEST_ASSERT_FALSE(hasSD);
  });
}

// #169: one unreadable sector stopped a log for good. Drive IotaLog over the
// real SdFat and compare every record on the card with what was written there.
namespace BadSector {
using namespace Image;
static const struct Shape { const char* path; uint32_t size, interval; int pre; uint32_t fill; } shapes[] = {
  {IOTA_CURRENT_LOG_PATH,256,5,24,1001},  // rings of 720, or 1440 for History
  {IOTA_CURRENT_LOG_PATH,256,5,24,1000},
  {IOTA_CURRENT_LOG_PATH,256,5,24,501},   // still growing: exactly one row in the last sector
  {IOTA_CURRENT_LOG_PATH,256,5,24,500},
  {IOTA_HISTORY_LOG_PATH,256,60,0,2000},
  {IOTA_HISTORY_LOG_PATH,256,60,0,701},
  {"/iotawatt/Net.log",32,5,32,1008},
  {"/iotawatt/Net.log",32,5,32,500}};
struct Bench {
  Disk disk;
  Reader& r;
  const Shape& s;
  std::unique_ptr<IotaLog> log;
  uint32_t slots = 0, at = 0, ring = 0;            // at: first sector of the file
  std::map<int32_t,std::array<uint8_t,256>> made;  // every acknowledged record, by serial
  uint32_t key = epoch;
  double wh = 0;
  int older = 0;                                   // which record put() offers as the prior one
  Bench(Reader& r, const Shape& s): r(r), s(s) { r.mount(disk); make(); }
  void make(){ log.reset(new IotaLog(s.size,s.interval,s.interval == 60,s.pre)); }
  bool history() const { return s.interval == 60; }
  int32_t next() const { return log->lastSerial() + 1; }
  // One attempt at the pending record, as the loggers do. Only dataLog has a prior.
  int put(){
    IotaLogRecord m, last;
    const bool landed = !log->closed() && log->lastKey() == key; // the owner sees it when it opens the log
    m.UNIXtime = key; m.logHours = wh/3600; m.accum1[0] = wh;
    if(s.size == 256) for(int i=1;i<15;++i){ m.accum1[i] = wh*i; m.accum2[i] = -wh*i; }
    const int32_t before = log->lastSerial();
    auto it = made.find(before - older);
    const bool prior = it != made.end() && s.size == 256 && !history();
    if(prior){
      memcpy((void*)&last,it->second.data(),256);
      last.UNIXtime += 600; // dataLog relabels its copy after a gap
    }
    const int rc = landed ? (m.serial = log->lastSerial(), 0) : log->write(&m,prior ? &last : nullptr);
    if(rc) return rc;
    TEST_ASSERT_EQUAL(landed ? before : before + 1,m.serial); // never behind records the owner hasn't seen
    std::array<uint8_t,256> b{};
    memcpy(b.data(),&m,s.size);
    made[m.serial] = b;
    key += s.interval; wh += s.interval;
    return 0;
  }
  // The callers' loop: a closed log is opened again, everything else retried.
  bool add(unsigned seconds = 0){
    for(unsigned t=0; ; t+=5){
      if(log->closed()) log->begin(s.path);
      if(!log->closed() && !put()) return true;
      if(t >= seconds) return false;
      advance(5000);
    }
  }
  void fill(uint32_t n){
    TEST_ASSERT_EQUAL(0,log->begin(s.path));
    for(uint32_t i=0;i<n;++i) TEST_ASSERT_TRUE(add());
    locate();
    hostLog.clear();
  }
  void locate(){
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    SdMedia::Fat f;
    TEST_ASSERT_TRUE(f.open(s.path,O_RDONLY));
    slots = f.fileSize()/s.size; at = f.firstSector();
    if(log->isOpen() && log->firstSerial() > 0) ring = log->lastSerial() + 1 - log->firstSerial();
    TEST_ASSERT_TRUE(f.close());
  }
  uint32_t sector(int32_t serial) const { return at + (ring ? serial % ring : serial)*s.size/512; }
  void bad(int32_t serial, uint32_t sectors){ r.fat.badFrom = sector(serial); r.fat.badCount = sectors; r.fat.discardCache(); }
  // The sectors of these records, also across the ring's end.
  void dies(int32_t first, int32_t last){
    back();
    for(int32_t i=first; i<=last; ++i) r.fat.bad.insert(sector(i));
  }
  void flush(){ IotaLog::syncAll(); r.fat.flushed(); }
  void back(){ flush(); r.fat.badCount = 0; r.fat.bad.clear(); r.fat.healed.clear(); r.fat.discardCache(); }
  int reopen(){
    log->detachMedia(false);
    make();
    return log->begin(s.path);
  }
  static unsigned logged(const char* text){
    return std::count_if(hostLog.begin(),hostLog.end(),[&](auto& l){ return l.find(text) != l.npos; });
  }
  // Every acknowledged record in range that isn't in the sectors [from,from+n)
  // is where it was, byte for byte. file: the original, even if set aside.
  void intact(int32_t first, int32_t last, uint32_t from = 0, uint32_t n = 0){
    r.fat.flushed();
    std::vector<uint8_t> all(slots*s.size);
    TEST_ASSERT_EQUAL(all.size(),pread(disk.fd,all.data(),all.size(),off_t(at)*512));
    for(int32_t i=std::max(first,0); i<=last; ++i) if(sector(i) - from >= n)
      TEST_ASSERT_EQUAL_MEMORY_MESSAGE(made.at(i).data(),&all[(ring ? i % ring : i)*s.size],s.size,("serial " + std::to_string(i)).c_str());
  }
};

static const Shape* shape;
static unsigned ahead, count, reads;
enum Card { Heals, Dead, Drops, Refuses };         // what a write does to an unreadable sector
static Card card;
static unsigned silence;                          // after each failed read no command is answered for so long, in ms
static void become(Reader& r, Card c){
  static Reader* card;
  card = &r;
  r.fat.heals = c == Heals; r.fat.drops = c == Drops; r.fat.refuses = c == Refuses;
  if(silence) r.fat.badRead = []{ advance(300); card->silentUntil = monotonicMillis() + silence; };
}

// Unreadable sectors ahead of the writer, in a ring or in padding.
static void crossing(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const auto old = b.made;
  const int32_t next = b.next(), from = next + ahead;
  if(!b.ring && uint32_t(from)*shape->size/512 >= b.slots*shape->size/512) return; // appended unread
  b.bad(from,count);
  if(b.sector(from) == b.sector(next-1)) return; // the newest row's own sector: below
  become(r,card);
  r.fat.badRead = []{ ++reads; };
  unsigned waited = 0;
  auto add = [&]{
    for(unsigned t=0; t<20000; t+=5){
      reads = 0;
      if(b.log->closed()) b.log->begin(shape->path);
      else {
        const int rc = b.put();
        TEST_ASSERT_LESS_OR_EQUAL(6,reads);        // each can take 300 ms
        IotaLogRecord m;
        m.UNIXtime = b.log->lastKey();
        if(!rc && b.ring) TEST_ASSERT_NOT_EQUAL(IotaLog::CORRUPT,b.log->readKey(&m)); // no reason to fill History
        if(!rc){ waited = std::max(waited,t); return true; }
      }
      if(SdMedia::blocked){ r.fat.discardCache(); b.log->detachMedia(false); r.mount(b.disk); } // as recovery does
      advance(5000);
    }
    return false;
  };
  const uint32_t rows = ahead + 2*count*512/shape->size + 40;
  for(uint32_t i=0; i<rows && (b.ring || b.next() < 700); ++i) if(!add()) break;
  const unsigned aside = Bench::logged("damaged log saved");
  TEST_ASSERT_LESS_OR_EQUAL(1,Bench::logged("rewriting"));
  if(card == Heals){
    TEST_ASSERT_EQUAL(0,waited + aside);
    TEST_ASSERT_FALSE(b.log->waiting());           // the next fault gets the full time
    const int32_t last = b.next() - 1;
    if(!b.ring) b.locate();
    b.intact(b.ring ? last + 1 - int32_t(b.ring) + (last + 1) % (512/shape->size ? 512/shape->size : 1) + int32_t(512/shape->size) : 0,last);
    TEST_ASSERT_EQUAL(0,b.reopen());
    TEST_ASSERT_EQUAL(last,b.log->lastSerial());
    return;
  }
  // Nothing before the dead sector was touched, whatever became of the file.
  b.made.insert(old.begin(),old.end());
  for(auto& m : old) b.made[m.first] = m.second;
  const int32_t bound = from*int32_t(shape->size)/512*512/int32_t(shape->size);
  b.intact(b.ring ? bound - int32_t(b.ring) + int32_t((count + 1)*512/shape->size) : 0,next-1,r.fat.badFrom,count);
  if(b.history()){
    TEST_ASSERT_EQUAL(0,aside);                    // it has no substitute
    r.fat.badCount = 0;
    TEST_ASSERT_TRUE(add());                       // and goes on when the card does
  } else {
    TEST_ASSERT_EQUAL(1,aside);
    TEST_ASSERT_LESS_OR_EQUAL(230,waited);
    TEST_ASSERT_TRUE(b.next() > 0 && b.next() < int32_t(rows + 1));
  }
}
}
static void test_bad_sector_ahead(){
  using namespace BadSector;
  for(auto& s : shapes) for(unsigned a : {0,1,2,51,80,300}) for(unsigned n : {1,2,8,128}) for(Card c : {Heals,Dead,Drops,Refuses}){
    if(c != Heals && n > 2) continue;
    shape = &s; ahead = a; count = n; card = c;
    Warp::isolated(crossing);
    if(Unity.CurrentTestFailed){ printf("CASE %s size=%u fill=%u ahead=%u sectors=%u card=%d\n",s.path,s.size,s.fill,a,n,c); return; }
  }
}

namespace BadSector {
static uint32_t clears;
static int cut;
// The newest rows can't be read at boot. Until 10 minutes have passed nothing
// may touch them, and when the fault clears they are all still in the log.
static void hidden(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t tail = b.next() - 1;
  TEST_ASSERT_EQUAL(0,b.log->end());
  b.bad(tail - (count-1)*512/shape->size,count);
  become(r,card);
  const auto start = hostMillis;
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.reopen());
  if(shape->size == 256 && clears == 60){          // a read-only card is served at once: nothing can be overwritten
    SdMedia::blocked = true;
    TEST_ASSERT_EQUAL(0,b.reopen());
    TEST_ASSERT_TRUE(b.log->lastSerial() < tail && b.log->end() == IotaLog::OK);
    SdMedia::blocked = false;
    TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.reopen());
  }
  while(hostMillis - start < clears*1000){ advance(shape->size == 32 ? 50000 : 5000); // integrator paces its own scans
    TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.log->begin(shape->path)); }
  r.fat.badCount = 0;
  for(int i=0; i<12 && b.log->begin(shape->path); ++i) advance(5000);
  TEST_ASSERT_FALSE(b.log->waiting());
  TEST_ASSERT_EQUAL(tail,b.log->lastSerial());
  for(int i=0; i<20; ++i) TEST_ASSERT_TRUE(b.add());
  TEST_ASSERT_EQUAL(tail+20,b.log->lastSerial());
  if(!b.ring) b.locate();
  b.intact(b.ring ? tail + 21 - int32_t(b.ring) : 0,tail+20);
  TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
}
// They come back just after they were given up, at the n-th failed read of the
// next write. It has cleared the last ones by then. The others are kept, and the
// totals go on from them.
static void backLate(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t tail = b.next() - 1, first = tail/2*2 - 2*(int32_t(count) - 1);
  TEST_ASSERT_EQUAL(0,b.log->end());
  b.bad(first,count);
  become(r,Heals);
  b.reopen();
  for(int i=0; i<200 && b.log->begin(shape->path); ++i) advance(5000);
  TEST_ASSERT_TRUE(b.log->isOpen() && b.log->lastSerial() == first - 1);
  if(!cut) r.fat.badCount = 0;
  r.fat.badRead = []{ if(!--cut) r.fat.badCount = 0; };
  r.fat.trace.clear();
  const auto old = b.made;
  const int rc = b.put();
  std::set<uint32_t> zeros;
  for(auto& t : r.fat.trace) if(t.kind == 'W' && t.sector - b.sector(first) < count) zeros.insert(t.sector);
  const int32_t kept = rc ? std::min(tail,first + 2*int32_t(count - zeros.size()) - 1) : first - 1;
  TEST_ASSERT_EQUAL(rc ? IotaLog::CLOSED : 0,rc);
  TEST_ASSERT_EQUAL(!rc,zeros.size() == count);
  for(int i=0; i<20; ++i) TEST_ASSERT_TRUE(b.add(60));
  TEST_ASSERT_EQUAL(kept+20+!rc,b.log->lastSerial());
  for(int32_t i=first; i<=kept; ++i) TEST_ASSERT_TRUE(b.made.at(i) == old.at(i));
  if(!b.ring) b.locate();
  b.intact(b.ring ? kept + 24 - int32_t(b.ring) : 0,b.next()-1);
  TEST_ASSERT_EQUAL(0,b.reopen());
  TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
}
// The sector with the newest record, seen by IotaLog alone. Restore that record
// byte for byte, or write nothing.
static void shared(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t next = b.next();
  if(next*shape->size % 512 == 0) return;
  b.older = cut;
  b.bad(next-1,1);
  become(r,Heals);
  const bool can = shape->size == 256 && !b.history() && !cut;
  TEST_ASSERT_EQUAL(can ? IotaLog::OK : IotaLog::CLOSED,b.put());
  TEST_ASSERT_EQUAL(can,r.fat.healed.size());
  if(can) b.intact(next-1,next);
}
// They never come back. Short: give them up, reuse their sectors. Long, or an
// integration's: set the file aside, whole.
static void givenUp(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t tail = b.next() - 1, first = (tail*int32_t(shape->size)/512 - int32_t(count) + 1)*512/int32_t(shape->size);
  TEST_ASSERT_EQUAL(0,b.log->end());
  b.bad(first,count);
  become(r,card);
  const auto start = hostMillis;
  static unsigned most, longScans;
  r.fat.badRead = []{ ++reads; };
  b.reopen();
  while(b.log->closed() && hostMillis - start < 4000000){
    advance(5000); reads = 0; b.log->begin(shape->path);
    most = std::max(most,reads); longScans += reads > 18;
  }
  TEST_ASSERT_LESS_OR_EQUAL(110,most);             // 300 ms each, metering stands still
  TEST_ASSERT_LESS_OR_EQUAL(3,longScans);
  const unsigned waited = (hostMillis - start)/1000, aside = Bench::logged("damaged log saved");
  // A growing file's padding uses up the 64 slots a scan looks at.
  const bool brief = b.ring ? count <= 32 : (b.slots + 1)/2*2 - first < 64;
  if(brief){
    TEST_ASSERT_UINT32_WITHIN(10,665,waited);
    TEST_ASSERT_EQUAL(first-1,b.log->lastSerial());
    TEST_ASSERT_EQUAL(0,aside);
    b.intact(b.ring ? tail + 1 - int32_t(b.ring) : 0,first-1);
    TEST_ASSERT_TRUE(b.add());                     // a power cycle here can bring the rest back
    b.flush();
    r.fat.discardCache();
    r.fat.badCount = 0;
    TEST_ASSERT_EQUAL(0,b.reopen());
    TEST_ASSERT_EQUAL(first,b.log->lastSerial());
    for(int i=0; i<2*int(count)+6; ++i) TEST_ASSERT_TRUE(b.add());
    if(!b.ring) b.locate();
    b.intact(b.ring ? b.next() + 2 - int32_t(b.ring) : 0,b.next()-1);
    const int32_t last = b.next() - 1;
    TEST_ASSERT_EQUAL(0,b.reopen());
    TEST_ASSERT_EQUAL(last,b.log->lastSerial());
  } else {
    b.intact(b.ring ? tail + 1 - int32_t(b.ring) : 0,first-1);
    TEST_ASSERT_EQUAL(1,aside);
  }
}

// More sectors go just before the first one is given up. They get 10 minutes too.
static void moreGone(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t tail = b.next() - 1;
  TEST_ASSERT_EQUAL(0,b.log->end());
  b.bad(tail,1);
  for(int i=0; i<(cut ? 119 : 50); ++i){ TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.log->begin(shape->path)); advance(5000); }
  b.bad(tail - 6,4);
  const auto start = hostMillis;
  while(b.log->begin(shape->path)) advance(5000);
  TEST_ASSERT_TRUE(hostMillis - start >= 600000 && hostMillis - start < 1300000);
  TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
}
// History has the only totals: it stays, for days, with three long scans. It opens
// when its sectors can be read again.
static void kept(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t tail = b.next() - 1;
  TEST_ASSERT_EQUAL(0,b.log->end());
  b.bad(tail - 80,41);
  r.fat.badRead = []{ ++reads; };
  unsigned longScans = 0;
  for(int i=0; i<600; ++i){
    reads = 0;
    TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.log->begin(shape->path,nullptr,IotaLog::PreserveBaseline));
    TEST_ASSERT_TRUE(b.log->waiting() || !i);
    longScans += reads > 18;
    advance(600000);
  }
  TEST_ASSERT_LESS_OR_EQUAL(3,longScans);
  // Served read-only in between, it still waits in the 10 minutes to the next scan.
  SdMedia::blocked = true;
  b.log->begin(shape->path);
  b.log->detachMedia(false);                       // as recovery does
  SdMedia::blocked = false;
  advance(5000);
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.log->begin(shape->path,nullptr,IotaLog::PreserveBaseline));
  TEST_ASSERT_TRUE(b.log->waiting());
  advance(600000);
  r.fat.badCount = 0;
  TEST_ASSERT_EQUAL(0,b.log->begin(shape->path,nullptr,IotaLog::PreserveBaseline));
  TEST_ASSERT_EQUAL(tail,b.log->lastSerial());
  TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
}

// Stop at each write inside the new path, then boot again.
static void powerCut(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const auto old = b.made;
  const int32_t next = b.next();
  b.bad(next,2);
  become(r,card);
  static auto gate = r.fat.gate;
  r.fat.gate = [](bool write){ return (!write || cut-- > 0) && gate(write); };
  for(int i=0; i<60 && cut >= 0; ++i) b.add();
  r.fat.gate = gate;
  b.log->detachMedia(false);
  r.mount(b.disk);
  b.make();
  hostLog.clear();
  b.made = old;
  // Rows in readable sectors are intact. The next lap may have taken some more.
  b.intact(b.ring ? next + 70 - int32_t(b.ring) : 0,next-1,r.fat.badFrom,2);
  bool open = false;
  for(int i=0; i<900 && !(open = !b.log->begin(shape->path)); ++i) advance(5000);
  TEST_ASSERT_TRUE(open || b.history());
  TEST_ASSERT_LESS_OR_EQUAL(1,Bench::logged("damaged log saved"));
}

static bool noHeap;
enum Fault { FailedOnce, Unhealthy, ReadOnly, Swapped, NoMemory, LostReply, BadReadback };
static Fault fault;
static void faulty(){
  static Reader r;
  Disk other;
  Bench b(r,*shape);
  b.fill(shape->fill + shape->fill % 2);
  b.bad(b.next(),1);
  become(r,Heals);
  const int32_t tail = b.log->lastSerial();
  auto image = [](Disk& d){ std::vector<uint8_t> all(8*1024*1024); TEST_ASSERT_EQUAL(all.size(),pread(d.fd,all.data(),all.size(),0)); return all; };
  const auto before = image(b.disk), blank = image(other);
  static auto gate = r.fat.gate;
  static int after;
  switch(fault){
    case FailedOnce: r.fat.failWriteAfter = 0; break;
    case Unhealthy: r.readFailed = true; break;
    case ReadOnly: SdMedia::rejected(); break;
    case Swapped: r.swapOnWrite = other.fd; break;
    case NoMemory: noHeap = true; break;
    case LostReply: r.loseAck = true; break;
    case BadReadback: after = 0; r.fat.gate = [](bool w){ if(w) after = 1; else if(after == 1){ after = 2; return false; } return gate(w); }; break;
  }
  const int first = b.put();
  if(fault == LostReply){                          // of the sync: once a minute in Current
    if(!b.history()) return;
    TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,first);
    TEST_ASSERT_EQUAL(0,b.put());                  // found, not written twice
    TEST_ASSERT_EQUAL(tail+1,b.log->lastSerial());
    return;
  }
  TEST_ASSERT_NOT_EQUAL(0,first);
  if(fault == BadReadback){                        // it did land: go on from there
    r.fat.gate = gate;
    TEST_ASSERT_EQUAL(IotaLog::CLOSED,first);
    advance(55000);
    TEST_ASSERT_EQUAL(0,b.log->begin(shape->path));
    TEST_ASSERT_EQUAL(tail+1,b.log->lastSerial());
    TEST_ASSERT_EQUAL(b.key,b.log->lastKey());
    return;
  }
  for(int i=0; i<20; ++i){ TEST_ASSERT_NOT_EQUAL(0,b.put()); advance(5000); }
  TEST_ASSERT_TRUE(before == image(b.disk) && blank == image(other));
  TEST_ASSERT_EQUAL(tail,b.log->lastSerial());
  if(fault == NoMemory){                           // and the next try can repair it
    noHeap = false;
    TEST_ASSERT_TRUE(!b.put() && !b.put());
    b.intact(tail+1,tail+2);
  }
}
// Asking whether the card works must not cost a record that is still in the cache.
static void cached(){
  static Reader r;
  Bench b(r,shapes[2]);
  b.fill(b.s.fill);
  TEST_ASSERT_TRUE(!b.put() && !b.put());          // one of the two isn't synced
  TEST_ASSERT_FALSE(SdMedia::healthy());
  TEST_ASSERT_TRUE(SdMedia::healthy());
  b.intact(0,b.next()-1);
}
}
static void test_bad_sector_hides_newest(){
  using namespace BadSector;
  for(auto& s : shapes) for(unsigned n : {1,2,4}) for(int c=0; c<4; ++c){
    shape = &s; count = n; cut = c;
    if(c < 2) Warp::isolated(shared);
    if(!Unity.CurrentTestFailed && s.size == 256) Warp::isolated(backLate);
    if(Unity.CurrentTestFailed){ printf("CASE back %s fill=%u sectors=%u cut=%d\n",s.path,s.fill,n,c); return; }
  }
  for(auto& s : shapes) for(unsigned n : {1,2,4,40}) for(uint32_t t : {1,60,500}) for(Card c : {Heals,Dead}){
    if(n == 40 && (s.size != 256 || s.fill < 720)) continue;
    shape = &s; count = n; clears = t; card = c;
    Warp::isolated(hidden);
    if(Unity.CurrentTestFailed){ printf("CASE hidden %s fill=%u sectors=%u clears=%u\n",s.path,s.fill,n,t); return; }
  }
  for(auto& s : shapes) if(s.size == 256) for(unsigned n : {1,2,20,31,32,34,60}){
    shape = &s; count = n; card = Heals;
    Warp::isolated(givenUp);
    if(Unity.CurrentTestFailed){ printf("CASE givenUp %s fill=%u sectors=%u\n",s.path,s.fill,n); return; }
  }
}
static void test_bad_sector_power_cut(){
  for(auto& s : BadSector::shapes) if(s.fill == 2000){
    BadSector::shape = &s;
    Warp::isolated(BadSector::kept);
    for(int c : {0,1}){ BadSector::cut = c; if(!Unity.CurrentTestFailed) Warp::isolated(BadSector::moreGone); }
    if(Unity.CurrentTestFailed) return;
  }
  using namespace BadSector;
  for(auto& s : shapes) for(Card k : {Heals,Dead,Refuses}) for(int c=0; c<10; ++c){
    shape = &s; card = k; cut = c;
    Warp::isolated(powerCut);
    if(Unity.CurrentTestFailed){ printf("CASE cut %s fill=%u card=%d cut=%d\n",s.path,s.fill,k,c); return; }
  }
}
static void test_bad_sector_with_card_fault(){
  using namespace BadSector;
  Warp::isolated(cached);
  for(auto& s : shapes) if(s.fill > 720 && s.size == 256) for(int f=0; f<=BadReadback; ++f){
    shape = &s; fault = Fault(f);
    Warp::isolated(faulty);
    if(Unity.CurrentTestFailed){ printf("CASE fault=%d %s\n",f,s.path); return; }
  }
}

// The whole logger on a full stock ring: 365 days and its zero padding, 6.3
// million slots made up as they are read. 5 Wh a record.
namespace BadSector {
static constexpr uint32_t year = 365*17280, padding = 32;
static uint32_t turn = 1000000;   // slot after the newest record
static constexpr double total = 50e6;
static uint32_t currentAt, historyAt;
static uint32_t runFor;
static int badSlot;               // from there
static bool staged;
static double surge;             // a big load during the last four records
static bool made(uint32_t sector, uint8_t* data){
  if(sector - currentAt >= (year + padding)/2) return false;
  IotaLogRecord two[2];
  for(int i=0;i<2;++i){
    const uint32_t slot = (sector - currentAt)*2 + i;
    if(slot >= year) continue;
    const uint32_t serial = slot < turn ? year + slot : slot, age = year + turn - 1 - serial;
    two[i].serial = serial;
    two[i].UNIXtime = epoch - 5 - 5*age;
    two[i].logHours = 20000 - age/720.0;
    two[i].accum1[0] = total - 5.0*age + (age < 4 ? surge*(4 - age) : 0);
  }
  memcpy(data,two,512);
  return true;
}
struct Meter {
  Disk disk;
  Reader& r;
  Meter(Reader& r, bool current, uint32_t behind = 60): r(r) {
    r.mount(disk);
    TEST_ASSERT_TRUE(SdMedia::mkdir("/iotawatt"));
    if(current){
      int f = r.fat.open(IOTA_CURRENT_LOG_PATH,RealSd::RDWR | RealSd::CREAT);
      TEST_ASSERT_TRUE(r.fat.preallocate(f,(year + padding)*256u) && r.fat.sync(f));
      currentAt = r.fat.firstSector(f);
      r.fat.synth = made;
    }
    IotaLog history(256,60,3652,0);
    TEST_ASSERT_EQUAL(0,history.begin(IOTA_HISTORY_LOG_PATH));
    IotaLogRecord m;
    for(int i=0;i<201;++i){
      const uint32_t ago = 60*(200 - i) + behind;
      m.UNIXtime = epoch - ago; m.logHours = 20000 - (ago - 5)/3600.0; m.accum1[0] = total + 5 - ago;
      TEST_ASSERT_EQUAL(0,history.write(&m));
    }
    TEST_ASSERT_EQUAL(0,history.end());
    SdMedia::Fat f;
    TEST_ASSERT_TRUE(f.open(IOTA_HISTORY_LOG_PATH,O_RDONLY));
    historyAt = f.firstSector();
    f.close();
  }
  void boot(){
    static IotaInputChannel power(0);
    static IotaInputChannel* channels[] = {&power};
    integrations = new ScriptSet;
    power.active(true); power._type = channelTypePower;
    maxInputs = 1; inputChannel = channels;
    step(epoch);
    hostLog.clear();
    NewService(dataLog,T_datalog); NewService(historyLog,T_history); NewService(SdRecovery::dispatch);
  }
  unsigned longest = 0, held = 0;                  // held: how often a card that doesn't answer blocked the loop
  void run(unsigned seconds){
    for(unsigned i=0; i<4*seconds; ++i){
      advance(250);
      const auto start = hostMillis;
      loop();
      longest = std::max(longest,unsigned(hostMillis - start));
      held += hostMillis - start >= 1000 && r.silentUntil > hostMillis;
      if(i%40 == 39) Boot::supervise();
    }
  }
  static unsigned logged(const char* text){
    return std::count_if(hostLog.begin(),hostLog.end(),[&](auto& l){ return l.find(text) != l.npos; });
  }
  // Totals and hours never go back, whatever happened on the way.
  static void monotonic(IotaLog& log, int32_t from){
    IotaLogRecord row;
    double wh = 0, hours = 0;
    uint32_t key = 0;
    for(int32_t s=std::max(from,log.firstSerial()); s<=log.lastSerial(); ++s) if(!log.readSerial(&row,s)){
      TEST_ASSERT_GREATER_THAN(key,row.UNIXtime);
      TEST_ASSERT_TRUE(row.accum1[0] >= wh - 0.001 && row.logHours >= hours - 1e-9);
      key = row.UNIXtime; wh = row.accum1[0]; hours = row.logHours;
    }
  }
  // Logging to the second, no energy missing and no restart.
  void good(double unknown = 0){
    IotaLogRecord row;
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
    TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
    TEST_ASSERT_DOUBLE_WITHIN(11 + unknown,total + monotonicMillis()/1000 - unknown,row.accum1[0]);
    TEST_ASSERT_DOUBLE_WITHIN(11 + unknown,20000*3600.0 + monotonicMillis()/1000 - unknown,row.logHours*3600);
    TEST_ASSERT_EQUAL(0,ESP.restarts);
    TEST_ASSERT_TRUE(History_log.isOpen());
    TEST_ASSERT_UINT32_WITHIN(65,UTCtime(),History_log.lastKey());
    monotonic(Current_log,Current_log.lastSerial() - 2000);
    monotonic(History_log,0);
  }
};
static void stockRing(){
  static Reader r;
  static Meter m(r,true);
  auto fail = []{ r.fat.badFrom = currentAt + (turn + badSlot)/2; r.fat.badCount = count; };
  become(r,card);
  r.fat.badRead = []{ advance(300); };
  if(!badSlot) fail();                             // right after the newest row at boot
  m.boot();
  m.run(5);
  const auto scan = m.longest;
  fail();
  m.longest = 0;
  m.run(runFor);
  const bool aside = card != Heals || (!badSlot && count > 32);
  TEST_ASSERT_EQUAL(aside,m.logged("damaged log saved"));
  m.good(!badSlot && count > 32 ? 30 : 0);         // from History: up to a minute less
  TEST_ASSERT_LESS_OR_EQUAL(1,m.logged("rewriting"));
  // Every older record the ring still holds is what it was.
  for(uint32_t s : r.fat.written) if(s - currentAt < (year + padding)/2){
    const uint32_t slot = (s - currentAt)*2;
    TEST_ASSERT_TRUE(slot >= turn && (aside || int32_t(slot) <= Current_log.lastSerial() - int32_t(year) + 1));
  }
  printf("INFO slot=%d sectors=%u card=%d longest=%ums boot=%ums\n",badSlot,count,card,m.longest,scan);
  if(badSlot && card == Heals) TEST_ASSERT_LESS_OR_EQUAL(1800,m.longest);
}
// The sector with the newest record goes bad before its second half is written.
static void newestSector(){
  static Reader r;
  static Meter m(r,true);
  m.boot();
  m.run(700);
  while(Current_log.lastSerial() % 2 || (staged && UTCtime() % 60 > 4)) m.run(5); // staged: History has just had it too
  IotaLogRecord before, after;
  const int32_t serial = Current_log.lastSerial();
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&before,serial));
  TEST_ASSERT_TRUE(IotaLog::syncAll());            // before the fault: a write would heal it
  r.fat.discardCache();
  r.fat.badFrom = currentAt + (serial % year)/2; r.fat.badCount = 1;
  become(r,card);
  m.run(600);
  m.good();
  TEST_ASSERT_EQUAL(card != Heals,m.logged("damaged log saved"));
  if(card == Heals){
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&after,serial));
    TEST_ASSERT_EQUAL_MEMORY(&before,&after,sizeof before);
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&after,serial+1));
  }
}
// Neon 1. The newest rows can't be read at boot and come back later, at once or
// one sector at a time. Totals go on from the newest. odd: exactly one row.
static void returning(){
  static Reader r;
  turn = clears % 2 ? 1000001 : 1000000;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + (turn - 1)/2 + 1 - count; r.fat.badCount = count;
  m.boot();
  m.run(clears);
  if(staged){ ++r.fat.badFrom; --r.fat.badCount; m.run(12); }
  r.fat.badCount = 0;
  m.run(400);
  m.good();
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  IotaLogRecord row, made[2];
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_DOUBLE_WITHIN(0.5,double(row.UNIXtime) - epoch,row.accum1[0] - total);
  for(int32_t s = year + turn - 2*count - 4; s < int32_t(year + turn); ++s){
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,s));
    BadSector::made(currentAt + (s - year)/2,(uint8_t*)made);
    TEST_ASSERT_EQUAL_MEMORY(&made[s % 2],&row,sizeof row);
  }
}
// Back between the scan that gave them up and the first write: nothing may go on
// behind them, and what was metered during those 10 minutes counts too.
static void backAtLast(){
  static Reader r;
  surge = 1000;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - 2; r.fat.badCount = 2;
  static auto gate = r.fat.gate;
  r.fat.gate = [](bool w){
    if(r.fat.badCount && Meter::logged("dataLog: service started")) r.fat.badCount = 0;
    return gate(w);
  };
  m.boot();
  m.run(1000);
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  IotaLogRecord row, made[2];
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(11,total + 4*surge + monotonicMillis()/1000,row.accum1[0]);
  Meter::monotonic(Current_log,year + turn - 10);
  for(int32_t s = year + turn - 4; s < int32_t(year + turn); ++s){
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,s));
    BadSector::made(currentAt + (s - year)/2,(uint8_t*)made);
    TEST_ASSERT_EQUAL_MEMORY(&made[s % 2],&row,sizeof row);
  }
}
// Never back: 10 minutes, then the totals go on without them.
static void lostForGood(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - count; r.fat.badCount = count;
  become(r,card);
  m.boot();
  m.run(3000);
  const bool brief = count <= 32;
  TEST_ASSERT_EQUAL(!brief || card != Heals,m.logged("damaged log saved"));
  m.good(brief ? 10.0*count : 30);
  TEST_ASSERT_EQUAL(0,m.logged("Totals"));
}
enum Away { Never, Clears, Sick };
static Away away;
// The newest row can be read: whatever else can't, the log opens at once.
static void newestReadable(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + badSlot/2; r.fat.badCount = count;
  r.fat.badRead = []{ advance(300); };
  m.boot();
  m.run(100);
  m.good(5);
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  TEST_ASSERT_TRUE(Current_log.lastSerial() >= int32_t(year + turn));
  TEST_ASSERT_LESS_OR_EQUAL(5000,m.longest);
}
// The newest rows can't. History has the totals.
static void unreadableCurrent(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + (staged ? turn/2 - count : 0); r.fat.badCount = count;
  m.boot();
  m.run(1700);
  TEST_ASSERT_FALSE(Current_log.isOpen());
  TEST_ASSERT_EQUAL(0,m.logged("damaged log saved"));
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  if(away == Clears) r.fat.badCount = 0;
  if(away == Sick) r.readFailed = true;
  m.run(1000);
  if(away == Sick){ // no scan counts, and the watchdog is live again
    TEST_ASSERT_EQUAL(0,m.logged("damaged log saved"));
    TEST_ASSERT_EQUAL(1,ESP.restarts);
    TEST_ASSERT_EQUAL(Boot::DataStall,Boot::ledger.intent);
    return;
  }
  m.good(away == Never ? 30 : 0); // from History: up to a minute less
  TEST_ASSERT_EQUAL(away == Never,m.logged("damaged log saved"));
  TEST_ASSERT_EQUAL(away == Never,Current_log.lastSerial() < int32_t(year));
}
// Neon 7. While running: the totals come from RAM, even if the new file can't be
// opened at first. History may be minutes behind.
static void setAsideWhileRunning(){
  static Reader r;
  static Meter m(r,true);
  m.boot();
  m.run(130);
  while(UTCtime() % 60 < 45) m.run(1);
  r.fat.badFrom = currentAt + (Current_log.lastSerial() - year)/2 + 3; r.fat.badCount = 4;
  become(r,card);
  static auto gate = r.fat.gate;
  static uint64_t until;
  if(staged) r.fat.gate = [](bool w){
    if(!until && Meter::logged("damaged log saved")) until = hostMillis + 1000;
    return !(w && until && hostMillis < until) && gate(w);
  };
  m.run(900);
  m.good();
  TEST_ASSERT_EQUAL(1,m.logged("damaged log saved"));
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_DOUBLE_WITHIN(5,double(row.UNIXtime) - epoch,row.accum1[0] - total);
}
// The set-aside fails, for a while or for good. Try again, and let the watchdog
// restart the meter. Never wait in silence.
static void asideFails(){
  static Reader r;
  static Meter m(r,true);
  m.boot();
  m.run(100);
  r.fat.badFrom = currentAt + (Current_log.lastSerial() - year)/2 + 3; r.fat.badCount = 1;
  become(r,Drops);
  SD.failRename = true;
  m.run(300);
  TEST_ASSERT_EQUAL(0,m.logged("damaged log saved"));
  SD.failRename = staged;
  m.run(400);
  if(staged) TEST_ASSERT_EQUAL(1,ESP.restarts);
  else m.good();
}
// Neon 2. A rebuilt integration has the same sums as Current.
static integrator* withNet(){
  JsonDocument json;
  TEST_ASSERT_FALSE(deserializeJson(json,R"([{"name":"Net","units":"Wh","script":"@0"}])"));
  delete integrations;
  integrations = new ScriptSet(json.as<JsonArray>());
  auto net = new integrator;
  integrations->first()->setParm(net);
  TEST_ASSERT_TRUE(net->config(integrations->first()));
  return net;
}
static void rebuilt(){
  static Reader r;
  static Meter m(r,true);
  m.boot();
  auto net = withNet();
  m.run(100);
  net->get_log()->setDays(0); // 720 rows
  m.run(4000 + 5*away);       // the next row is at the start of a sector, or not
  IotaLog* log = net->get_log();
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(IOTA_INTEGRATIONS_DIR "Net.log",O_RDONLY));
  r.fat.badFrom = f.firstSector(); r.fat.badCount = (f.fileSize() + 511)/512;
  f.close();
  if(card == Heals){
    r.fat.badFrom += (log->lastSerial() + 1) % (log->lastSerial() + 1 - log->firstSerial()) / 16 + 2;
    r.fat.badCount = 3;
  }
  become(r,card);
  for(int i=0; i<140; ++i){
    m.run(100);
    int services = 0;
    for(auto s = serviceQueue; s; s = s->next) services += s->serviceParm == net;
    TEST_ASSERT_LESS_OR_EQUAL(1,services);
  }
  TEST_ASSERT_EQUAL(card != Heals,m.logged("damaged log saved"));
  log = net->get_log();
  TEST_ASSERT_TRUE(log && log->isOpen());
  TEST_ASSERT_UINT32_WITHIN(65,UTCtime(),log->lastKey());
  IotaLogRecord a, b, from, to;
  TEST_ASSERT_EQUAL(0,log->readSerial(&a,log->lastSerial() - 600));
  TEST_ASSERT_EQUAL(0,log->readSerial(&b,log->lastSerial()));
  from.UNIXtime = a.UNIXtime; to.UNIXtime = b.UNIXtime;
  TEST_ASSERT_EQUAL(0,Current_log.readKey(&from));
  TEST_ASSERT_EQUAL(0,Current_log.readKey(&to));
  TEST_ASSERT_DOUBLE_WITHIN(1,to.accum1[0] - from.accum1[0],b.Import + b.Export - a.Import - a.Export);
  m.good();
}
static IotaLog& shortCurrent(IotaLog& current, int rows){
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,current.begin(IOTA_CURRENT_LOG_PATH));
  for(int i=0;i<rows;++i){
    row.UNIXtime = epoch - 5*(rows - i); row.logHours = 20000 - (rows - 1 - i)/720.0; row.accum1[0] = total - 5*(rows - 1 - i);
    TEST_ASSERT_EQUAL(0,current.write(&row));
  }
  TEST_ASSERT_EQUAL(0,current.end());
  return current;
}
// Current is set aside at boot. The integration still counts what was metered
// while the meter waited.
static void integrationKeepsWait(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current;
  shortCurrent(current,400);
  static IotaLog old(32,5,366,32);
  TEST_ASSERT_TRUE(SdMedia::mkdir("/iotawatt/integrations"));
  TEST_ASSERT_EQUAL(0,old.begin(IOTA_INTEGRATIONS_DIR "Net.log"));
  IotaLogRecord row;
  row.UNIXtime = epoch - 5;
  TEST_ASSERT_TRUE(!old.write(&row) && !old.end());
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(IOTA_CURRENT_LOG_PATH,O_RDONLY));
  r.fat.badCount = staged ? 2 : 40;                // staged: given up, but the first new row can't be written
  r.fat.badFrom = f.firstSector() + 200 - r.fat.badCount;
  f.close();
  become(r,Dead);
  m.boot();
  auto net = withNet();
  m.run(3300);
  TEST_ASSERT_EQUAL(1,m.logged("damaged log saved"));
  TEST_ASSERT_EQUAL(0,net->get_log()->readSerial(&row,net->get_log()->lastSerial()));
  TEST_ASSERT_DOUBLE_WITHIN(11,monotonicMillis()/1000.0,row.Import + row.Export);
}
// History has no padding: its newest row can share its sector with the end of
// the file. Current goes on. History waits, then writes that minute again.
static void historySector(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current;
  shortCurrent(current,400);
  m.boot();
  m.run(100);
  if(History_log.lastSerial() % 2) m.run(60);
  const int32_t serial = History_log.lastSerial();
  const uint32_t lost = History_log.lastKey();
  r.fat.badFrom = historyAt + serial/2; r.fat.badCount = 1;
  become(r,card);
  m.run(1500);
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  if(card != Heals){                               // slow, silent, untouched
    TEST_ASSERT_FALSE(History_log.isOpen());
    const auto lines = hostLog.size();
    m.run(20000);
    TEST_ASSERT_LESS_OR_EQUAL(lines + 1,hostLog.size());
    r.fat.badCount = 0;
    m.run(700);
  }
  m.good();
  row.UNIXtime = lost;
  TEST_ASSERT_EQUAL(0,History_log.readKey(&row));
  TEST_ASSERT_EQUAL(serial,row.serial);
  TEST_ASSERT_DOUBLE_WITHIN(6,total + 5 - (double(epoch) - lost),row.accum1[0]);
}
// Neon 9. History still needs a minute that Current lost to an unreadable sector.
static void historyBehind(){
  static Reader r;
  static Meter m(r,true,540);
  r.fat.badFrom = currentAt + (turn - 98)/2; r.fat.badCount = 17; // the minutes 480, 420 and 360 s ago
  static auto gate = r.fat.gate;
  if(staged) r.fat.gate = [](bool w){                  // once given up, only the minute 120 s ago is bad
    if(r.fat.badCount == 17 && Meter::logged("filling gap")){ r.fat.badFrom = currentAt + (turn - 26)/2; r.fat.badCount = 2; }
    return gate(w);
  };
  m.boot();
  m.run(1800);
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_EQUAL(epoch - 540,History_log.lastKey()); // waits for the real one
  if(away == Clears){
    r.fat.badFrom = currentAt + (turn - 26)/2; r.fat.badCount = 2;  // now the minute 120 s ago
    m.run(600);
    TEST_ASSERT_EQUAL(epoch - 180,History_log.lastKey());           // waits anew
    r.fat.badCount = 0;
  }
  if(away == Sick){                                     // time offline proves nothing
    r.absent = true;
    m.run(200);
    r.absent = false;
    m.run(2000);
    TEST_ASSERT_EQUAL(epoch - 540,History_log.lastKey());
    return;
  }
  if(away == Never) m.run(480);
  if(staged){
    TEST_ASSERT_EQUAL(epoch - 180,History_log.lastKey());
    r.fat.badCount = 0;
  }
  m.run(120);
  m.good();
  for(uint32_t ago : {480,420,360,120}){                // the last good minute, or the real ones
    row.UNIXtime = epoch - ago;
    TEST_ASSERT_EQUAL(0,History_log.readKey(&row));
    TEST_ASSERT_DOUBLE_WITHIN(1,total + 5 - (away == Never && ago > (staged ? 420 : 300) ? 540 : ago),row.accum1[0]);
  }
}
// Neon 10. History's newest minutes can't be read when it opens, with a Current
// that has them or that starts long after. They come back, or are written again.
static void historyTail(){
  static Reader r;
  static Meter m(r,!staged,staged ? 7200 : 120);
  static IotaLog current;
  if(staged) shortCurrent(current,400);
  r.fat.badFrom = historyAt + 100 - count + 1; r.fat.badCount = count;
  become(r,Heals);
  m.boot();
  m.run(clears);
  r.fat.badCount = 0;
  m.run(2400);
  m.good();
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  IotaLogRecord row;
  for(uint32_t ago : {120,180,240,300}){
    row.UNIXtime = epoch - (staged ? 7080 : 0) - ago;
    TEST_ASSERT_EQUAL(0,History_log.readKey(&row));
    if(!staged || clears < 500) TEST_ASSERT_DOUBLE_WITHIN(1,total + 5 - (staged ? 7080 : 0) - ago,row.accum1[0]);
  }
}
// History alone can't be read. After half an hour Current's rows replace it.
static void historyReplaced(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current;
  shortCurrent(current,400);
  r.fat.badFrom = historyAt; r.fat.badCount = 101;
  m.boot();
  m.run(1700);
  TEST_ASSERT_FALSE(History_log.isOpen());
  TEST_ASSERT_EQUAL(0,m.logged("damaged log saved"));
  m.run(400);
  m.good();
  TEST_ASSERT_EQUAL(1,m.logged("damaged log saved"));
}
// A second outage ends the health check itself. The failed first write
// after a long scan must survive, even when newer rows turn up on remount.
static void pendingThroughDropouts(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - 4; r.fat.badCount = 4;
  m.boot();
  for(int i=0; i<1200 && !Current_log.isOpen(); ++i) m.run(1);
  TEST_ASSERT_TRUE(Current_log.isOpen());
  r.absent = true;
  m.run(6);
  TEST_ASSERT_TRUE(Boot::progress.logPending);
  SdMedia::quiesce();
  r.absent = false;
  m.run(15);
  TEST_ASSERT_TRUE(Current_log.waiting());
  r.absent = true;
  m.run(45);
  TEST_ASSERT_FALSE(SdMedia::ready());
  TEST_ASSERT_TRUE(Boot::progress.logPending);
  r.absent = false;
  r.fat.badCount = 0;
  m.run(300);
  m.good();
}
// A refused write, a pulled or read-only card in the middle of the wait.
static void sickWhileWaiting(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - 2; r.fat.badCount = 2;
  become(r,Heals);
  m.boot();
  m.run(300);
  const auto before = r.fat.written.size();
  if(away == Clears) r.fat.readOnly = true, SdMedia::rejected(); else r.absent = true;
  m.run(280);
  r.fat.readOnly = r.absent = false;
  if(away == Never) SdMedia::quiesce();             // back, and mounted again
  if(away == Clears) TEST_ASSERT_TRUE(r.fat.written.size() <= before + 1);
  r.fat.badCount = 0;
  m.run(900);
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  if(away == Never) TEST_ASSERT_DOUBLE_WITHIN(11,total + monotonicMillis()/1000,row.accum1[0]); // metered in RAM, across the remount
  Meter::monotonic(Current_log,year + turn - 10);
  for(int32_t s = year + turn - 4; s < int32_t(year + turn); ++s) TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,s));
}
// The ring is smaller than the setting, and its newest rows are in the first
// sector. That sector can't be read for a while.
static void justWrapped(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current(256,5,0,0);               // 720 rows
  shortCurrent(current,722);
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(IOTA_CURRENT_LOG_PATH,O_RDONLY));
  r.fat.badFrom = f.firstSector(); r.fat.badCount = 1;
  f.close();
  m.boot();
  m.run(clears);
  r.fat.badCount = 0;
  m.run(100);
  m.good();
  TEST_ASSERT_EQUAL(720,int(Current_log.fileSize()/256));
}
// Seed 1225. Read-only at boot, then the newest row can't be read. Its totals
// must not count twice.
static void readOnlyFirst(){
  static Reader r;
  turn = 1000001;                                  // alone in its sector
  static Meter m(r,true);
  r.fat.readOnly = true; SdMedia::rejected();
  m.boot();
  m.run(20);
  r.fat.badFrom = currentAt + turn/2; r.fat.badCount = 1;
  r.fat.discardCache();
  r.fat.readOnly = false;
  become(r,Drops);
  m.run(1200);
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(75,total + monotonicMillis()/1000,row.accum1[0]);
}
// A wrapped Current opens before the dead block for reading only. After
// quarantine, start from the newer History, not the stale preview.
static void readOnlyCurrent(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - 128; r.fat.badCount = 128;
  m.boot(); m.run(120);
  r.fat.readOnly = true; SdMedia::rejected(); m.run(400);
  TEST_ASSERT_TRUE(Current_log.isOpen() && Boot::progress.logSeeded);
  TEST_ASSERT_TRUE(Current_log.lastKey() < History_log.lastKey());
  r.fat.readOnly = false;
  m.run(3200);
  TEST_ASSERT_EQUAL(1,m.logged("damaged log saved"));
  TEST_ASSERT_EQUAL(epoch - 60,Current_log.firstKey());
  m.good(60);
}
// Seed 315. A new Current needs the import receipt only to retire it. If that
// can't be read, go on without it after 10 minutes.
static void receipt(){
  static Reader r;
  static Meter m(r,false);
  SdMedia::Fat f;
  uint8_t old[16] = {};
  TEST_ASSERT_TRUE(f.open("/iotawatt/config.log",O_RDWR | O_CREAT) && f.write(old,16) == 16 && f.sync());
  r.fat.badFrom = f.firstSector(); r.fat.badCount = 1;
  f.close();
  r.fat.discardCache();
  m.boot();
  m.run(300);
  TEST_ASSERT_FALSE(Current_log.isOpen());
  m.run(700);
  m.good(30);                                      // from History, a minute behind
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
}
// Neither log can be read. No restarts, and nothing metered meanwhile is lost.
static void bothUnreadable(){
  static Reader r;
  static Meter m(r,!staged);                       // staged: no Current, and only History's tail
  r.fat.badCount = staged ? 40 : historyAt + 101 - currentAt;
  r.fat.badFrom = historyAt + 101 - r.fat.badCount;
  m.boot();
  m.run(6000);
  TEST_ASSERT_EQUAL(!staged,m.logged("damaged log saved")); // Current
  TEST_ASSERT_EQUAL(-1,Current_log.lastSerial());
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  r.fat.badCount = 0;
  m.run(700);
  m.good(30);
}
// A ring can end in the middle of a sector. That one can't be read, but the newest
// row, in the first slot, can.
static void oddRing(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current, log(256,5,0,0);
  shortCurrent(current,721);
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(IOTA_CURRENT_LOG_PATH,O_RDWR));
  IotaLogRecord row;
  auto put = [&](int s, uint32_t key){
    row.serial = s; row.UNIXtime = key; row.logHours = row.accum1[0] = key;
    TEST_ASSERT_TRUE(f.seekSet(s % 721 * 256) && f.write((uint8_t*)&row,256) == 256);
  };
  for(int s=722; s<=1440; ++s) put(s,epoch - 5*(1440 - s));
  put(1441,epoch + 660); put(1442,epoch + 665);
  r.fat.badFrom = f.firstSector() + 360; r.fat.badCount = 1;
  TEST_ASSERT_TRUE(f.close());
  r.fat.discardCache();
  for(int i=0; i<200 && log.begin(IOTA_CURRENT_LOG_PATH); ++i) advance(5000);
  TEST_ASSERT_EQUAL(1442,log.lastSerial());
  TEST_ASSERT_EQUAL(epoch + 665,log.lastKey());
}
// History waits for its sectors when another card comes, where no log can be
// made. The old wait must not hold off the watchdog.
static void waitEndsWithCard(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current;
  shortCurrent(current,400);
  static Disk other;
  const int first = r.fat.image;
  auto insert = [&](int image){ SdMedia::quiesce(); r.fat.discardCache(); r.fat.image = image; SdMedia::phase = SdMedia::Offline; };
  insert(other.fd);
  TEST_ASSERT_TRUE(hasSD = mountSD());
  SdMedia::Fat f;
  const uint8_t data = 42; // a nonempty file must still block the logger
  TEST_ASSERT_TRUE(f.open("/iotawatt",O_RDWR | O_CREAT) && f.write(&data,1) == 1 && f.close());
  insert(first);
  TEST_ASSERT_TRUE(hasSD = mountSD());
  r.fat.badFrom = historyAt; r.fat.badCount = 101;
  m.boot();
  m.run(300);
  TEST_ASSERT_TRUE(History_log.waiting());
  r.fat.badCount = 0;
  SdMedia::quiesce();
  r.fat.image = other.fd;
  m.run(700);
  uint8_t saved;
  TEST_ASSERT_TRUE(f.open("/iotawatt",O_RDONLY) && f.read(&saved,1) == 1 && saved == data);
  TEST_ASSERT_EQUAL(1,ESP.restarts);
  TEST_ASSERT_EQUAL(Boot::DataStall,Boot::ledger.intent);
}
// Current is set aside after a remount between two rows. Integrations count the wait.
static void asideBetweenRows(){
  static Reader r;
  static Meter m(r,true);
  m.boot();
  auto net = withNet();
  m.run(300);
  while(Boot::progress.logPending) m.run(1);
  IotaLogRecord row;
  auto sum = [&]{ TEST_ASSERT_EQUAL(0,net->get_log()->readSerial(&row,net->get_log()->lastSerial())); return row.Import + row.Export; };
  const double before = sum(), since = monotonicMillis()/1000.0;
  TEST_ASSERT_TRUE(IotaLog::syncAll());
  r.fat.discardCache();
  r.fat.badFrom = currentAt + (Current_log.lastSerial() - year)/2 - 39; r.fat.badCount = 40;
  become(r,Dead);
  SdMedia::quiesce();
  m.run(3000);
  m.good();
  TEST_ASSERT_EQUAL(1,m.logged("damaged log saved"));
  TEST_ASSERT_DOUBLE_WITHIN(11,monotonicMillis()/1000.0 - since,sum() - before);
}
// Records are given up in real sequences: the newest sectors die, the meter restarts
// and waits. All shapes, and the ring's end inside the lost records.
static const Shape tails[] = {
  shapes[0],shapes[1],shapes[2],shapes[3],shapes[4],shapes[5],
  {IOTA_CURRENT_LOG_PATH,256,5,24,722},{IOTA_CURRENT_LOG_PATH,256,5,24,1441},{IOTA_CURRENT_LOG_PATH,256,5,24,1443},{IOTA_HISTORY_LOG_PATH,256,60,0,2885}};
static bool restart(Bench& b){                     // a power cycle, then up to 40 minutes
  b.flush();
  b.r.fat.discardCache();
  int rc = b.reopen();
  for(int i=0; rc && i<480; ++i){ advance(5000); rc = b.log->begin(b.s.path); }
  return !rc;
}
// The last n records (whole sectors) die, and are given up. Returns the first of them.
static int32_t loses(Bench& b, int n){
  const int32_t last = b.next() - 1, first = (last + 1 - n)/2*2;
  b.dies(first,last);
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(first - 1,b.log->lastSerial());
  b.key += 700/b.s.interval*b.s.interval;          // the clock went on
  return first;
}
// Everything acknowledged is still there after 80 more records, and the log was
// never set aside.
static void goesOn(Bench& b, int32_t last){
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
  TEST_ASSERT_EQUAL(last,b.log->lastSerial());
  for(int i=0;i<80;++i) TEST_ASSERT_TRUE(b.add());
  b.locate();                                      // it may have grown
  b.intact(last - 200,last + 80);
}
// They come back after `more` new records: none may be left behind the newest.
// staged: the newest came after a pause.
static void backBehind(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  become(r,Heals);
  const int32_t last = b.next() - 1, first = loses(b,count);
  for(unsigned i=0; i<clears; ++i){
    if(staged && i + 1 == clears) b.key += 5*shape->interval;
    TEST_ASSERT_TRUE(b.add());
  }
  b.back();
  goesOn(b,clears ? first + clears - 1 : last);    // nothing is cleared before the first new one
}
// Then the newest die again, new ones and what was cleared. They come back in the
// wait, or are given up too.
static void losesTwice(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  become(r,Heals);
  const int32_t first = loses(b,count);
  for(unsigned i=0; i<clears; ++i) TEST_ASSERT_TRUE(b.add());
  int32_t last = first + clears - 1;
  if(staged){
    b.dies(last/2*2 - 4,last + 8);
    b.reopen();
    for(int i=0;i<60;++i){ TEST_ASSERT_TRUE(b.log->closed()); advance(5000); b.log->begin(shape->path); }
  } else {
    b.dies(last/2*2,last + 8);
    TEST_ASSERT_TRUE(restart(b));
    b.key += 700/shape->interval*shape->interval;
    last = last/2*2;
    TEST_ASSERT_TRUE(b.add());
  }
  b.back();
  goesOn(b,last);
}
// The next record lands, but can't be read back for a while. No old ones are left
// that the log could go on behind.
static void landsUnread(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  become(r,Heals);
  const int32_t first = loses(b,count);
  TEST_ASSERT_TRUE(b.add());
  b.dies(first,first);
  become(r,Dead);
  TEST_ASSERT_EQUAL(IotaLog::CLOSED,b.put());
  advance(55000);
  TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,b.log->begin(shape->path));
  b.back();
  advance(55000);
  TEST_ASSERT_TRUE(b.add(120));
  const int32_t last = b.next() - 1;
  TEST_ASSERT_GREATER_OR_EQUAL(first,last);
  for(unsigned i=0;i<clears;++i) TEST_ASSERT_TRUE(b.add());
  goesOn(b,last + clears);
}
// A sector doesn't take the zeros, or can't be read afterwards. No record is written
// behind the others. Current is set aside, History waits: whole, but for the zeros.
static void cantClear(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t last = b.next() - 1;
  become(r,card);
  loses(b,count);
  r.fat.trace.clear();
  TEST_ASSERT_NOT_EQUAL(0,b.put());
  for(auto& t : r.fat.trace) if(t.kind == 'W' || t.kind == 'X'){ TEST_ASSERT_EQUAL(b.sector(last),t.sector); break; }
  TEST_ASSERT_NOT_EQUAL(0,b.put());
  if(SdMedia::blocked){ r.fat.discardCache(); b.log->detachMedia(false); r.mount(b.disk); } // as recovery does
  for(int i=0; i<200 && b.log->begin(shape->path); ++i) advance(5000);
  TEST_ASSERT_EQUAL(!b.history(),Bench::logged("damaged log saved"));
  b.intact(b.ring ? last + 2 - int32_t(b.ring) : 0,card == Dead ? last/2*2 - 1 : last);
  if(!b.history()) return;
  TEST_ASSERT_TRUE(b.log->closed());
  b.back();
  goesOn(b,card == Dead ? last/2*2 - 1 : last);
}
// The power fails at each write of the clearing, and the lost records are back
// afterwards. The ones not cleared yet are the log's end again.
static void cutWhileClearing(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  become(r,Heals);
  const int32_t last = b.next() - 1, first = loses(b,count);
  const auto old = b.made;
  static auto gate = r.fat.gate;
  const int stop = cut;
  r.fat.gate = [](bool write){ return (!write || cut-- > 0) && gate(write); };
  b.put();
  r.fat.gate = gate;
  b.log->detachMedia(false);
  r.fat.discardCache();
  b.back();
  r.mount(b.disk);
  TEST_ASSERT_TRUE(restart(b));
  const int32_t sectors = last/2 - first/2 + 1, left = std::min(last,first + 2*(sectors - stop) - 1);
  if(stop <= sectors){
    b.made = old;
    TEST_ASSERT_EQUAL(left,b.log->lastSerial());
  } else if(b.log->lastSerial() == first){         // it landed, acknowledged or not
    IotaLogRecord m;
    TEST_ASSERT_EQUAL(0,b.log->readSerial(&m,first));
    memcpy(b.made[first].data(),&m,sizeof m);
  } else TEST_ASSERT_EQUAL(first - 1,b.log->lastSerial());
  b.key = b.log->lastKey() + 700/shape->interval*shape->interval;
  goesOn(b,b.log->lastSerial());
}
// The record `count` before the last has a time in the future. Nobody gave up the
// records after it: the log is set aside, whole. Further back it is only a hole.
static void tooNew(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t last = b.next() - 1, row = last - count;
  TEST_ASSERT_EQUAL(0,b.log->end());
  r.fat.flushed();
  uint32_t key;
  memcpy(&key,b.made[row].data(),4);
  key += 1000*shape->interval;
  memcpy(b.made[row].data(),&key,4);
  TEST_ASSERT_EQUAL(4,pwrite(b.disk.fd,&key,4,off_t(b.at)*512 + (b.ring ? row % b.ring : row)*shape->size));
  r.fat.discardCache();
  if(count > 63){ goesOn(b,last); return; }
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(1,Bench::logged("damaged log saved"));
  b.intact(b.ring ? last + 1 - int32_t(b.ring) : 0,last);
  TEST_ASSERT_TRUE(b.add());
}
// Current and History lose their newest records together.
static void bothGivenUp(){
  static Reader r;
  static Meter m(r,false);
  static IotaLog current;
  shortCurrent(current,400);
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(IOTA_CURRENT_LOG_PATH,O_RDONLY));
  const uint32_t at = f.firstSector();
  f.close();
  const uint32_t newest[] = {at + 198,at + 199,historyAt + 99,historyAt + 100};
  r.fat.bad.insert(std::begin(newest),std::end(newest));
  become(r,card);
  m.boot();
  m.run(1500);
  if(card == Heals) m.good(20);
  else {                                           // Current starts again, History waits
    IotaLogRecord row;
    TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
    TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
    TEST_ASSERT_DOUBLE_WITHIN(31,total + monotonicMillis()/1000 - 20,row.accum1[0]);
    TEST_ASSERT_FALSE(History_log.isOpen());
    r.fat.bad.clear();
    m.run(700);
    TEST_ASSERT_TRUE(History_log.isOpen());
    TEST_ASSERT_UINT32_WITHIN(65,UTCtime(),History_log.lastKey());
  }
  TEST_ASSERT_EQUAL(card != Heals,m.logged("damaged log saved"));
}
// The card is away for `silence` ms, from the cut-th failed read of the wait on or
// (clears) of the clearing. It holds the loop once, and nothing counts against it.
static void awayForAWhile(){
  static Reader r;
  static Meter m(r,true);
  r.fat.badFrom = currentAt + turn/2 - count; r.fat.badCount = count;
  static bool armed;
  armed = !clears;
  const unsigned away = silence;
  silence = 0;
  become(r,Heals);
  silence = away;
  r.fat.badRead = []{ advance(300); if(armed && cut && !--cut) r.silentUntil = monotonicMillis() + silence; };
  m.boot();
  for(int i=0; clears && i<1200 && !m.logged("Last log entry"); ++i) m.run(1);
  armed = true;
  m.run(200);
  TEST_ASSERT_EQUAL(0,cut);
  TEST_ASSERT_LESS_OR_EQUAL(1,m.held);
  TEST_ASSERT_LESS_OR_EQUAL(8000,m.longest);       // a scan of these sectors takes 5 s
  if(silence > 60000) return;                      // pulled
  m.run(1200);
  TEST_ASSERT_EQUAL(0,m.logged("damaged"));
  m.good(10.0*count);
}
// One read fails, and the card is silent afterwards. The sector itself is fine: it
// must not be written over with its next oldest record.
static void failsOnce(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t next = b.next();
  if(!b.ring || next % 2) return;
  b.back();
  r.fat.bad.insert(b.sector(next));
  r.fat.badRead = []{ r.fat.bad.clear(); r.silentUntil = monotonicMillis() + silence; };
  TEST_ASSERT_TRUE(b.add(60));
  TEST_ASSERT_TRUE(r.fat.bad.empty());
  b.intact(next + 1 - int32_t(b.ring),next);
  TEST_ASSERT_EQUAL(0,Bench::logged("rewriting"));
}
// As failsOnce(), but the card drops out a second time, in rewrite()'s own read.
static void failsTwice(){
  static Reader r;
  static unsigned fails;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t next = b.next();
  if(!b.ring || next % 2) return;
  b.back();
  r.fat.bad.insert(b.sector(next));
  r.fat.badRead = []{ if(++fails == 2){ r.fat.bad.clear(); r.silentUntil = monotonicMillis() + silence; } };
  TEST_ASSERT_TRUE(b.add(60));
  TEST_ASSERT_EQUAL(2,fails);
  b.intact(next + 1 - int32_t(b.ring),next);
  TEST_ASSERT_EQUAL(0,Bench::logged("rewriting"));
}
// Change a record on the card behind the firmware's back.
static void poke(Bench& b, int32_t serial, uint32_t offset, const void* data, size_t n){
  b.flush();
  memcpy(b.made[serial].data() + offset,data,n);
  TEST_ASSERT_EQUAL(n,pwrite(b.disk.fd,data,n,off_t(b.at)*512 + (b.ring ? serial % b.ring : serial)*b.s.size + offset));
  b.r.fat.discardCache();
}
// The card stops answering at the cut-th failed read of the clearing, and is back
// 5 s later. staged: only `clears` reads fail, and the given-up records can all be read.
static void shortFault(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  become(r,Heals);
  const int32_t last = b.next() - 1, first = loses(b,count);
  const auto old = b.made;
  static auto gate = r.fat.gate;
  static Reader* card;
  card = &r;
  if(staged){
    b.back();
    r.fat.gate = [](bool write){
      if(!write && cut > 1) --cut;
      else if(!write && clears){ --clears; return false; }
      return gate(write);
    };
  } else {
    r.fat.badRead = []{ if(cut && !--cut) card->absent = card->readFailed = true; };
    r.fat.gate = [](bool write){ return !card->absent && gate(write); };
  }
  b.put();
  r.fat.gate = gate;
  r.fat.badRead = nullptr;
  r.absent = r.readFailed = false;
  if(SdMedia::blocked){ r.fat.discardCache(); b.log->detachMedia(false); r.mount(b.disk); } // as recovery does
  TEST_ASSERT_TRUE(b.add(120));
  TEST_ASSERT_EQUAL((staged ? last : first - 1) + 1,b.log->lastSerial());
  if(staged) for(int32_t i=first; i<=last; ++i) TEST_ASSERT_TRUE(b.made.at(i) == old.at(i));
  b.back();
  goesOn(b,b.log->lastSerial());
}
// The file grew under a longer setting. What is given up is at its end, not at the
// start. staged: it's back before the first write.
static void longer(){
  static Reader r;
  Bench b(r,*shape);
  b.log->setDays(shape->interval == 60 ? 10 : 1);
  b.fill(shape->fill);
  TEST_ASSERT_EQUAL(0,b.ring);
  become(r,Heals);
  const int32_t last = b.next() - 1, first = loses(b,count);
  if(staged) b.back();
  TEST_ASSERT_TRUE(b.add(60));
  TEST_ASSERT_EQUAL(staged ? last + 1 : first,b.log->lastSerial());
  b.locate();
  for(unsigned i=1; i<clears; ++i) TEST_ASSERT_TRUE(b.add());
  b.back();
  goesOn(b,b.log->lastSerial());
}
// It wrapped under a shorter setting, before its padding. Then the start dies, with
// the newest records, and is back before the first write.
static void wrapsEarly(){
  static Reader r;
  Bench b(r,*shape);
  b.log->setDays(1);
  b.fill(shape->fill);
  TEST_ASSERT_GREATER_THAN(shape->fill,b.slots);
  TEST_ASSERT_TRUE(restart(b));
  for(unsigned i=0; i<2*count; ++i) TEST_ASSERT_TRUE(b.add());
  b.locate();
  TEST_ASSERT_EQUAL(shape->fill,b.ring);
  const int32_t last = b.next() - 1;
  b.dies(shape->fill,last);
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(shape->fill - 1,b.log->lastSerial());
  b.key += 700;
  b.back();
  TEST_ASSERT_TRUE(b.add(60));
  TEST_ASSERT_EQUAL(last + 1,b.log->lastSerial());
  goesOn(b,last + 1);
}
// A damaged record before the ring's end, and all 32 sectors after it dead. That is
// more than can be cleared: the log isn't opened before them.
static void tooFarAround(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(2*720 + 64);
  const int32_t last = b.next() - 1;
  const double bad = NAN;
  poke(b,2*720 - 1,8,&bad,8);
  b.dies(2*720,last);
  b.reopen();
  for(int i=0;i<240;++i){ TEST_ASSERT_TRUE(b.log->closed()); advance(5000); b.log->begin(shape->path); }
  b.back();
  goesOn(b,last);
}
// A growing log is far from its end: nothing newer can be in a dead first sector.
static void deadStart(){
  static Reader r;
  Bench b(r,*shape);
  b.log->setDays(1);
  b.fill(shape->fill);
  const int32_t last = b.next() - 1;
  b.dies(0,1);
  b.log->detachMedia(false);
  b.make();
  b.log->setDays(365);
  int waited = 0;
  while(b.log->begin(shape->path)){ advance(5000); waited += 5; TEST_ASSERT_LESS_THAN(720,waited); }
  TEST_ASSERT_EQUAL(last,b.log->lastSerial());
  TEST_ASSERT_TRUE(b.add());
}
// Current gave records up, so History's newest has fewer hours than the one before.
// In Current that is damage.
static void hoursFall(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t last = b.next() - 1;
  b.wh -= 5*shape->interval;
  TEST_ASSERT_TRUE(b.add());
  if(b.history()){ goesOn(b,last + 1); return; }
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(1,Bench::logged("damaged log saved"));
}
// The power failed while a sector was cleared: its first record is gone, its second
// isn't. Later sectors die around it, so that a scan leaps over the ones between.
static void halfCleared(){
  static Reader r;
  Bench b(r,*shape);
  b.fill(shape->fill);
  const int32_t last = b.next() - 1, from = last/2*2 - 20, hole = from + 10;
  const uint8_t zeros[256] = {};
  poke(b,hole,0,zeros,sizeof zeros);
  b.back();
  for(int i : {0,1,3,7}) r.fat.bad.insert(b.sector(from + 2*i));
  TEST_ASSERT_TRUE(restart(b));
  TEST_ASSERT_EQUAL(last,b.log->lastSerial());
  TEST_ASSERT_TRUE(b.add());
  b.back();
  goesOn(b,last + 1);
}
// Full-size rings, Current of 365 days and History of 3652, made up as they are
// read. The newest record is at slot `badSlot` from the ring's end, and it and
// the others of the last `count` sectors are given up. The zeros are on one side
// of the end or on both. Then the meter restarts, before and after new records.
static uint32_t hugeAt, hugeRing, hugeStep, hugeNewest, hugePad;
static IotaLogRecord hugeRow(uint32_t slot){
  IotaLogRecord m;
  const uint32_t age = (hugeNewest % hugeRing + hugeRing - slot) % hugeRing;
  if(slot >= hugeRing || age > hugeNewest) return m;
  m.serial = hugeNewest - age; m.UNIXtime = epoch/hugeStep*hugeStep - hugeStep*age; m.logHours = 500000 - age/60.0; m.accum1[0] = 1e9 - age;
  return m;
}
static bool huge(uint32_t sector, uint8_t* data){
  if(sector - hugeAt >= (hugeRing + hugePad)/2) return false;
  for(int i=0;i<2;++i){ const auto m = hugeRow((sector - hugeAt)*2 + i); memcpy(data + 256*i,&m,256); }
  return true;
}
static void fullRing(){
  static Reader r;
  static Disk disk;
  r.mount(disk);
  TEST_ASSERT_TRUE(SdMedia::mkdir("/iotawatt"));
  const char* path = staged ? IOTA_HISTORY_LOG_PATH : IOTA_CURRENT_LOG_PATH;
  hugeStep = staged ? 60 : 5; hugeRing = (staged ? 3652 : 365)*(86400/hugeStep); hugeNewest = clears*hugeRing + badSlot;
  const int f = r.fat.open(path,RealSd::RDWR | RealSd::CREAT);
  TEST_ASSERT_TRUE(r.fat.preallocate(f,(hugeRing + hugePad)*256u) && r.fat.sync(f));
  hugeAt = r.fat.firstSector(f);
  r.fat.synth = huge;
  become(r,Heals);
  const int32_t last = hugeNewest, first = last/2*2 - 2*(int32_t(count) - 1), wrap = clears*hugeRing;
  // A scan looks at 64 slots before the end of the file, and stock put padding there.
  if(first < wrap && wrap <= last + 2 + (clears == 1)*100 && wrap - first + int32_t(hugePad) >= 64) return;
  for(int32_t i=first; i<=last; ++i) r.fat.bad.insert(hugeAt + i % hugeRing/2);
  std::unique_ptr<IotaLog> log;
  auto open = [&](int scans){
    if(log) log->detachMedia(false);
    r.fat.discardCache();
    log.reset(new IotaLog(256,hugeStep,staged ? 3652 : 365,hugePad));
    for(; scans && log->begin(path); --scans) advance(55000);
    TEST_ASSERT_EQUAL(0,Bench::logged("damaged"));
    TEST_ASSERT_TRUE(scans);
  };
  open(20);
  TEST_ASSERT_EQUAL(first - 1,log->lastSerial());
  IotaLogRecord m;
  auto put = [&]{ m = IotaLogRecord(); m.UNIXtime = log->lastKey() + 900; m.logHours = 500001; m.accum1[0] = 1e9; return log->write(&m); };
  static unsigned left;                            // the power fails after the zeros, before the record
  static auto gate = r.fat.gate;
  left = count;
  r.fat.gate = [](bool write){ return (!write || (left && left--)) && gate(write); };
  put();
  r.fat.gate = gate;
  for(int n : {0,1,2,5,70}){                       // records since
    r.fat.discardCache();
    r.fat.bad.clear();
    open(1);
    const int32_t end = log->lastSerial();
    if(!n) TEST_ASSERT_EQUAL(first - 1,end);
    if(end >= int32_t(hugeRing)) TEST_ASSERT_EQUAL(end + 1 - int32_t(hugeRing),log->firstSerial());
    while(log->lastSerial() < first - 1 + n) TEST_ASSERT_EQUAL(0,put());
    TEST_ASSERT_TRUE(IotaLog::syncAll());
    r.fat.flushed();
  }
  open(1);
  for(int32_t i=first - 60; i<first; ++i){         // nothing before them was touched
    if(i < log->firstSerial()) continue;
    const auto was = hugeRow(i % hugeRing);
    TEST_ASSERT_EQUAL(0,log->readSerial(&m,i));
    TEST_ASSERT_EQUAL_MEMORY(&was,&m,sizeof m);
  }
}
// #165. There is no Current, and the contents of History's last `count` sectors are
// damaged. Its first sector identifies the file whatever it's called.
static uint8_t image[101*512], intactHistory[101*512];
static bool called(const char* name){
  SdMedia::Fat dir, e;
  char found[40];
  bool hit = false;
  TEST_ASSERT_TRUE(dir.open("/iotawatt",O_RDONLY));
  for(; e.openNext(&dir); e.close())
    hit |= e.firstSector() == historyAt && e.fileSize() && e.getName(found,sizeof found) && !strncmp(found,name,strlen(name)) && (name[11] || !found[11]);
  dir.close();
  uint8_t now[sizeof image];
  TEST_ASSERT_EQUAL(sizeof now,pread(static_cast<Reader*>(hostCard)->fat.image,now,sizeof now,off_t(historyAt)*512));
  TEST_ASSERT_EQUAL_MEMORY(image,now,sizeof now);  // nothing is written into it, ever
  return hit;
}
static void damage(Reader& r, bool repair = false){
  r.fat.flushed();
  if(!repair){
    TEST_ASSERT_EQUAL(sizeof image,pread(r.fat.image,intactHistory,sizeof image,off_t(historyAt)*512));
    memcpy(image,intactHistory,sizeof image);
    memset(image + sizeof image - count*512,0xa5,count*512);
  } else memcpy(image,intactHistory,sizeof image);
  TEST_ASSERT_EQUAL(sizeof image,pwrite(r.fat.image,image,sizeof image,off_t(historyAt)*512));
  r.fat.discardCache();
}
static void stillHeld(unsigned restarts = 0, unsigned starts = 1){
  TEST_ASSERT_EQUAL_UINT32(0,Current_log.fileSize());
  TEST_ASSERT_FALSE(History_log.isOpen());
  TEST_ASSERT_TRUE(called("histlog.log"));
  TEST_ASSERT_FALSE(called("histlog.log.damaged-"));
  TEST_ASSERT_EQUAL(starts,Meter::logged("Current held"));
  TEST_ASSERT_EQUAL(0,Meter::logged("again from zero"));
  TEST_ASSERT_EQUAL(restarts,ESP.restarts);
}
// Logs again, from zero, with all that was metered since the boot, but for `lost` seconds.
static void fromZero(double lost = 0){
  IotaLogRecord row;
  TEST_ASSERT_TRUE(Current_log.isOpen());
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(11 + lost,monotonicMillis()/1000 - lost,row.accum1[0]);
  TEST_ASSERT_DOUBLE_WITHIN(11 + lost,monotonicMillis()/1000 - lost,row.logHours*3600);
  TEST_ASSERT_TRUE(called("histlog.log.damaged-"));
  TEST_ASSERT_EQUAL(1,Meter::logged("again from zero"));
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  TEST_ASSERT_TRUE(History_log.isOpen());
  TEST_ASSERT_UINT32_WITHIN(65,UTCtime(),History_log.lastKey());
  Meter::monotonic(Current_log,0);
  Meter::monotonic(History_log,0);
  TEST_ASSERT_UINT32_WITHIN(7200,localTime(),IotaLog::damagedHistory);
  // The zero row in front, from when metering began: what counts from row to row needs it.
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,0));
  TEST_ASSERT_EQUAL_DOUBLE(0,row.accum1[0]);
  TEST_ASSERT_EQUAL_DOUBLE(0,row.logHours);
  TEST_ASSERT_UINT32_WITHIN(15,epoch,row.UNIXtime);
}
// The first write of the zero row fails once, without a refusal: the card isn't
// remounted, and the logger tries again. clears 0: the cut-th sector written. 1: the
// sync. 2: the cut-th is refused.
static void zeroRowFails(){
  static Reader r;
  static Meter m(r,false);
  damage(r);
  m.boot();
  auto net = withNet();
  m.run(3500); stillHeld();
  static auto gate = r.fat.gate;
  static bool failed;
  r.fat.gate = [](bool write){
    if(write && !failed && Meter::logged("New current log created") && !cut--){
      failed = true;
      if(clears == 1) r.loseAck = true;
      else if(clears == 2) r.fat.failWriteAfter = 0;
      else return false;
    }
    return gate(write);
  };
  m.run(600);
  TEST_ASSERT_TRUE(failed);
  TEST_ASSERT_EQUAL(0,Meter::logged("Last log entry"));
  fromZero();
  IotaLogRecord row, sum;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_EQUAL(0,net->get_log()->readSerial(&sum,net->get_log()->lastSerial()));
  TEST_ASSERT_DOUBLE_WITHIN(0.01,row.accum1[0],sum.Export);
}
// A read-only scan can see an older tail. Wait for the missing hour
// after writes resume, then add the whole wait to the recovered totals once.
static void readOnlyTail(){
  static Reader r;
  static Meter m(r,false);
  r.fat.badFrom = historyAt + 101 - count; r.fat.badCount = count;
  m.boot();
  m.run(120);
  r.fat.readOnly = true; SdMedia::rejected();
  m.run(400);
  TEST_ASSERT_TRUE(History_log.isOpen() && Boot::progress.logSeeded);
  TEST_ASSERT_EQUAL(epoch - 120 * count,History_log.lastKey());
  r.fat.readOnly = false;
  m.run(600);
  TEST_ASSERT_EQUAL(-1,Current_log.lastSerial());
  r.fat.badCount = 0;
  m.run(800);
  TEST_ASSERT_EQUAL(epoch - 60,Current_log.firstKey());
  m.good(30);
}
// A read-only preview must not disable the normal second scan. This
// fixture's 32-sector tail exceeds the scan budget even without a preview.
static void permanentHistoryTail(){
  static Reader r;
  static Meter m(r,false);
  r.fat.badFrom = historyAt + 101 - count; r.fat.badCount = count;
  m.boot(); m.run(120);
  r.fat.readOnly = true; SdMedia::rejected(); m.run(60);
  TEST_ASSERT_TRUE(History_log.isOpen() && Boot::progress.logSeeded);
  r.fat.readOnly = false;
  m.run(500);
  TEST_ASSERT_EQUAL(-1,Current_log.lastSerial());
  m.run(3600);
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  if(count == 32){
    TEST_ASSERT_TRUE(History_log.waiting());
    TEST_ASSERT_EQUAL(-1,Current_log.lastSerial());
    return;
  }
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(11,total + monotonicMillis()/1000 - (120 * count - 5),row.accum1[0]);
}
// 32 sectors of History can't be read, which opens read-only but not for writing. The card
// is read-only for a while, and the logger can't seed until the real recovery is through:
// no input is active, or (staged) the clock isn't valid. It still waits then. clears: the
// oldest record can't be read either, so that maintenance() looks for it once a minute.
static void readOnlyWait(){
  static Reader r;
  static Meter m(r,false);
  r.fat.badFrom = historyAt + 101 - 32; r.fat.badCount = 32;
  if(clears) r.fat.bad.insert(historyAt);
  m.boot();
  m.run(3000);
  r.fat.readOnly = true; SdMedia::rejected();
  if(staged) timeValid = false; else inputChannel[0]->active(false);
  m.run(badSlot);
  TEST_ASSERT_EQUAL(badSlot > 310,History_log.isOpen()); // 10 minutes after its last scan
  r.fat.readOnly = false;
  m.run(60);
  timeValid = true; inputChannel[0]->active(true);
  m.run(1500);
  TEST_ASSERT_EQUAL(1,SdMedia::remounts);
  TEST_ASSERT_EQUAL(0,ESP.restarts);
  TEST_ASSERT_TRUE(History_log.waiting());
  TEST_ASSERT_EQUAL(-1,Current_log.lastSerial());
}
static void endsAfterAnHour(){
  static Reader r;
  static Meter m(r,false);
  damage(r);
  m.boot();
  auto net = withNet();
  m.run(3500);
  stillHeld();
  m.run(400);
  fromZero();
  // The integration has the energy of the hour too.
  IotaLogRecord row, first, sum;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&first,0));
  TEST_ASSERT_EQUAL_DOUBLE(0,first.accum1[0]);
  TEST_ASSERT_UINT32_WITHIN(15,epoch,first.UNIXtime);
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_EQUAL(0,net->get_log()->readSerial(&sum,net->get_log()->lastSerial()));
  TEST_ASSERT_EQUAL(row.UNIXtime,sum.UNIXtime);
  TEST_ASSERT_DOUBLE_WITHIN(0.01,row.accum1[0],sum.Export); // sumNet at byte 24
  // What an uploader sends: nothing for an interval without hours, else the mean power.
  double sent = 0;
  IotaLogRecord from, to;
  from.UNIXtime = Current_log.firstKey();
  TEST_ASSERT_EQUAL(0,Current_log.readKey(&from));
  for(uint32_t key = from.UNIXtime + 10; key <= row.UNIXtime; key += 10){
    to.UNIXtime = key;
    TEST_ASSERT_EQUAL(0,Current_log.readKey(&to));
    const double hours = to.logHours - from.logHours, wh = to.accum1[0] - from.accum1[0];
    TEST_ASSERT_TRUE(hours >= 0 && wh >= 0);
    if(hours > 0) TEST_ASSERT_DOUBLE_WITHIN(40,3600,wh/hours);
    sent += wh;
    from = to;
  }
  TEST_ASSERT_DOUBLE_WITHIN(11,row.accum1[0],sent);
}
// What happens in the hour. clears: which one.
static void inTheHour(){
  static Reader r;
  static Meter other(r,false);
  static Meter m(r,false);
  damage(r);
  m.boot();
  switch(clears){
    case 0:                                        // repaired after 50 minutes
      // An earlier one, another log, and what a cut rename leaves.
      for(auto name : {"/iotawatt/histlog.log.damaged-1700000000","/iotawatt/histlog.log.damaged-1600000000","/iotawatt/iotalog.log.damaged-1710000000","/iotawatt/histlog.log.damaged-1720000000"}){
        SdMedia::Fat f;
        TEST_ASSERT_TRUE(f.open(name,O_RDWR | O_CREAT | O_EXCL));
        if(!strstr(name,"-172")) TEST_ASSERT_EQUAL(1,f.write((const uint8_t*)"x",1));
        TEST_ASSERT_TRUE(f.close());
        advance(1);                                // SdFat makes the short names from micros()
      }
      m.run(3000); stillHeld();
      damage(r,true);
      m.run(130);
      m.good(30);
      TEST_ASSERT_EQUAL_UINT32(1700000000,IotaLog::damagedHistory);
      TEST_ASSERT_EQUAL(0,m.logged("damaged"));
      return;
    case 1:                                        // damaged and unreadable: no limit
      r.fat.bad.insert(historyAt + 100 - badSlot);
      m.run(9000); stillHeld();
      r.fat.bad.clear();                           // now it is only damaged. The next scan can be 10 minutes away
      m.run(3400); stillHeld();
      m.run(1100);
      return fromZero();
    case 2:                                        // unreadable for two hours of it: they don't count
      m.run(2400); stillHeld();
      r.fat.bad.insert(historyAt + 100);
      m.run(7200); stillHeld();
      r.fat.bad.clear();
      m.run(900); stillHeld();
      m.run(1000);
      return fromZero();
    case 3:                                        // read-only
      m.run(1800);
      r.fat.readOnly = true; SdMedia::rejected();
      m.run(5400);
      TEST_ASSERT_TRUE(SdMedia::blocked);
      TEST_ASSERT_TRUE(called("histlog.log"));
      TEST_ASSERT_FALSE(logHold.active());
      r.fat.readOnly = false;
      m.run(1500); stillHeld(0,2); // A second wait after the read-only hour.
      TEST_ASSERT_TRUE(logHold.active());
      m.run(700);
      return fromZero();
    case 4:                                        // gone for a while
      m.run(1800);
      r.absent = true;
      m.run(150);
      r.absent = false;
      m.run(1500); stillHeld();
      m.run(500);
      return fromZero();
    case 8:                                        // it answers, but doesn't read
      m.run(1800);
      r.readFailed = true;
      m.run(3000);
      r.readFailed = false;
      m.run(1500); stillHeld(ESP.restarts);
      return;
    case 5: {                                      // another card, damaged too: its own hour
      m.run(3000); stillHeld();
      uint8_t both[sizeof image];
      memcpy(both,image,sizeof both);
      TEST_ASSERT_EQUAL(sizeof both,pwrite(other.disk.fd,both,sizeof both,off_t(historyAt)*512));
      hostLog.clear();
      IotaLog::damagedHistory = 1700000000;        // on the first card
      SdMedia::quiesce();
      r.fat.image = other.disk.fd;
      m.run(60);
      TEST_ASSERT_TRUE(hasSD);
      TEST_ASSERT_EQUAL_UINT32(0,IotaLog::damagedHistory);
      inputChannel[0]->active(true); inputChannel[0]->_type = channelTypePower;
      m.run(3000); stillHeld(0,0); // No break of three minutes between the two waits.
      TEST_ASSERT_TRUE(logHold.active());
      damage(r,true);                              // then its History is repaired
      m.run(130);
      IotaLogRecord row;
      TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
      TEST_ASSERT_DOUBLE_WITHIN(200,total + 3130,row.accum1[0]);
      r.fat.image = m.disk.fd;                     // the first card is as it was
      damage(r);
      return;
    }
    case 6:                                        // the rename fails: try again, and let the watchdog restart
      m.run(3400);
      SD.failRename = true;
      m.run(staged ? 700 : 300); stillHeld(staged);
      SD.failRename = false;
      if(staged) return;
      m.run(200);
      return fromZero();
    case 7:                                        // one write of the rename or the new files is refused
      m.run(3500); stillHeld();
      while(!m.logged("damaged log saved") && r.fat.trace.size()){ r.fat.trace.clear(); m.run(5); if(monotonicMillis() > 3590000) break; }
      r.fat.failWriteAfter = cut;
      m.run(1500);
      return fromZero();
  }
}
static void copyDisk(int from, int to){
  std::vector<uint8_t> all(8*1024*1024);
  TEST_ASSERT_EQUAL(all.size(),pread(from,all.data(),all.size(),0));
  TEST_ASSERT_EQUAL(all.size(),pwrite(to,all.data(),all.size(),0));
}
static Disk* kept165;
// The first boot: a restart after 50 minutes, or no write lands from the cut-th on.
static void beforeRestart(){
  static Reader r;
  static Meter m(r,false);
  damage(r);
  m.boot();
  m.run(staged ? 3500 : 3000); stillHeld();
  static auto gate = r.fat.gate;
  if(staged){
    r.fat.gate = [](bool write){ return (!write || cut-- > 0) && gate(write); };
    m.run(200);
  }
  copyDisk(r.fat.image,kept165->fd);
}
static void afterRestart(){
  static Reader r;
  static Meter m(r,false);                         // the same layout
  damage(r);
  r.mount(*kept165);
  const bool old = called("histlog.log");
  m.boot();
  if(old){
    m.run(3400); stillHeld();
    m.run(500);
    return fromZero();
  }
  m.run(300);                                      // the first boot had started from zero
  TEST_ASSERT_TRUE(called("histlog.log.damaged-") && Current_log.isOpen() && History_log.isOpen());
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  TEST_ASSERT_LESS_THAN(4100,row.accum1[0]);
  TEST_ASSERT_NOT_EQUAL(0,IotaLog::damagedHistory);
  TEST_ASSERT_EQUAL(0,ESP.restarts);
}
#define EACH(test) Warp::isolated(test); if(Unity.CurrentTestFailed){ printf("CASE " #test " silence=%u %s fill=%u slot=%d sectors=%u card=%d clears=%u staged=%d away=%d\n",silence,shape ? shape->path : "",shape ? shape->fill : 0,badSlot,count,card,clears,staged,away); return; }
}
static void test_bad_sector_given_up(){
  using namespace BadSector;
  staged = false;
  for(auto& s : tails){
    shape = &s;
    for(unsigned n : {1,2,9,63}) for(uint32_t c : {0,1,2,3,40}) for(bool p : {false,true}){
      if((p && !c) || (n == 63 && s.fill < 720)) continue; // too close to the 64 slots a scan looks at
      count = n; clears = c; staged = p; EACH(backBehind)
    }
    for(uint32_t c : {1,2,14}) for(bool p : {false,true}){ count = 20; clears = c; staged = p; EACH(losesTwice) }
    for(uint32_t c : {0,1,5,40}){ count = 10; clears = c; EACH(landsUnread) }
    for(Card c : {Dead,Drops,Refuses}) for(unsigned n : {1,6}){ card = c; count = n; EACH(cantClear) }
    for(unsigned n : {9,63}) for(int c = 0; c < int(n + 5)/2; ++c){
      if(n == 63 && s.fill < 720) continue;
      count = n; cut = c; EACH(cutWhileClearing)
    }
  }
  for(auto& s : shapes) if(s.size == 256) for(unsigned n : {1,30,63,64,65}){ shape = &s; count = n; EACH(tooNew) }
  for(Card c : {Heals,Dead}){ card = c; EACH(bothGivenUp) }
  for(bool h : {false,true}) for(uint32_t laps : {1,2,4}) for(unsigned pad : {0,48}) for(int at : {-70,-3,-2,-1,0,1,2,5,40,62,63,64,1000}) for(unsigned n : {1,4,31,32}){
    if(laps == 1 && pad) continue;
    staged = h; clears = laps; hugePad = pad; badSlot = at; count = n;
    EACH(fullRing)
  }
}
static void test_bad_sector_boundaries(){
  using namespace BadSector;
  count = 9;
  for(auto& s : tails) for(uint32_t n : {0,1,2,3}) for(int c = 1; c < 9; ++c){ shape = &s; staged = n; clears = n; cut = c; EACH(shortFault) }
  static const Shape longs[] = {{IOTA_CURRENT_LOG_PATH,256,5,0,1000},{IOTA_CURRENT_LOG_PATH,256,5,24,1001},{IOTA_HISTORY_LOG_PATH,256,60,0,2000},{IOTA_HISTORY_LOG_PATH,256,60,0,2001}};
  for(auto& s : longs) for(unsigned n : {1,4,20}) for(uint32_t c : {1,3,30}) for(bool p : {false,true}){ shape = &s; count = n; clears = c; staged = p; EACH(longer) }
  for(unsigned n : {1,2,6}){ shape = &longs[1]; count = n; EACH(wrapsEarly) }
  shape = &shapes[0];
  EACH(tooFarAround)
  shape = &longs[1];
  EACH(deadStart)
  for(auto& s : shapes) if(s.size == 256){ shape = &s; EACH(hoursFall) }
  for(int i : {2,3,5}){ shape = &shapes[i]; EACH(halfCleared) }
}
static void test_bad_sector_silent_card(){
  using namespace BadSector;
  for(unsigned ms : {10,30,100,300,1000}){
    silence = ms;
    for(unsigned n : {1,4,32}) for(Card c : {Heals,Dead,Refuses}){ if(n == 32 && ms == 1000) continue; count = n; card = c; EACH(lostForGood) }
    for(bool s : {false,true}) for(Card c : {Heals,Dead,Refuses}){ staged = s; card = c; EACH(newestSector) }
    for(bool s : {false,true}) for(Card c : {Dead,Refuses}){ staged = s; card = c; EACH(setAsideWhileRunning) }
    for(Card c : {Heals,Dead}){ card = c; EACH(bothGivenUp) }
    for(Card c : {Heals,Dead,Refuses}){ card = c; EACH(historySector) }
    for(auto& s : tails){ shape = &s; EACH(failsOnce) EACH(failsTwice) }
    shape = nullptr;
  }
  for(unsigned ms : {1000,5000,20000,600000}) for(uint32_t in : {0,1}) for(int c = 1; c < (in ? 9 : 14); ++c){
    silence = ms; clears = in; cut = c; count = 4;
    EACH(awayForAWhile)
  }
  silence = 0;
}
static void test_damaged_history(){
  using namespace BadSector;
  count = 40;
  EACH(endsAfterAnHour)
  count = 101;
  EACH(endsAfterAnHour)
  count = 40;
  for(int at : {0,20}){ clears = 1; badSlot = at; EACH(inTheHour) }
  for(uint32_t c : {0,2,3,4,5,8}){ clears = c; EACH(inTheHour) }
  for(bool s : {false,true}){ staged = s; clears = 6; EACH(inTheHour) }
  for(uint32_t c : {0,1,2}) for(int n = 0; n < 6; ++n){ clears = c; cut = n; EACH(zeroRowFails) }
  for(unsigned n : {1,32}){ count = n; EACH(readOnlyTail) }
  for(unsigned n : {1,8,31,32}){ count = n; EACH(permanentHistoryTail) }
  count = 40;
  for(bool c : {false,true}) for(int t : {200,320,340,400}) for(uint32_t o : {0,1}){ staged = c; badSlot = t; clears = o; EACH(readOnlyWait) }
  staged = false;
  for(int c = 0; c < 14; ++c){ clears = 7; cut = c; EACH(inTheHour) }
  for(int c = -1; c < 14; ++c){                    // -1: only a restart
    staged = c >= 0; cut = c;
    kept165 = new Disk;
    EACH(beforeRestart)
    EACH(afterRestart)
    delete kept165;
  }
  staged = false;
}
static void test_bad_sector_stock_ring(){
  using namespace BadSector;
  for(int at : {0,50,100,101}) for(unsigned n : {1,8,128}) for(Card c : {Heals,Dead,Refuses}){
    if(!at && n == 128 && c != Heals) continue; // set aside before any write
    badSlot = at; count = n; card = c; runFor = (at ? 800 : 3000) + 12*n;
    EACH(stockRing)
  }
  badSlot = 400; count = 8192; card = Heals; runFor = 3600; // into a 4 MB erase block
  EACH(stockRing)
}
static void test_bad_sector_newest(){
  using namespace BadSector;
  for(bool s : {false,true}) for(Card c : {Heals,Dead,Refuses}){ staged = s; card = c; EACH(newestSector) }
  card = Dead;
  for(unsigned n : {1,2,4,32,34,200}) for(uint32_t c : {0,1,2,3,8,20,61,300}) for(bool s : {false,true}){
    if(s && (n == 1 || c > 8)) continue;
    count = n; clears = c; staged = s;
    EACH(returning)
  }
  for(unsigned n : {1,2,32,40,300}) for(Card c : {Heals,Dead,Refuses}){ count = n; card = c; EACH(lostForGood) }
  EACH(backAtLast)
}
static void test_bad_sector_unreadable_current(){
  using namespace BadSector;
  staged = false;
  for(auto at : {std::make_pair(0u,4u),{0u,300u},{turn - 10,2u},{year + padding - 130,65u},{3153585u,129u}}){ badSlot = at.first; count = at.second; EACH(newestReadable) }
  for(bool s : {false,true}) for(auto a : {Never,Clears,Sick}){ staged = s; count = s ? 40 : (year + padding)/2; away = a; EACH(unreadableCurrent) }
  for(bool s : {false,true}) for(Card c : {Dead,Refuses}){ staged = s; card = c; EACH(setAsideWhileRunning) }
  for(bool s : {false,true}){ staged = s; EACH(asideFails) }
  for(auto a : {Never,Clears}){ away = a; EACH(sickWhileWaiting) }
  EACH(pendingThroughDropouts)
  EACH(oddRing)
  EACH(receipt)
  for(uint32_t c : {4,600}){ clears = c; EACH(justWrapped) }
  EACH(readOnlyFirst)
  EACH(readOnlyCurrent)
  for(bool s : {false,true}){ staged = s; EACH(bothUnreadable) }
}
static void test_bad_sector_integration(){
  using namespace BadSector;
  for(auto a : {Never,Clears}) for(Card c : {Heals,Dead,Refuses}){ away = a; card = c; EACH(rebuilt) }
  for(bool s : {false,true}){ staged = s; EACH(integrationKeepsWait) }
  EACH(asideBetweenRows)
}
static void test_bad_sector_history(){
  using namespace BadSector;
  for(Card c : {Heals,Dead,Refuses}){ card = c; EACH(historySector) }
  staged = false;
  for(auto a : {Never,Clears,Sick}){ away = a; EACH(historyBehind) }
  staged = true; away = Never; EACH(historyBehind)
  EACH(historyReplaced)
  EACH(waitEndsWithCard)
  for(bool s : {false,true}) for(unsigned n : {1,2}) for(uint32_t c : {1,20,90,400,900}){ staged = s; count = n; clears = c; EACH(historyTail) }
}

// The whole-sector write is the only nothrow array allocation it tests.
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return BadSector::noHeap ? nullptr : ::operator new[](n); }
