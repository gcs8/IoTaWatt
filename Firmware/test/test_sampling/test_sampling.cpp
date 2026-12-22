#include <unity.h>
// Drive the real acquisition loop at the FIFO boundary. One V/I pair per
// 26 us; the I conversion sits midway between consecutive voltage reads.
#include "host_config_deps.h"
#include "jsonSplit.cpp"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "setConfig.cpp"
#include "messageFile.h"
#include "iotaInputChannel.cpp"
#define IotaWatt_h
#include "samplePower.h"
#define WDT_FEED() ((void)0)
constexpr int ADC_BITS=12, ADC_RANGE=4096, Vadj_3=13, MAX_SAMPLES=1000;
constexpr int SPILMISO=8, SPILMOSI=17, SPIMMISO=511, SPIMMOSI=511;
constexpr int SPIBUSY=1<<18, MSBFIRST=1, SPI_MODE0=0, pin_CS_SDcard=15;
float samplesPerCycle;
uint64_t spiSkips, sampleSkips;
uint32_t sumVsq, sumIsq, lastCrossUs, SPI1W0, SPI1U1;
int16_t cycleSamples, samples, Vsample[MAX_SAMPLES], Isample[MAX_SAMPLES];
int word(int a, int b){ return 256*a+b; }

static constexpr unsigned idle=(1<<15)|5;
static unsigned GPO=idle, transfers, jamAt, us, stallAt;
static int transactions, refCode=3200, refPortCode[8], pos, count;
static int volts[MAX_SAMPLES], amps[MAX_SAMPLES];
struct Pin {
  bool high;
  void operator=(unsigned mask){ if(high) GPO|=mask; else GPO&=~mask; }
} GPOS{true}, GPOC{false};
struct SPISettings { SPISettings(int,int,int){} };
struct {
  void beginTransaction(SPISettings){ ++transactions; }
  void endTransaction(){ --transactions; }
} SPI;
struct Command {
  unsigned busy=0;
  uint32_t previousStart=0, minGap=UINT32_MAX;
  bool completeDuringInterrupt=false;
  operator unsigned(){
    const unsigned polled=busy;
    if(busy && completeDuringInterrupt){
      // The first BUSY read is stale by the time the CPU resumes.
      completeDuringInterrupt=false;
      ESP.cycles+=110*(F_CPU/1000000);
      busy=0;
    }
    return polled;
  }
  void operator=(unsigned v){ busy=v; }
  void operator|=(unsigned){
    if(++transfers==jamAt){ busy=SPIBUSY; return; }
    const bool slow=((SPI1U1>>SPILMOSI)&511)==23;
    if(!slow){
      if(transfers > 2) minGap=std::min(minGap,ESP.cycles-previousStart);
      previousStart=ESP.cycles;
    }
    const int port=(SPI1W0>>(slow?0:3))&7;
    const int code=!(GPO&4) ? (refPortCode[port] ? refPortCode[port] : refCode) : port ? amps[pos] : volts[pos];
    SPI1W0=slow ? ((code>>6)<<8)|((code&63)<<18)
                : (code>>11)|(((code>>3)&255)<<8)|((code&7)<<21);
    us+=13;
    if(transfers==stallAt){ us+=3510; pos=(pos+135)%count; }
    if(!slow && !(transfers&1)) pos=(pos+1)%count;
  }
} SPI1CMD;
#define micros() us
#define millis() (uint32_t(hostMillis) + us/1000)
#include "SampleCycle.cpp"
#undef millis
#include "samplePower.cpp"

static IotaInputChannel vt(0), ct(1);
static IotaInputChannel *channels[]={&vt,&ct};
static void wave(int hz=60, int peak=400, double lag=0, double harmonic=0){
  inputChannel=channels;
  vt=IotaInputChannel(0); ct=IotaInputChannel(1);
  vt._type=channelTypeVoltage; ct._type=channelTypePower;
  vt._calibration=10; ct._calibration=25; ct._vmult=1;
  vt._active=ct._active=ct._signed=true;
  count=lround(1e6/(26*hz));
  SPI1CMD=0;
  SPI1CMD.minGap=UINT32_MAX;
  pos=transfers=jamAt=stallAt=us=0;
  GPO=idle; refCode=3200; memset(refPortCode, 0, sizeof refPortCode);
  for(int i=0;i<count;i++){
    const double a=(i-20.25)*2*M_PI/count, b=a+M_PI/count;
    volts[i]=2047+lround(1500*sin(a));
    amps[i]=2047+lround(peak*(sin(b-lag)+harmonic*sin(3*b)));
  }
}

void setUp(){ hostMillis=spiSkips=sampleSkips=pendingFaults=0; hostLog.clear(); wave(); }
void tearDown(){ TEST_ASSERT_EQUAL(0,transactions); }

