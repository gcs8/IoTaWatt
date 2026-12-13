#include <unity.h>
// Drive the real acquisition loop at the FIFO boundary. One V/I pair per
// 26 us; the I conversion sits midway between consecutive voltage reads.
#include "host_iotawatt.h"
#include "iotaInputChannel.cpp"
#define IotaWatt_h
#include "samplePower.h"
#define WDT_FEED() ((void)0)
constexpr int ADC_BITS=12, ADC_RANGE=4096, Vadj_3=13, MAX_SAMPLES=1000;
constexpr int SPILMISO=8, SPILMOSI=17, SPIMMISO=511, SPIMMOSI=511;
constexpr int SPIBUSY=1<<18, MSBFIRST=1, SPI_MODE0=0, pin_CS_SDcard=15;
constexpr int pin_CS_ADC0=0, pin_CS_ADC1=2;
uint8_t ADC_selectPin[]={0,2};
float VrefVolts=2.5f, samplesPerCycle;
uint64_t spiSkips, sampleSkips;
uint32_t sumVsq, sumIsq, lastCrossUs, SPI1W0, SPI1U1;
int16_t cycleSamples, samples, Vsample[MAX_SAMPLES], Isample[MAX_SAMPLES];
int word(int a, int b){ return 256*a+b; }

static constexpr unsigned idle=(1<<15)|5;
static unsigned GPO=idle, transfers, jamAt, us;
static int transactions, refCode=3200, pos, count;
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
  operator unsigned() const { return busy; }
  void operator=(unsigned v){ busy=v; }
  void operator|=(unsigned){
    if(++transfers==jamAt){ busy=SPIBUSY; return; }
    const bool slow=((SPI1U1>>SPILMOSI)&511)==23;
    const int port=(SPI1W0>>(slow?0:3))&7;
    const int code=!(GPO&4) ? refCode : port ? amps[pos] : volts[pos];
    SPI1W0=slow ? ((code>>6)<<8)|((code&63)<<18)
                : (code>>11)|(((code>>3)&255)<<8)|((code&7)<<21);
    us+=13;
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
  pos=transfers=jamAt=us=0;
  GPO=idle; refCode=3200;
  for(int i=0;i<count;i++){
    const double a=(i-20.25)*2*M_PI/count, b=a+M_PI/count;
    volts[i]=2047+lround(1500*sin(a));
    amps[i]=2047+lround(peak*(sin(b-lag)+harmonic*sin(3*b)));
  }
}

void setUp(){ hostMillis=spiSkips=sampleSkips=pendingFaults=0; hostLog.clear(); wave(); }
void tearDown(){ TEST_ASSERT_EQUAL(0,transactions); }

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
    TEST_ASSERT_EQUAL(SpiBusy,ct._sampleFault);
    TEST_ASSERT_EQUAL(idle,GPO);
    TEST_ASSERT_EQUAL(0,SPI1CMD.busy);
  }
}

static void reject_faults_without_backfilling(){
  hostMillis=3600000;
  samplePower(1,0);
  double wh=ct.dataBucket.wattHrs, vah=ct.dataBucket.VAHrs;
  TEST_ASSERT_TRUE(wh>590);
  for(int code : {0,4095,100,3800}){
    refCode=code;
    hostMillis+=10000; pos=transfers=0;
    samplePower(1,0);
    TEST_ASSERT_EQUAL(BadAref,ct._sampleFault);
    hostMillis+=10000;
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
  refCode=3200; pos=transfers=0; hostMillis+=10000;
  samplePower(1,0);
  TEST_ASSERT_EQUAL(SampleOK,ct._sampleFault);
  TEST_ASSERT_EQUAL_DOUBLE(wh,ct.dataBucket.wattHrs);
  TEST_ASSERT_EQUAL_DOUBLE(vah,ct.dataBucket.VAHrs);
  hostMillis+=3600000; ct.ageBuckets(millis());
  TEST_ASSERT_EQUAL_DOUBLE(2*wh,ct.dataBucket.wattHrs);
}

static void rails_and_open_voltage(){
  for(int code : {0,4095}){
    wave(); std::fill_n(amps,count,code); hostMillis+=1000;
    samplePower(1,0);
    TEST_ASSERT_EQUAL(BadBias,ct._sampleFault);
    TEST_ASSERT_EQUAL_DOUBLE(0,ct.dataBucket.VAHrs);
  }
  for(int code : {0,2047,4095}){
    wave(); std::fill_n(volts,count,code);
    samplePower(0,0); samplePower(1,0);
    TEST_ASSERT_EQUAL(NoVoltage,vt._sampleFault);
    TEST_ASSERT_EQUAL(NoVoltage,ct._sampleFault);
    TEST_ASSERT_EQUAL(idle,GPO);
  }
  wave(); refCode=4095;
  samplePower(0,0);
  TEST_ASSERT_EQUAL(BadAref,vt._sampleFault);
  TEST_ASSERT_EQUAL(9,sampleSkips);
}

static void accumulate_across_millis_wrap(){
  hostMillis=UINT32_MAX-499; wave();
  hostMillis+=1000; ct.setPower(-3600,3600);
  TEST_ASSERT_EQUAL_DOUBLE(-1,ct.dataBucket.wattHrs);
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

int main(){
  UNITY_BEGIN();
  RUN_TEST(bus_exclusion_and_timeout);
  RUN_TEST(reject_faults_without_backfilling);
  RUN_TEST(rails_and_open_voltage);
  RUN_TEST(accumulate_across_millis_wrap);
  RUN_TEST(waveform_energy);
  return UNITY_END();
}
