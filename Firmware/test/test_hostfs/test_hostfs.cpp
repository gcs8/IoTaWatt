// T3a: the SdFat-faithful card model (test/shim/host_sdfat.h), and IotaLog on it.
// The model tests pin each SdFat rule the harness claims; the IotaLog tests are the scenarios that
// P0-2, P0-5 and P1-1 build on. test_sdfat_diff checks the model against the real ESP8266SdFat.
#include <unity.h>
#include "host_iotawatt.h"
#include "IotaLog.cpp"
#include "host_sdfat.h"
#include "messageFile.h"

static const uint32_t T0 = 1795560000;          // 2026-11-24, a multiple of 5

void setUp(void){ SdMedia::phase = SdMedia::Ready; SD.reset(); hostLog.clear(); ESP.restarts = 0; }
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

// One hour of growth (including preformatted slots), then a day of steady overwrites.
// Count directory-sector writes to the card, not sync() calls. Keep the real record sizes and cadences.
static void checkWear(const char* path, unsigned bytes, unsigned seconds, unsigned preformat){
  HostSdCard card;
  TEST_ASSERT_TRUE(SD.mkdir("/iotawatt"));
  File settings = SD.open("/iotawatt/config.a", FILE_WRITE);
  settings.write((const uint8_t*)"{}", 2);
  settings.close();
  SD.open(path, FILE_WRITE).close();             // exclude creation of the empty directory entry
  IotaLog log(bytes, seconds, 0, preformat);
  TEST_ASSERT_EQUAL_INT(0, log.begin(path));
  TEST_ASSERT_EQUAL_UINT32(card.entrySectorOf("/iotawatt/config.a"), card.entrySectorOf(path));
  uint32_t key = T0;
  const unsigned slots = 3600 / seconds;
  unsigned before = card.dirWritesIn("/iotawatt");
  for(unsigned i = 0; i < slots; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, key += seconds));
  unsigned growth = card.dirWritesIn("/iotawatt") - before;
  uint32_t modified = card.modified(path);
  Delta day(card);
  before = card.dirWritesIn("/iotawatt");
  for(unsigned i = 0; i < 86400 / seconds; ++i) TEST_ASSERT_EQUAL_INT(0, put(log, key += seconds));
  unsigned wrapped = card.dirWritesIn("/iotawatt") - before;
  char msg[128];
  snprintf(msg, sizeof msg, "%s: %u directory writes filling ring, %u per wrapped day, %u per 3652 days",
           path, growth, wrapped, wrapped * 3652);
  TEST_MESSAGE(msg);
  TEST_ASSERT_EQUAL_UINT(0, wrapped);
  TEST_ASSERT_NOT_EQUAL(0, modified);
  TEST_ASSERT_EQUAL_UINT32(modified, card.modified(path));
  TEST_ASSERT_EQUAL_UINT((slots + preformat) / (preformat + 1), growth);
  TEST_ASSERT_EQUAL_UINT32(slots * bytes, log.fileSize());
  if(bytes == 256 && seconds == 5) TEST_ASSERT_EQUAL_UINT(6 * 1440, day.data());
  TEST_ASSERT_TRUE(FsDateTime::callback == hostStamp);
  TEST_ASSERT_TRUE(card.consistent());
  hostSDSpace = 0;
  TEST_ASSERT_EQUAL_INT(IotaLog::IO_ERROR, put(log, key + seconds));
  hostSDSpace = -1;
  TEST_ASSERT_TRUE(FsDateTime::callback == hostStamp);
}
static void test_current_wear(){ checkWear(IOTA_CURRENT_LOG_PATH, 256, 5, 32); }
static void test_history_wear(){ checkWear(IOTA_HISTORY_LOG_PATH, 256, 60, 48); }
static void test_integration_wear(){ checkWear("/iotawatt/int.log", 32, 5, 32); }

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
    if(wrapped){
      TEST_ASSERT_EQUAL_UINT(1, j.size());
      TEST_ASSERT_EQUAL(HostSdCard::Data, j.back().kind);
    } else {
      TEST_ASSERT_TRUE(j.size() >= 2);
      TEST_ASSERT_EQUAL(HostSdCard::Dir, j.back().kind);
      TEST_ASSERT_EQUAL(HostSdCard::Data, j[j.size() - 2].kind);
    }
    for(size_t k = 0; k <= j.size(); k++){
      card.crashAt(k);
      IotaLog log(256, 5, 0, 0);
      char msg[64]; snprintf(msg, sizeof msg, "wrapped %d, prefix %u of %u", wrapped, unsigned(k), unsigned(j.size()));
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.begin(path), msg);
      // Growth: every record is synced, and exists only once the directory says so. Wrapped: the record
      // lands with its data sector. The 11th record of the minute shared that sector and was acknowledged
      // from the cache (IotaLog syncs once a minute), so it goes with it.
      bool landed = k == j.size();
      uint32_t previous = wrapped ? key - 10 : key - 5;
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(landed ? key : previous, log.lastKey(), msg);
      IotaLogRecord r; r.UNIXtime = previous;
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, log.readKey(&r), msg);
      TEST_ASSERT_EQUAL_DOUBLE_MESSAGE(previous / 5.0, r.logHours, msg);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, put(log, key + 5), msg);   // and it keeps logging
    }
  }
}

