// T3a: the SdFat-faithful card model (test/shim/host_sdfat.h), and IotaLog on it.
// The model tests pin each SdFat rule the harness claims; the IotaLog tests are the scenarios that
// P0-2, P0-5 and P1-1 build on.
#include <unity.h>
#include "host_iotawatt.h"
#include "IotaLog.cpp"
#include "host_sdfat.h"

static const uint32_t T0 = 1795560000;          // 2026-11-24, a multiple of 5

void setUp(void){ SD.reset(); hostLog.clear(); ESP.restarts = 0; }
void tearDown(void){}

static int put(IotaLog& log, uint32_t key){
  IotaLogRecord r; r.UNIXtime = key; r.logHours = key / 5.0;
  return log.write(&r);
}
static void putAt(FatFile& f, uint32_t pos, uint8_t fill, size_t n = 256){
  std::vector<uint8_t> b(n, fill);
  TEST_ASSERT_TRUE(f.seekSet(pos));
  TEST_ASSERT_EQUAL_UINT32(n, f.write(b.data(), n));
}
struct Delta {                                   // device writes since construction
  HostSdCard& c; HostSdCard::Counts at;
  explicit Delta(HostSdCard& card) : c(card), at(card.counts) {}
  unsigned data() const { return c.counts.data - at.data; }
  unsigned dir() const { return c.counts.dir - at.dir; }
  unsigned fat() const { return c.counts.fat - at.fat; }
};

// FatFile.cpp:1463-1470 and :1203-1226 through the single sector cache.
static void test_dirty_rules_and_sector_cache(void){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  {
    Delta d(card);                               // first write allocates: the dirty new entry and FAT go out
    putAt(f, 0, 1);
    TEST_ASSERT_EQUAL_UINT(0, d.data());         // half a sector stays in the cache
    TEST_ASSERT_TRUE(f.sync());
    TEST_ASSERT_EQUAL_UINT(1, d.data());
    TEST_ASSERT_EQUAL_UINT(2, d.dir());          // entry evicted by the FAT read, then the size
    TEST_ASSERT_EQUAL_UINT(2, d.fat());          // EOC on the new cluster, both FAT copies
  }
  {
    Delta d(card);                               // growth: dirty even without the clock callback
    Settings::NoTimestamp guard;
    putAt(f, 256, 2);
    TEST_ASSERT_EQUAL_UINT(1, d.data());         // the sector filled: written at once
    TEST_ASSERT_TRUE(f.sync());
    TEST_ASSERT_EQUAL_UINT(1, d.dir());
  }
  {
    Delta d(card);                               // same-size overwrite with SDFS's callback installed
    putAt(f, 0, 3);
    TEST_ASSERT_TRUE(f.sync());
    TEST_ASSERT_EQUAL_UINT(1, d.data());
    TEST_ASSERT_EQUAL_UINT(1, d.dir());
  }
  {
    Delta d(card);                               // the same overwrite under NoTimestamp: data only
    Settings::NoTimestamp guard;
    putAt(f, 0, 4);
    TEST_ASSERT_TRUE(f.sync());
    TEST_ASSERT_EQUAL_UINT(1, d.data());
    TEST_ASSERT_EQUAL_UINT(0, d.dir());
    TEST_ASSERT_EQUAL_UINT(0, d.fat());
  }
  TEST_ASSERT_TRUE(card.consistent());
  // Unsynced bytes live only in RAM: a power cut loses them, and the size the directory last saw wins.
  putAt(f, 512, 5);
  TEST_ASSERT_TRUE(card.dirty());
  card.powerCut();
  TEST_ASSERT_EQUAL_UINT32(512, SD.data("/iotawatt/a.log")->size);
  uint8_t b[512];
  SD.data("/iotawatt/a.log")->readAt(0, b, sizeof b);
  TEST_ASSERT_EQUAL_UINT8(4, b[0]);
  TEST_ASSERT_EQUAL_UINT8(2, b[511]);
}

