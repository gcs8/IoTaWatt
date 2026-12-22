// Exercise the generated device driver with a scripted shared SPI bus.
// Separate TU: SdFat and the firmware shim have conflicting Arduino types.
#ifdef IOTA_TEST_SDFAT
#include <unity.h>
#include <deque>
#include <Arduino.h>
#define ARDUINO 10813
#define SPI_DRIVER_SELECT 3
#define SD_CHIP_SELECT_MODE 2
struct Print{};
struct Stream{};
#include "SdSpiCard.cpp"

static bool high=true;
void sdCsInit(SdCsPin_t){}
void sdCsWrite(SdCsPin_t,bool level){ high=level; }
struct Bus : SdSpiBaseClass {
  uint32_t rate=0; int idle=0, attempts=0, poll=0, cmd=0, remain=0;
  bool busy=false, active=false;
  int readyAt=3;
  uint64_t busyUntil=0;
  std::deque<uint8_t> data;
  void activate() override{TEST_ASSERT_TRUE(!active); active=true;}
  void deactivate() override{TEST_ASSERT_TRUE(active && high); active=false;}
  void begin(SdSpiConfig) override{}
  void setSckSpeed(uint32_t v) override {rate=v;}
  uint32_t subMs = 0;
  void cost(){
    const auto us = 8000000/rate;
    hostMicros += us;
    subMs += us;
    hostMillis += subMs/1000;
    subMs %= 1000;
  }
  uint8_t receive() override {
    if(hostMillis < busyUntil){ ++hostMillis; hostMicros += 1000; return 0; }
    cost(); if(busy) return 0; if(data.empty()) return 255;
    uint8_t v=data.front(); data.pop_front(); return v;
  }
  uint8_t receive(uint8_t*b,size_t n) override { memset(b,1,n);return 0; }
  void send(uint8_t b) override {
    cost(); if(high){if(!attempts && b==255) idle++;return;}
    if(cmd==24 && !remain && b==254) return; // start-of-block token
    if(!remain){ if(b!=255){cmd=b&63;remain=5;}return; }
    if(--remain) return;

    data.push_back(255);
    if(cmd==0){TEST_ASSERT_TRUE(idle>=10);attempts++;data.push_back(attempts==1?255:1);}
    else if(cmd==8){data.insert(data.end(),{1,0,0,1,170});}
    else if(cmd==55) data.push_back(1);
    else if(cmd==41) data.push_back(++poll<readyAt?1:0);
    else if(cmd==58) data.insert(data.end(),{0,192,0,0,0});
    else if(cmd==10) data.insert(data.end(),{0,254,255,255});
    else if(cmd==24) data.push_back(0);
    else TEST_ASSERT_TRUE(false);
  }
  void send(const uint8_t*,size_t n) override{
    TEST_ASSERT_TRUE(cmd==24 && n==512);
    data.push_back(5); // DATA_RES_ACCEPTED
  }
};

static Bus bus;
static DedicatedSpiCard card;
bool scriptedBegin(uint32_t hz, bool stuck, int readyAt){
  bus.busy = stuck;
  bus.readyAt = readyAt;
  bool result = card.begin(SdSpiConfig(15, SHARED_SPI, hz, &bus));
  TEST_ASSERT_TRUE(high && !bus.active);
  TEST_ASSERT_EQUAL(!result, bool(card.errorCode()));
  return result;
}
int scriptedPolls(){ return bus.poll; }
// Replay the last accepted image write and its busy interval through the
// actual CMD24 -> CMD10 path, including the generated driver's deadlines.
bool scriptedReady(uint64_t until){
  if(until){
    uint8_t sector[512]{};
    TEST_ASSERT_TRUE(card.writeSector(1,sector));
    bus.busyUntil = until;
  }
  cid_t cid;
  return card.readCID(&cid);
}
#endif