// Fail the FAT flush before the directory edit. The next cache eviction
// completes the free; the old name survives, pointing at a reused sector.
static void test_failed_message_delete(){
  HostSdCard card;
  card.implicitClose = true;
  auto append = []{ return MessageFile::append((const uint8_t*)"log",3); };
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_TRUE(append());
  const auto first = MessageFile::checkedSector;
  TEST_ASSERT_NOT_EQUAL(0, first);
  auto file = SD.open("/iotawatt/later",FILE_WRITE); // advance allocation cursor
  TEST_ASSERT_EQUAL(1,file.write("x"));
  file.close();
  card.failWriteAfter = 0;
  TEST_ASSERT_FALSE(sdRemove("/IOTAWATT/IOTAMSGS.TXT"));
  TEST_ASSERT_EQUAL(1,card.counts.rejected);
  TEST_ASSERT_TRUE(SD.exists(IOTA_MESSAGE_LOG_PATH));
  file = SD.open("/iotawatt/reused",FILE_WRITE);
  TEST_ASSERT_EQUAL(5,file.write("other"));
  file.close();
  FatFile reused;
  TEST_ASSERT_TRUE(reused.open("/iotawatt/reused", O_RDONLY));
  TEST_ASSERT_EQUAL(first, reused.firstSector());
  TEST_ASSERT_TRUE(reused.close());
  TEST_ASSERT_TRUE(append());
  TEST_ASSERT_EQUAL(6,SD.open(IOTA_MESSAGE_LOG_PATH).size());
  TEST_ASSERT_TRUE(SD.open("/iotawatt/iotamsgs.alt").readString() == "log");
}