// Exercise the mount service on the same bus as the real acquisition loop.
namespace sdRecovery {
namespace Boot { static void rememberRate(uint8_t rate){ SdMedia::rateHint = rate; } }
struct serviceBlock;
constexpr int HIGH=1;
static void digitalWrite(int pin, int value){ if(value) GPOS=1u<<pin; else GPOC=1u<<pin; }
static void delay(unsigned long ms){ hostMillis+=ms; }
static bool hasSD, validConfig=true;
static unsigned starts, refreshes;
namespace IotaLog { static bool upstreamCard(){ return false; } }
static void startSDServices(bool){ ++starts; }
static void wifiRefreshName(){ ++refreshes; }
enum Pattern { Off, LED_SD_INIT_FAILURE, LED_BAD_CONFIG };
static Pattern led=LED_SD_INIT_FAILURE;
static struct { void detach(){ led=Off; } } Led_timer;
static void setLedCycle(Pattern p){ led=p; }
static void endLedCycle(){ led=Off; }
#if F_CPU == 80000000L
#define IOTAWATT_XFER
namespace Xfer { static bool selectorOK = true; static bool boot(){ return selectorOK; } }
#endif
#include "sdMount.h"
#ifdef IOTAWATT_XFER
#undef IOTAWATT_XFER
static void bad_selector_unmounts(){
  SdMedia::phase = SdMedia::Offline;
  SDFS.onBegin=[](SDFSConfig){ return true; };
  Xfer::selectorOK = false;
  TEST_ASSERT_FALSE(mountSDAt(0));
  TEST_ASSERT_EQUAL(1,SDFS.ends);
  Xfer::selectorOK = true;
}
#endif

static void missing_card_yields_between_rates(){
  SdMedia::phase = SdMedia::Offline;
  static std::vector<uint32_t> rates;
  static bool probing;
  SDFS.onBegin=[](SDFSConfig cfg){
    TEST_ASSERT_EQUAL(pin_CS_SDcard,cfg.cs);
    TEST_ASSERT_TRUE(AdcBus::idle());
    rates.push_back(cfg.hz);
    hostMillis+=5;                       // simulated cost of one synchronous begin
    if(probing && rates.size()==2) return true;
    GPOC=1u<<cfg.cs;                     // even a failed driver leaving SD selected
    return false;
  };
  GPO=0;                                 // start with every chip selected
  TEST_ASSERT_FALSE(mountSD());          // boot still waits after each miss
  TEST_ASSERT_EQUAL(105,hostMillis);
  TEST_ASSERT_EQUAL(1,rates.size());
  TEST_ASSERT_TRUE(AdcBus::idle());
  rates.clear();
  probing = true;
  hostMillis=UINT32_MAX-30000u;
  auto dispatch=[](){
    const auto before=hostMillis;
    const auto next=probeSD(nullptr);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(5,hostMillis-before);
    TEST_ASSERT_TRUE(AdcBus::idle());
    hostMillis+=next;
    return next;
  };
  auto waitForProbe=[&](uint64_t due){
    const auto attempts=rates.size();
    while(hostMillis<due){
      const auto next=dispatch();
      TEST_ASSERT_TRUE(next>=2 && next<=1000);
      TEST_ASSERT_EQUAL(attempts,rates.size());
      TEST_ASSERT_EQUAL(LED_SD_INIT_FAILURE,led);
    }
    TEST_ASSERT_EQUAL_UINT64(due,hostMillis);
  };
  waitForProbe(hostMillis+60000);         // first minute spans millis() wrap
  const auto first=hostMillis;
  for(unsigned i=0;i<2;++i){
    auto next=dispatch();
    TEST_ASSERT_EQUAL(i+1,rates.size());
    TEST_ASSERT_EQUAL(25000000,rates.back());
    if(i==1){ TEST_ASSERT_EQUAL(0,next); break; }
    TEST_ASSERT_FALSE(hasSD);
    TEST_ASSERT_EQUAL(0,starts);
    TEST_ASSERT_EQUAL(SampleOK,sampleCycle(&vt,&ct));
    TEST_ASSERT_EQUAL(0,transactions);
    TEST_ASSERT_EQUAL(LED_SD_INIT_FAILURE,led);
    TEST_ASSERT_TRUE(next>=2 && next<=1000);
    waitForProbe(first+60000);
  }
  TEST_ASSERT_TRUE(hasSD);
  TEST_ASSERT_EQUAL(1,starts);
  TEST_ASSERT_EQUAL(1,refreshes);
  TEST_ASSERT_EQUAL(Off,led);
  SDFS.onBegin=nullptr;
}
static void remount_rechecks_message_chain(){
  SdMedia::phase = SdMedia::Offline;
  SD.reset();
  SDFS.onBegin=[](SDFSConfig){ return true; };
  TEST_ASSERT_TRUE(mountSDAt(0)); // independent of a preceding rejected selector
  auto append=[](){ return MessageFile::append((const uint8_t*)"line",4); };
  auto first = SD.create(IOTA_MESSAGE_LOG_PATH);
  first->size = 1;
  TEST_ASSERT_TRUE(append());
  // Replacement card: same sector number, but a cut left two names on one chain.
  SD.reset();
  auto second = SD.create(IOTA_MESSAGE_LOG_PATH);
  second->sector = first->sector;
  second->size = 1;
  SD.renameAcrossSectors(IOTA_MESSAGE_LOG_PATH,"/iotawatt/iotamsgs.old",1);
  SdMedia::phase = SdMedia::Offline; // fresh boot on replacement card
  TEST_ASSERT_TRUE(mountSDAt(0));
  SDFS.onBegin=nullptr;
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_EQUAL_UINT(1,second->size);
  TEST_ASSERT_TRUE(SD.open("/iotawatt/iotamsgs.alt").readString() == "line");
}
} // namespace sdRecovery

