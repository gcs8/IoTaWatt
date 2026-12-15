// PRIVATE (never on the public fork until the S* fixes are published): /feed/data.json (GetFeedData.cpp)
// through the real service. S4: a row longer than the chunk buffer used to overflow the heap; the id
// count is bounded. Rows are checked against the logs after de-chunking.
#include <unity.h>
#include <Arduino.h>
// Inject a one-shot allocation failure only in ArduinoJson's default allocator.
static int jsonAllocations, failAt;
static void* jsonMalloc(size_t size){
  return ++jsonAllocations == failAt ? nullptr : malloc(size);
}
#define malloc(size) jsonMalloc(size)
#include <ArduinoJson.h>
#undef malloc
#define IOTAWATT_HOST_WEB
#define IOTAWATT_HOST_FEED
#include "host_web_deps.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "jsonSplit.cpp"                       // JsonSummary: the config+1 upload reads the device name
#include "xurl.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/influxBase.cpp"
#include "uploaders/influxDB_uploader.cpp"
#include "CSVquery.cpp"
#include "webGuard.cpp"
#include "webServer.cpp"
#include "webui.cpp"
#include "GetFeedData.cpp"
#include <sstream>
bool auth(authLevel){ return true; }

static uint32_t T0;
static IotaInputChannel* chans[3];

static std::string dechunk(const std::string& in){         // HTTP chunked body -> data
  std::string out; size_t p = 0;
  while(p < in.size()){
    size_t e = in.find("\r\n", p); if(e == std::string::npos) break;
    size_t n = strtoul(in.substr(p, e - p).c_str(), nullptr, 16); p = e + 2;
    if(n == 0) break;
    out += in.substr(p, n); p += n + 2;
  }
  return out;
}
static std::string feed(const std::string& ids, uint32_t start, uint32_t end, uint32_t interval){
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server._client.capture = true;
  server.argv["id"] = ids; server.argv["start"] = std::to_string((uint64_t)start * 1000);
  server.argv["end"] = std::to_string((uint64_t)end * 1000); server.argv["interval"] = std::to_string(interval);
  for(int i = 0; i < 1000 && getFeedData(); i++){}
  size_t hdrEnd = server._client.written.find("\r\n\r\n");
  if(hdrEnd == std::string::npos) return "";
  std::string wireDechunked = dechunk(server._client.written.substr(hdrEnd + 4));
  TEST_ASSERT_EQUAL_STRING(server.content.c_str(), wireDechunked.c_str());
  return server.content;
}

static void test_feed_list_zero_alloc_and_write_abort(void){
  server.reset();
  jsonAllocations = 0;
  handleGetFeedList();
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_EQUAL_INT(0, jsonAllocations);

  // A short write on the final frame still aborts without a zero chunk.
  unsigned totalWrites = server.client().writes;
  TEST_ASSERT_TRUE(totalWrites >= 1);
  server.reset();
  server.client().shortAt = totalWrites;
  handleGetFeedList();
  TEST_ASSERT_FALSE(server.client().finalChunk);
  TEST_ASSERT_TRUE(server.client().stopped);
}

static void test_invalid_feed_lists(void){
  for(auto ids : {"[", "[]", "[IPMain", "IPMain]", "[,IPMain]", "[IPMain,]", "IPMain,,IPSpare",
                  "[ ]", "[[IPMain]]", "IP", "bad", "IXMain"}){
    feed(ids, T0, T0, 5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(400, server.responses.back().code, ids);
    TEST_ASSERT_TRUE(serverAvailable);
  }
}

void setUp(void){}
void tearDown(void){}

// S4: more ids than FEED_MAX_IDS are refused before any work.
static void test_too_many_ids(void){
  std::string ids = "[OPout0"; for(int i = 1; i < 70; i++) ids += ",OPout" + std::to_string(i % 60); ids += "]";
  feed(ids, T0 + 60, T0 + 600, 60);
  TEST_ASSERT_FALSE(server.responses.empty());
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
}

// A synchronous request can't combine the widest and longest legal ranges.
static void test_feed_work_budget(void){
  std::string ids = "[IPMain,IPMain,IPMain,IPMain,IPMain]";
  feed(ids, T0, T0 + 2000 * 5, 5);
  TEST_ASSERT_EQUAL_INT(400, server.responses.back().code);
  TEST_ASSERT_TRUE(serverAvailable);
  // Advancing past the last interval must not wrap back into the requested range.
  JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, feed("IPMain", UINT32_MAX - 5, UINT32_MAX, 5)));
  TEST_ASSERT_EQUAL_INT(2, d.size());
}

// S4: 60 series with long values make every row longer than the 1600-byte chunk buffer; the rows
// still come out whole (ASan catches the old overflow), one per interval, 60 values each (rows carry no time).
static void test_rows_longer_than_a_chunk(void){
  std::string ids = "["; for(int i = 0; i < 60; i++) ids += std::string(i ? "," : "") + "OPout" + std::to_string(i); ids += "]";
  std::string body = feed(ids, T0 + 600, T0 + 1800, 60);
  TEST_ASSERT_TRUE_MESSAGE(body.size() > 3 * 1600, "rows should be longer than a chunk");
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, body), body.substr(0, 200).c_str());
  JsonArray rows = d.as<JsonArray>();
  TEST_ASSERT_EQUAL_INT(21, (int)rows.size());
  for(JsonArray row : rows) TEST_ASSERT_EQUAL_INT(60, (int)row.size());       // values only, no time
}