// A History slot is already published in the directory. Its sector
// contains both the last committed record and the new one.
static void test_preformatted_power_cut(){
  HostSdCard card;
  constexpr auto path = IOTA_HISTORY_LOG_PATH;
  {
    IotaLog log(256,60,0,48);
    TEST_ASSERT_EQUAL(0, log.begin(path));
    Delta growth(card);
    TEST_ASSERT_EQUAL(0, put(log,T0));
    TEST_ASSERT_EQUAL(2, growth.dir()); // first allocation and published size
    TEST_ASSERT_EQUAL(49 * 256, SD.open(path).size());
    card.startJournal();
    TEST_ASSERT_EQUAL(0, put(log,T0 + 60));
  }
  TEST_ASSERT_EQUAL(1, card.journal.size());
  TEST_ASSERT_EQUAL(HostSdCard::Data, card.journal.front().kind);
  for(unsigned k : {0, 1}){
    card.crashAt(k);
    IotaLog log(256,60,0,48);
    TEST_ASSERT_EQUAL(0, log.begin(path));
    TEST_ASSERT_EQUAL(k, log.lastSerial());
    for(unsigned i = 0; i <= k; ++i){
      IotaLogRecord r;
      TEST_ASSERT_EQUAL(0, log.readSerial(&r,i));
      TEST_ASSERT_EQUAL_UINT32(T0 + 60*i,r.UNIXtime);
      TEST_ASSERT_EQUAL_DOUBLE((T0 + 60*i) / 5.0,r.logHours);
    }
    Delta resumed(card);
    TEST_ASSERT_EQUAL(0, put(log,T0 + 60*(k+1)));
    TEST_ASSERT_EQUAL(0, resumed.dir());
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

static void boot(HostSdCard& card){
  card.powerCut();
  SdMedia::phase = SdMedia::Offline; // new firmware boot, no old handles
  SDFS.onBegin = [](SDFSConfig){ return true; };
  TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
  SDFS.onBegin = nullptr;
}

// Boot a second disk image with matching paths and allocation order. A failed
// sync leaves both a retryable record and a dirty sector on the original.
static void swapDuringWrite(bool populated, bool reinsert){
  HostSdCard card;
  const char* path = "/iotawatt/test.log";
  auto seed = [&](uint32_t key){
    IotaLog log(256, 5, 0, 0);
    TEST_ASSERT_EQUAL(0, log.begin(path));
    TEST_ASSERT_EQUAL(0, put(log, key));
    TEST_ASSERT_EQUAL(0, log.end());
  };
  if(populated) seed(T0);
  auto replacement = card.replaceCard();
  auto image = replacement->sectors;
  card.powerCut();
  seed(T0 + 10);
  boot(card);
  const auto owner = SdMedia::generation;
  unsigned before;
  int retry, closed;
  bool synced;
  {
    IotaLog live(256, 5, 0, 0);
    TEST_ASSERT_EQUAL(0, live.begin(path));
    // A missed CMD10 (unlike a rejected sector) must retain the dirty line.
    card.missWriteCID = true;
    TEST_ASSERT_EQUAL(IotaLog::IO_ERROR, put(live, T0 + 15));
    card.failCID = false;
    TEST_ASSERT_TRUE(card.dirty());
    auto original = card.replaceCard(replacement);
    before = card.counts.total();
    if(reinsert){
      // Observe removal before the original card comes back.
      TEST_ASSERT_FALSE(IotaLog::syncAll());
      card.replaceCard(original);
    }
    retry = put(live, T0 + 15);
    synced = IotaLog::syncAll();
    closed = live.end();
  }
  TEST_ASSERT_EQUAL_UINT(0, card.counts.crossVolume);
  TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
  TEST_ASSERT_TRUE(replacement->sectors == image);
  TEST_ASSERT_NOT_EQUAL(0, retry);
  TEST_ASSERT_FALSE(synced);
  TEST_ASSERT_NOT_EQUAL(0, closed);
  TEST_ASSERT_FALSE(card.dirty());
  TEST_ASSERT_EQUAL_UINT32(owner + 1, SdMedia::generation);
  TEST_ASSERT_FALSE(SdMedia::begin());
  { IotaLog fresh; TEST_ASSERT_NOT_EQUAL(0, fresh.begin(path)); }
  TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
  boot(card);
  IotaLog next(256, 5, 0, 0);
  TEST_ASSERT_EQUAL(0, next.begin(path));
  TEST_ASSERT_EQUAL_UINT32(reinsert ? T0 + 10 : populated ? T0 : 0, next.lastKey());
  TEST_ASSERT_EQUAL(0, put(next, T0 + 20));
  TEST_ASSERT_TRUE(card.consistent());
}
static void test_populated_swap(){ swapDuringWrite(true, false); }
static void test_blank_swap(){ swapDuringWrite(false, false); }
static void test_reinsert(){ swapDuringWrite(true, true); }

// Change media *inside* a write, after the handle check but before the
// sector command. The raw card model above remains an unfenced control.
static void test_swap_at_sector_commit(){
  HostSdCard card;
  const auto path = "/iotawatt/test.log";
  {
    IotaLog other(256, 5, 0, 0);
    TEST_ASSERT_EQUAL(0, other.begin(path));
    TEST_ASSERT_EQUAL(0, put(other,T0));
  }
  auto replacement = card.replaceCard();
  auto image = replacement->sectors;
  boot(card);
  IotaLog live(256, 5, 0, 0);
  TEST_ASSERT_EQUAL(0, live.begin(path));
  TEST_ASSERT_EQUAL(0, put(live,T0+5));
  card.swapOnWrite = replacement;
  int rc = put(live,T0+10);
  TEST_ASSERT_EQUAL_UINT(0, card.counts.crossVolume);
  TEST_ASSERT_NOT_EQUAL(0, rc);
  TEST_ASSERT_EQUAL(replacement->id, card.volumeId());
  TEST_ASSERT_FALSE(live.isOpen());
  TEST_ASSERT_FALSE(card.dirty());
  TEST_ASSERT_TRUE(image == replacement->sectors);
}

// The second byte needs no sector traffic. A missing pre-check would
// acknowledge it and advance the cursor even though CMD10 cannot complete.
static void test_buffered_cid_retry(){
  HostSdCard card;
  boot(card);
  SdMedia::Fat file;
  TEST_ASSERT_TRUE(file.open("/partial", O_RDWR | O_CREAT));
  const uint8_t data[] = {1,2};
  TEST_ASSERT_EQUAL(1, file.write(data,1));
  TEST_ASSERT_TRUE(card.dirty());
  card.failCID = true;
  TEST_ASSERT_EQUAL(0, file.write(data+1,1));
  TEST_ASSERT_TRUE(card.dirty() && hasSD);
  TEST_ASSERT_EQUAL(1, file.curPosition());
  card.failCID = false;
  TEST_ASSERT_EQUAL(1, file.write(data+1,1));
  TEST_ASSERT_TRUE(file.close());
  boot(card);
  TEST_ASSERT_TRUE(file.open("/partial", O_RDONLY));
  uint8_t got[2];
  TEST_ASSERT_EQUAL(2, file.read(got,2));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(data,got,2);
}

static void test_read_window(){
  HostSdCard card;
  boot(card);
  SdMedia::Fat file;
  uint8_t buf[512]{};
  TEST_ASSERT_TRUE(file.open("/bulk",O_RDWR | O_CREAT));
  for(int i=0; i<32; ++i) TEST_ASSERT_EQUAL(512,file.write(buf,512));
  TEST_ASSERT_TRUE(file.close());
  TEST_ASSERT_TRUE(file.open("/bulk",O_RDONLY));
  SdMedia::startVisit();
  const auto before = card.cidReads;
  for(int i=0; i<32; ++i) TEST_ASSERT_EQUAL(512,file.read(buf,512));
  TEST_ASSERT_EQUAL_UINT(before+1,card.cidReads);
  TEST_ASSERT_TRUE(file.seekSet(0));
  SdMedia::startVisit();
  card.failCID = true;
  TEST_ASSERT_EQUAL(-1,file.read(buf,512)); // direct sector
  TEST_ASSERT_EQUAL(-1,file.read(buf,1));   // cache fill
  TEST_ASSERT_TRUE(hasSD);
  card.failCID = false;
  TEST_ASSERT_EQUAL(1,file.read(buf,1));
}

static void test_stale_sdfs_last_release(){
  HostSdCard card;
  boot(card);
  card.implicitClose = true;
  const uint8_t b = 7;
  for(int path = 0; path < 3; ++path){
    unsigned before;
    {
      auto upload = SdMedia::open("/upload.part", FILE_WRITE);
      TEST_ASSERT_EQUAL(1, upload.write(&b,1));
      SdMedia::quiesce();
      card.replaceCard();
      card.sectorGuard = nullptr; // reinitialize the raw card before begin
      TEST_ASSERT_TRUE(card.remount()); // no power cut: old File still alive
      SdMedia::phase = SdMedia::Offline;
      SDFS.onBegin = [](SDFSConfig){ return true; };
      TEST_ASSERT_TRUE(hasSD = SdMedia::begin());
      SDFS.onBegin = nullptr;
      before = card.counts.total();
      if(path == 0) TEST_ASSERT_FALSE(upload.close());
      if(path == 1) upload = SdMedia::Stream(); // static upload slot reused
    }
    TEST_ASSERT_EQUAL_UINT(before,card.counts.total());
    TEST_ASSERT_EQUAL_UINT(0,card.counts.crossVolume);
  }
  { auto fresh = SdMedia::open("/fresh",FILE_WRITE); TEST_ASSERT_EQUAL(1,fresh.write(&b,1)); }
  TEST_ASSERT_FALSE(card.dirty()); // positive control for implicit sync
}

static void test_directory_error_is_not_eof(){
  HostSdCard card;
  boot(card);
  TEST_ASSERT_TRUE(SdMedia::mkdir("/dir"));
  SdMedia::Fat parent, child;
  TEST_ASSERT_TRUE(parent.open("/dir",O_RDONLY));
  hostReadFail = true;
  bool opened = child.openNext(&parent);
  hostReadFail = false;
  TEST_ASSERT_FALSE(opened);
  TEST_ASSERT_TRUE(parent.getError()); // sticky, even after the transient clears
}

static void test_fault_retires_all_handles(){
  HostSdCard card;
  boot(card);
  Settings::Slots staging(Settings::Config);
  TEST_ASSERT_TRUE(staging.begin());
  const uint8_t bytes[] = {'{','}'};
  TEST_ASSERT_TRUE(staging.append(bytes,sizeof bytes));
  TEST_ASSERT_TRUE(staging.finish());
  SdMedia::Fat parent, child;
  TEST_ASSERT_TRUE(parent.open("/iotawatt",O_RDONLY));
  auto upload = SdMedia::open("/iotawatt/a.part",FILE_WRITE);
  TEST_ASSERT_EQUAL(2, upload.write(bytes,2));
  TEST_ASSERT_TRUE(card.dirty());
  MessageFile::checkedSector = 123;
  unsigned before = card.counts.total();
  SdMedia::quiesce();
  TEST_ASSERT_FALSE(card.dirty());
  TEST_ASSERT_EQUAL(0, MessageFile::checkedSector);
  TEST_ASSERT_FALSE(child.open(&parent,"config.a",O_RDONLY));
  TEST_ASSERT_TRUE(parent.getError());
  TEST_ASSERT_FALSE(staging.publish());
  TEST_ASSERT_EQUAL(0, upload.write(bytes,2));
  TEST_ASSERT_FALSE(upload.close());
  TEST_ASSERT_FALSE(SdMedia::open("/new",FILE_WRITE));
  TEST_ASSERT_EQUAL_UINT(before, card.counts.total());
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_dirty_rules_and_sector_cache);
  RUN_TEST(test_rename_crash_points);
  RUN_TEST(test_full_and_read_only_cards);
  RUN_TEST(test_card_replaced_under_open_handle);
  RUN_TEST(test_preformatted_power_cut);
  RUN_TEST(test_current_wear);
  RUN_TEST(test_history_wear);
  RUN_TEST(test_integration_wear);
  RUN_TEST(test_power_cut_between_data_and_directory);
  RUN_TEST(test_failed_message_delete);
  RUN_TEST(test_read_only_card_keeps_log_intact);
  RUN_TEST(test_failed_close_syncs_once);
  RUN_TEST(test_exists_and_rmdir_use_the_card);
  RUN_TEST(test_first_sector_survives_power_cut);
  RUN_TEST(test_contiguous_handle_and_failed_allocation);
  RUN_TEST(test_write_progress_and_open_rdwr);
  RUN_TEST(test_mkdir_lfn_and_cache_fill);
  RUN_TEST(test_case_only_rename_without_card);
  RUN_TEST(test_bulk_write_cursor_without_card);
  RUN_TEST(test_populated_swap);
  RUN_TEST(test_blank_swap);
  RUN_TEST(test_reinsert);
  RUN_TEST(test_buffered_cid_retry);
  RUN_TEST(test_read_window);
  RUN_TEST(test_stale_sdfs_last_release);
  RUN_TEST(test_directory_error_is_not_eof);
  RUN_TEST(test_fault_retires_all_handles);
  RUN_TEST(test_swap_at_sector_commit);
  return UNITY_END();
}