static void bus_exclusion_and_timeout(){
  for(unsigned mask : {1u, 4u, 1u<<15}){
    GPO=idle^mask;
    samplePower(1,0);
    TEST_ASSERT_EQUAL(idle^mask,GPO);
  }
  GPO=idle; SPI1CMD=SPIBUSY;
  samplePower(1,0);
  TEST_ASSERT_EQUAL(SPIBUSY,SPI1CMD.busy);
  TEST_ASSERT_EQUAL(0,transfers);
  TEST_ASSERT_EQUAL(4,spiSkips);
  for(unsigned i : {1u, 2u, 3u}){ // prime, I and V
    wave(); jamAt=i;
    TEST_ASSERT_EQUAL(3,sampleCycle(&vt,&ct));
    TEST_ASSERT_EQUAL(idle,GPO);
    TEST_ASSERT_EQUAL(0,SPI1CMD.busy);
  }
  wave(); jamAt=2;
  TEST_ASSERT_TRUE(samplePhase(0,1)<-900);
  TEST_ASSERT_EQUAL(idle,GPO);
  TEST_ASSERT_EQUAL(8,spiSkips);
  wave(); samplePower(1,0);
  TEST_ASSERT_TRUE(ct.getPower()>590);
  unsigned lastRead=transfers;
  for(unsigned read : {lastRead-1,lastRead}){ // Vref and Iref
    wave(); jamAt=read;
    samplePower(1,0);
    TEST_ASSERT_EQUAL(SampleOK,ct._sampleFault);
    TEST_ASSERT_EQUAL(idle,GPO);
    TEST_ASSERT_EQUAL(0,SPI1CMD.busy);
  }
}

#if F_CPU > 80000000L
static void completed_spi_survives_a_late_deadline_check(){
  GPO=idle^1u;
  SPI1CMD=SPIBUSY;
  SPI1CMD.completeDuringInterrupt=true;
  TEST_ASSERT_TRUE(AdcBus::finish(1u));
  TEST_ASSERT_EQUAL(0,spiSkips);
  TEST_ASSERT_EQUAL(idle,GPO);
}

static void stuck_spi_has_a_wall_time_budget(){
  // Host counter advances one microsecond per read, including across wrap.
  const uint32_t start = ESP.cycles = UINT32_MAX - 20 * (F_CPU / 1000000);
  jamAt=1;
  TEST_ASSERT_EQUAL(SpiBusy,sampleCycle(&vt,&ct));
  TEST_ASSERT_UINT32_WITHIN(3,100,(ESP.cycles-start)/(F_CPU/1000000));
  TEST_ASSERT_EQUAL(idle,GPO);
}
#endif

static void bounded_acquisition(){
#if F_CPU > 80000000L
  const uint32_t perUs = F_CPU / 1000000;
  ESP.cycles = UINT32_MAX - 5 * perUs;
  AdcCadence cadence;
  cadence.start();
  for(unsigned pause : {0u, 500u, 0u}){
    uint32_t before = ESP.cycles;
    ESP.cycles += pause * perUs;
    cadence.start();
    TEST_ASSERT_UINT32_WITHIN(1,pause ? pause : 12,(ESP.cycles-before)/perUs);
  }
#endif
  // The waveform advances by 26 us per pair at both clocks. Check the
  // production start spacing independently on the simulated CPU clock.
  for(int hz=45; hz<=65; ++hz){
    wave(hz);
    TEST_ASSERT_EQUAL(SampleOK,sampleCycle(&vt,&ct));
    TEST_ASSERT_TRUE(samples == count && samples < MAX_SAMPLES);
#if F_CPU > 80000000L
    TEST_ASSERT_EQUAL_UINT32(12*perUs,SPI1CMD.minGap);
#else
    TEST_ASSERT_EQUAL_UINT32(0,SPI1CMD.minGap); // main does not poll ccount
#endif
    wave(hz); stallAt=240;
    TEST_ASSERT_EQUAL(Interrupted,sampleCycle(&vt,&ct));
    TEST_ASSERT_TRUE(samples < MAX_SAMPLES);
  }
  // A second cycle cannot fit. Force exhaustion, including a missed
  // crossing. ASan covers the extra interpolated write and the next pair.
  for(unsigned stall : {0u,240u}){
    wave(50); stallAt=stall;
    TEST_ASSERT_EQUAL(NoVoltage,sampleCycle(&vt,&ct,2));
    TEST_ASSERT_EQUAL(MAX_SAMPLES,samples);
    TEST_ASSERT_EQUAL(idle,GPO);
  }
}

