// IotaLog: the fixed-record, keyed, wrapping log behind the current/history datalogs and integrations.
// Every test checks the real IotaLog against an independent model of what was written.
#include <random>
#include <unity.h>
#include "host_iotawatt.h"
#include "IotaLog.cpp"

static const char* PATH = "/iotawatt/test.log";
static const uint32_t T0 = 1795560000;          // 2026-11-24, a multiple of 5
static const uint16_t RS = 32;                  // record size (integration logs); 720 records = 1 hour min size

struct ModelRec { uint32_t key; int32_t serial; };

// Write a record with key and an identifying logHours; returns IotaLog's result.
static int put(IotaLog& log, uint32_t key){
  IotaLogRecord r; r.UNIXtime = key; r.logHours = key / 5.0;
  return log.write(&r);
}

// begin() on a file with unreadable sectors that matter, scans 55 s apart.
static int waitOpen(IotaLog& log, const char* path, int scans){
  for(int i = 1; i < scans; ++i){
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.begin(path));
    TEST_ASSERT_FALSE(log.isOpen());
    hostMillis += 54999;
    if(i > 1) TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.begin(path)); // doesn't count
    ++hostMillis;
  }
  return log.begin(path);
}

// readKey and check it against the model: the record with the largest key <= k (or the first record),
// returned with UNIXtime set to k rounded down to the interval.
static void checkRead(IotaLog& log, const std::vector<ModelRec>& m, uint32_t k, uint16_t interval, const char* where){
  IotaLogRecord r; r.UNIXtime = k;
  int rc = log.readKey(&r);
  uint32_t kk = k - k % interval;
  char msg[160];
  snprintf(msg, sizeof msg, "%s: key %u (first %u last %u)", where, kk, m.front().key, m.back().key);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(kk, r.UNIXtime, msg);
  if(kk < m.front().key){
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, rc, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(m.front().serial, r.serial, msg);
    return;
  }
  auto it = std::upper_bound(m.begin(), m.end(), kk, [](uint32_t v, const ModelRec& x){ return v < x.key; });
  const ModelRec& want = *(it - 1);
  TEST_ASSERT_EQUAL_INT_MESSAGE(kk > m.back().key ? 1 : 0, rc, msg);          // B17: past the end is 1
  TEST_ASSERT_EQUAL_INT32_MESSAGE(want.serial, r.serial, msg);
  TEST_ASSERT_EQUAL_DOUBLE_MESSAGE(want.key / 5.0, r.logHours, msg);
}

static void checkBounds(IotaLog& log, const std::vector<ModelRec>& m, const char* where){
  char msg[96]; snprintf(msg, sizeof msg, "%s: bounds", where);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(m.front().key, log.firstKey(), msg);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(m.back().key, log.lastKey(), msg);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(m.front().serial, log.firstSerial(), msg);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(m.back().serial, log.lastSerial(), msg);
}

void setUp(void){ SD.reset(); hostLog.clear(); ESP.restarts = 0; }
void tearDown(void){}

static void test_new_log_is_empty(void){
  IotaLog log(RS, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(log.isOpen());
  TEST_ASSERT_TRUE(SD.exists("/iotawatt"));
  IotaLogRecord r; r.UNIXtime = T0;
  TEST_ASSERT_EQUAL_INT(1, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));     // second begin is a no-op
}

static void test_sequential_write_and_keyed_reads(void){
  IotaLog log(RS, 5, 1, 24);
  log.begin(PATH);
  std::vector<ModelRec> m;
  for(int i = 0; i < 600; i++){
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    m.push_back({T0 + 5 * (uint32_t)i, i});
  }
  checkBounds(log, m, "sequential");
  for(uint32_t k = T0 - 20; k < T0 + 5 * 600 + 20; k += 1) checkRead(log, m, k, 5, "sequential");
}

static void test_holes_return_previous_record(void){
  IotaLog log(RS, 5, 1, 0);
  log.begin(PATH);
  std::vector<ModelRec> m; uint32_t k = T0; int32_t s = 0;
  for(int i = 0; i < 200; i++){
    put(log, k); m.push_back({k, s++});
    k += 5 * (1 + (i % 7 == 0 ? 37 : 0) + (i % 13 == 0 ? 3 : 0));      // gaps of various lengths
  }
  for(uint32_t q = T0; q <= m.back().key + 10; q += 5) checkRead(log, m, q, 5, "holes");
}

static void test_write_rejects_non_increasing_keys(void){
  IotaLog log(RS, 5, 1, 0);
  log.begin(PATH);
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 100));
  TEST_ASSERT_EQUAL_INT(1, put(log, T0 + 100));      // same key
  TEST_ASSERT_EQUAL_INT(1, put(log, T0 + 50));       // older key
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 105));
  TEST_ASSERT_EQUAL_INT32(1, log.lastSerial());
}

// Wrap: the file stops growing at max size and overwrites the oldest record.
static void test_wrap_keeps_bounds_and_reads_exact(void){
  IotaLog log(RS, 5, 0, 0);                        // 0 days -> minimum: 1 hour = 720 records
  log.begin(PATH);
  std::vector<ModelRec> all;
  const uint32_t cap = 720;
  for(uint32_t i = 0; i < cap * 3 + 17; i++){
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    all.push_back({T0 + 5 * i, (int32_t)i});
    std::vector<ModelRec> m(all.end() - std::min<size_t>(all.size(), cap), all.end());
    // B25: after the write that lands on the last physical record, firstKey must not equal lastKey.
    char where[48]; snprintf(where, sizeof where, "after write %u", i);
    checkBounds(log, m, where);
  }
  TEST_ASSERT_EQUAL_UINT32(cap * RS, log.fileSize());
  std::vector<ModelRec> m(all.end() - cap, all.end());
  for(uint32_t k = all.front().key; k <= all.back().key + 10; k += 5) checkRead(log, m, k, 5, "wrapped");
}

// Reopen: a new IotaLog on the same file reconstructs first/last and the wrap point.
static void test_reopen_reconstructs_state(void){
  const uint32_t cap = 720;
  for(uint32_t total : {1u, 2u, 500u, cap - 1, cap, cap + 1, cap + 359, 2 * cap - 1, 2 * cap, 5 * cap + 123}){
    SD.reset();
    std::vector<ModelRec> all;
    {
      IotaLog log(RS, 5, 0, 24);
      log.begin(PATH);
      for(uint32_t i = 0; i < total; i++){ put(log, T0 + 5 * i); all.push_back({T0 + 5 * i, (int32_t)i}); }
      log.end();
    }
    IotaLog again(RS, 5, 0, 24);
    TEST_ASSERT_EQUAL_INT(0, again.begin(PATH));
    TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
    std::vector<ModelRec> m(all.end() - std::min<size_t>(all.size(), cap), all.end());
    char where[48]; snprintf(where, sizeof where, "reopen after %u", total);
    checkBounds(again, m, where);
    for(uint32_t k = m.front().key; k <= m.back().key; k += 5 * 7) checkRead(again, m, k, 5, where);
    // and it keeps writing correctly after reopening
    uint32_t next = all.back().key + 5;
    TEST_ASSERT_EQUAL_INT(0, put(again, next));
    all.push_back({next, (int32_t)total});
    std::vector<ModelRec> m2(all.end() - std::min<size_t>(all.size(), cap), all.end());
    checkBounds(again, m2, where);
  }
}

static void test_failed_io_does_not_commit(void){
  IotaLog log(256, 60, 1, 2);
  log.begin(PATH);
  auto d = SD.data(PATH);
  hostSDSpace = 260;                          // only part of the preformat fits
  TEST_ASSERT_EQUAL_INT(3, put(log, T0));
  TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL_INT(0, put(log, T0));
  uint8_t zero[512] = {}, padding[512];
  d->readAt(256, padding, sizeof padding);
  TEST_ASSERT_EQUAL_MEMORY(zero, padding, sizeof padding);
  for(int fault = 0; fault < 3; fault++){
    d->failSeek = fault == 0; hostSDSpace = fault == 1 ? 17 : -1; d->failSync = fault == 2;
    TEST_ASSERT_EQUAL_INT(3, put(log, T0 + 60));
    TEST_ASSERT_EQUAL_UINT32(T0, log.lastKey());
    TEST_ASSERT_EQUAL_INT(0, log.lastSerial());
    TEST_ASSERT_EQUAL_UINT32(256, log.fileSize());
  }
  d->failSync = false;
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 60));
}

static void test_wrap_writes_stay_forward(void){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 720; i++) put(log, T0 + 5 * i);
  auto d = SD.data(PATH);
  d->backwardSeeks = 0;
  for(int i = 720; i < 980; i++) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  TEST_ASSERT_EQUAL_UINT32(0, d->backwardSeeks); // includes two 32 KiB cluster boundaries
  d->shortRead = true;
  TEST_ASSERT_EQUAL_INT(3, put(log, T0 + 4900));
  TEST_ASSERT_EQUAL_INT(979, log.lastSerial());
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(3, log.readSerial(&r, log.firstSerial()));
  d->shortRead = false;
  r.serial = 979;
  TEST_ASSERT_EQUAL_INT(0, log.readNext(&r)); // a reader can reconcile the landed write
  TEST_ASSERT_EQUAL_INT(980, r.serial);
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 4900));
  d->failSync = true;                         // previous write was synced on retry
  TEST_ASSERT_EQUAL_INT(3, put(log, T0 + 4960));
  TEST_ASSERT_EQUAL_INT(3, log.readSerial(&r, log.firstSerial()));
  d->failSync = false;
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 4960));
  TEST_ASSERT_EQUAL_INT(981, log.lastSerial());
}

static void test_partial_overwrite_requires_recovery(void){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 720; i++) put(log, T0 + 5 * i);
  hostSDSpace = 1;
  int rc = put(log, T0 + 3600);
  hostSDSpace = -1;
  TEST_ASSERT_EQUAL_INT(3, rc);
  TEST_ASSERT_FALSE(log.isOpen());
  TEST_ASSERT_EQUAL_INT(719, log.lastSerial());
  IotaLogRecord r;
  TEST_ASSERT_NOT_EQUAL(0, log.readSerial(&r, 0));
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 1));
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 3600));
  TEST_ASSERT_EQUAL_INT(720, log.lastSerial());
}