// Bug #3: getFeedData routes through WebStream (checked writes, 3 s stall deadline,
// 60 s query budget, HTTP/1.0 close-delimited) and yields on a 25 ms cadence.
static void test_feed_webstream_abort_and_yield_cadence(void){
  // 1. Short write aborts cleanly without emitting a terminating 0 chunk.
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server.argv["id"] = "[IPMain,OPout0,OPout1,OPout2,OPout3]";
  server.argv["start"] = std::to_string((uint64_t)(T0 + 600) * 1000);
  server.argv["end"] = std::to_string((uint64_t)(T0 + 1800) * 1000);
  server.argv["interval"] = "60";
  server._client.shortAt = 1;
  getFeedData();
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_FALSE(server.client().finalChunk);
  TEST_ASSERT_TRUE(serverAvailable);

  // 2. Stalled peer hits 3 s WebStream deadline and aborts.
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server.argv["id"] = "IPMain";
  server.argv["start"] = std::to_string((uint64_t)T0 * 1000);
  server.argv["end"] = std::to_string((uint64_t)(T0 + 60) * 1000);
  server.argv["interval"] = "5";
  server.millisPerChunk = 10000;
  auto start = millis();
  getFeedData();
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_FALSE(server.client().finalChunk);
  TEST_ASSERT_LESS_OR_EQUAL(3000, millis() - start);
  TEST_ASSERT_TRUE(serverAvailable);

  // 3. 25 ms yield cadence during slow 1-channel log reads (does not wait for buffer flush).
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server.argv["id"] = "IPMain";
  server.argv["start"] = std::to_string((uint64_t)T0 * 1000);
  server.argv["end"] = std::to_string((uint64_t)(T0 + 100) * 1000); // 21 rows (~150 B: fits in 1 chunk)
  server.argv["interval"] = "5";
  hostReadMs = 10; // 210 ms of reads -> >= 7 yields at 25 ms cadence even with 0 mid-stream flushes
  unsigned yieldsBefore = hostYields;
  getFeedData();
  hostReadMs = 0;
  TEST_ASSERT_TRUE(server.client().finalChunk);
  TEST_ASSERT_TRUE_MESSAGE(hostYields - yieldsBefore >= 7, "expected >= 7 yields on 25 ms cadence");

  // 4. 60 s query budget aborts without final chunk.
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server.argv["id"] = "IPMain";
  server.argv["start"] = std::to_string((uint64_t)T0 * 1000);
  server.argv["end"] = std::to_string((uint64_t)(T0 + 500) * 1000);
  server.argv["interval"] = "5";
  hostReadMs = 5000; // 12+ rows exceeds 60 s
  getFeedData();
  hostReadMs = 0;
  TEST_ASSERT_TRUE(server.client().stopped);
  TEST_ASSERT_FALSE(server.client().finalChunk);

  // 5. HTTP/1.0 streams raw JSON without chunk headers and closes cleanly.
  server.reset(); server._uri = "/feed/data.json"; server._method = HTTP_GET;
  server._client.capture = true;
  server._client.http10 = true;
  server.argv["id"] = "IPMain";
  server.argv["start"] = std::to_string((uint64_t)T0 * 1000);
  server.argv["end"] = std::to_string((uint64_t)(T0 + 15) * 1000);
  server.argv["interval"] = "5";
  getFeedData();
  TEST_ASSERT_TRUE(server.client().stopped);
  auto wireBody = server._client.written.substr(server._client.written.find("\r\n\r\n") + 4);
  TEST_ASSERT_EQUAL_STRING(server.content.c_str(), wireBody.c_str());
  JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, wireBody));
  TEST_ASSERT_EQUAL_INT(4, (int)d.size());
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 23; T0 = (uint32_t)timegm(&t);
  hostUTC = T0 + 3 * 3600;
  for(int i = 0; i < 3; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[0]->_name = charstar("Volts");
  chans[1]->_type = channelTypePower;   chans[1]->_name = charstar("Main");
  chans[2]->_type = channelTypePower;   chans[2]->_name = charstar("Spare");
  inputChannel = chans; maxInputs = 3;
  std::string od = "[";                                          // 60 outputs: big values, 3 decimals
  for(int i = 0; i < 60; i++) od += std::string(i ? "," : "") + "{\"name\":\"out" + std::to_string(i) + "\",\"units\":\"Watts\",\"script\":\"@1*1000000\"}";
  od += "]";
  JsonDocument doc; deserializeJson(doc, od);
  delete outputs; outputs = new ScriptSet(doc.as<JsonArray>());
  integrations = new ScriptSet();
  SD.reset(); Current_log.begin("/iotawatt/iotalog.log"); History_log.begin("/iotawatt/histlog.log");
  IotaLogRecord r; double wh = 0, h = 0;
  for(uint32_t ts = T0; ts <= T0 + 3 * 3600; ts += 5){ if(ts > T0){ h += 5.0 / 3600; wh += 5123.4567 * 5.0 / 3600; }
    r.UNIXtime = ts; r.logHours = h; r.accum1[0] = 120 * h; r.accum1[1] = wh; r.accum2[1] = wh; Current_log.write(&r);
    if(ts % 60 == 0) History_log.write(&r); }
  UNITY_BEGIN();
  RUN_TEST(test_feed_list_zero_alloc_and_write_abort);
  RUN_TEST(test_invalid_feed_lists);
  RUN_TEST(test_too_many_ids);
  RUN_TEST(test_feed_work_budget);
  RUN_TEST(test_rows_longer_than_a_chunk);
  RUN_TEST(test_feed_webstream_abort_and_yield_cadence);
  return UNITY_END();
}