static void reject_faults_without_backfilling(){
  ct.setPower(5000,5000);
  hostMillis=500;
  for(int code : {0,4095,100,3800}){
    refCode=code;
    pos=transfers=0;
    samplePower(1,0);
    TEST_ASSERT_EQUAL(BadAref,ct._sampleFault);
    hostMillis+=100;
    ct.ageBuckets(millis()); // statService / dataLog between failed samples
  }
  TEST_ASSERT_EQUAL(4,sampleSkips);
  GPO=5; reportSampleFaults(); // no message log while SD selected
  TEST_ASSERT_TRUE(hostLog.empty());
  GPO=idle; reportSampleFaults();
  TEST_ASSERT_EQUAL(1,hostLog.size());
  TEST_ASSERT_TRUE(hostLog[0].find("0x0002")!=std::string::npos);
  pos=transfers=0; samplePower(1,0); reportSampleFaults();
  TEST_ASSERT_EQUAL(1,hostLog.size());
  refCode=3200; pos=transfers=0; hostMillis=1000;
  samplePower(1,0);
  TEST_ASSERT_EQUAL(SampleOK,ct._sampleFault);
  double wh=5000.*500/3600000;
  TEST_ASSERT_EQUAL_DOUBLE(wh,ct.dataBucket.wattHrs);
  TEST_ASSERT_EQUAL_DOUBLE(wh,ct.dataBucket.VAHrs);
  hostMillis+=3600000; ct.ageBuckets(millis());
  TEST_ASSERT_EQUAL_DOUBLE(wh+ct.getPower(),ct.dataBucket.wattHrs);
}

static void incomplete_cycle_is_not_a_bias_fault(){
  stallAt=240; // omit 3.51 ms around the positive peak
  TEST_ASSERT_EQUAL(Interrupted,sampleCycle(&vt,&ct));
  transfers=pos=0;
  samplePower(0,0); // voltage retries the interrupted cycle
  TEST_ASSERT_TRUE(vt.getVoltage()>100 && vt._sampleFault==SampleOK);
}

static void busy_visit_holds_energy(){
  ct.setPower(3600,3600);
  hostMillis=500; GPO=5;
  samplePower(1,0);
  hostMillis=1000; ct.setPower(3600,3600);
  TEST_ASSERT_EQUAL_DOUBLE(1,ct.dataBucket.wattHrs);
  TEST_ASSERT_EQUAL(1,spiSkips);
  for(int n=0;n<3;n++) samplePower(1,0);
  TEST_ASSERT_EQUAL(SpiBusy,ct._sampleFault);
}

static void good_cycle_clears_bias_evidence(){
  for(int code : {0,4095,3047}){
    wave(); std::fill_n(amps,count,code);
    samplePower(1,0); pos=transfers=0; samplePower(1,0);
    std::fill_n(amps,count,2047); // one valid cycle must break the streak
    pos=transfers=0; samplePower(1,0);
    std::fill_n(amps,count,code);
    for(int n=1;n<=3;n++){
      hostMillis+=1000; pos=transfers=0;
      samplePower(1,0);
      TEST_ASSERT_EQUAL(n==3 ? BadBias : SampleOK,ct._sampleFault);
      TEST_ASSERT_EQUAL_DOUBLE(0,ct.dataBucket.VAHrs);
    }
  }
}

static void mixed_failures_do_not_renew_the_hold(){
  // R = rail, S = interrupted rail read, D = bus selected by SD.
  for(const char* pattern : {"RRSR", "RSRSR", "RRD"}){
    wave(); ct.setPower(3600,3600);
    std::fill_n(amps,count,4095);
    for(const char* p=pattern; *p; ++p){
      pos=transfers=0; stallAt=*p=='S' ? 240 : 0;
      GPO=*p=='D' ? 5 : idle;
      hostMillis+=1000; samplePower(1,0);
      TEST_ASSERT_EQUAL_MESSAGE(p[1] ? SampleOK : (*p=='D' ? SpiBusy : BadBias),ct._sampleFault,pattern);
    }
    GPO=idle; hostMillis+=5000; ct.ageBuckets(millis());
    TEST_ASSERT_EQUAL_DOUBLE(strlen(pattern),ct.dataBucket.wattHrs);
  }
}

static void persistent_asymmetry_stops_stale_energy(){
  ct.setPower(3600,3600); vt.setVoltage(120);
  for(int i=0;i<count;i++) volts[i]+=500;
  for(int n=1;n<=128;n++){
    hostMillis+=1000;
    for(int ch : {0,1}){
      pos=transfers=0; samplePower(ch,0);
      inputChannel[ch]->ageBuckets(millis()); // logger must not renew the hold
      TEST_ASSERT_EQUAL(n<128 ? SampleOK : NoValidCycle,inputChannel[ch]->_sampleFault);
    }
  }
  TEST_ASSERT_EQUAL(3,pendingFaults);
  TEST_ASSERT_EQUAL(2,sampleSkips);
  hostMillis+=5000; ct.ageBuckets(millis());
  for(int i=0;i<count;i++) volts[i]-=500;
  hostMillis+=1000; pos=transfers=0; samplePower(1,0);
  TEST_ASSERT_EQUAL(SampleOK,ct._sampleFault);
  TEST_ASSERT_EQUAL_DOUBLE(128,ct.dataBucket.wattHrs);
}