static void test_holes_do_not_stop_eviction(void){
  for(int run : {3, 90}){
    SD.reset();
    IotaLog log(256, 5, 0, 0);
    log.begin(PATH);
    for(int i = 0; i < 1500; i++) put(log, T0 + 5 * i);
    log.end();
    auto d = SD.data(PATH);
    uint8_t zero[256] = {};
    for(int i = 880; i < 880 + run; i++) d->writeAt((i % 720) * 256, zero, sizeof zero);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 1500; i < 1600; i++) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    TEST_ASSERT_EQUAL_INT(880, log.firstSerial());
    IotaLogRecord evicted; evicted.UNIXtime = T0 + 5 * 820;
    TEST_ASSERT_EQUAL_INT(1, log.readKey(&evicted));
    TEST_ASSERT_EQUAL_UINT32(T0 + 5 * (880 + run), log.firstKey());
    unsigned reads = d->reads;
    TEST_ASSERT_EQUAL_INT(1, log.readKey(&evicted));
    TEST_ASSERT_EQUAL_UINT32(reads, d->reads); // no second scan of the same gap
    log.end();
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    TEST_ASSERT_TRUE(SD.data(PATH) == d);
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 8000));
    TEST_ASSERT_EQUAL_INT(881, log.firstSerial());
    TEST_ASSERT_EQUAL_UINT32(T0 + 5 * (880 + run), log.firstKey());
    IotaLogRecord r; r.UNIXtime = log.firstKey() - 5;
    TEST_ASSERT_EQUAL_INT(1, log.readKey(&r));
  }
}

static void test_unreadable_head_sector(void){
  for(int n : {500, 1000}){
    SD.reset();
    IotaLog log(256, 5, 0, 32);
    log.begin(PATH);
    for(int i = 0; i < n; i++) put(log, T0 + 5 * i);
    log.end();
    auto d = SD.data(PATH);
    d->badSectors.insert((n - 1) % 720 / 2);
    TEST_ASSERT_EQUAL_INT(0, waitOpen(log, PATH, 14));
    TEST_ASSERT_EQUAL_INT(n - 3, log.lastSerial());
    TEST_ASSERT_EQUAL_INT(IotaLog::CLOSED, put(log, T0 + 5 * n)); // it stays dead here
    TEST_ASSERT_EQUAL_INT(3, log.begin(PATH));
    d->badSectors.clear();
    hostReadFail = true;
    int rc = log.begin(PATH);
    hostReadFail = false;
    TEST_ASSERT_EQUAL_INT(3, rc);
    TEST_ASSERT_TRUE(SD.data(PATH) == d);
  }
}

static void test_unwrapped_long_leading_gap(void){
  IotaLog log(256, 5, 1, 0);
  log.begin(PATH);
  for(int i = 0; i < 200; i++) put(log, T0 + 5 * i);
  log.end();
  auto d = SD.data(PATH);
  uint8_t zero[256] = {};
  for(int i = 0; i < 90; i++) d->writeAt(i * 256, zero, sizeof zero);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_UINT32(T0 + 450, log.firstKey());
  IotaLogRecord r; r.UNIXtime = T0 - 1000;
  TEST_ASSERT_EQUAL_INT(1, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 1000));
  TEST_ASSERT_EQUAL_UINT32(T0 + 450, log.firstKey());
}

// Losing a cluster at either physical end must not hide the newer lap.
static void checkCluster(int slot, int count){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 1740; i++) put(log, T0 + 5 * i);
  log.end();
  auto d = SD.data(PATH);
  uint8_t zero[256] = {};
  for(int i = slot; i < slot + count; i++) d->writeAt(i * 256, zero, sizeof zero);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == d);
  TEST_ASSERT_EQUAL_INT(1739, log.lastSerial());
  TEST_ASSERT_EQUAL_INT(1020, log.firstSerial());
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * 1740));
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 1739));
  TEST_ASSERT_EQUAL_UINT32(T0 + 5 * 1739, r.UNIXtime);
}

static void test_cluster_at_zero(void){ checkCluster(0, 70); }
static void test_cluster_at_ring_end(void){ checkCluster(720 - 128, 128); }

static void test_cold_lookup_past_cluster(void){
  auto key = [](int i){ return T0 + 5 * (i + i / 97 * 2 + i / 1001 * 7); };
  IotaLog log(256, 5, 1, 0);
  log.begin(PATH);
  for(int i = 0; i < 3000; i++) put(log, key(i));
  log.end();
  auto d = SD.data(PATH);
  uint8_t zero[256] = {};
  for(int i = 1500; i < 2524; i++) d->writeAt(i * 256, zero, sizeof zero);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  IotaLogRecord r; r.UNIXtime = key(2524);
  TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(2524, r.serial);
  r.UNIXtime = key(2523);
  TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(1499, r.serial);
}

static void test_damage_across_ring_and_padding(void){
  IotaLog log(256, 5, 1, 32);
  log.begin(PATH);
  for(int i = 0; i < 1450; i++){
    if(i == 725) log.setDays(0);
    put(log, T0 + 5 * i);
  }
  log.end();
  auto d = SD.data(PATH);
  uint8_t sector[512]; memset(sector, 0xff, sizeof sector);
  d->writeAt(724 * 256, sector, sizeof sector);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == d);
  TEST_ASSERT_EQUAL_INT(1448, log.lastSerial());
  TEST_ASSERT_EQUAL_INT(724, log.firstSerial());
}

static void test_hole_reads_use_valid_neighbours(void){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 1000; i++) put(log, T0 + 5 * i);
  log.end();
  auto d = SD.data(PATH);
  double bad = NAN;
  for(int i : {980, 981}) d->writeAt((i % 720) * 256 + 8, (uint8_t*)&bad, 8);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  IotaLogRecord r;
  for(int i : {980, 981, 982, 980}){
    r.UNIXtime = T0 + 5 * i;
    TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
    TEST_ASSERT_EQUAL_UINT32(T0 + 5 * i, r.UNIXtime);
    TEST_ASSERT_EQUAL_INT(i == 982 ? 982 : 979, r.serial);
  }
  TEST_ASSERT_EQUAL_INT(0, log.readNext(&r));
  TEST_ASSERT_EQUAL_INT(982, r.serial);
  TEST_ASSERT_EQUAL_INT(4, log.readSerial(&r, 981));
  // A previously cached endpoint can also tear.
  d->writeAt((982 % 720) * 256 + 8, (uint8_t*)&bad, 8);
  r.UNIXtime = T0 + 5 * 982;
  TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(979, r.serial);
}

static void test_torn_key_at_oldest(void){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 1000; i++) put(log, T0 + 5 * i);
  log.end();
  // Only the key of the next overwrite landed.
  auto d = SD.data(PATH);
  IotaLogRecord r;
  uint32_t next = T0 + 5 * 999; // equal to newest: the rejected header still looks in-range
  d->writeAt(280 * 256, (uint8_t*)&next, 4);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == d);
  TEST_ASSERT_EQUAL_UINT32(T0 + 5 * 281, log.firstKey());
  TEST_ASSERT_EQUAL_INT(4, log.readSerial(&r, 280));
}

static void test_sync_failure_reconciles_batch(void){
  IotaLog log(256, 5, 1, 24);
  log.begin(PATH);
  auto d = SD.data(PATH);
  for(int i = 0; i < 12; i++) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  TEST_ASSERT_EQUAL_UINT32(1, d->syncs);          // growth only
  d->failSync = true;
  TEST_ASSERT_EQUAL_INT(3, put(log, T0 + 60));
  TEST_ASSERT_EQUAL_UINT32(T0 + 55, log.lastKey());
  d->failSync = false;
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 60));  // bytes reached the card despite failed sync
  TEST_ASSERT_EQUAL_INT(12, log.lastSerial());
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 65));
  log.end();
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(13, log.lastSerial());
}

// Keep each original record as the oracle, including bytes outside its header.
// A missing serial is a hole, never permission to renumber the surviving data.
enum Tear { BAD_HOURS, ZEROED, BAD_SERIAL };
static void exerciseTear(int size, int total, int torn, int lost, Tear fault = BAD_HOURS){
  SD.reset();
  IotaLog log(size, 5, 0, 32);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  auto d = SD.data(PATH);
  std::map<int, IotaLogRecord> live;
  auto append = [&](int s){
    IotaLogRecord r;
    r.UNIXtime = T0 + 5 * s;
    r.logHours = s;
    r.accum1[0] = s + 0.5;
    r.accum2[14] = -s;
    TEST_ASSERT_EQUAL_INT(0, log.write(&r));
    TEST_ASSERT_EQUAL_INT(s, r.serial);
    live[s] = r;
    live.erase(s - 720);
  };
  for(int i = 0; i < total; i++) append(i);
  log.end();
  for(int i = torn; i < torn + lost; i++){
    IotaLogRecord bad;
    if(fault == BAD_HOURS){ bad = live.at(i); bad.logHours = NAN; }
    if(fault == BAD_SERIAL){ bad = live.at(i); bad.serial = 9999; }
    d->writeAt((i % 720) * size, (uint8_t*)&bad, size);
    live.erase(i);
  }
  int newest = live.rbegin()->first;
  if(newest >= 720) log.setDays(1);   // increasing retention must not move a wrapped slot
  for(int pass = 0; pass < 3; pass++){
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    TEST_ASSERT_TRUE(SD.data(PATH) == d);
    TEST_ASSERT_EQUAL_INT(newest, log.lastSerial());
    TEST_ASSERT_EQUAL_INT(std::max(0, newest - 719), log.firstSerial());
    TEST_ASSERT_EQUAL_UINT32(live.begin()->second.UNIXtime, log.firstKey());
    for(int i = log.firstSerial(); i <= newest; i++){
      IotaLogRecord r;
      if(!live.count(i)) TEST_ASSERT_EQUAL_INT(4, log.readSerial(&r, i));
      else {
        TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, i));
        TEST_ASSERT_EQUAL_MEMORY(&live.at(i), &r, size);
      }
    }
    if(pass < 2) for(int n = 0; n <= lost; n++) append(++newest);
    log.end();
  }
}

static void test_unwrapped_slot_zero_is_a_hole(void){
  for(int size : {256, 32}) exerciseTear(size, 10, 0, 1);
  exerciseTear(32, 40, 0, 16, ZEROED);
}

static void test_torn_eof_does_not_shrink_ring(void){
  exerciseTear(256, 1440, 1439, 1);
  exerciseTear(256, 1440, 1438, 2, ZEROED);
  exerciseTear(256, 721, 719, 2, ZEROED);
  exerciseTear(256, 1700, 1439, 1, BAD_SERIAL); // physical EOF well away from newest
}

