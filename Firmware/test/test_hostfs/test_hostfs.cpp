// T3a: the SdFat-faithful card model (test/shim/host_sdfat.h), and IotaLog on it.
// The model tests pin each SdFat rule the harness claims; the IotaLog tests are the scenarios that
// P0-2, P0-5 and P1-1 build on. test_sdfat_diff checks the model against the real ESP8266SdFat.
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
  // #66: every path walk needs another sector, so lookups fail too, even of files that exist.
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/b.log"));
  TEST_ASSERT_FALSE(SD.open("/iotawatt/b.log"));
  TEST_ASSERT_FALSE(SD.open("/iotawatt"));
  FatFile h;
  TEST_ASSERT_FALSE(h.open("/iotawatt/b.log", O_RDONLY));
  TEST_ASSERT_TRUE(SD.exists("/"));              // openRoot needs no I/O
  TEST_ASSERT_EQUAL_UINT(0, d.data() + d.dir() + d.fat());
  TEST_ASSERT_TRUE(ro.counts.rejected >= 2);
  ro.readOnly = false;                           // the stuck sector finally lands, then reads work again
  TEST_ASSERT_TRUE(g.sync());
  TEST_ASSERT_EQUAL_INT(16, g.read(r, sizeof r));
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/b.log"));
}

// A card swapped under the running firmware: open handles keep the old card's geometry and write it
// onto the new volume, before a remount and after one (FatVolume::begin does not touch a FatFile).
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
  TEST_ASSERT_TRUE(f.sync());                    // a clean sync writes nothing, so it is not counted
  TEST_ASSERT_EQUAL_UINT(2, card.counts.crossVolume);
  card.remount();
  TEST_ASSERT_FALSE(SD.exists("/iotawatt/a.log"));
  putAt(f, 0, 3, 512);                           // the handle outlives the remount and still writes
  TEST_ASSERT_TRUE(f.sync());
  TEST_ASSERT_EQUAL_UINT(4, card.counts.crossVolume);
  card.replaceCard(old);
  card.remount();
  uint8_t b[1];
  SD.data("/iotawatt/a.log")->readAt(0, b, 1);
  TEST_ASSERT_EQUAL_UINT8(1, b[0]);              // the original card never saw the later writes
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
    // P0-2 must update the wrapped case: once wrapped puts hold Settings::NoTimestamp, the journal of
    // a wrapped minute is data only (no trailing directory write). Keep the growth case as it is.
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
  TEST_ASSERT_TRUE(card.dirty());                // #66: the refused sector is stuck in the cache, so
  TEST_ASSERT_FALSE(SD.exists(path));            // the log can no longer even be found or reopened
  {
    IotaLog again(256, 5, 0, 0);
    TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, again.begin(path));
  }
  TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
  card.readOnly = false;
  card.powerCut();
  IotaLog log(256, 5, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, log.begin(path));
  TEST_ASSERT_EQUAL_UINT32(key, log.lastKey());
  TEST_ASSERT_EQUAL_UINT32(40u * 256, log.fileSize());
}

// Review #70 item 1: FatFile::close() is one sync() (FatFile.cpp:104-109). When it fails the dirty sector
// stays in the shared cache; nothing reaches the card until the next cache operation evicts it.
static void test_failed_close_syncs_once(void){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(f, 0, 1, 512);
  TEST_ASSERT_TRUE(f.sync());
  putAt(f, 0, 2);
  card.failWriteAfter = 0;
  Delta d(card);
  TEST_ASSERT_FALSE(f.close());
  TEST_ASSERT_EQUAL_UINT(0, d.data() + d.dir() + d.fat());
  TEST_ASSERT_TRUE(card.dirty());
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/a.log"));  // the next path walk evicts it
  TEST_ASSERT_EQUAL_UINT(1, d.data());
}

// Item 2: SD.exists(), directory opens and rmdir go through the card (FatVolume.h:84-87, :191-194).
// A miss scans the directory up to its first never-used entry, evicting a dirty sector on the way.
static void test_exists_and_rmdir_use_the_card(void){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(f, 0, 1, 512);
  TEST_ASSERT_TRUE(f.sync());
  putAt(f, 0, 2);                                // dirty data sector in the cache
  {
    Delta d(card);
    TEST_ASSERT_FALSE(SD.exists("/iotawatt/missing.log"));
    TEST_ASSERT_EQUAL_UINT(1, d.data());
  }
  TEST_ASSERT_TRUE(f.close());
  TEST_ASSERT_TRUE(SD.mkdir("/scratch"));
  File child = SD.open("/scratch/x", FILE_WRITE);
  child.close();
  TEST_ASSERT_FALSE(SD.rmdir("/scratch"));       // not empty
  TEST_ASSERT_TRUE(SD.remove("/scratch/x"));
  TEST_ASSERT_TRUE(SD.rmdir("/scratch"));
  card.powerCut();
  TEST_ASSERT_FALSE(SD.exists("/scratch"));      // the deletion reached the card
  TEST_ASSERT_TRUE(SD.exists("/iotawatt/a.log"));
  TEST_ASSERT_TRUE(SD.mkdir("/scratch"));        // and its cluster and entry are reusable
}