static void asymmetric_loads_are_not_bias_faults(){
  for(bool inrush : {false,true}){
    wave();
    for(int n=0;n<12;n++){
      for(int i=0;i<count;i++){
        double a=(i-19.75)*2*M_PI/count, t=(n+i/double(count))/60;
        double raw=inrush ? 1800*(sin(a)-exp(-t/.5)) : 6000*(std::max(0.,sin(a))-1/M_PI);
        amps[i]=std::clamp(2047L+lround(raw),0L,4095L);
      }
      hostMillis+=17; pos=transfers=0;
      samplePower(1,0);
      TEST_ASSERT_EQUAL(SampleOK,ct._sampleFault);
      TEST_ASSERT_TRUE(ct.getPower()>0);
    }
  }
}

static void no_voltage_is_not_an_adc_fault(){
  for(int code : {0,2047,4095}){
    wave(); vt.setVoltage(120); ct.setPower(2400,2400);
    std::fill_n(volts,count,code); hostMillis+=1000;
    samplePower(0,0); samplePower(1,0);
    TEST_ASSERT_EQUAL(NoVoltage,vt._sampleFault);
    TEST_ASSERT_EQUAL(NoVoltage,ct._sampleFault);
    TEST_ASSERT_EQUAL_DOUBLE(0,vt.getVoltage());
    TEST_ASSERT_EQUAL_DOUBLE(0,ct.getPower());
    TEST_ASSERT_EQUAL_DOUBLE(0,ct.dataBucket.VA);
    TEST_ASSERT_EQUAL_DOUBLE(0,ct.getPf());
    TEST_ASSERT_EQUAL_FLOAT(0,sampleVoltage(0,10));
    TEST_ASSERT_EQUAL(idle,GPO);
  }
  TEST_ASSERT_EQUAL(0,sampleSkips);
  TEST_ASSERT_EQUAL(0,pendingFaults);
  wave(); refCode=4095;
  samplePower(0,0);
  TEST_ASSERT_EQUAL(BadAref,vt._sampleFault);
  TEST_ASSERT_EQUAL(1,sampleSkips);
}

static void accumulate_across_millis_wrap(){
  hostMillis=UINT32_MAX-499; wave();
  hostMillis+=1000; ct.setPower(-3600,3600);
  TEST_ASSERT_EQUAL_DOUBLE(-1,ct.dataBucket.wattHrs);
  ct.ageBuckets(millis()-1); // stale caller, not another wrap
  TEST_ASSERT_EQUAL_DOUBLE(-1,ct.dataBucket.wattHrs);
  TEST_ASSERT_EQUAL(millis(),ct.dataBucket.timeThen);
  hostMillis+=7200000; ct.ageBuckets(millis());
  TEST_ASSERT_EQUAL_DOUBLE(-3601,ct.dataBucket.wattHrs);
  reportSampleFaults();
  TEST_ASSERT_EQUAL(1,hostLog.size());
  TEST_ASSERT_TRUE(hostLog[0].find("age capped")!=std::string::npos);
}

static void logger_does_not_renew_acquisition(){
  hostMillis=UINT32_MAX-999; wave();
  ct.setPower(3600,7200);
  hostMillis+=2400; ct.ageBuckets(millis()); // logger, just before the next sample
  hostMillis+=100; ct.setPower(-3600,3600);
  TEST_ASSERT_DOUBLE_WITHIN(1e-9,2.5,ct.dataBucket.wattHrs);
  TEST_ASSERT_DOUBLE_WITHIN(1e-9,5,ct.dataBucket.VAHrs);
  hostMillis+=250; ct.setPower(-7200,10800); // normal cadence uses the new reading
  TEST_ASSERT_DOUBLE_WITHIN(1e-9,2,ct.dataBucket.wattHrs);
  TEST_ASSERT_DOUBLE_WITHIN(1e-9,5.75,ct.dataBucket.VAHrs);
}

static void waveform_energy(){
  // Peak V * peak I * cos(lag) / 2. A current third harmonic adds
  // apparent but no real power against a pure sine voltage.
  struct Load { int peak; double lag, harmonic; float phase, cal; };
  const Load loads[]={{400,0,0,0,25}, {3,0,0,0,.25f}, {0,0,0,0,25},
                      {400,M_PI,0,0,25}, {400,M_PI/3,0,0,25},
                      {400,0,.35,0,25}, {400,0,0,-1.35f,25}};
  for(int hz : {49,50,51,59,60,61}) for(auto load : loads){
    hostMillis=0;
    wave(hz,load.peak,load.lag,load.harmonic);
    ct._calibration=load.cal; ct._phase=load.phase;
    double v=1500*130*2.5/3200, i=load.peak*load.cal*2.5/3200;
    double watts=v*i*cos(load.lag+load.phase*M_PI/180)/2;
    double tolerance=load.peak==3 ? .002 : fabs(watts)*.0002;
    samplePower(1,0); // establish the load at t=0 before the first hour-long gap
    for(int hour=0;hour<720;hour++){
      hostMillis+=3600000; pos=transfers=us=0;
      samplePower(1,0);
    }
    pos=transfers=us=0; samplePower(0,0);
    TEST_ASSERT_EQUAL(0,sampleSkips);
    TEST_ASSERT_DOUBLE_WITHIN(.05,hz,vt.getHz());
    TEST_ASSERT_DOUBLE_WITHIN(.002,v/sqrt(2),vt.getVoltage());
    TEST_ASSERT_DOUBLE_WITHIN(tolerance,watts,ct.getPower());
    TEST_ASSERT_DOUBLE_WITHIN(720*tolerance,720*watts,ct.dataBucket.wattHrs);
  }
  // Exact main (2875aaac) vector at an interpolation truncation boundary.
  // Q16 moves this result by 0.17 W.
  wave(49,400,.71,.35); ct._phase=30; samplePower(1,0);
  TEST_ASSERT_TRUE(ct.getPower()==0x1.8a5a8ep+7 && ct.dataBucket.VA==0x1.3b3f68p+9);
}

