#pragma once
// Run the real scheduler, logger, fence and recovery service over the
// pinned FAT implementation. Only the transport, CID and setup hooks are
// synthetic. Independent descriptors, not a byte-store mirror, hold the cards.
static constexpr int pin_CS_ADC0 = 0, pin_CS_ADC1 = 2, pin_CS_SDcard = 15;
static constexpr int LED_SD_INIT_FAILURE = 0, LED_BAD_CONFIG = 1;
static struct { void detach(){} } Led_timer;
static void startSDServices(bool){}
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
static struct { void end(){} } *PVoutput;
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
      return write ? r.sectorGuard(true) : SdMedia::readable(&r);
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
  bool readCID(uint32_t* cid) override { advance(cidCost); *cid = fat.image; return !absent; }
  void discardCache() override { fat.discardCache(); }
  bool flushed() override { return fat.flushed(); }
  bool readFailed = false;
  bool probeRead() override { return !readFailed && fat.probeRead(); }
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

// #165: no usable Current, and a History that can't be read. Its first
// sector and size identify the file whatever it is called.
namespace Image {
static constexpr uint32_t rows = 200, extent = rows/2, oldWh = 500000;
static Disk* card;
static uint32_t historyAt;
static bool named(uint32_t sector, const char* name, unsigned* names = nullptr){
  SdMedia::Fat dir, e;
  char found[40];
  bool hit = false;
  TEST_ASSERT_TRUE(dir.open("/iotawatt",O_RDONLY));
  while(e.openNext(&dir)){
    if(e.firstSector() == sector && e.fileSize() == rows*256 && e.getName(found,sizeof found)){
      hit |= !strncmp(found,name,strlen(name));
      if(names) ++*names;
    }
    TEST_ASSERT_TRUE(e.close());
  }
  return hit && dir.close();
}
// Rows 60 s apart ending now, a kilowatt-hour total in input 0.
static uint32_t fill(const char* path, IotaLog& log, uint32_t interval, uint32_t wh){
  TEST_ASSERT_EQUAL(0,log.begin(path));
  IotaLogRecord row;
  for(uint32_t i=0; i<rows; ++i){
    row.UNIXtime = epoch - interval*(rows-i);
    row.logHours = 100 + i*interval/3600.0;
    row.accum1[0] = wh;
    TEST_ASSERT_EQUAL(0,log.write(&row));
  }
  TEST_ASSERT_EQUAL(0,log.end());
  SdMedia::Fat f;
  TEST_ASSERT_TRUE(f.open(path,O_RDONLY));
  const uint32_t sector = f.firstSector();
  TEST_ASSERT_TRUE(f.close());
  return sector;
}
static void prepare(Reader& r, Disk& disk){
  r.mount(disk);
  IotaLog history(256,60,3652,0);
  historyAt = fill(IOTA_HISTORY_LOG_PATH,history,60,oldWh);
}
static void meter(){
  static IotaInputChannel power(0);
  static IotaInputChannel* channels[] = {&power};
  integrations = new ScriptSet;
  power.active(true); power._type = channelTypePower;
  maxInputs = 1; inputChannel = channels;
  hostLog.clear();
  NewService(dataLog,T_datalog); NewService(historyLog,T_history); NewService(SdRecovery::dispatch);
}
static void run(unsigned seconds){
  for(unsigned i=0; i<4*seconds; ++i){ advance(250); loop(); if(i%40==39) Boot::supervise(); }
}
static unsigned logged(const char* text){
  return std::count_if(hostLog.begin(),hostLog.end(),[&](auto& l){ return l.find(text) != l.npos; });
}
static IotaLogRecord newest(){
  IotaLogRecord row;
  TEST_ASSERT_TRUE(Current_log.isOpen());
  TEST_ASSERT_EQUAL(0,Current_log.readSerial(&row,Current_log.lastSerial()));
  TEST_ASSERT_UINT32_WITHIN(5,UTCtime(),row.UNIXtime);
  return row;
}
static void held(){
  TEST_ASSERT_EQUAL_UINT32(0,Current_log.fileSize());
  TEST_ASSERT_TRUE(named(historyAt,"histlog.log"));
  TEST_ASSERT_FALSE(named(historyAt,"histlog.log.damaged-"));
}
}