// Rename creates the new entry, then deletes the old one (FatFile.cpp:905-1012). Across two directory
// sectors a cut between them leaves two names for one chain; inside one sector it is atomic.
static void test_rename_crash_points(void){
  for(bool across : {true, false}){
    SD.reset();
    HostSdCard card;
    TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
    File f = SD.open("/iotawatt/live.log", FILE_WRITE);
    f.write((const uint8_t*)"payload", 7);
    f.close();
    const char* to = across ? "/live.log" : "/iotawatt/old.log";
    card.startJournal();
    TEST_ASSERT_TRUE(SD.rename("/iotawatt/live.log", to));
    std::vector<HostSdCard::Write> j = card.journal;
    TEST_ASSERT_EQUAL_UINT(across ? 2 : 1, j.size());
    for(size_t k = 0; k <= j.size(); k++){
      card.crashAt(k);
      bool from = SD.exists("/iotawatt/live.log"), dest = SD.exists(to);
      char msg[48]; snprintf(msg, sizeof msg, "across %d, prefix %u", across, unsigned(k));
      TEST_ASSERT_TRUE_MESSAGE(from || dest, msg);
      TEST_ASSERT_EQUAL_MESSAGE(k == 0, from && !dest, msg);
      TEST_ASSERT_EQUAL_MESSAGE(k == j.size(), dest && !from, msg);
      if(from && dest) TEST_ASSERT_EQUAL_UINT32(SD.data("/iotawatt/live.log")->sector, SD.data(to)->sector);
    }
  }
}