static void sample_phase_uses_channel_references(){
  // Single shared reference (channel 0 and channel 1 both _aRef == 8): baseline.
  wave(60, 400, 0.25, 0);
  double vPriShared = 0, vSecShared = 0;
  float phaseShared = samplePhase(0, 1, 0, &vPriShared, &vSecShared);
  TEST_ASSERT_TRUE(phaseShared > -900.0f);
  TEST_ASSERT_TRUE(vPriShared > 0 && vSecShared > 0);

  // Distinct per-channel references: channel 0 uses port 0 (3200), channel 1 uses port 1 (3000),
  // channel 2 (clone of channel 1 signal) uses port 2 (3400).
  wave(60, 400, 0.25, 0);
  IotaInputChannel ct2(2);
  ct2 = ct; ct2._channel = 2; ct2._addr = 1; // reads amps[pos] on ADC0 port 1
  vt._aRef = 8; ct._aRef = 9; ct2._aRef = 10;
  IotaInputChannel* three[] = {&vt, &ct, &ct2};
  inputChannel = three;
  refPortCode[0] = 3200;
  refPortCode[1] = 3000;
  refPortCode[2] = 3400;
  double vPri = 0, vSec = 0;
  float phase = samplePhase(0, 1, 0, &vPri, &vSec);
  TEST_ASSERT_EQUAL_FLOAT(phaseShared, phase);
  TEST_ASSERT_EQUAL_DOUBLE(vPriShared, vPri);
  // Secondary uses channel 1's _aRef (3000 vs 3200), scaling VSec by 3200/3000.
  TEST_ASSERT_DOUBLE_WITHIN(1e-6, vSecShared * (3200.0 / 3000.0), vSec);

  // Primary != 0 and secondary != 0: both must read their own channel's _aRef, not channel 0.
  pos = transfers = us = 0;
  double vPri2 = 0, vSec2 = 0;
  float phase2 = samplePhase(1, 2, 0, &vPri2, &vSec2);
  TEST_ASSERT_TRUE(phase2 > -900.0f);
  // Both channel 1 and channel 2 sample identical amps[], so VPri/VSec must equal (3400/3000).
  TEST_ASSERT_DOUBLE_WITHIN(1e-4, 3400.0 / 3000.0, vPri2 / vSec2);
  inputChannel = channels;
}

// Verbatim loop from main's samplePower.cpp (with Vindex normalized for
// stepCorrection < -n to avoid UB in the reference when testing wide shifts).
static void refPhaseAccumulate(const int16_t* V, const int16_t* I, int n,
                               int stepCorrection, float stepFraction,
                               int64_t& sumVsq, int64_t& sumVI){
  int16_t rawV;
  int16_t rawI;
  int64_t _sumVI = 0;
  int64_t _sumVsq = 0;
  int Vindex = (n + stepCorrection) % n;
  if(Vindex < 0) Vindex += n;
  const int16_t* IsamplePtr = I;
  for(int i = 0; i < n; i++){
    rawI = *IsamplePtr;
    rawV = V[Vindex];
    rawV += int(stepFraction * (V[Vindex + 1] - V[Vindex]));
    _sumVsq += rawV * rawV;
    _sumVI += rawV * rawI;
    IsamplePtr++;
    if(++Vindex == n) Vindex = 0;
  }
  sumVsq = _sumVsq;
  sumVI = _sumVI;
}

// SD/index.htm derived references. Reduce current for line-to-line voltages
// to keep the same 595 W unity-PF load at the ADC boundary.
static void configured_three_phase_power(){
  maxInputs = 2;
  for(int hz : {50, 60}) for(bool sign : {true, false}){
    for(int angle : {0, 120, 240, -30, 90, -150, -360, 360}){
      bool pair = angle % 120 != 0;
      wave(hz, pair ? 231 : 400, angle * M_PI / 180);
      char inputs[200];
      snprintf(inputs, sizeof inputs, R"([{"channel":0,"type":"VT","cal":10},)"
        R"({"channel":1,"type":"CT","cal":25,"vchan":0,"signed":%s,"vphase":%d,"vmult":%s}])",
        sign ? "true" : "false", angle, pair ? "1.732" : "1");
      TEST_ASSERT_TRUE(configInputs(inputs));
      samplePower(1, 0);
      TEST_ASSERT_FLOAT_WITHIN_MESSAGE(1, 595, ct.getPower(), inputs);
      TEST_ASSERT_EQUAL_FLOAT(angle, ct._vphase);
      TEST_ASSERT_EQUAL(sign, ct._signed);
      vt.reset(); ct.reset();
    }
  }
}