static void test_sector_holes_preserve_serial_bytes(void){
  for(int size : {256, 32}){
    int sector = 512 / size;
    for(int total : {1440, 1456, 1808, 2144, 3728}){
      for(int i = total - 64; i < total; i += sector)
        exerciseTear(size, total, i, sector, i % (sector * 2) ? BAD_HOURS : ZEROED);
    }
  }
}

static void test_retention_changes_do_not_remap_a_ring(void){
  IotaLog log(256, 5, 0, 32);
  log.begin(PATH);
  auto d = SD.data(PATH);
  log.setDays(1);
  for(int i = 0; i < 725; i++) put(log, T0 + 5 * i);
  TEST_ASSERT_TRUE(d->size > log.fileSize());
  log.setDays(0); // wrap at 725, not at the end of preformat
  for(int i = 725; i < 727; i++) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.end();
  double bad = NAN;
  d->writeAt(256 + 8, (uint8_t*)&bad, 8);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(725, log.lastSerial());
  log.setDays(0);
  for(int i = 726; i <= 1451; i++) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.end();
  IotaLog again(256, 5, 1, 32);
  TEST_ASSERT_EQUAL_INT(0, again.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == d);
  TEST_ASSERT_EQUAL_INT(727, again.firstSerial());
  for(int i = 727; i <= 1451; i++){
    IotaLogRecord r;
    TEST_ASSERT_EQUAL_INT(0, again.readSerial(&r, i));
    TEST_ASSERT_EQUAL_UINT32(T0 + 5 * i, r.UNIXtime);
  }
}

static void test_failed_read_does_not_publish(void){
  IotaLog log(256, 5, 1, 0);
  log.begin(PATH);
  for(int i = 0; i < 3; i++) put(log, T0 + 5 * i);
  auto d = SD.data(PATH);
  IotaLogRecord r; r.UNIXtime = T0 + 5; r.serial = 99;
  d->shortRead = true;
  TEST_ASSERT_EQUAL_INT(3, log.readKey(&r));
  TEST_ASSERT_EQUAL_INT(99, r.serial);
  d->shortRead = false;
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 1));
  log.end();
  TEST_ASSERT_EQUAL_INT(2, log.readSerial(&r, 1));
  d->shortRead = true;
  TEST_ASSERT_EQUAL_INT(3, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == d);
  d->shortRead = false;
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_UINT32(T0 + 10, log.lastKey());
  int32_t bogus = 42;
  d->writeAt(256 + 4, (uint8_t*)&bogus, 4);
  TEST_ASSERT_EQUAL_INT(4, log.readSerial(&r, 1));
  TEST_ASSERT_EQUAL_INT(1, r.serial);
}

static void test_salvage_mismatched_serial(void){
  {
    IotaLog log(RS, 5, 1, 0);
    log.begin(PATH);
    for(int i = 0; i < 100; i++) put(log, T0 + 5 * i);
    log.end();
  }
  int32_t bogus = 9999;                                         // corrupt the last record's serial
  SD.data(PATH)->writeAt(99 * RS + 4, (const uint8_t*)&bogus, 4);
  IotaLog again(RS, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, again.begin(PATH));
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  TEST_ASSERT_EQUAL_INT(98, again.lastSerial());
  TEST_ASSERT_EQUAL_UINT32(100 * RS, SD.data(PATH)->size);
  TEST_ASSERT_FALSE(hostLog.empty());
  TEST_ASSERT_EQUAL_INT(0, put(again, T0 + 495));
  again.end();
  TEST_ASSERT_EQUAL_INT(0, again.begin(PATH));
  TEST_ASSERT_EQUAL_INT(99, again.lastSerial());
}

static void test_ambiguous_capacity_is_quarantined(void){
  // Slot 720 could be padding or a torn record. Every surviving serial fits
  // both capacities; choosing the smaller would change the next write slot.
  auto d = SD.create(PATH);
  d->size = 721 * RS;
  for(int i = 0; i < 720; i++){
    IotaLogRecord r;
    r.serial = 720 * 721 + i;
    r.UNIXtime = T0 + 5 * i;
    d->writeAt(i * RS, (uint8_t*)&r, RS);
  }
  IotaLog log(RS, 5, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) != d);
  TEST_ASSERT_TRUE(SD.data((std::string(PATH) + ".damaged-" + std::to_string(localTime())).c_str()) == d);
}

static void test_excessive_damage_is_quarantined(void){
  IotaLog log(256, 5, 0, 0);
  log.begin(PATH);
  for(int i = 0; i < 1440; i++) put(log, T0 + 5 * i);
  log.end();
  auto d = SD.data(PATH);
  double bad = NAN;
  for(int i = 660; i < 720; i++) d->writeAt(i * 256 + 8, (uint8_t*)&bad, 8);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) != d);
  TEST_ASSERT_TRUE(SD.data((std::string(PATH) + ".damaged-" + std::to_string(localTime())).c_str()) == d);
}

// Bad input: a file that isn't a whole number of records (e.g. power lost mid-write) must not crash.
static void test_truncated_file_does_not_crash(void){
  {
    IotaLog log(RS, 5, 1, 0);
    log.begin(PATH);
    for(int i = 0; i < 40; i++) put(log, T0 + 5 * i);
    log.end();
  }
  SD.data(PATH)->size -= 7;
  IotaLog again(RS, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, again.begin(PATH));
  TEST_ASSERT_EQUAL_INT(38, again.lastSerial());
  TEST_ASSERT_EQUAL_INT(0, put(again, T0 + 195));
  TEST_ASSERT_EQUAL_UINT32(40 * RS, SD.data(PATH)->size);
  IotaLogRecord r; r.UNIXtime = T0 + 50;
  again.readKey(&r);
}

// Bad input: random workload: random gaps, reopens and lookups, against the model.
static void test_fuzz_random_workload(void){
  uint32_t seed = 4242;
  auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
  const uint32_t cap = 720;
  std::vector<ModelRec> all; uint32_t k = T0; int32_t s = 0;
  IotaLog* log = new IotaLog(RS, 5, 0, 24);
  log->begin(PATH);
  for(int step = 0; step < 6000; step++){
    int op = rnd() % 100;
    if(op < 70){
      k += 5 * (1 + ((rnd() % 10 == 0) ? rnd() % 50 : 0));
      TEST_ASSERT_EQUAL_INT(0, put(*log, k)); all.push_back({k, s++});
    } else if(op < 72){
      log->end(); delete log;
      log = new IotaLog(RS, 5, 0, 24);
      TEST_ASSERT_EQUAL_INT(0, log->begin(PATH));
      TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
    } else if(!all.empty()){
      std::vector<ModelRec> m(all.end() - std::min<size_t>(all.size(), cap), all.end());
      uint32_t span = m.back().key - m.front().key + 200;
      checkRead(*log, m, m.front().key - 100 + (uint32_t)(((uint64_t)rnd() << 15 | rnd()) % span), 5, "fuzz");
    }
  }
  delete log;
}

// B25: a wrapped log larger than 2 GB. The file is synthesized (sparse, generated on read), so this
// needs no memory: 15,000,000 records of 256 bytes = 3.84 GB, wrap point near the end so that
// offset + wrap passes 4 GB for most of the log.
static void test_huge_wrapped_log_over_2GB(void){
  const uint32_t N = 15000000, W = N - 1000;                    // physical index of the oldest record
  const int32_t S0 = W; // the oldest serial must live at W
  auto d = SD.create(PATH);
  d->size = (uint64_t)N * 256;
  d->generator = [=](uint64_t pos, uint8_t* out, size_t len){
    for(size_t i = 0; i < len; i++){
      uint64_t p = (pos + i) / 256, off = (pos + i) % 256;
      uint32_t L = (uint32_t)((p + N - W) % N);                 // logical index
      uint8_t rec[16];
      uint32_t key = T0 + 5 * L; int32_t serial = S0 + (int32_t)L; double hours = key / 5.0;
      memcpy(rec, &key, 4); memcpy(rec + 4, &serial, 4); memcpy(rec + 8, &hours, 8);
      out[i] = off < 16 ? rec[off] : 0;
    }
  };
  IotaLog log(256, 5, 365, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  TEST_ASSERT_EQUAL_UINT32(T0, log.firstKey());
  TEST_ASSERT_EQUAL_UINT32(T0 + 5 * (N - 1), log.lastKey());
  std::vector<ModelRec> ends = {{T0, S0}, {T0 + 5 * (N - 1), S0 + (int32_t)N - 1}};
  for(uint32_t L : {0u, 1u, 999u, 1000u, 1001u, 8388608u, 9000000u, N / 2, N - 2, N - 1}){
    IotaLogRecord r; r.UNIXtime = T0 + 5 * L;
    TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
    char msg[64]; snprintf(msg, sizeof msg, "logical record %u", L);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(S0 + (int32_t)L, r.serial, msg);
    TEST_ASSERT_EQUAL_DOUBLE_MESSAGE((T0 + 5.0 * L) / 5.0, r.logHours, msg);
  }
}

static void test_setDays_clamps(void){
  IotaLog a(256, 5, 365, 0);   TEST_ASSERT_EQUAL_UINT32(365, a.setDays(365));
  IotaLog b(256, 5, 1000, 0);  TEST_ASSERT_EQUAL_UINT32(970, b.setDays(1000));   // 4 GB limit (was 29 days)
  IotaLog c(256, 5, 0, 0);     TEST_ASSERT_EQUAL_UINT32(0, c.setDays(0));        // 1 hour minimum, reported as 0 days
}

// B58: reopening a log (end() then begin()) must not leak the previous path. Counted with ASan's
// allocator statistics: the live heap is the same after 100 reopen cycles as after the first.
extern "C" size_t __sanitizer_get_current_allocated_bytes();   // ASan runtime
static void test_reopen_does_not_leak_path(void){
  IotaLog log(256, 5, 365, 24);
  log.begin("/iotawatt/reopen.log"); log.end();
  log.begin("/iotawatt/reopen.log"); log.end();                 // warm up (SD stand-in, String buffers)
  size_t before = __sanitizer_get_current_allocated_bytes();
  for(int i = 0; i < 100; i++){ log.begin("/iotawatt/reopen.log"); log.end(); }
  size_t after = __sanitizer_get_current_allocated_bytes();
  TEST_ASSERT_TRUE_MESSAGE(after <= before + 64, "heap grew over 100 reopen cycles");
}

static void test_quarantine_preserves_unrecoverable_log(void){
  IotaLog log(RS, 5, 1, 0);
  log.begin(PATH);
  for(int i = 0; i < 4000; i++) put(log, T0 + 5 * i);
  log.end();
  auto d = SD.data(PATH);
  for(int i = 1; i < 4000; i += 2){ int32_t bogus = 1000000 + 7 * i; d->writeAt(i * RS + 4, (const uint8_t*)&bogus, 4); }
  auto original = d->pages;
  SD.failRename = true;
  TEST_ASSERT_EQUAL_INT(4, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(4, put(log, T0 + 20000));
  TEST_ASSERT_TRUE(SD.data(PATH) == d && d->pages == original);
  TEST_ASSERT_TRUE(d->reads <= 1024);
  log.end();
  SD.failRename = false;
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(0, ESP.restarts);
  TEST_ASSERT_FALSE(hostLog.empty());
  TEST_ASSERT_TRUE(SD.data((std::string(PATH) + ".damaged-" + std::to_string(localTime())).c_str()) == d);
  TEST_ASSERT_EQUAL_UINT32(0, log.fileSize());
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 20000));
  TEST_ASSERT_TRUE(d->pages == original);
}