static void test_history_hold_ends(){
  static bool readable; // junk that reads back, or sectors that don't
  for(bool junk : {false,true}){
    readable = junk;
    Warp::isolated([]{
      using namespace Image;
      Disk disk;
      static Reader r;
      prepare(r,disk);
      // An earlier History, another log, and what a cut rename leaves.
      for(auto name : {"/iotawatt/histlog.log.damaged-4200000000","/iotawatt/iotalog.log.damaged-4210000000",
                       "/iotawatt/histlog.log.damaged-4220000000"}){
        SdMedia::Fat f;
        TEST_ASSERT_TRUE(f.open(name,O_RDWR|O_CREAT|O_EXCL));
        if(!strstr(name,"422")) TEST_ASSERT_EQUAL(1,f.write((const uint8_t*)"x",1));
        TEST_ASSERT_TRUE(f.close());
      }
      const uint32_t bad = historyAt + extent - 40;
      if(!readable){ r.fat.badFrom = bad; r.fat.badCount = 40; }
      else for(uint32_t i=0; i<40; ++i){
        uint8_t junk[512]; memset(junk,0xa5,sizeof junk);
        TEST_ASSERT_EQUAL(512,pwrite(disk.fd,junk,512,off_t(bad+i)*512));
      }
      step(epoch); meter();
      run(3500);
      held();
      TEST_ASSERT_EQUAL(LogHealth::Stalled,logHealth().storage);
      run(400);
      const auto row = newest();
      TEST_ASSERT_DOUBLE_WITHIN(5,3900,row.accum1[0]); // metered through the hold
      TEST_ASSERT_DOUBLE_WITHIN(5,3900,row.logHours*3600);
      TEST_ASSERT_EQUAL(LogHealth::Recording,logHealth().storage);
      TEST_ASSERT_EQUAL(0,ESP.restarts);
      TEST_ASSERT_EQUAL(1,logged("Energy totals restart from zero"));
      unsigned names = 0;
      TEST_ASSERT_TRUE(named(historyAt,"histlog.log.damaged-",&names));
      TEST_ASSERT_EQUAL(1,names);
      TEST_ASSERT_EQUAL_UINT32(4200000000u,IotaLog::damagedHistory);
      TEST_ASSERT_TRUE(History_log.isOpen() && History_log.lastKey() > epoch);
    });
  }
}

static void test_history_hold_recovers(){
  static uint32_t from, count, wait;
  auto recovers = [](uint32_t first, uint32_t n, uint32_t seconds){
    from = first; count = n; wait = seconds;
    Warp::isolated([]{
      using namespace Image;
      Disk disk;
      static Reader r;
      prepare(r,disk);
      r.fat.badFrom = historyAt + from; r.fat.badCount = count;
      step(epoch); meter();
      if(wait){
        run(wait);
        held();
        r.fat.badCount = 0;
        run(65);
      } else run(20);
      TEST_ASSERT_DOUBLE_WITHIN(5,oldWh + monotonicMillis()/1000,newest().accum1[0]);
      TEST_ASSERT_EQUAL(0,logged("restart from zero"));
      TEST_ASSERT_EQUAL(0,ESP.restarts);
      TEST_ASSERT_NULL(hold.file); // the next fault gets its own hour
    });
  };
  recovers(0,40,0);                    // the start alone, with a good end
  recovers(0,60,0);
  recovers(Image::extent-40,40,1800);  // errors that clear after 30 minutes
  recovers(0,Image::extent,1800);
}

// Two hours of failed scans, but never an hour of proof against the file.
static void test_history_hold_needs_a_working_card(){
  static int fault;
  for(fault=0; fault<6; ++fault) Warp::isolated([]{
    using namespace Image;
    Disk disk, other;
    static Reader r;
    if(fault == 5) prepare(r,other);
    prepare(r,disk);
    r.fat.badFrom = historyAt; r.fat.badCount = extent;
    step(epoch); meter();
    run(20);
    held();
    switch(fault){
      case 0: r.readFailed = true; break;             // answers, but reads nothing
      case 1: r.absent = true; break;
      case 2: inputChannel[0]->active(false); break;  // no scans at all
      case 3: r.fat.readOnly = true; SdMedia::rejected(); break;
      case 4:                                         // a remount between any two scans
        for(int i=0; i<240; ++i){
          run(30);
          Current_log.detachMedia(false); History_log.detachMedia(false);
          SdMedia::advanceGeneration();
          SdMedia::resumed = SdMedia::generation;
        }
        return held();
      case 5:                                         // another card starts over
        run(3000);
        r.fat.image = other.fd;
        run(3000);
        TEST_ASSERT_TRUE(SdMedia::medium > 1);
        return held();
    }
    run(3000);
    TEST_ASSERT_LESS_THAN(120000,hold.ms);
    run(4200);
    r.readFailed = r.absent = r.fat.readOnly = false;
    inputChannel[0]->active(true);
    if(!hasSD || SdMedia::blocked) run(120);
    TEST_ASSERT_TRUE(SdMedia::canWrite());
    run(130); // two more scans
    held();
    // Even after the hour, a sick card is no reason to give up on the file.
    hold.ms = HoldLimit;
    if(fault == 0) r.readFailed = true;
    else SdMedia::ioFault = true;
    SdRecovery::retryAt = UINT64_MAX;
    for(int i=0; i<130; ++i){ advance(1000); dataLog(serviceQueue); }
    held();
  });
}

