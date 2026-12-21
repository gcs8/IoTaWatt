#pragma once
// Run the real scheduler, logger, fence and recovery service over the
// pinned FAT implementation. Only the transport, CID and setup hooks are
// synthetic. Independent descriptors, not a byte-store mirror, hold the cards.
static constexpr int pin_CS_ADC0 = 0, pin_CS_ADC1 = 2, pin_CS_SDcard = 15;
static constexpr int LED_SD_INIT_FAILURE = 0, LED_BAD_CONFIG = 1;
static struct { void detach(){} } Led_timer;
static void startSDServices(bool){}
static int authLoads, configLoads;
static void authRetryAfterMount(bool fresh){ if(fresh && hasSD) ++authLoads; }
static bool loadConfig(bool){ ++configLoads; return true; }
static void webUpdateBegin(){}
static void detachSDUsers(bool){ retireLogServices(); }
static void resumeSDUsers(bool){ NewService(dataLog,T_datalog); }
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
  unsigned stuck = 0, latency = 0;
  std::vector<uint32_t> attempts;
  Reader(){
    hostCard = this;
    fat.gate = [](bool write){
      auto& r = *static_cast<Reader*>(hostCard);
      if(r.latency) advance(r.latency);
      return write ? SdMedia::writable(SdMedia::generation) : SdMedia::readable(&r);
    };
    SDFS.onBegin = [](SDFSConfig config){
      auto& r = *static_cast<Reader*>(hostCard);
      r.attempts.push_back(config.hz);
      if(r.stuck){ --r.stuck; advance(8); return false; }
      return r.fat.remount();
    };
  }
  ~Reader(){ hostCard = nullptr; SDFS.onBegin = nullptr; }
  bool absent = false;
  bool readCID(uint32_t* cid) override { *cid = fat.image; return !absent; }
  void discardCache() override {} // FatPartition::init invalidates on begin; no sync
  bool open(HostHandle& h,const std::string& p,int flags,bool& made,HostHandle* parent) override {
    int n = parent ? fat.openAt(parent->index,p.c_str(),flags) : fat.open(p.c_str(),flags);
    if(n < 0) return false;
    h.card = true; h.index = n; h.dir = fat.isDir(n); h.size = fat.fileSize(n);
    h.pos = fat.curPosition(n); made = flags & HOST_O_EXCL;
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
  bool sync(HostHandle& h) override { return fat.sync(h.index); }
  uint32_t firstSector(const HostHandle& h) override { return fat.firstSector(h.index); }
  uint32_t cursor(HostHandle& h,uint64_t) override {
    uint32_t pos, cluster; fat.fgetpos(h.index,&pos,&cluster); return cluster;
  }
  void setCursor(HostHandle& h,uint64_t p,uint32_t c) override { fat.fsetpos(h.index,p,c); }
  bool remove(const std::string& p) override { return fat.remove(p.c_str()); }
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
  ScriptSet scripts;
  integrations = &scripts;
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
  TEST_ASSERT_EQUAL(8,SdMedia::mhz);
  for(size_t i=before; i<r.fat.trace.size(); ++i) TEST_ASSERT_NOT_EQUAL('W',r.fat.trace[i].kind);
  TEST_ASSERT_TRUE(original == a.bytes() && other == b.bytes());
  for(unsigned i=0; i<24; ++i){ advance(1000); loop(); }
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
  TEST_ASSERT_EQUAL(1,SdMedia::rateHint);
  Reader reboot;
  reboot.mount(replacement ? b : a);
  TEST_ASSERT_EQUAL(8000000,reboot.attempts.at(0));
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
    NewService(SdRecovery::dispatch);
    for(unsigned i=0; i<3; ++i){ LogIO::check(LogIO::Sync,false); advance(5000); }
    r.stuck = 1;
    loop();
    TEST_ASSERT_FALSE(hasSD);
    loop(); // quiesce -> reset
    samplerHealth = {};
    loop(); // stuck 8 MHz
    TEST_ASSERT_EQUAL(2,r.attempts.size());
    TEST_ASSERT_EQUAL(8000000,r.attempts.back());
    loop();
    TEST_ASSERT_EQUAL(8,samplerHealth.maxLoopGapMs);
    r.latency = 8;
    advance(100); loop(); // delayed partition block at 4 MHz
    TEST_ASSERT_EQUAL(4000000,r.attempts.back());
    TEST_ASSERT_FALSE(hasSD);
    r.latency = 0;
    for(int i=0; i<29; ++i){ advance(1000); loop(); }
    TEST_ASSERT_EQUAL(3,r.attempts.size());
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
    TEST_ASSERT_EQUAL(8,SdMedia::mhz);
    TEST_ASSERT_EQUAL(8000000,SdSlice::speed);
    Boot::begin(Boot::PowerOn,"warp");
    TEST_ASSERT_EQUAL(0,SdMedia::rateHint);
  });
}