// A failed boundary read advances SdFat's cluster but not its byte offset.
// Cover the next read, a direct write, and a write at the exact failed offset
// (including zero, where seekSet(0) can take the same-position shortcut).
static void test_half_advanced_cursor(){
  SD.clusterBytes = 1024;
  for(int n : {1000, 720}){
    SD.reset();
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    log.end();
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    IotaLogRecord r;
    auto fault = [&](int serial){
      FatFile::failNextBoundaryRead = true;
      TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.readSerial(&r, serial));
      TEST_ASSERT_FALSE(FatFile::failNextBoundaryRead);
    };
    if(n == 1000){
      TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 799));
      fault(800);
      TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 805));
      TEST_ASSERT_EQUAL_INT(805, r.serial);
    }
    fault(n - 720);
    auto file = SD.data(PATH);
    for(int i = n; i < n + 12; ++i){
      TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
      file->readAt((i % 720) * 256, (uint8_t*)&r, sizeof r);
      TEST_ASSERT_EQUAL_INT(i, r.serial);
    }
    log.end();
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    TEST_ASSERT_EQUAL_INT(n + 11, log.lastSerial());
  }
  SD.clusterBytes = 32768;
}

// A failed oldest probe is not evidence of a torn record. Callers can
// clamp to firstKey() before they ever ask readKey() for the old sample.
static void test_history_retries_unreadable_oldest(){
  IotaLog history(256, 60, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, history.begin(PATH));
  for(int i = 0; i < 100; ++i) TEST_ASSERT_EQUAL_INT(0, put(history, T0 + 60 * i));
  history.end();
  auto file = SD.data(PATH);
  file->badSectors.insert(0);
  hostMillis = UINT32_MAX - 30000;
  TEST_ASSERT_EQUAL_INT(0, history.begin(PATH));
  unsigned before = FatFile::reads;
  for(int i = 0; i < 1000; ++i) TEST_ASSERT_EQUAL_UINT32(T0 + 120, history.firstKey());
  TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
  IotaLogRecord r;
  for(int i = 0; i < 1000; ++i){
    r.UNIXtime = T0;
    TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, history.readKey(&r));
    TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, history.readSerial(&r, 0));
  }
  TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
  hostMillis += 59999; // wraps millis()
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
  ++hostMillis;
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT(before + 1, FatFile::reads);
  file->badSectors.clear();
  hostMillis += 59999;
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT(before + 1, FatFile::reads);
  ++hostMillis;
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT32(T0, history.firstKey());
  TEST_ASSERT_EQUAL_INT(0, history.readSerial(&r, 0));
  TEST_ASSERT_EQUAL_UINT32(T0, r.UNIXtime);
  TEST_ASSERT_EQUAL_INT(0, history.readNext(&r));
  TEST_ASSERT_EQUAL_INT(1, r.serial);
}

// Random unreadable runs in linear logs and rings. The log never opens before
// records that can be read, or without more than the last 64.
static void test_unreadable_runs_never_hide_records(){
  std::mt19937 any(77);
  for(int k = 0; k < 700; ++k){
    SD.reset();
    IotaLog log(256, 5, 0, any() % 2 ? 32 : 0);    // wraps after 720 slots
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    const int n = 1 + any() % (any() % 3 ? 2500 : 700);
    for(int i = 0; i < n; ++i) put(log, T0 + 5 * i);
    log.end();
    auto file = SD.data(PATH);
    const int slots = file->size / 256, ring = n > 720 ? 720 : slots;
    char where[120];
    int w = snprintf(where, sizeof where, "n=%d slots=%d", n, slots);
    for(int runs = 1 + any() % 3; runs; --runs){
      const int len = 1 + any() % (any() % 2 ? 4 : any() % 2 ? 40 : 200), last = (n - 1) % ring / 2;
      const int at = any() % 4 ? any() % 2 ? last - int(any() % (len + 3)) : last + int(any() % 4) : any() % 2 ? 0 : slots / 2 - len;
      w += snprintf(where + w, sizeof where - w, " %d+%d", at, len);
      for(int i = std::max(at, 0); i < at + len && i <= slots / 2; ++i) file->badSectors.insert(i);
    }
    int scans = 1;
    while(log.begin(PATH) && scans < 40){ ++scans; hostMillis += 55000; }
    if(SD.data(PATH) != file) continue;            // set aside, whole
    TEST_ASSERT_TRUE_MESSAGE(log.isOpen(), where);
    TEST_ASSERT_TRUE_MESSAGE(log.lastSerial() == n - 1 || (scans > 13 && log.lastSerial() < n - 1 && log.lastSerial() >= n - 65), where);
    for(int i = log.lastSerial() + 1; i < n; ++i) TEST_ASSERT_TRUE_MESSAGE(file->badSectors.count(i % ring / 2), where);
  }
}

static void test_datalog_quarantine_resumes_logging(){
  for(char probe : {'a', 'b', 'c', 'd'}){
    SD.reset();
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    int n = probe == 'd' ? 800 : 200;
    for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    log.end();
    auto file = SD.data(PATH);
    uint8_t zero[512] = {};
    if(probe == 'a') file->writeAt(91 * 512, zero, sizeof zero);
    if(probe == 'c') file->pages.clear(); // keep the extent, lose every header
    if(probe == 'a') file->badSectors = {90};
    if(probe == 'b') file->badSectors = {90, 91};
    if(probe == 'c') file->badSectors = {99};
    if(probe == 'd') file->badSectors = {30, 31}; // writer at slot 80
    log.end();
    if(probe != 'c'){ // the newest record can be read: holes, not damage
      TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
      TEST_ASSERT_TRUE(SD.data(PATH) == file);
      TEST_ASSERT_EQUAL_INT(n - 1, log.lastSerial());
      TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * n));
      continue;
    }
    TEST_ASSERT_EQUAL_INT(0, waitOpen(log, PATH, 36));
    TEST_ASSERT_TRUE(SD.data((std::string(PATH) + ".damaged-" + std::to_string(localTime())).c_str()) == file);
    TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * n));
    TEST_ASSERT_EQUAL_INT(0, log.lastSerial());
  }
}

static void test_linear_integration_prefix_cannot_hide_a_wrap(){
  for(int n : {800, 1000, 5000}){
    SD.reset();
    IotaLog log(32, 5, 366, 32);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    log.end();
    SD.data(PATH)->badSectors = {0};
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    TEST_ASSERT_EQUAL_UINT32(T0 + 80, log.firstKey());
    TEST_ASSERT_EQUAL_INT(n - 1, log.lastSerial());
  }
}

static void test_integration_excess_holes_need_readable_evidence(){
  IotaLog log(RS, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 200; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.end();
  auto file = SD.data(PATH);
  file->badSectors = {9, 10}; // 32 unreadable slots, but serial 199 is readable
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == file);
  TEST_ASSERT_EQUAL_INT(199, log.lastSerial());
  log.end();
  file->badSectors.clear();
  // The same slots with readable, invalid bytes still warrant quarantine.
  uint8_t zeros[1024] = {};
  file->writeAt(9 * 512, zeros, sizeof zeros);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) != file);
  TEST_ASSERT_EQUAL_UINT32(0, log.fileSize());
}

static void checkBadSectorPairs(int n){
  SD.reset();
  IotaLog log(RS, 5, 0, 0); // wraps after 720 slots
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.end();
  auto file = SD.data(PATH);
  unsigned sectors = (file->size + 511) / 512;
  for(unsigned a = 0; a < sectors; ++a) for(unsigned b = a + 1; b < sectors; ++b){
    char where[80];
    snprintf(where, sizeof where, "N=%d sectors=%u,%u", n, a, b);
    file->badSectors = {a, b};
    int rc = log.begin(PATH);
    TEST_ASSERT_TRUE_MESSAGE(SD.data(PATH) == file, where);
    if(n == 200 && a == 1 && b == 2) TEST_ASSERT_EQUAL_INT(0, rc); // outside validation window
    if(rc == IotaLog::IO_ERROR){
      // Keep both faults active through the entire retry budget. The
      // original must survive, and the replacement must accept an append.
      for(int attempt = 2; attempt <= 40; ++attempt){
        TEST_ASSERT_FALSE_MESSAGE(log.isOpen(), where);
        TEST_ASSERT_TRUE_MESSAGE(SD.data(PATH) == file, where);
        TEST_ASSERT_EQUAL_INT_MESSAGE(attempt < 40 ? IotaLog::IO_ERROR : IotaLog::OK, log.begin(PATH), where);
      }
      std::string backup = std::string(PATH) + ".damaged-" + std::to_string(localTime());
      TEST_ASSERT_TRUE_MESSAGE(SD.data(backup.c_str()) == file, where);
      TEST_ASSERT_EQUAL_INT_MESSAGE(-1, log.lastSerial(), where);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, put(log, T0 + 5 * n), where);
      log.end();
      TEST_ASSERT_TRUE(SD.remove(PATH));
      TEST_ASSERT_TRUE(SD.rename(backup.c_str(), PATH));
      file->badSectors.clear();
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.begin(PATH), where);
    } else TEST_ASSERT_EQUAL_INT_MESSAGE(0, rc, where);
    TEST_ASSERT_EQUAL_INT_MESSAGE(n - 1, log.lastSerial(), where);
    IotaLogRecord r;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.readSerial(&r, n - 1), where);
    TEST_ASSERT_EQUAL_DOUBLE_MESSAGE((T0 + 5 * (n - 1)) / 5.0, r.logHours, where);
    file->badSectors.clear();
    hostMillis += 60000;
    IotaLog::maintenance();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(T0 + 5 * std::max(0, n - 720), log.firstKey(), where);
    log.end();
  }
}