// The scan passes, then its last row can't be read. Scan again, don't wait.
static void test_seed_tail_lost_after_open(){
  static bool current;
  for(bool c : {false,true}){
    current = c;
    Warp::isolated([]{
      using namespace Image;
      Disk disk;
      static Reader r;
      prepare(r,disk);
      uint32_t at = historyAt;
      if(current){
        IotaLog log;
        at = fill(IOTA_CURRENT_LOG_PATH,log,5,oldWh);
      }
      IotaLog& log = current ? Current_log : History_log;
      TEST_ASSERT_EQUAL(0,log.begin(current ? IOTA_CURRENT_LOG_PATH : IOTA_HISTORY_LOG_PATH));
      const uint32_t tail = at + extent - 1;
      if(!current){ r.fat.badFrom = tail; r.fat.badCount = 1; }
      else {
        uint8_t junk[512]; memset(junk,0xa5,sizeof junk);
        TEST_ASSERT_EQUAL(512,pwrite(disk.fd,junk,512,off_t(tail)*512));
      }
      r.fat.discardCache();
      step(epoch); meter();
      run(20);
      TEST_ASSERT_FALSE(logFailed);
      TEST_ASSERT_DOUBLE_WITHIN(5,oldWh + 20,newest().accum1[0]);
    });
  }
}

// A failed read can take a second. Bound them, however large the damage.
static void test_unreadable_start_is_bounded(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    static Reader r;
    static unsigned reads;
    r.mount(disk);
    static auto gate = r.fat.gate;
    r.fat.gate = [](bool write){ reads += !write; return gate(write); };
    for(uint32_t size : {256,32}){
      const char* path = size == 256 ? "/big.log" : "/small.log";
      const uint32_t n = size == 256 ? 800 : 6400;
      IotaLog log(size,5,3652,0);
      TEST_ASSERT_EQUAL(0,log.begin(path));
      IotaLogRecord row;
      for(uint32_t i=0; i<n; ++i){ row.UNIXtime = epoch+5*i; TEST_ASSERT_EQUAL(0,log.write(&row)); }
      TEST_ASSERT_EQUAL(0,log.end());
      SdMedia::Fat f;
      TEST_ASSERT_TRUE(f.open(path,O_RDONLY));
      r.fat.badFrom = f.firstSector();
      TEST_ASSERT_TRUE(f.close());
      auto open = [&](uint32_t bad){
        r.fat.badCount = bad;
        r.fat.discardCache();
        reads = 0;
        const int rc = log.begin(path,nullptr,IotaLog::PreserveBaseline);
        if(!rc) TEST_ASSERT_EQUAL(n-1,log.lastSerial());
        if(!rc) log.end();
        r.fat.badCount = 0;
        return rc;
      };
      TEST_ASSERT_EQUAL(0,open(0));
      TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,open(400));   // nothing answers
      TEST_ASSERT_LESS_THAN(20,reads);
      TEST_ASSERT_EQUAL(IotaLog::IO_ERROR,open(150));   // too much for one visit
      TEST_ASSERT_LESS_THAN(250,reads);
      // Integration logs keep their own retry budget.
      TEST_ASSERT_EQUAL(size == 256 ? IotaLog::OK : IotaLog::IO_ERROR,open(40));
    }
  });
}