// Item 3: firstSector() is clusterStart(m_firstCluster) from the first allocation on, so it matches the
// value after a reboot (IotaLog::openCurrent compares it with the config.log origin).
static void test_first_sector_survives_power_cut(void){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(f, 0, 1, 512);
  TEST_ASSERT_TRUE(f.sync());
  uint32_t sector = f.firstSector();
  TEST_ASSERT_NOT_EQUAL(0, sector);
  TEST_ASSERT_TRUE(f.close());
  card.powerCut();
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDONLY));
  TEST_ASSERT_EQUAL_UINT32(sector, f.firstSector());
}

// Item 4: with USE_FAT_FILE_FLAG_CONTIGUOUS 1 (SdFatConfig.h:86) addCluster() dirties the entry only
// after the allocation succeeds (FatFile.cpp:30-51), and a handle that allocated a file's clusters in
// order skips the FAT in seekSet, read, and in-file writes (:766-769, :1164-1169, :1363-1374).
static void test_contiguous_handle_and_failed_allocation(void){
  {
    HostSdCard card(3);
    TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
    FatFile f;
    TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
    std::vector<uint8_t> b(card.clusterBytes(), 7);
    TEST_ASSERT_EQUAL_UINT32(b.size(), f.write(b.data(), b.size()));
    TEST_ASSERT_TRUE(f.sync());
    Delta d(card);
    TEST_ASSERT_EQUAL_UINT32(0, f.write(b.data(), 256));
    TEST_ASSERT_TRUE(f.sync());
    TEST_ASSERT_EQUAL_UINT(0, d.dir());            // no entry rewrite after ENOSPC
    TEST_ASSERT_TRUE(f.close());
  }
  for(bool reopened : {false, true}){
    SD.reset();
    HostSdCard card;
    TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
    FatFile f;
    TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
    std::vector<uint8_t> b(2 * card.clusterBytes(), 1);
    TEST_ASSERT_EQUAL_UINT32(b.size(), f.write(b.data(), b.size()));
    TEST_ASSERT_TRUE(f.sync());
    if(reopened){ TEST_ASSERT_TRUE(f.close()); TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR)); }
    putAt(f, 0, 2);                              // a dirty data sector
    Delta d(card);
    unsigned reads = card.counts.reads;
    TEST_ASSERT_TRUE(f.seekSet(card.clusterBytes() + 512));
    TEST_ASSERT_TRUE(f.seekSet(card.clusterBytes()));
    putAt(f, card.clusterBytes(), 3, 512);       // a whole sector at a cluster start, inside the file
    TEST_ASSERT_EQUAL_UINT_MESSAGE(reopened ? 2 : 1, d.data(), reopened ? "reopened" : "contiguous");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(reopened ? 1 : 0, card.counts.reads - reads, reopened ? "reopened" : "contiguous");
    TEST_ASSERT_TRUE(card.dirty() != reopened);
    TEST_ASSERT_TRUE(f.close());
    TEST_ASSERT_TRUE(card.consistent());
  }
}

// Item 5: a failed write keeps the progress it made (FatFile.cpp:1459 runs per chunk), and
// FatFile::open(O_RDWR) has no O_AT_END, so it does not walk the FAT to the end.
static void test_write_progress_and_open_rdwr(void){
  {
    HostSdCard card(3);
    TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
    FatFile f;
    TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
    std::vector<uint8_t> b(card.clusterBytes() + 256, 7);
    TEST_ASSERT_EQUAL_UINT32(0, f.write(b.data(), b.size()));
    TEST_ASSERT_EQUAL_UINT32(card.clusterBytes(), f.curPosition());
    TEST_ASSERT_EQUAL_UINT32(0, f.fileSize());   // the size is not published
    TEST_ASSERT_TRUE(f.close());
  }
  SD.reset();
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  std::vector<uint8_t> b(3 * card.clusterBytes(), 1);
  TEST_ASSERT_EQUAL_UINT32(b.size(), f.write(b.data(), b.size()));
  TEST_ASSERT_TRUE(f.close());
  unsigned reads[2];
  for(int rw : {0, 1}){
    card.powerCut();
    unsigned at = card.counts.reads;
    TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", rw ? O_RDWR : O_RDONLY));
    TEST_ASSERT_EQUAL_UINT32(0, f.curPosition());
    reads[rw] = card.counts.reads - at;
    TEST_ASSERT_TRUE(f.close());
  }
  TEST_ASSERT_EQUAL_UINT(reads[0], reads[1]);
}