static void test_linear_bad_sector_pairs(){
  for(int n : {33, 64, 65, 100, 200, 400, 720}) checkBadSectorPairs(n);
}

static void test_wrapped_bad_sector_pairs(){
  for(int n : {721, 735, 736, 737, 751, 752, 753, 800, 801, 1000,
               1079, 1080, 1081, 1376, 1424, 1439, 1440, 1441, 2160, 2879}) checkBadSectorPairs(n);
}

static void test_history_retries_past_a_torn_slot(){
  IotaLog history(256, 60, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, history.begin(PATH));
  for(int i = 0; i < 100; ++i) TEST_ASSERT_EQUAL_INT(0, put(history, T0 + 60 * i));
  history.end();
  auto file = SD.data(PATH);
  uint8_t zero[256] = {};
  file->writeAt(0, zero, sizeof zero);
  file->badSectors.insert(0);
  TEST_ASSERT_EQUAL_INT(0, history.begin(PATH));
  file->badSectors.clear();
  hostMillis += 60000;
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT32(T0 + 60, history.firstKey());
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, history.readSerial(&r, 0));
  TEST_ASSERT_EQUAL_INT(0, history.readSerial(&r, 1));
}

static void test_retry_skips_rotted_hours_once(){
  IotaLog log(256, 60, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 100; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 60 * i));
  log.end();
  auto file = SD.data(PATH);
  file->badSectors = {0};
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  file->badSectors.clear();
  double rotten = 1e30;
  file->writeAt(offsetof(IotaLogRecord, logHours), (uint8_t*)&rotten, sizeof rotten);
  hostMillis += 60000;
  IotaLog::maintenance();
  TEST_ASSERT_EQUAL_UINT32(T0 + 60, log.firstKey());
  unsigned before = FatFile::reads;
  hostMillis += 60000;
  IotaLog::maintenance();
  IotaLogRecord r; r.UNIXtime = T0;
  TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, log.readKey(&r));
  TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
}

static void test_pending_ring_keeps_first_unreadable_slot(){
  for(unsigned sector : {1u, 33u}){ // failure during writer scan or pending readKey scan
    SD.reset();
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 0; i < 720; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    auto file = SD.data(PATH);
    uint8_t zero[256] = {};
    for(unsigned i = 1; i <= 65; ++i) if(i / 2 != sector) file->writeAt(i * 256, zero, sizeof zero);
    file->badSectors = {sector};
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * 720));
    IotaLogRecord r; r.UNIXtime = T0;
    TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, log.readKey(&r));
    TEST_ASSERT_TRUE(log.firstKey() > T0 + 10 * sector);
    file->badSectors.clear();
    hostMillis += 60000;
    IotaLog::maintenance();
    TEST_ASSERT_EQUAL_UINT32(T0 + 10 * sector, log.firstKey());
  }
}

static void test_unreadable_new_lap_with_padding(){
  IotaLog log(RS, 5, 1, 32);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 720; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.setDays(0); // wrap at 720, leaving preformat past the ring
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * 720));
  log.end();
  auto file = SD.data(PATH);
  file->badSectors.insert(0);
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.begin(PATH));
  file->badSectors.clear();
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(720, log.lastSerial());
}

static void test_unreadable_eof_window(){
  IotaLog log(RS, 5, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 1440; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  log.end();
  auto file = SD.data(PATH);
  file->badSectors = {41, 42, 43, 44}; // older probes cannot disprove a missed tail
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.begin(PATH));
  TEST_ASSERT_TRUE(SD.data(PATH) == file);
  file->badSectors.clear();
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  TEST_ASSERT_EQUAL_INT(1439, log.lastSerial());
}

static void test_transient_oldest_probe(){
  SD.clusterBytes = 1024;
  IotaLog log(256, 5, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 723; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  FatFile::failNextBoundaryRead = true;  // writer probes slot 4 next
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * 723));
  TEST_ASSERT_FALSE(FatFile::failNextBoundaryRead);
  TEST_ASSERT_EQUAL_UINT32(T0 + 5 * 4, log.firstKey());
  SD.clusterBytes = 32768;
}

// Synthetic noon poll. Current's six-record lookback straddles a cluster;
// History serves minute-aligned anchors. Compare every payload byte against
// a plain FatFile. Reopen on a different chain without changing logical data.
static void test_fat_seek_budget(){
  for(uint32_t bytes : {32768u, 4096u}) for(bool history : {false, true}){
    SD.clusterBytes = bytes;
    uint32_t n = history ? 4131061 : 6307200, interval = history ? 60 : 5;
    uint32_t oldest = history ? 0 : n - 125;
    uint32_t now = 1797076800 + (history ? 0 : 15);
    auto file = SD.create(PATH);
    file->size = n * 256;
    file->generator = [=](uint64_t pos, uint8_t* out, size_t len){
      while(len){
        IotaLogRecord r;
        uint32_t slot = pos / 256, off = pos % 256;
        r.serial = slot < oldest ? slot + n : slot;
        r.UNIXtime = now - (oldest + n - 1 - r.serial) * interval;
        r.logHours = r.serial / 3600.0;
        r.accum2[14] = r.serial * 9.25;
        size_t chunk = min(len, sizeof(r) - off);
        memcpy(out, (uint8_t*)&r + off, chunk);
        pos += chunk; out += chunk; len -= chunk;
      }
    };
    IotaLog log(256, interval);
    for(uint32_t step : {1u, 129u}){
      FatFile::step = step;
      FatFile::maxSeek = FatFile::links = 0;
      unsigned slices = log.seekStats().slices;
      TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
      unsigned boot = FatFile::links, longest = FatFile::maxSeek;
      TEST_ASSERT_TRUE(boot <= 2 * file->size / bytes);
      TEST_ASSERT_TRUE(log.seekStats().slices - slices >= boot / 128);
      for(uint32_t key : {history ? 1797033600u : now - 30, 1767225600u}){
        if(!history && key == 1767225600u) continue;
        uint32_t end = (oldest + n - 1) % n;
        uint32_t target = end - (now - key) / interval;
        FatFile plain;
        IotaLogRecord expected, actual;
        TEST_ASSERT_TRUE(plain.open(PATH, O_RDONLY));
        TEST_ASSERT_TRUE(plain.seekSet((end + 1) * 256));
        FatFile::links = 0;
        TEST_ASSERT_TRUE(plain.seekSet(target * 256));
        TEST_ASSERT_EQUAL_INT(256, plain.read((uint8_t*)&expected, 256));
        unsigned before = FatFile::links;
        for(int poll = 0; poll < 2; ++poll){
          if(history){
            actual.UNIXtime = log.lastKey();
            TEST_ASSERT_EQUAL_INT(0, log.readKey(&actual));
          } else TEST_ASSERT_EQUAL_INT(0, log.readSerial(&actual, log.lastSerial()));
          FatFile::links = 0;
          actual.UNIXtime = key;
          TEST_ASSERT_EQUAL_INT(0, log.readKey(&actual));
          TEST_ASSERT_EQUAL_MEMORY(&expected, &actual, 256);
          printf("FAT %u step=%u key=%u boot=%u max=%u poll=%d %u -> %u\n",
                 bytes, step, key, boot, longest, poll, before, unsigned(FatFile::links));
          TEST_ASSERT_TRUE(FatFile::links <= 1 + file->size / bytes / 128);
          TEST_ASSERT_EQUAL_UINT32(FatFile::links, log.seekStats().lastLinks);
        }
      }
      if(!history && bytes == 32768 && step == 129){
        // The entire last cluster goes unreadable after begin. The writer's
        // oldest-slot probe must not walk from cluster zero for every hole.
        for(uint32_t i = 1; i <= bytes / 512; ++i) file->badSectors.insert(file->size / 512 - i);
        FatFile::links = 0;
        TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, now + 5));
        printf("unreadable cluster: %u links\n", unsigned(FatFile::links));
        TEST_ASSERT_TRUE(FatFile::links <= 2 * 65 * (1 + file->size / bytes / 128));
      }
      TEST_ASSERT_TRUE(longest <= 8);
      TEST_ASSERT_EQUAL_UINT32(0, FatFile::stale);
      TEST_ASSERT_EQUAL_INT(0, log.end());
    }
  }
  SD.clusterBytes = 32768;
  FatFile::step = 1;
}

// Force multiple stride doublings from empty, then exercise fault recovery.
static void test_checkpoint_lifetime(){
  SD.clusterBytes = 4096;
  FatFile::step = 129;
  IotaLog log(256, 5, 1, 24);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  auto file = SD.data(PATH);
  const int n = 17280;
  for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
  IotaLogRecord r;
  auto check = [&](int serial){
    IotaLogRecord expected;
    expected.serial = serial;
    expected.UNIXtime = T0 + 5 * serial;
    expected.logHours = expected.UNIXtime / 5.0;
    TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, serial));
    TEST_ASSERT_EQUAL_MEMORY(&expected, &r, sizeof r);
    TEST_ASSERT_EQUAL_UINT32(0, FatFile::stale);
  };
  check(0);
  FatFile::links = 0;
  check(n - 1);
  TEST_ASSERT_TRUE(FatFile::links <= 16);
  for(bool seek : {true, false}){
    file->failSeek = seek;
    file->shortRead = !seek;
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.readSerial(&r, n / 2));
    file->failSeek = file->shortRead = false;
    FatFile::links = 0;
    check(n - 1);
    TEST_ASSERT_TRUE(FatFile::links <= 16);
    check(n / 2);
  }
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * n));
  check(n);
  check(n - 1);
  file->failSync = true;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, log.lastKey() + 60));
  file->failSync = false;
  ++FatFile::first;  // old checkpoints must not survive resync
  FatFile::seekMs = 4;
  unsigned slices = log.seekStats().slices;
  check(n - 1);  // forces reconcile and recovery
  TEST_ASSERT_TRUE(log.seekStats().slices - slices >= 128);
  FatFile::seekMs = 0;
  TEST_ASSERT_EQUAL_INT(n + 1, log.lastSerial());
  file->size -= 256;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.readSerial(&r, n - 1));
  SD.clusterBytes = 32768;
  FatFile::first = 128;
  FatFile::step = 1;
}