static void phase_sweep_bit_identical(){
  // Both 36,006-pair phase sweeps (-30..+30 deg in 0.01 deg steps x 6 frequencies):
  // peak=400 (test_sampling vector family) and peak=1400 (Opus PR #21 sweep).
  for(int peak : {400, 1400}){
    for(int hz : {49, 50, 51, 59, 60, 61}){
      wave(hz, peak, 0.71, 0.35);
      TEST_ASSERT_EQUAL(SampleOK, sampleCycle(&vt, &ct));
      Isample[samples] = Isample[0];
      Vsample[samples] = Vsample[0];
      for(int p = -3000; p <= 3000; p++){
        float pc = (p * 0.01f) * samples / 360.0;
        int sc = int(pc);
        float sf = pc - sc;
        if(sf < 0){ sc--; sf += 1.0; }
        int64_t refVsq, refVI, qVsq, qVI;
        refPhaseAccumulate(Vsample, Isample, samples, sc, sf, refVsq, refVI);
        phaseAccumulate(Vsample, Isample, samples, sc, sf, qVsq, qVI);
        TEST_ASSERT_EQUAL_INT64(refVsq, qVsq);
        TEST_ASSERT_EQUAL_INT64(refVI, qVI);
      }
    }
  }
}

static void differential_scenarios_bit_identical(){
  // End-to-end samplePower() bit-identity across harmonics, clipping, DC drift,
  // 3-phase _vphase, _vmult, signed/unsigned, reverse flags, and varied loads.
  struct Case { int hz, vPeak, iPeak, vDc, iDc; double lag, h2, h3; float phase, vphase, vmult; bool sgn, rev; };
  const Case cases[] = {
    {50, 1500, 0,    0,    0,    0,       0,   0,   0.0f,    0.0f,  1.0f, true,  false},
    {50, 1500, 1,    0,    0,    0,       0,   0,   -1.35f,  0.0f,  1.0f, true,  false},
    {50, 1500, 2,    0,    0,    0,       0,   0,   7.5f,    0.0f,  1.0f, false, false},
    {50, 1500, 3,    0,    0,    M_PI/3,  0,   0,   -30.0f,  0.0f,  1.0f, true,  false},
    {60, 1500, 10,   0,    0,    M_PI,    0,   0,   30.0f,   0.0f,  1.0f, false, true},
    {60, 1500, 400,  0,    0,    -M_PI/2, 0,   0.8, 0.90f,   120.0f,2.0f, true,  false},
    {59, 1500, 1900, 120, -250,  0.71,    0.5, 0.8, 1.80f,  -120.0f,1.0f, true,  false},
    {49, 2400, 2047, -200, 250,  0.71,    0.5, 0.8, 0.90f,   240.0f,2.0f, true,  true},
    {61, 2047, 2300, 250, -250,  M_PI/3,  0.5, 0.8, -1.35f,  240.0f,1.0f, false, false},
  };
  for(const auto& c : cases){
    wave(c.hz, c.iPeak, c.lag, c.h3);
    for(int i = 0; i < count; i++){
      double a = (i - 20.25) * 2 * M_PI / count, b = a + M_PI / count;
      long vv = 2047 + (c.vDc / 2) + lround(c.vPeak * (sin(a) + c.h3 * sin(3*a)));
      long ii = 2047 + c.iDc + lround(c.iPeak * (sin(b - c.lag) + c.h2 * sin(2*b) + c.h3 * sin(3*b)));
      volts[i] = std::clamp(vv, 0L, 4095L);
      amps[i]  = std::clamp(ii, 0L, 4095L);
    }
    ct._phase = c.phase; ct._vphase = c.vphase; ct._vmult = c.vmult;
    ct._signed = c.sgn; ct._reverse = c.rev;
    samplePower(1, 0);
    TEST_ASSERT_EQUAL(SampleOK, ct._sampleFault);
    TEST_ASSERT_EQUAL_UINT8(0, ct._missedVisits); // confirm cycle was accepted, not Interrupted
    // Recompute reference W and VA from the exact same captured Vsample/Isample/samples.
    float refV = getAref(0), refI = getAref(1);
    double Vratio = vt._calibration * Vadj_3 * refV / double(ADC_RANGE);
    double Iratio = ct._calibration * refI / double(ADC_RANGE);
    double Irms = Iratio * sqrt((double)sumIsq / samples);
    double Vrms0 = Vratio * sqrt((double)sumVsq / samples);
    float pc = (ct.getPhase(Irms) - vt.getPhase(Vrms0) - ct._vphase) * samples / 360.0;
    int sc = int(pc);
    float sf = pc - sc;
    if(sf < 0){ sc--; sf += 1.0; }
    int64_t refVsq, refVI;
    refPhaseAccumulate(Vsample, Isample, samples, sc, sf, refVsq, refVI);
    double refVrms = Vratio * sqrt((double)refVsq / samples);
    double refW = Vratio * Iratio * ((double)refVI / samples) * ct._vmult;
    double refVA = refVrms * Irms * ct._vmult;
    if(!ct._signed && refW < 0) refW = -refW;
    TEST_ASSERT_EQUAL_FLOAT(float(refW), float(ct.getPower()));
    TEST_ASSERT_EQUAL_FLOAT(float(refVA), float(ct.dataBucket.VA));
    // Bit-identical IEEE-754 doubles as stored in dataBucket (via setPower(float, float)).
    TEST_ASSERT_TRUE(ct.getPower() == double(float(refW)));
    TEST_ASSERT_TRUE(ct.dataBucket.VA == double(float(refVA)));
  }
}