// ENOSPC: SdFat returns 0 for the whole write and does not publish the size (FatFile.cpp:1474-1477).
// A read-only card rejects every device write; the dirty sector then stays in the single cache, so the
// first read of any other sector fails too, until a remount (#66).
static void test_full_and_read_only_cards(void){
  HostSdCard card(3);                            // root, /iotawatt and one data cluster
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  std::vector<uint8_t> b(card.clusterBytes(), 7);
  TEST_ASSERT_EQUAL_UINT32(b.size(), f.write(b.data(), b.size()));
  TEST_ASSERT_EQUAL_UINT32(0, f.write(b.data(), 256));
  TEST_ASSERT_EQUAL_UINT32(b.size(), f.fileSize());
  TEST_ASSERT_TRUE(f.close());

  SD.reset();
  HostSdCard ro;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile g;
  TEST_ASSERT_TRUE(g.open("/iotawatt/b.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(g, 0, 1, 1024);
  TEST_ASSERT_TRUE(g.close());
  ro.readOnly = true;
  Delta d(ro);
  TEST_ASSERT_TRUE(g.open("/iotawatt/b.log", O_RDWR));
  putAt(g, 0, 2);                                // lands in the cache: the call itself succeeds
  TEST_ASSERT_FALSE(g.sync());
  uint8_t r[16];
  TEST_ASSERT_TRUE(g.seekSet(512));
  TEST_ASSERT_EQUAL_INT(-1, g.read(r, sizeof r));
  TEST_ASSERT_EQUAL_UINT(0, d.data() + d.dir() + d.fat());
  TEST_ASSERT_TRUE(ro.counts.rejected >= 2);
  ro.readOnly = false;                           // the stuck sector finally lands, then reads work again
  TEST_ASSERT_TRUE(g.sync());
  TEST_ASSERT_EQUAL_INT(16, g.read(r, sizeof r));
}

// A card swapped under the running firmware: open handles keep the old card's geometry and write it
// onto the new volume until something remounts.
static void test_card_replaced_under_open_handle(void){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(f, 0, 1, 512);
  TEST_ASSERT_TRUE(f.sync());
  uint32_t first = card.volumeId();
  auto old = card.replaceCard();
  TEST_ASSERT_NOT_EQUAL(first, card.volumeId());
  putAt(f, 0, 2, 512);
  TEST_ASSERT_TRUE(f.sync());                    // SdFat cannot tell: success, on the wrong card
  TEST_ASSERT_EQUAL_UINT(2, card.counts.crossVolume);
  card.remount();
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/a.log"));
  card.replaceCard(old);
  card.remount();
  uint8_t b[1];
  SD.data("/iotawatt/a.log")->readAt(0, b, 1);
  TEST_ASSERT_EQUAL_UINT8(1, b[0]);              // the original card never saw the second write
}

// F-H15 / P0-2: once Current has wrapped it never grows, so its per-minute sync should not rewrite the
// /iotawatt/ directory sector (which also holds config.a/b, auth.a/b and trust.a/b). Today every
// wrapped minute does, because IotaLog::write keeps SDFS's clock callback installed (IotaLog.cpp:936).
static unsigned wrappedMinuteDirWrites(bool noTimestamp, unsigned minutes, unsigned* growthDir){
  SD.reset();
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  File settings = SD.open("/iotawatt/config.a", FILE_WRITE);
  settings.write((const uint8_t*)"{}", 2);
  settings.close();
  IotaLog log(256, 5, 0, 32);                    // Current's record and preformat; one hour of ring
  TEST_ASSERT_EQUAL_INT(0, log.begin(IOTA_CURRENT_LOG_PATH));
  TEST_ASSERT_EQUAL_UINT32(card.entrySectorOf("/iotawatt/config.a"), card.entrySectorOf(IOTA_CURRENT_LOG_PATH));
  uint32_t key = T0;
  unsigned before = card.dirWritesIn("/iotawatt");
  while(log.fileSize() < 720u * 256 || log.firstSerial() == 0) TEST_ASSERT_EQUAL_INT(0, put(log, key += 5));
  *growthDir = card.dirWritesIn("/iotawatt") - before;
  // P0-2 holds the guard around every write that does not extend the file, i.e. all of them from here.
  auto wrappedPut = [&](){
    if(!noTimestamp) return put(log, key += 5);
    Settings::NoTimestamp guard;
    return put(log, key += 5);
  };
  while((key + 5 - T0) % 60) TEST_ASSERT_EQUAL_INT(0, wrappedPut());   // align to the minute sync
  Delta d(card);
  unsigned dir = card.dirWritesIn("/iotawatt");
  for(unsigned i = 0; i < 12 * minutes; i++) TEST_ASSERT_EQUAL_INT(0, wrappedPut());
  TEST_ASSERT_EQUAL_UINT32(720u * 256, log.fileSize());
  TEST_ASSERT_EQUAL_UINT(6 * minutes, d.data()); // 12 records = 6 sectors, each written once
  TEST_ASSERT_TRUE(card.consistent());
  return card.dirWritesIn("/iotawatt") - dir;
}

// XFAIL (F-H15 / P0-2): want 0 directory-sector writes per wrapped Current minute; about 1 today.
// When P0-2 lands this test fails with XPASS: replace it with TEST_ASSERT_EQUAL_UINT(0, dir).
static void test_wrapped_current_minute_rewrites_directory_xfail(void){
  const unsigned minutes = 10;
  unsigned growth, dir = wrappedMinuteDirWrites(false, minutes, &growth);
  TEST_ASSERT_TRUE(growth > 0);                  // growth still publishes the size
  if(dir == 0) TEST_FAIL_MESSAGE("XPASS F-H15/P0-2: wrapped minutes no longer rewrite /iotawatt/; make this a plain assertion");
  TEST_ASSERT_EQUAL_UINT_MESSAGE(minutes, dir, "XFAIL F-H15/P0-2 expects exactly one directory write per wrapped minute");
  TEST_MESSAGE("XFAIL F-H15/P0-2: 1 directory-sector write per wrapped Current minute (want 0)");
}

// The control for the expected failure: the same run with P0-2's guard held around each write.
static void test_wrapped_minute_with_no_timestamp_writes_no_directory(void){
  unsigned growth;
  TEST_ASSERT_EQUAL_UINT(0, wrappedMinuteDirWrites(true, 10, &growth));
}

// Power cut between the data and the directory write, at every durable prefix of one logged record:
// growth (the size is published last) and a wrapped overwrite (the data is already in place).
static void test_power_cut_between_data_and_directory(void){
  for(bool wrapped : {false, true}){
    SD.reset();
    HostSdCard card;
    const char* path = "/iotawatt/test.log";
    uint32_t key = T0;
    std::vector<HostSdCard::Write> j;
    {
      IotaLog log(256, 5, 0, 0);
      TEST_ASSERT_EQUAL_INT(0, log.begin(path));
      unsigned n = wrapped ? 720 + 11 : 5;
      for(unsigned i = 0; i < n; i++) TEST_ASSERT_EQUAL_INT(0, put(log, key += 5));
      card.startJournal();
      TEST_ASSERT_EQUAL_INT(0, put(log, key += 5)); // a growth write, or the 12th of a wrapped minute
      j = card.journal;
    }
    TEST_ASSERT_TRUE(j.size() >= 2);
    TEST_ASSERT_EQUAL(HostSdCard::Dir, j.back().kind);
    TEST_ASSERT_EQUAL(HostSdCard::Data, j[j.size() - 2].kind);
    for(size_t k = 0; k <= j.size(); k++){
      card.crashAt(k);
      IotaLog log(256, 5, 0, 0);
      char msg[64]; snprintf(msg, sizeof msg, "wrapped %d, prefix %u of %u", wrapped, unsigned(k), unsigned(j.size()));
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.begin(path), msg);
      // Growth: every record is synced, and exists only once the directory says so. Wrapped: the record
      // lands with its data sector. The 11th record of the minute shared that sector and was acknowledged
      // from the cache (IotaLog syncs once a minute), so it goes with it.
      bool landed = wrapped ? k >= j.size() - 1 : k == j.size();
      uint32_t previous = wrapped ? key - 10 : key - 5;
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(landed ? key : previous, log.lastKey(), msg);
      IotaLogRecord r; r.UNIXtime = previous;
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.readKey(&r), msg);
      TEST_ASSERT_EQUAL_DOUBLE_MESSAGE(previous / 5.0, r.logHours, msg);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, put(log, key + 5), msg);   // and it keeps logging
    }
  }
}