// A smaller logdays stops growth, but does not trim the last preformat batch.
// Reboot after exactly one replacement lap, when there is no split to find.
static void test_lowered_logdays_at_lap_boundary(){
  for(int days : {1, 2}) for(bool atBoot : {false, true}){
    for(int residue = 0; residue < 33; ++residue){
      SD.reset();
      int n = days * 17280 + residue;
      IotaLog live(256, 5, 365, 32), boot(256, 5, 365, 32);
      TEST_ASSERT_EQUAL_INT(0, live.begin(IOTA_CURRENT_LOG_PATH));
      unsigned before = FatFile::reads;
      for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(live, T0 + 5 * i));
      TEST_ASSERT_EQUAL_UINT(before, FatFile::reads);
      auto file = SD.data(IOTA_CURRENT_LOG_PATH);
      TEST_ASSERT_EQUAL_UINT32((n + 32) / 33 * 33 * 256, file->size);
      IotaLog& writer = atBoot ? boot : live;
      if(atBoot) live.end();
      writer.setDays(days);
      if(atBoot) TEST_ASSERT_EQUAL_INT(0, writer.begin(IOTA_CURRENT_LOG_PATH));
      before = FatFile::reads;
      for(int i = n; i < 2 * n; ++i) TEST_ASSERT_EQUAL_INT(0, put(writer, T0 + 5 * i));
      TEST_ASSERT_EQUAL_UINT(before + n, FatFile::reads);
      writer.end();

      IotaLog reopened(256, 5, 365, 32);
      // Restore the larger setting at reboot. Padding is not provenance.
      reopened.setDays(365);
      bool moved = false;
      TEST_ASSERT_EQUAL_INT(0, reopened.begin(IOTA_CURRENT_LOG_PATH, &moved));
      TEST_ASSERT_FALSE(moved);
      TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == file);
      TEST_ASSERT_EQUAL_INT(n, reopened.firstSerial());
      TEST_ASSERT_EQUAL_INT(2 * n - 1, reopened.lastSerial());
      TEST_ASSERT_EQUAL_UINT32(T0 + 5 * n, reopened.firstKey());
      TEST_ASSERT_EQUAL_UINT32(T0 + 5 * (2 * n - 1), reopened.lastKey());
      TEST_ASSERT_EQUAL_UINT32(n * 256, reopened.fileSize());
      TEST_ASSERT_EQUAL_INT(0, put(reopened, T0 + 5 * (2 * n)));
      TEST_ASSERT_EQUAL_INT(n + 1, reopened.firstSerial());
    }
  }
}

// upstream cbba3248 IotaLog::write: wrap at one hour, then raise logdays
// with _wrap == 0. Appends and zero preformat resume, serials never restart.
static void test_upstream_growth_after_wrap(){
  constexpr int old = 720, day = 17280;
  // Growth lengths straddle preformat, wrap, tail-window and exact re-wrap boundaries.
  const std::vector<int> single = {1, 2, 32, 33, 34, 67, 357, 358, 359, 360, 361,
    718, 719, 720, 721, 1438, 1439, 1440, 1441, 16560, 16561, 16562, 33777,
    33839, 33840, 33841, 51120};
  const std::vector<int> multi = {2 * old + 67}; // outgrow the three-lap displacement
  for(int laps : {1, 3}) for(int growth : (laps == 1 ? single : multi)){
    SD.reset();
    auto file = SD.create(IOTA_CURRENT_LOG_PATH);
    auto sample = [](int s){
      IotaLogRecord r;
      r.serial = s; r.UNIXtime = T0 + 5 * s; r.logHours = s / 720.0;
      r.accum1[3] = s + 0.5; r.accum2[14] = -s;
      return r;
    };
    int base = laps * old, next = 0, slots = 0, wrap = 0;
    int extended = base + old + growth;
    for(int limit : {old, day}){
      int stop = limit == old ? base + old : extended;
      while(next < stop){
        auto r = sample(next++);
        int slot = wrap;
        if(wrap || slots >= limit) wrap = (wrap + 1) % slots;
        else slot = slots++;
        if(slot * 256u == file->size) file->size = std::min(limit, slot + 33) * 256u;
        file->writeAt(slot * 256u, (uint8_t*)&r, sizeof r);
      }
    }
    auto original = file->pages;
    std::vector<int> stops = {extended + 1};
    // Continue one early snapshot from each origin through a landed I/O failure.
    if(growth == 67 || laps == 3)
      stops.insert(stops.end(), {base + day + 1, base + day + 301, base + 2 * day - 1, base + 2 * day + 1});
    for(int stop : stops){
      IotaLog log(256, 5, 1, 32);
      bool moved = false;
      if(next == extended) log.upstreamUpgrade();
      TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
      TEST_ASSERT_FALSE(moved);
      TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == file);
      if(next == extended) TEST_ASSERT_TRUE(original == file->pages);
      if(next == base + 2 * day) TEST_ASSERT_EQUAL_UINT32(1, log.setDays(365)); // exact re-wrap, not linear
      int first = std::max(base, next - day);
      TEST_ASSERT_EQUAL_INT(first, log.firstSerial());
      TEST_ASSERT_EQUAL_INT(next - 1, log.lastSerial());
      TEST_ASSERT_EQUAL_UINT32((next - first) * 256, log.fileSize());
      unsigned before = FatFile::reads;
      for(int s = first; s < next; ++s){
        auto want = sample(s);
        IotaLogRecord r;
        TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, s));
        TEST_ASSERT_EQUAL_MEMORY(&want, &r, sizeof r);
        r = IotaLogRecord(); r.UNIXtime = want.UNIXtime;
        TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
        TEST_ASSERT_EQUAL_MEMORY(&want, &r, sizeof r);
      }
      TEST_ASSERT_EQUAL_UINT(before + 2 * (next - first), FatFile::reads);
      before = FatFile::reads;
      int wraps = 0;
      while(next < stop){
        if(next >= base + day) ++wraps;
        auto r = sample(next++);
        TEST_ASSERT_EQUAL_INT(0, log.write(&r));
        TEST_ASSERT_EQUAL_INT(next - 1, r.serial);
      }
      TEST_ASSERT_EQUAL_UINT(before + wraps, FatFile::reads);
      if(next == base + 2 * day - 1){
        // A landed write at the lap boundary must reconcile with the
        // original mapping, even though only one displacement remains.
        auto r = sample(next);
        file->shortRead = true;
        TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.write(&r));
        file->shortRead = false;
        TEST_ASSERT_EQUAL_INT(0, log.write(&r));
        TEST_ASSERT_EQUAL_INT(next, r.serial);
        ++next;
      }
    }
  }
}

// A receipt that cannot be retired must never authorize shifted coordinates.
enum class ReceiptCase { Empty, Existing, Retire };
static void unusableReceipt(bool directory, ReceiptCase action){
  SD.reset();
  const char* marker = "/iotawatt/config.log";
  auto file = SD.create(IOTA_CURRENT_LOG_PATH);
  for(int i = 0; i < 800; ++i){
    IotaLogRecord r;
    r.serial = 720 + i;
    r.UNIXtime = T0 + 5 * i;
    file->writeAt(i * 256, (uint8_t*)&r, sizeof r);
  }
  file->size = 800 * 256;
  IotaLog log;
  log.upstreamUpgrade();
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(720, log.firstSerial());
  log.end();
  if(directory){
    SD.remove(marker);
    SD.mkdir(marker);
  } else SD.data(marker)->readOnly = true;
  if(action == ReceiptCase::Retire){
    SD.remove(IOTA_CURRENT_LOG_PATH);
    TEST_ASSERT_TRUE(IotaLog::retireCurrent());
    return;
  }
  if(action == ReceiptCase::Empty) SD.create(IOTA_CURRENT_LOG_PATH);
  bool moved = false;
  log.upstreamUpgrade();
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
  TEST_ASSERT_EQUAL(action == ReceiptCase::Existing, moved);
  TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
  TEST_ASSERT_EQUAL_INT(0, put(log, T0));
  log.end();
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_INT(0, log.lastSerial());
}

static void test_directory_receipt_empty(){ unusableReceipt(true, ReceiptCase::Empty); }
static void test_directory_receipt_existing(){ unusableReceipt(true, ReceiptCase::Existing); }
static void test_directory_receipt_retire(){ unusableReceipt(true, ReceiptCase::Retire); }
static void test_readonly_receipt_empty(){ unusableReceipt(false, ReceiptCase::Empty); }
static void test_readonly_receipt_existing(){ unusableReceipt(false, ReceiptCase::Existing); }
static void test_readonly_receipt_retire(){ unusableReceipt(false, ReceiptCase::Retire); }

// Truncating before the wrap pointer leaves a contiguous but stale prefix.
// Even an exact match for a reduced logdays setting isn't proof of a re-wrap.
static void test_truncated_wrapped_current(){
  struct Case { int capacity, lap, wrap, n, days; };
  for(auto c : {Case{17280, 1, 5000, 4000, 1}, Case{17280, 2, 5000, 4000, 1},
                Case{6307200, 1, 5000, 4000, 365}, Case{6307200, 1, 5000, 721, 365},
                Case{6307200, 1, 35000, 34560, 2}}){
    SD.reset();
    auto file = SD.create(IOTA_CURRENT_LOG_PATH);
    for(int i = 0; i < c.wrap; ++i){
      IotaLogRecord r;
      r.serial = c.lap * c.capacity + i;
      r.UNIXtime = T0 + 5 * r.serial;
      r.logHours = r.serial / 720.0;
      file->writeAt(i * 256, (uint8_t*)&r, sizeof r);
    }
    file->size = c.n * 256;
    IotaLog log(256, 5, c.days, 32);
    bool moved = false;
    log.upstreamUpgrade();
    TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_TRUE(moved);
    TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
  }
}

// Upstream preformats in batches of 33. A divisor of the displacement
// near the last sample is not proof of a small fixed ring inside the padding.
static void test_multilap_growth_near_divisor(){
  struct Case { int laps, divisor, physical; };
  for(auto c : {Case{2, 1440, 1446}, Case{3, 1080, 1083}, Case{3, 2160, 2172}}){
    for(int end = c.divisor - 2; end <= c.divisor; ++end){
      SD.reset();
      auto file = SD.create(IOTA_CURRENT_LOG_PATH);
      file->size = c.physical * 256;
      for(int i = 0; i < end; ++i){
        IotaLogRecord r;
        r.serial = c.laps * 720 + i;
        r.UNIXtime = T0 + 5 * r.serial;
        file->writeAt(i * 256, (uint8_t*)&r, sizeof r);
      }
      IotaLog log(256, 5, 1, 32);
      bool moved = false;
      log.upstreamUpgrade();
      TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
      TEST_ASSERT_EQUAL_UINT32(365, log.setDays(365));
      TEST_ASSERT_TRUE(moved);
      TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
    }
  }
}