static void phase_accumulate_fullscale_no_overflow(){
  // Worst-case 12-bit amplitude (|V|, |I| = 4095, |dV| = 4095) at max samples (999)
  // plus edge stepFractions (-0.0f, 1.0f, 1/8192, nextafter(1,0), exact float32 round-up).
  int16_t fullV[MAX_SAMPLES], fullI[MAX_SAMPLES];
  const int n = MAX_SAMPLES - 1; // 999 (largest valid sample count, since SampleCycle rejects >= MAX_SAMPLES)
  for(int i = 0; i < n; i++){
    fullV[i] = (i & 1) ? 4095 : 0;      // |dV| == 4095 every sample
    fullI[i] = (i & 2) ? 4095 : -4095;  // |rawI| == 4095 every sample
  }
  fullV[n] = fullV[0];
  fullI[n] = fullI[0];
  const float edgeFracs[] = {
    0.0f, -0.0f, 1.0f / 16384.0f, 1.0f / 8192.0f, 1.0f / 4096.0f,
    0.2599999905f, 0.626945496f, 0.9624999762f, std::nextafterf(1.0f, 0.0f), 1.0f
  };
  for(int sc : {-n-1, -n, -100, -1, 0, 1, 500, n, n+1}){
    for(float sf : edgeFracs){
      int64_t refVsq, refVI, qVsq, qVI;
      refPhaseAccumulate(fullV, fullI, n, sc, sf, refVsq, refVI);
      phaseAccumulate(fullV, fullI, n, sc, sf, qVsq, qVI);
      TEST_ASSERT_EQUAL_INT64(refVsq, qVsq);
      TEST_ASSERT_EQUAL_INT64(refVI, qVI);
    }
  }
  // Constant max +4095/+4095 (maximal positive sum: 999 * 4095^2 = 16,752,255,975 > UINT32_MAX).
  std::fill_n(fullV, n + 1, int16_t(4095));
  std::fill_n(fullI, n + 1, int16_t(4095));
  int64_t qVsq = 0, qVI = 0;
  phaseAccumulate(fullV, fullI, n, 0, 0.0f, qVsq, qVI);
  TEST_ASSERT_EQUAL_INT64(int64_t(n) * 4095LL * 4095LL, qVsq);
  TEST_ASSERT_EQUAL_INT64(int64_t(n) * 4095LL * 4095LL, qVI);

  // Non-finite and negative stepFraction values must fall back to the zero-fraction
  // path without hitting a UB shift (k = 126 - exp out of 0..12).
  int64_t zeroVsq = 0, zeroVI = 0;
  phaseAccumulate(fullV, fullI, n, 0, 0.0f, zeroVsq, zeroVI);
  for(float badSf : {NAN, -INFINITY, -0.5f}){
    int64_t badVsq = 0, badVI = 0;
    phaseAccumulate(fullV, fullI, n, 0, badSf, badVsq, badVI);
    TEST_ASSERT_EQUAL_INT64(zeroVsq, badVsq);
    TEST_ASSERT_EQUAL_INT64(zeroVI, badVI);
  }
  int64_t infVsq = 0, infVI = 0;
  phaseAccumulate(fullV, fullI, n, 0, INFINITY, infVsq, infVI);
  TEST_ASSERT_EQUAL_INT64(zeroVsq, infVsq);
  TEST_ASSERT_EQUAL_INT64(zeroVI, infVI);
}

int main(){
  UNITY_BEGIN();
  RUN_TEST(sdRecovery::missing_card_yields_between_rates);
#if F_CPU == 80000000L
  RUN_TEST(sdRecovery::bad_selector_unmounts);
#endif
  RUN_TEST(sdRecovery::remount_rechecks_message_chain);
  RUN_TEST(bus_exclusion_and_timeout);
#if F_CPU > 80000000L
  RUN_TEST(completed_spi_survives_a_late_deadline_check);
  RUN_TEST(stuck_spi_has_a_wall_time_budget);
#endif
  RUN_TEST(bounded_acquisition);
  RUN_TEST(reject_faults_without_backfilling);
  RUN_TEST(incomplete_cycle_is_not_a_bias_fault);
  RUN_TEST(busy_visit_holds_energy);
  RUN_TEST(good_cycle_clears_bias_evidence);
  RUN_TEST(mixed_failures_do_not_renew_the_hold);
  RUN_TEST(persistent_asymmetry_stops_stale_energy);
  RUN_TEST(asymmetric_loads_are_not_bias_faults);
  RUN_TEST(no_voltage_is_not_an_adc_fault);
  RUN_TEST(accumulate_across_millis_wrap);
  RUN_TEST(logger_does_not_renew_acquisition);
  RUN_TEST(waveform_energy);
  RUN_TEST(sample_phase_uses_channel_references);
  RUN_TEST(configured_three_phase_power);
  RUN_TEST(phase_sweep_bit_identical);
  RUN_TEST(differential_scenarios_bit_identical);
  RUN_TEST(phase_accumulate_fullscale_no_overflow);
  return UNITY_END();
}
