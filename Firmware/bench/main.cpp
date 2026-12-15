// Not part of the default source tree. No network or serial benchmark commands.
#ifndef IOTAWATT_BENCH
#error This source is for core3_bench only
#endif
#include <IotaWatt.h>
#include "adc.h"
#include "uploaders/influxDB_uploader.h"
#include "updateImage.h"
#include "phaseColdPairs.h"
#include <memory>

void benchPhaseBlockFrac(const int16_t* vp, const int16_t* ip, int run,
                         uint32_t hi, uint32_t lo, uint32_t k,
                         uint32_t& outVsq, int32_t& outVI);
void benchPhaseAccumulate(const int16_t* V, const int16_t* I, int count,
                          int stepCorrection, float stepFraction,
                          int64_t& sumVsq, int64_t& sumVI);

namespace {
struct Memory {
  uint32_t heap = UINT32_MAX, block = UINT32_MAX;
  uint8_t frag = 0;
  void sample(){
    uint32_t h, b;
    uint8_t f;
    ESP.getHeapStats(&h, &b, &f);
    heap = min(heap, h);
    block = min(block, b);
    frag = max(frag, f);
  }
};
Memory* observing;
unsigned failures, rows;
volatile uint32_t consumed;

// One instrumented warmup, then repeated calls without heap walks or UART
// inside the timed interval. Keep interrupts and production yields enabled.
struct NoSetup { void operator()() const {} };
template<class Operation, class Prepare = NoSetup>
void measure(const char* name, unsigned count, Operation op, Prepare prepare = {}){
  Serial.flush();
  yield();
  Memory memory;
  observing = &memory;
  memory.sample();
  prepare();
  bool ok = op();
  memory.sample();
  observing = nullptr;
  ESP.resetFreeContStack();
  uint32_t total = 0;
  for(unsigned i = 0; i < count; ++i){
    prepare();
    uint32_t start = ESP.getCycleCount();
    bool result = op();
    total += ESP.getCycleCount() - start;
    ok &= result;
    memory.sample();
    yield();
  }
  unsigned stack = ESP.getFreeContStack();
  ++rows;
  if(!ok) ++failures;
  Serial.printf_P(PSTR("BENCH,%s,%u,%u,%u,%u,%u,%u,%u\n"), name, count,
      total, memory.heap, memory.block, unsigned(memory.frag), stack, unsigned(ok));
}

void channels(){
  BenchAdc::init();
  inputChannel = new IotaInputChannel*[MAXINPUTS];
  for(unsigned i = 0; i < MAXINPUTS; ++i){
    auto ch = inputChannel[i] = new IotaInputChannel(i);
    ch->_name = charstar(String('C') + i);
    ch->_type = i ? channelTypePower : channelTypeVoltage;
    ch->_calibration = i ? 45 : 16;
    ch->_vmult = 1;
    ch->_phase = i ? 1.7 : 0;
    ch->_lastPhase = 0;
    ch->active(true);
    statRecord.accum1[i] = i ? 360 + 10*i : 120;
    statRecord.accum2[i] = i ? 400 + 10*i : 60;
  }
  maxInputs = MAXINPUTS;
}

__attribute__((noinline))
int refMainPhaseInterp(float stepFraction, int16_t v0, int16_t v1){
  // Literal float expression from main's samplePower.cpp, compiled for xtensa
  // against mask-ROM __floatsisf / __mulsf3 and libgcc __fixsfsi.
  return int(stepFraction * (v1 - v0));
}

void phaseSelfCheck(){
  uint32_t sweepPairs = 0, coldPairs = 0, edgeChecks = 0, diffs = 0;
  measure("phase.selfcheck", 1, [&]{
    sweepPairs = coldPairs = edgeChecks = diffs = 0;
    int16_t v[2], ip[1] = {1};
    // 13 binades (k = 0..12) x 10 strided mantissas x all dV 1..8190 = 1,064,700 pairs.
    for(uint32_t k = 0; k < 13; ++k){
      uint32_t exp = 126u - k;
      for(uint32_t m = 0; m < 10; ++m){
        uint32_t mantFrac = (m < 9) ? (m * 0x0E38E3u) : 0x7FFFFFu;
        uint32_t bits = (exp << 23) | mantFrac;
        uint32_t mant = mantFrac | 0x800000u;
        uint32_t hi = mant >> 12;
        uint32_t lo = mant & 0xFFFu;
        float sf;
        memcpy(&sf, &bits, sizeof sf);
        for(int dV = 1; dV <= 8190; ++dV){
          v[0] = -4095;
          v[1] = int16_t(-4095 + dV);
          uint32_t bVsq;
          int32_t bVI;
          benchPhaseBlockFrac(v, ip, 1, hi, lo, k, bVsq, bVI);
          int got = bVI + 4095;
          int want = refMainPhaseInterp(sf, v[0], v[1]);
          if(got != want || bVsq != uint32_t(bVI * bVI)) ++diffs;
          ++sweepPairs;
        }
        ESP.wdtFeed();
        yield();
      }
    }
    // Host-generated cold-path boundary pairs (+dV and -dV).
    constexpr size_t nCold = sizeof(kPhaseColdPairs) / sizeof(kPhaseColdPairs[0]);
    for(size_t idx = 0; idx < nCold; ++idx){
      PhaseColdPair pair;
      memcpy_P(&pair, &kPhaseColdPairs[idx], sizeof pair);
      uint32_t bits = pair.bits;
      uint32_t mant = (bits & 0x7FFFFFu) | 0x800000u;
      uint32_t hi = mant >> 12;
      uint32_t lo = mant & 0xFFFu;
      uint32_t k = 126u - ((bits >> 23) & 0xFFu);
      float sf;
      memcpy(&sf, &bits, sizeof sf);
      for(int sgn : {1, -1}){
        if(sgn > 0){ v[0] = -4095; v[1] = int16_t(-4095 + pair.dV); }
        else       { v[0] =  4095; v[1] = int16_t( 4095 - pair.dV); }
        uint32_t bVsq;
        int32_t bVI;
        benchPhaseBlockFrac(v, ip, 1, hi, lo, k, bVsq, bVI);
        int got = bVI - v[0];
        int want = refMainPhaseInterp(sf, v[0], v[1]);
        if(got != want || bVsq != uint32_t(bVI * bVI)) ++diffs;
        ++coldPairs;
      }
    }
    // Edge stepFractions through phaseAccumulate (zero path, just below 1/8192, 1.0f, NaN).
    int16_t eV[3] = {-4095, 4095, -4095};
    int16_t eI[3] = {100, -200, 100};
    int64_t zeroVsq = 0, zeroVI = 0;
    benchPhaseAccumulate(eV, eI, 2, 0, 0.0f, zeroVsq, zeroVI);
    float belowMin;
    uint32_t belowBits = 0x38FFFFFFu;
    memcpy(&belowMin, &belowBits, sizeof belowMin);
    for(float sf : {0.0f, -0.0f, belowMin, NAN}){
      int64_t sVsq = 0, sVI = 0;
      benchPhaseAccumulate(eV, eI, 2, 0, sf, sVsq, sVI);
      if(sVsq != zeroVsq || sVI != zeroVI) ++diffs;
      ++edgeChecks;
    }
    int64_t step1Vsq = 0, step1VI = 0, ref1Vsq = 0, ref1VI = 0;
    benchPhaseAccumulate(eV, eI, 2, 0, 1.0f, step1Vsq, step1VI);
    benchPhaseAccumulate(eV, eI, 2, 1, 0.0f, ref1Vsq, ref1VI);
    if(step1Vsq != ref1Vsq || step1VI != ref1VI) ++diffs;
    ++edgeChecks;
    return diffs == 0 && sweepPairs == 1064700u && coldPairs == 2u * nCold;
  });
  Serial.printf_P(PSTR("SELFCHECK,phase,sweep=%u,cold=%u,edge=%u,diffs=%u\n"),
      sweepPairs, coldPairs, edgeChecks, diffs);
}

void samplingBench(){
  measure("sampleCycle", 32, []{
    return sampleCycle(inputChannel[0], inputChannel[1]) == SampleOK && samples == 640;
  });
  for(int channel : {0, 1}){
    measure(channel ? "samplePower" : "sampleVoltage", 32, [channel]{
      auto ch = inputChannel[channel];
      ch->dataBucket.value1 = 0;
      samplePower(channel, 0);
      return ch->_sampleFault == SampleOK && ch->dataBucket.value1 > 0 && samples == 640;
    });
  }
  Serial.printf_P(PSTR("SIGNAL,pairs=%d,V=%.2f,W=%.2f,Hz=%.3f\n"), samples,
      inputChannel[0]->getVoltage(), inputChannel[1]->getPower(), inputChannel[0]->getHz());
  phaseSelfCheck();
}

// The server is listening but the cooperative request loop hasn't run yet.
bool discard, finished;
size_t bytes;
void statusBench(){
  server.benchArgs(F("device=1&stats=1&inputs=1"));
  discard = true;
  measure("status.inputs", 8, []{
    bytes = 0;
    finished = false;
    handleStatus();
    return finished && bytes > 1024;
  });
  discard = false;
  Serial.printf_P(PSTR("OUTPUT,status=%u\n"), unsigned(bytes));
}

bool query(){
  std::unique_ptr<CSVquery> q(new CSVquery);
  if(!q->setup() || !q->isJson()) return false;
  uint8_t buf[256];
  bytes = 0;
  char last = 0;
  while(size_t n = q->readResult(buf, sizeof buf)){
    if(observing) observing->sample();
    bytes += n;
    last = buf[n-1];
    yield();
  }
  return !q->timedOut() && !q->unavailable() && bytes > 128 && (last == ']' || last == '}');
}

void logBench(){
  static_assert(sizeof(IotaLogRecord) == 256);
  constexpr unsigned records = 17; // one instrumented append, then 16 timed
  constexpr uint32_t first = 1700000000;
  std::unique_ptr<uint8_t[]> storage(new uint8_t[records * sizeof(IotaLogRecord)]);
  Current_log.benchFile(storage.get(), records * sizeof(IotaLogRecord));
  IotaLogRecord record;
  record.UNIXtime = first - 5;
  record.logHours = 1;
  measure("log.write", records-1, [&]{
    return Current_log.write(&record) == IotaLog::OK;
  }, [&]{
    record.UNIXtime += 5;
    record.logHours += 5.0/3600;
    for(unsigned i = 0; i < MAXINPUTS; ++i){
      record.accum1[i] += statRecord.accum1[i] * (5.0/3600);
      record.accum2[i] += statRecord.accum2[i] * (5.0/3600);
    }
  });
  unsigned index = 0;
  measure("log.readSerial", 128, [&]{
    index = (index+7)%records;
    return Current_log.readSerial(&record, index) == IotaLog::OK && record.UNIXtime == first+5*index;
  });
  measure("log.readKey", 128, [&]{
    index = (index+7)%records;
    record.UNIXtime = first+5*index;
    return Current_log.readKey(&record) == IotaLog::OK && record.serial == int(index);
  });
  server.benchArgs(F("select=[time.unix,C0.volts,C1.watts,C2.watts]&begin=1700000000&end=1700000080&group=5s&format=json&header=no"));
  measure("query.16x4", 8, query);
  Serial.printf_P(PSTR("OUTPUT,query=%u\n"), unsigned(bytes));
  server.benchArgs(F("show=series"));
  measure("query.series", 8, query);
  Serial.printf_P(PSTR("OUTPUT,series=%u\n"), unsigned(bytes));
  server.benchArgs("");

  // Exercise handle_write_s() with a 9-level-deep script (MAX_PAREN_DEPTH = 8)
  // plus heap telemetry on the live cont stack while Current_log is populated.
  {
    struct WriteBench : public influxDB_uploader {
      WriteBench(){ _serviceStarted = true; } // keep config() from registering a live service
      ~WriteBench(){ delete _outputs; _outputs = nullptr; }
      void resetRun(uint32_t lastSent){
        reqData.flush();
        freeRecords();
        delete _POSTrequest;
        _POSTrequest = nullptr;
        _state = write_s;
        _lastSent = lastSent;
        _lastPost = 0;
        _skip = _postSkip = 0;
        _resume = _resumeAfter = 0;
        _isolateThrough = 0;
        _sentHeap = false;
      }
      size_t queuedBytes(){ return reqData.available(); }
      String peekBody(){ return reqData.peekString(reqData.available()); }
      using influxBase::handle_write_s;
    } writer;
    static const char kCfg[] PROGMEM =
      "{\"type\":\"influxdb\",\"revision\":1,\"url\":\"http://127.0.0.1:8086\","
      "\"database\":\"bench\",\"postInterval\":5,\"bulksend\":1,\"heap\":true,"
      "\"measurement\":\"panel power\",\"fieldkey\":\"$units\","
      "\"tagset\":[{\"key\":\"channel\",\"value\":\"$name\"}],"
      "\"outputs\":[{\"name\":\"Deep 9\",\"units\":\"Watts\","
      "\"script\":\"((((((((@1+#1)+#1)+#1)+#1)+#1)+#1)+#1)+#1)\"}]}";
    uint32_t heapBefore = ESP.getFreeHeap();
    bool cfgOk = false;
    {
      String cfg(FPSTR(kCfg));
      cfgOk = writer.config(cfg.c_str());
    }
    uint32_t heapIdle = ESP.getFreeHeap();
    size_t bodyLen = 0;
    measure("influx.write.deep9", 16, [&]{
      if(!cfgOk) return false;
      uint32_t rc = writer.handle_write_s();
      bodyLen = writer.queuedBytes();
      if(observing) observing->sample();
      return rc == 1 && writer._state == Uploader::HTTPpost_s && bodyLen >= 200;
    }, [&]{
      writer.resetRun(first);
      bingoTime = micros() + 5000000u;
    });
    String body = writer.peekBody();
    bool bodyOk = body.indexOf("=378.00 ") > 0 && body.indexOf("heap,channel=Deep\\ 9 value=") > 0;
    if(!bodyOk) ++failures;
    Serial.printf_P(PSTR("OUTPUT,influx.write.deep9=%u,bodyOk=%u,heapBefore=%u,heapIdle=%u\n"),
        unsigned(bodyLen), unsigned(bodyOk), unsigned(heapBefore), unsigned(heapIdle));
  }
  Current_log.end();
}

class Points : public influxDB_uploader {
public:
  Points(){
    _measurement = charstar("panel power");
    _fieldKey = charstar("$units");
    _tagSet = new influxTag;
    _tagSet->key = charstar("channel");
    _tagSet->value = charstar("$name");
  }
  using influxBase::point;
};

void lineBench(){
  Points uploader;
  Script script("Line 1", "Watts", "@1");
  measure("influx.point", 64, [&]{
    String line;
    bool ok = uploader.point(line, &script, 628.75, 1700000000, false);
    if(observing) observing->sample();
    return ok && line.endsWith(" 1700000000\n");
  });
}

void cadenceBench(){
  for(unsigned hz : {45u, 50u, 60u, 65u}){
    BenchAdc::hz = hz;
    unsigned good = 0, interrupted = 0, sum = 0, low = MAX_SAMPLES, high = 0;
    for(unsigned i = 0; i < 32; ++i){
      yield();
      auto result = sampleCycle(inputChannel[0], inputChannel[1]);
      if(result == Interrupted) ++interrupted;
      if(result != SampleOK) continue;
      ++good;
      sum += samples;
      low = min(low, unsigned(samples));
      high = max(high, unsigned(samples));
    }
    Serial.printf_P(PSTR("CADENCE,%u,%u,%u,%u,%u,%u\n"),
                    hz, good, interrupted, sum, good ? low : 0, high);
    if(!good || good + interrupted != 32 || high >= MAX_SAMPLES) ++failures;
  }
  BenchAdc::hz = 0;
}

void digestBench(){
  // Hash four blocks of actual captured samples. No signing, storage or OTA.
  const auto data = reinterpret_cast<const uint8_t*>(Vsample);
  uint8_t expected[32], output[32];
  SHA256 reference;
  reference.update(data, 1024);
  reference.finalize(expected, sizeof expected);
  measure("slots.crc32.1k", 32, [&]{
    consumed = Settings::crc32(~0u, data, 1024);
    return consumed != 0;
  });
  measure("config.sha256.1k", 32, [&]{
    SHA256 sha;
    for(int i=0; i<1024; i+=256) sha.update(data+i, 256);
    sha.finalize(output, sizeof output);
    return memcmp(expected, output, sizeof output) == 0;
  });
  measure("ota.imageHash.1k", 32, [&]{
    OTA::ImageHash hash;
    hash.begin();
    for(int i=0; i<1024; i+=256) hash.add(data+i, 256);
    hash.end();
    consumed = hash.complete(false); // a waveform is not an installable image
    return !consumed && memcmp(expected, hash.hash(), sizeof expected) == 0;
  });
}
} // namespace

bool benchSink(const void* data, size_t len, bool final){
  (void)data;
  if(!discard) return false;
  if(observing) observing->sample();
  bytes += len;
  finished = final;
  return true;
}

void runBench(){
  Serial.printf_P(PSTR("\nBENCH_BEGIN,1,%s,%u\n"), IOTAWATT_BUILD, unsigned(ESP.getCpuFreqMHz()));
  channels();
  samplingBench();
  statusBench();
  logBench();
  lineBench();
  digestBench();
  cadenceBench();
  Serial.printf_P(PSTR("BENCH_END,%u,%u\n"), rows, failures);
  // Leave synthetic channels active for the normal loop and statService.
}