static void test_duplicate_block_at_zero(){
  for(int total : {2000, 2 * 17280 + 5000}){
    for(int count : {2, 128}){ // one sector or a whole cluster
      SD.reset();
      IotaLog log(256, 5, 1, 0);
      TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
      for(int i = 0; i < total; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
      log.end();
      auto file = SD.data(IOTA_CURRENT_LOG_PATH);
      int src = total == 2000 ? 800 : 17280 - 128; // same source for both copy lengths
      std::vector<uint8_t> block(count * 256);
      file->readAt(src * 256, block.data(), block.size());
      file->writeAt(0, block.data(), block.size());
      SD.remove("/iotawatt/config.log");
      log.upstreamUpgrade();
      TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
      TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == file);
      TEST_ASSERT_EQUAL_INT(total - 1, log.lastSerial());
      int first = std::max(0, total - 17280);
      TEST_ASSERT_EQUAL_INT(first, log.firstSerial());
      TEST_ASSERT_EQUAL_UINT32(T0 + 5 * (first ? first : count), log.firstKey());
      for(int s = first; s < total; ++s){
        IotaLogRecord r;
        int rc = log.readSerial(&r, s);
        if(s % 17280 < count) TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, rc);
        else {
          TEST_ASSERT_EQUAL_INT(0, rc);
          TEST_ASSERT_EQUAL_UINT32(T0 + 5 * s, r.UNIXtime);
        }
      }
    }
  }
}

static void test_one_bad_serial_is_not_an_upstream_origin(){
  IotaLog log(256, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
  for(int i = 0; i < 800; ++i) put(log, T0 + 5 * i);
  log.end();
  auto file = SD.data(IOTA_CURRENT_LOG_PATH);
  int bad = 9999;
  file->writeAt(4, (uint8_t*)&bad, sizeof bad);
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == file);
  TEST_ASSERT_EQUAL_UINT32(T0 + 5, log.firstKey());
  TEST_ASSERT_EQUAL_INT(799, log.lastSerial());
}

static void test_impossible_live_oldest_key(){
  for(int bad : {1, 66}){ // write probe or the next keyed read after 65 holes
    SD.reset();
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 0; i < 720; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    auto file = SD.data(PATH);
    uint32_t zero = 0, late = T0 + 5 * 719;
    for(int i = 1; i < bad; ++i) file->writeAt(256 * i, (uint8_t*)&zero, 4);
    file->writeAt(256 * bad, (uint8_t*)&late, 4);
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * 720));
    IotaLogRecord r; r.UNIXtime = T0 + 5 * (bad + 1);
    TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
    TEST_ASSERT_EQUAL_INT(bad + 1, r.serial);
    TEST_ASSERT_EQUAL_UINT32(r.UNIXtime, log.firstKey());
    TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, log.readSerial(&r, bad));
    TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 720));
  }
}

static void test_changed_endpoint_not_published(){
  IotaLog log(256, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 60 * i));
  auto file = SD.data(PATH);
  for(int i : {0, 2}){
    uint32_t actual = T0 + 60 * i, changed = i ? actual - 5 : actual + 5;
    file->writeAt(i * 256, (uint8_t*)&changed, 4);
    IotaLogRecord r; r.serial = -1;
    TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, log.readSerial(&r, i));
    TEST_ASSERT_EQUAL_INT(-1, r.serial);
    r.UNIXtime = actual;
    unsigned reads = FatFile::reads;
    TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, log.readKey(&r));
    TEST_ASSERT_EQUAL_INT(-1, r.serial);
    TEST_ASSERT_EQUAL_UINT(reads + 1, FatFile::reads);
    TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 1));
    file->writeAt(i * 256, (uint8_t*)&actual, 4);
    TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, i));
    TEST_ASSERT_EQUAL_UINT32(actual, r.UNIXtime);
  }
}

static void test_delayed_ack_only_confirms_the_landed_sample(){
  for(int size : {32, 256}){
    SD.reset();
    IotaLog log(size, 5, 1, 24);
    TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
    for(int i = 0; i < 12; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5 * i));
    auto file = SD.data(PATH);
    IotaLogRecord r; r.UNIXtime = T0 + 60; r.serial = -1; r.logHours = r.UNIXtime / 5.0;
    file->failSync = true;
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.write(&r));
    file->failSync = false;
    TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, put(log, T0));
    r.accum1[0] = 42;
    TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, log.write(&r));
    TEST_ASSERT_EQUAL_INT(-1, r.serial);
    r.accum1[0] = 0;
    file->shortRead = true;
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.write(&r));
    file->shortRead = false;
    TEST_ASSERT_EQUAL_INT(0, log.write(&r));
    TEST_ASSERT_EQUAL_INT(12, r.serial);
    TEST_ASSERT_EQUAL_INT(IotaLog::OUT_OF_RANGE, log.write(&r));
  }
}

// A full Current ring. The displaced record can be a duplicate, the only
// copy (its home still holds the previous lap), or itself a stale lap.
// Use the write order, not the recovered bounds, as the query oracle.
static void foreignCurrent(std::vector<int> stale, std::map<int,int> copies,
                           bool quarantine = false, int n = 1024, int wrap = 813, int priorKey = -1){
  SD.reset();
  const int first = 6*n + wrap, last = first + n - 1;
  auto file = SD.create(IOTA_CURRENT_LOG_PATH);
  file->size = 1024 * 256;
  auto sample = [](int serial){
    IotaLogRecord r;
    r.serial = serial;
    r.UNIXtime = T0 + 5 * serial;
    r.logHours = serial / 720.0;
    r.accum2[14] = serial + 0.25;
    return r;
  };
  std::vector<int> good;
  for(int s = first; s <= last; ++s){
    int slot = s % n, actual = s;
    if(std::find(stale.begin(), stale.end(), slot) != stale.end()) actual -= n;
    if(copies.count(slot)) actual = copies.at(slot);
    if(actual == s) good.push_back(s);
    auto r = actual < 0 ? IotaLogRecord() : sample(actual);
    if(s == last - 64 && priorKey >= 0) r.UNIXtime = sample(priorKey).UNIXtime;
    file->writeAt(slot * 256, (uint8_t*)&r, sizeof r);
  }
  auto before = file->pages;
  IotaLog log(256, 5, 365, 32);
  log.upstreamUpgrade();
  for(int pass = 0; pass < 2; ++pass){
    bool moved = false;
    TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH, &moved));
    TEST_ASSERT_EQUAL(quarantine, moved);
    TEST_ASSERT_TRUE(file->pages == before);
    if(quarantine){
      TEST_ASSERT_EQUAL_INT(-1, log.lastSerial());
      return;
    }
    TEST_ASSERT_TRUE(SD.data(IOTA_CURRENT_LOG_PATH) == file);
    TEST_ASSERT_EQUAL_INT(good.back(), log.lastSerial());
    TEST_ASSERT_EQUAL_INT(good.back() + 1 - n, log.firstSerial());
    TEST_ASSERT_EQUAL_UINT32(sample(good.front()).UNIXtime, log.firstKey());
    TEST_ASSERT_EQUAL_UINT32(sample(good.back()).UNIXtime, log.lastKey());
    // Cold interpolation into a potential hole, then exercise the cache.
    for(int s = good.front(); s <= good.back(); ++s){
      int target = pass ? s : good.front() + (s - good.front() + 512) % (good.back() - good.front() + 1);
      int floor = *std::prev(std::upper_bound(good.begin(), good.end(), target));
      auto want = sample(floor);
      IotaLogRecord got;
      got.UNIXtime = want.UNIXtime = sample(target).UNIXtime;
      unsigned reads = FatFile::reads;
      TEST_ASSERT_EQUAL_INT(0, log.readKey(&got));
      TEST_ASSERT_EQUAL_MEMORY(&want, &got, sizeof got);
      TEST_ASSERT_TRUE(FatFile::reads - reads <= 24);
      if(target != floor) TEST_ASSERT_EQUAL_INT(IotaLog::CORRUPT, log.readSerial(&got, target));
    }
    TEST_ASSERT_EQUAL_INT(0, log.end());
  }
}

// A one-day ring whose newest serial can also address slot zero in a
// 60-record shorter ring. Require independent evidence at both ends of
// the supposed padding: either witness may itself be the second fault.
static void checkFalsePadding(int damaged){
  constexpr int slots = 17280, drop = 17220, last = 287 * slots + drop;
  static_assert(last == 289 * drop);
  auto file = SD.create(PATH);
  file->size = slots * 256;
  for(int i = 0; i < slots; ++i){
    if(i == damaged) continue;
    IotaLogRecord r;
    // The displaced write missed its home, which still holds lap 286.
    r.serial = i == 0 ? last : (i < drop ? 287 : 286) * slots + i;
    r.UNIXtime = T0 + 5 * r.serial;
    r.logHours = r.serial / 720.0;
    file->writeAt(i * 256,(uint8_t*)&r,sizeof r);
  }
  IotaLog log(256,5,1,32);
  bool moved = false;
  TEST_ASSERT_EQUAL(0,log.begin(PATH,&moved));
  TEST_ASSERT_FALSE(moved);
  TEST_ASSERT_EQUAL(slots * 256,log.fileSize());
  TEST_ASSERT_EQUAL(last - 1,log.lastSerial());
  IotaLogRecord row;
  TEST_ASSERT_EQUAL(0,log.readSerial(&row,log.lastSerial()));
  TEST_ASSERT_EQUAL(T0 + 5 * log.lastSerial(),row.UNIXtime);
}
static void test_padding_boundary(){ checkFalsePadding(17279); }
static void test_padding_eof(){ checkFalsePadding(17220); }