// A card that has gone read-only: the log opens and reads, a write is refused within one minute of
// records, nothing reaches the card, and the next boot on a healthy card sees the log unchanged.
static void test_read_only_card_keeps_log_intact(void){
  HostSdCard card;
  const char* path = "/iotawatt/test.log";
  uint32_t key = T0;
  {
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(path));
    for(int i = 0; i < 40; i++) TEST_ASSERT_EQUAL_INT(0, put(log, key += 5));
  }
  card.powerCut();
  card.readOnly = true;
  unsigned before = card.counts.total();
  {
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, log.begin(path));
    IotaLogRecord r; r.UNIXtime = T0 + 50;
    TEST_ASSERT_EQUAL_INT(0, log.readKey(&r));
    int rc = 0;
    for(int i = 0; i < 13 && !rc; i++) rc = put(log, key + 5 * (i + 1));
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, rc);
    TEST_ASSERT_EQUAL_UINT32(key, log.lastKey());
  }
  TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
  TEST_ASSERT_TRUE(card.counts.rejected > 0);
  card.readOnly = false;
  card.powerCut();
  IotaLog log(256, 5, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(path));
  TEST_ASSERT_EQUAL_UINT32(key, log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(40u * 256, log.fileSize());
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_dirty_rules_and_sector_cache);
  RUN_TEST(test_rename_crash_points);
  RUN_TEST(test_full_and_read_only_cards);
  RUN_TEST(test_card_replaced_under_open_handle);
  RUN_TEST(test_wrapped_current_minute_rewrites_directory_xfail);
  RUN_TEST(test_wrapped_minute_with_no_timestamp_writes_no_directory);
  RUN_TEST(test_power_cut_between_data_and_directory);
  RUN_TEST(test_read_only_card_keeps_log_intact);
  return UNITY_END();
}