// Item 6: mkdir writes the entry twice and the '.'/'..' sector (FatFile.cpp:346-412); createLFN fills
// slots from the short entry downwards (FatFileLFN.cpp:111-146); a sector that fills but cannot be
// written still holds the new bytes in the cache.
static void test_mkdir_lfn_and_cache_fill(void){
  {
    HostSdCard card;
    Delta d(card);
    TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
    TEST_ASSERT_EQUAL_UINT(card.clusterBytes() / 512 + 4, d.dir());
    TEST_ASSERT_EQUAL_UINT(2, d.fat());
  }
  {
    SD.reset();
    HostSdCard card;
    for(int i = 0; i < 15; i++){
      char name[16]; snprintf(name, sizeof name, "/F%d.TXT", i);
      File f = SD.open(name, FILE_WRITE); f.close();
    }
    Delta d(card);                               // root slots 15 and 16 take the LFN, 17 the short entry
    File f = SD.open("/abcdefghijklmn.log", FILE_WRITE);
    TEST_ASSERT_TRUE(f);
    TEST_ASSERT_EQUAL_UINT(2, d.dir());          // slot 16, then 15 evicts it, then 17 evicts 15
    TEST_ASSERT_TRUE(card.entrySectorOf("/abcdefghijklmn.log") != card.entrySectorOf("/F14.TXT"));
    f.close();
  }
  SD.reset();
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL));
  putAt(f, 0, 1, 512);
  TEST_ASSERT_TRUE(f.sync());
  card.failWriteAfter = 0;
  std::vector<uint8_t> b(256, 7);
  TEST_ASSERT_TRUE(f.seekSet(256));
  TEST_ASSERT_EQUAL_UINT32(0, f.write(b.data(), b.size()));
  TEST_ASSERT_TRUE(card.consistent());
  TEST_ASSERT_TRUE(f.sync());
  card.powerCut();
  uint8_t r[1];
  SD.data("/iotawatt/a.log")->readAt(256, r, 1);
  TEST_ASSERT_EQUAL_UINT8(7, r[0]);
}

// Review #70 round 2, item 6: without a card a case-only rename keeps the new spelling, as before
// the card hooks (erase the source, then resolve the target name).
static void test_case_only_rename_without_card(void){
  File f = SD.open("/File.log", FILE_WRITE);
  f.write((const uint8_t*)"x", 1);
  f.close();
  TEST_ASSERT_TRUE(SD.rename("/File.log", "/FILE.LOG"));
  std::vector<HostDirEntry> root = SD.list("/");
  TEST_ASSERT_EQUAL_UINT(1, root.size());
  TEST_ASSERT_EQUAL_STRING("FILE.LOG", root[0].name.c_str());
}

// Item 5 without a card: the shim's own FatFile cluster cursor follows a write across two clusters, so
// the next write continues at the end instead of overwriting the second cluster.
static void test_bulk_write_cursor_without_card(void){
  FatFile f;
  TEST_ASSERT_TRUE(f.open("/bulk.log", O_RDWR | O_CREAT | O_EXCL));
  std::vector<uint8_t> b(2 * SD.clusterSize(), 1);
  TEST_ASSERT_EQUAL_UINT32(b.size(), f.write(b.data(), b.size()));
  uint8_t m[256]; memset(m, 0x91, sizeof m);
  TEST_ASSERT_EQUAL_UINT32(sizeof m, f.write(m, sizeof m));
  TEST_ASSERT_EQUAL_UINT32(b.size() + sizeof m, f.fileSize());
  uint8_t r[1];
  SD.data("/bulk.log")->readAt(SD.clusterSize(), r, 1);
  TEST_ASSERT_EQUAL_UINT8(1, r[0]);
  SD.data("/bulk.log")->readAt(b.size(), r, 1);
  TEST_ASSERT_EQUAL_UINT8(0x91, r[0]);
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
  RUN_TEST(test_failed_close_syncs_once);
  RUN_TEST(test_exists_and_rmdir_use_the_card);
  RUN_TEST(test_first_sector_survives_power_cut);
  RUN_TEST(test_contiguous_handle_and_failed_allocation);
  RUN_TEST(test_write_progress_and_open_rdwr);
  RUN_TEST(test_mkdir_lfn_and_cache_fill);
  RUN_TEST(test_case_only_rename_without_card);
  RUN_TEST(test_bulk_write_cursor_without_card);
  return UNITY_END();
}