static void test_foreign_at_lap_pivot(){
  // First bisection of [3, 960). A stale lap passes serial % capacity.
  foreignCurrent({481}, {});
}
static void test_foreign_at_edges(){
  // Both displacements fit plausible padded rings, one below and one above the expected lap.
  foreignCurrent({}, {{0, 7*1023}, {970, 7*990 + 970}, {1023, 7500}});
}
static void test_stale_at_edges(){ foreignCurrent({0, 1023}, {}); }
static void test_repeated_missed_overwrites(){
  foreignCurrent({}, {{0, 5*1024}});
  foreignCurrent({}, {{0, -1}, {1, 5*1024 + 1}});
  for(int slot : {1, 970, 1023}) foreignCurrent({}, {{slot, 4*1024 + slot}});
  // Padding is not part of a lap. A real rise after the split is not stale.
  foreignCurrent({}, {{0, 4*1000}, {970, 3*1000 + 970}}, false, 1000);
  foreignCurrent({}, {{1, 1}}, false, 1000, 1); // lap zero next to a one-slot new lap
  foreignCurrent({}, {{970, 7*1024 + 970}}, true);
}
static void test_foreign_near_wrap(){
  // Lost original at 700; duplicate at the cold key probe and a hole at oldest.
  foreignCurrent({700}, {{302, 7500}, {811, 7*1024 + 700}, {813, 7500}});
}
static void test_foreign_in_tail(){
  foreignCurrent({790}, {{761, 7500}, {803, 7500}, {812, 7500}});
}

static void test_foreign_tail_limit(){
  std::map<int,int> copies;
  for(int i = 1; i <= 31; ++i){
    copies[812 - 2*i] = 7500;
    if(i == 8){
      hostLog.clear();
      foreignCurrent({}, copies);
      TEST_ASSERT_FALSE(hostLog.empty());
      TEST_ASSERT_TRUE(hostLog.back().find("foreign: 8") != std::string::npos);
    }
    if(i == 9 || i == 31) foreignCurrent({}, copies, true);
  }
}

static void test_foreign_tail_boundary(){
  for(int key : {1,9000})
    foreignCurrent({}, {{749, 7500}, {780, -1}, {781, -1}}, true, 1024, 813, key);
  // last - 63 plus a torn sector. Never assume an unseen neighbour is good.
  foreignCurrent({}, {{749, 7500}, {780, -1}, {781, -1}});
  foreignCurrent({}, {{748, -1}, {749, 7500}, {780, -1}, {781, -1}}, true);
}

static void test_foreign_copies_and_lost_originals(){
  std::vector<int> stale;
  std::map<int,int> copies;
  for(int i = 0; i < 70; ++i){
    int home = 500 + 3*i;
    copies[3 + 5*i] = 7*1024 + home;
    if(i < 17) stale.push_back(home); // the other 53 have good originals
  }
  foreignCurrent(stale, copies);
}

static void test_stale_successful_seek(){
  for(int interval : {5, 60}){
    SD.reset();
    IotaLog log(256, interval, 0, 0);
    const char* path = interval == 5 ? IOTA_CURRENT_LOG_PATH : IOTA_HISTORY_LOG_PATH;
    TEST_ASSERT_EQUAL_INT(0, log.begin(path));
    int n = 3600 / interval;
    for(int s = 0; s < n; ++s) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + interval*s));
    auto file = SD.data(path);
    // A zero-byte boundary write can advance only the FAT cluster. Retry
    // must reset that cursor even though the byte position still looks right.
    hostSDSpace = 0;
    int rc = put(log, T0 + interval*n);
    hostSDSpace = -1;
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, rc);
    TEST_ASSERT_EQUAL_INT(0, put(log, T0 + interval*n));
    IotaLogRecord r;
    file->readAt(0, (uint8_t*)&r, sizeof r);
    TEST_ASSERT_EQUAL_INT(n, r.serial);
    TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 4)); // leave cursor on slot 5
    auto before = file->pages;
    FatFile::staleSeek = true;
    uint32_t key = T0 + interval*(n+1);
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, key));
    TEST_ASSERT_TRUE(before == file->pages);
    TEST_ASSERT_EQUAL_INT(n, log.lastSerial());
    TEST_ASSERT_EQUAL_INT(0, put(log, key));
    file->readAt(256, (uint8_t*)&r, sizeof r);
    TEST_ASSERT_EQUAL_INT(n+1, r.serial);
    file->readAt(5*256, (uint8_t*)&r, sizeof r);
    TEST_ASSERT_EQUAL_INT(5, r.serial);
  }
}

static void test_stale_read_seek(){
  IotaLog log(256, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  for(int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5*i));
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 0));
  unsigned reads = FatFile::reads;
  FatFile::staleSeek = true;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, log.readSerial(&r, 2));
  TEST_ASSERT_EQUAL_UINT(reads, FatFile::reads);
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 2));
}

static void test_stale_checkpoint_before_write(){
  IotaLog log(256, 5, 1, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  int n = 2 * SD.clusterSize() / 256;
  for(int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5*i));
  IotaLogRecord r;
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, 0));
  // Exact checkpoint hit: fsetpos alone, no subsequent seekSet.
  auto before = SD.data(PATH)->pages;
  FatFile::staleRestore = true;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, T0 + 5*n));
  TEST_ASSERT_TRUE(before == SD.data(PATH)->pages);
  TEST_ASSERT_EQUAL_INT(0, put(log, T0 + 5*n));
  TEST_ASSERT_EQUAL_INT(0, log.readSerial(&r, n));
}

static void test_stale_cursor_before_preformat(){
  IotaLog log(256, 5, 1, 1);
  TEST_ASSERT_EQUAL_INT(0, log.begin(PATH));
  const auto writes = LogIO::errors[LogIO::Write];
  FatFile::staleAfterWrite = true;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, T0));
  TEST_ASSERT_EQUAL(writes+1,LogIO::errors[LogIO::Write]);
  IotaLogRecord r;
  SD.data(PATH)->readAt(0, (uint8_t*)&r, sizeof r);
  TEST_ASSERT_EQUAL_UINT32(T0, r.UNIXtime); // not overwritten by padding
  TEST_ASSERT_EQUAL_INT(0, put(log, T0));
  TEST_ASSERT_EQUAL_UINT32(512, SD.data(PATH)->size);
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_repeated_missed_overwrites);
  RUN_TEST(test_foreign_tail_limit);
  RUN_TEST(test_foreign_tail_boundary);
  RUN_TEST(test_padding_boundary);
  RUN_TEST(test_padding_eof);
  RUN_TEST(test_stale_read_seek);
  RUN_TEST(test_stale_checkpoint_before_write);
  RUN_TEST(test_stale_cursor_before_preformat);
  RUN_TEST(test_foreign_at_lap_pivot);
  RUN_TEST(test_foreign_at_edges);
  RUN_TEST(test_stale_at_edges);
  RUN_TEST(test_foreign_near_wrap);
  RUN_TEST(test_foreign_in_tail);
  RUN_TEST(test_foreign_copies_and_lost_originals);
  RUN_TEST(test_stale_successful_seek);
  RUN_TEST(test_new_log_is_empty);
  RUN_TEST(test_sequential_write_and_keyed_reads);
  RUN_TEST(test_holes_return_previous_record);
  RUN_TEST(test_write_rejects_non_increasing_keys);
  RUN_TEST(test_wrap_keeps_bounds_and_reads_exact);
  RUN_TEST(test_reopen_reconstructs_state);
  RUN_TEST(test_failed_io_does_not_commit);
  RUN_TEST(test_wrap_writes_stay_forward);
  RUN_TEST(test_partial_overwrite_requires_recovery);
  RUN_TEST(test_holes_do_not_stop_eviction);
  RUN_TEST(test_unreadable_head_sector);
  RUN_TEST(test_unwrapped_long_leading_gap);
  RUN_TEST(test_cluster_at_zero);
  RUN_TEST(test_cluster_at_ring_end);
  RUN_TEST(test_cold_lookup_past_cluster);
  RUN_TEST(test_damage_across_ring_and_padding);
  RUN_TEST(test_hole_reads_use_valid_neighbours);
  RUN_TEST(test_torn_key_at_oldest);
  RUN_TEST(test_sync_failure_reconciles_batch);
  RUN_TEST(test_unwrapped_slot_zero_is_a_hole);
  RUN_TEST(test_torn_eof_does_not_shrink_ring);
  RUN_TEST(test_sector_holes_preserve_serial_bytes);
  RUN_TEST(test_retention_changes_do_not_remap_a_ring);
  RUN_TEST(test_failed_read_does_not_publish);
  RUN_TEST(test_ambiguous_capacity_is_quarantined);
  RUN_TEST(test_excessive_damage_is_quarantined);
  RUN_TEST(test_salvage_mismatched_serial);
  RUN_TEST(test_quarantine_preserves_unrecoverable_log);
  RUN_TEST(test_truncated_file_does_not_crash);
  RUN_TEST(test_fuzz_random_workload);
  RUN_TEST(test_huge_wrapped_log_over_2GB);
  RUN_TEST(test_setDays_clamps);
  RUN_TEST(test_reopen_does_not_leak_path);
  RUN_TEST(test_half_advanced_cursor);
  RUN_TEST(test_unreadable_eof_window);
  RUN_TEST(test_transient_oldest_probe);
  RUN_TEST(test_fat_seek_budget);
  RUN_TEST(test_checkpoint_lifetime);
  RUN_TEST(test_unreadable_runs_never_hide_records);
  RUN_TEST(test_datalog_quarantine_resumes_logging);
  RUN_TEST(test_linear_integration_prefix_cannot_hide_a_wrap);
  RUN_TEST(test_history_retries_unreadable_oldest);
  RUN_TEST(test_integration_excess_holes_need_readable_evidence);
  RUN_TEST(test_linear_bad_sector_pairs);
  RUN_TEST(test_wrapped_bad_sector_pairs);
  RUN_TEST(test_history_retries_past_a_torn_slot);
  RUN_TEST(test_retry_skips_rotted_hours_once);
  RUN_TEST(test_pending_ring_keeps_first_unreadable_slot);
  RUN_TEST(test_unreadable_new_lap_with_padding);
  RUN_TEST(test_lowered_logdays_at_lap_boundary);
  RUN_TEST(test_upstream_growth_after_wrap);
  RUN_TEST(test_directory_receipt_empty);
  RUN_TEST(test_directory_receipt_existing);
  RUN_TEST(test_directory_receipt_retire);
  RUN_TEST(test_readonly_receipt_empty);
  RUN_TEST(test_readonly_receipt_existing);
  RUN_TEST(test_readonly_receipt_retire);
  RUN_TEST(test_truncated_wrapped_current);
  RUN_TEST(test_multilap_growth_near_divisor);
  RUN_TEST(test_duplicate_block_at_zero);
  RUN_TEST(test_one_bad_serial_is_not_an_upstream_origin);
  RUN_TEST(test_impossible_live_oldest_key);
  RUN_TEST(test_changed_endpoint_not_published);
  RUN_TEST(test_delayed_ack_only_confirms_the_landed_sample);
  return UNITY_END();
}