// Put the two directory entries in different sectors, stop every write from
// the nth on, then boot again. Both logs must be the old or the new state.
static void test_history_hold_power_cut(){
  using namespace Image;
  static int cut;
  static unsigned moved;
  for(cut=0; cut<8; ++cut){
    card = new Disk;
    Warp::isolated([]{
      static Reader r;
      prepare(r,*card);
      for(int i=0; i<24; ++i){
        char name[32]; snprintf(name,sizeof name,"/iotawatt/F%07d.DAT",i);
        SdMedia::Fat f;
        TEST_ASSERT_TRUE(f.open(name,O_RDWR|O_CREAT|O_EXCL) && f.close());
      }
      r.fat.badFrom = historyAt; r.fat.badCount = extent;
      step(epoch); meter();
      run(20);
      hold.ms = HoldLimit;
      static auto gate = r.fat.gate;
      r.fat.gate = [](bool write){ return (!write || cut-- > 0) && gate(write); };
      run(60);
    });
    Warp::isolated([]{
      static Reader r;
      r.mount(*card);
      SdMedia::Fat dir, e; // the harness knows the sector only in the first child
      TEST_ASSERT_TRUE(dir.open("/iotawatt",O_RDONLY));
      while(e.openNext(&dir)){ if(e.fileSize() == rows*256) historyAt = e.firstSector(); e.close(); }
      TEST_ASSERT_TRUE(historyAt && dir.close());
      r.fat.badFrom = historyAt; r.fat.badCount = extent;
      const bool old = named(historyAt,"histlog.log");
      step(epoch+200); meter();
      run(20);
      if(SdMedia::exists(IOTA_HISTORY_LOG_PATH) && !Current_log.fileSize()){ hold.ms = HoldLimit; run(60); }
      TEST_ASSERT_TRUE(old || newest().accum1[0] < 100);
      run(200);
      TEST_ASSERT_TRUE(newest().accum1[0] < 400);
      unsigned names = 0;
      TEST_ASSERT_TRUE(named(historyAt,"histlog.log.damaged-",&names));
      TEST_ASSERT_LESS_OR_EQUAL(2,names); // the same bytes, never a second file
      TEST_ASSERT_TRUE(History_log.isOpen() && History_log.lastKey() > epoch);
    });
    delete card;
  }
}

// A refused rename leaves History alone for another hour, then tries again.
static void test_history_hold_refused(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    static Reader r;
    prepare(r,disk);
    r.fat.badFrom = historyAt; r.fat.badCount = extent;
    step(epoch); meter();
    run(20);
    hold.ms = HoldLimit;
    r.fat.failWriteAfter = 0;
    run(600);
    TEST_ASSERT_TRUE(SdMedia::canWrite());
    TEST_ASSERT_EQUAL(1,SdMedia::remounts);
    held();
    run(3600);
    TEST_ASSERT_DOUBLE_WITHIN(5,4220,newest().accum1[0]);
    TEST_ASSERT_TRUE(named(historyAt,"histlog.log.damaged-"));
    TEST_ASSERT_EQUAL(0,ESP.restarts);
  });
}

static void test_unreadable_current_falls_back(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    static Reader r;
    prepare(r,disk);
    {
      IotaLog current;
      r.fat.badFrom = fill(IOTA_CURRENT_LOG_PATH,current,5,oldWh);
      r.fat.badCount = extent + 6; // and its padding
    }
    step(epoch); meter();
    run(3500);
    TEST_ASSERT_FALSE(Current_log.isOpen());
    TEST_ASSERT_TRUE(SdMedia::exists(IOTA_CURRENT_LOG_PATH));
    run(400);
    TEST_ASSERT_DOUBLE_WITHIN(5,oldWh + 3900,newest().accum1[0]);
    TEST_ASSERT_TRUE(History_log.isOpen());
    TEST_ASSERT_EQUAL(epoch - 60*rows,History_log.firstKey());
    TEST_ASSERT_EQUAL(0,logged("restart from zero"));
    TEST_ASSERT_EQUAL(0,IotaLog::damagedHistory);
    TEST_ASSERT_EQUAL(0,ESP.restarts);
  });
}

// The check drops the cache, so another writer's half sector must land first.
static void test_health_check_keeps_dirty_data(){
  Warp::isolated([]{
    using namespace Image;
    Disk disk;
    static Reader r;
    r.mount(disk);
    TEST_ASSERT_TRUE(SdMedia::healthy());
    SdMedia::Fat f;
    TEST_ASSERT_TRUE(f.open("/half.dat",O_RDWR|O_CREAT|O_EXCL));
    TEST_ASSERT_EQUAL(5,f.write((const uint8_t*)"hello",5));
    TEST_ASSERT_FALSE(SdMedia::healthy());
    TEST_ASSERT_TRUE(SdMedia::healthy());
    uint8_t back[5];
    TEST_ASSERT_TRUE(f.seekSet(0));
    TEST_ASSERT_EQUAL(5,f.read(back,5));
    TEST_ASSERT_EQUAL_MEMORY("hello",back,5);
    SdMedia::ioFault = true;
    TEST_ASSERT_FALSE(SdMedia::healthy());
  });
}
