// HostSdCard (test/shim/host_sdfat.h) against the real thing: the pinned core 3.1.2 ESP8266SdFat,
// compiled unchanged on the host (real_sdfat.cpp) over an in-memory card of the same geometry. Each step
// runs on both. Compare the scripted results and ordered device operations (kind and sector number,
// not sector contents). Swap cases also inspect the durable data bytes on each image.
//
// The firmware reaches the card through SD/SDFS (fs::File) and FatFile (IotaLog); the shim's SD.open and
// FatFile::open are driven here, and the real side reproduces SDFSImpl::open (SDFS.cpp:42-75).
// Without the ESP8266 SDK (scripts/sdfat_test.py) the suite is ignored; CI requires it.
#include <unity.h>
#ifdef IOTA_TEST_SDFAT
#define IOTAWATT_HOST_HISTORY
#define IOTAWATT_HOST_INTEGRATOR
#define IOTA_INTEGRATIONS_DIR "/iotawatt/integrations/"
#include "timewarp.h"
#include "historyLog.cpp"
static struct { void end(){} void invalidateBase(){} } *PVoutput;
#include "integrator.cpp"
#include "xurl.cpp"
#include "uploaders/Uploader.cpp"
#include "uploaders/Emoncms_uploader.cpp"
#endif
#include "host_sdfat.h"
#include "real_sdfat.h"
#include <string>

void setUp(void){ SD.reset(); }
void tearDown(void){}

#ifdef IOTA_TEST_SDFAT
// FAT32 by SdFat's rule (at least 65525 clusters), 64 sectors per cluster, as on the device's cards.
static const uint32_t Clusters = 65600;
#include "recovery_image.h"

struct Diff {
  HostSdCard m{Clusters};
  RealSd::Card r{{m.reservedSectors(), m.fatSectors(), Clusters, m.clusterBytes() / 512}};
  struct Handle { std::unique_ptr<FatFile> m; int r = -1; bool sdfs = false; };
  std::vector<Handle> h;
  size_t mt = 0, rt = 0;
  std::shared_ptr<HostSdCard::Media> mOld;
  std::shared_ptr<RealSd::Media> rOld;
  Diff() { TEST_ASSERT_TRUE(r.remount()); same("initial mount"); }

  // Both sides made the same device operations since the last step.
  void same(const std::string& step) {
    std::vector<std::string> a, b;
    for (size_t i = mt; i < m.trace.size(); i++) a.push_back(std::string(1, m.trace[i].kind) + std::to_string(m.trace[i].sector));
    for (size_t i = rt; i < r.trace.size(); i++) b.push_back(std::string(1, r.trace[i].kind) + std::to_string(r.trace[i].sector));
    mt = m.trace.size(); rt = r.trace.size();
    if (a == b) return;
    size_t k = 0; while (k < a.size() && k < b.size() && a[k] == b[k]) k++;
    auto show = [&](const std::vector<std::string>& v) {
      std::string s; for (size_t i = k > 3 ? k - 3 : 0; i < v.size() && i < k + 6; i++) s += (i == k ? " [" : " ") + v[i] + (i == k ? "]" : "");
      return s + " (" + std::to_string(v.size()) + " ops)";
    };
    std::string msg = step + ": device ops differ at " + std::to_string(k) + "; model" + show(a) + " | SdFat" + show(b);
    TEST_FAIL_MESSAGE(msg.c_str());
  }
  template<class T> void eq(const std::string& step, T model, T real) {
    if (model == real) return;
    std::string msg = step + ": model " + std::to_string(model) + ", SdFat " + std::to_string(real);
    TEST_FAIL_MESSAGE(msg.c_str());
  }

  // FatVolume calls, through SD/SDFS on the model.
  bool exists(const char* p) { bool a = SD.exists(p), b = r.exists(p); eq(std::string("exists ") + p, a, b); same(std::string("exists ") + p); return a; }
  bool mkdir(const char* p) { bool a = SD.mkdir(p), b = r.mkdir(p); eq(std::string("mkdir ") + p, a, b); same(std::string("mkdir ") + p); return a; }
  bool rmdir(const char* p) { bool a = SD.rmdir(p), b = r.rmdir(p); eq(std::string("rmdir ") + p, a, b); same(std::string("rmdir ") + p); return a; }
  bool remove(const char* p) { bool a = SD.remove(p), b = r.remove(p); eq(std::string("remove ") + p, a, b); same(std::string("remove ") + p); return a; }
  bool rename(const char* p, const char* q) {
    std::string s = std::string("rename ") + p + " " + q;
    bool a = SD.rename(p, q), b = r.rename(p, q); eq(s, a, b); same(s); return a;
  }
  // Handles: FatFile::open(path, flags), or SD.open(path, FILE_READ / FILE_WRITE). Returns the slot or -1.
  int open(const char* p, int flags) {
    std::string s = std::string("open ") + p;
    Handle x; x.m = std::make_unique<FatFile>();
    bool a = x.m->open(p, flags);
    int ro = (flags & O_RDWR) ? RealSd::RDWR : RealSd::RDONLY;
    if (flags & O_CREAT) ro |= RealSd::CREAT;
    if (flags & O_EXCL) ro |= RealSd::EXCL;
    x.r = r.open(p, ro);
    eq(s, a, x.r >= 0); same(s);
    if (!a) return -1;
    h.push_back(std::move(x)); return (int)h.size() - 1;
  }
  int openAt(int parent, const char* name, uint8_t expectedError) {
    auto& dir = h.at(parent);
    Handle x; x.m = std::make_unique<FatFile>();
    bool a = x.m->open(dir.m.get(), name, O_RDONLY);
    x.r = r.openAt(dir.r, name, RealSd::RDONLY);
    eq(name, a, x.r >= 0); same(name);
    TEST_ASSERT_EQUAL_UINT8(expectedError, r.getError(dir.r));
    TEST_ASSERT_EQUAL_UINT8(expectedError, dir.m->getError());
    if (!a) return -1;
    h.push_back(std::move(x)); return (int)h.size() - 1;
  }
  int sdOpen(const char* p, bool write) {
    std::string s = std::string(write ? "SD.open(w) " : "SD.open(r) ") + p;
    Handle x; x.m = std::make_unique<FatFile>(); x.sdfs = true;
    static_cast<File&>(*x.m) = SD.open(p, write ? FILE_WRITE : FILE_READ);
    bool a = bool(*x.m);
    x.r = r.sdOpen(p, write);
    eq(s, a, x.r >= 0); same(s);
    if (!a) return -1;
    h.push_back(std::move(x)); return (int)h.size() - 1;
  }
  size_t write(int i, uint8_t fill, size_t n) {
    std::vector<uint8_t> b(n, fill);
    auto& x = h.at(i);
    size_t a = x.sdfs ? x.m->File::write(b.data(), n) : x.m->write(b.data(), n);
    size_t c = r.write(x.r, b.data(), n);
    std::string s = "write " + std::to_string(n) + " at handle " + std::to_string(i);
    eq(s, a, c); same(s); position(i, s);
    return a;
  }
  // Reads compare the bytes too.
  int read(int i, size_t n) {
    std::vector<uint8_t> a(n, 0xEE), b(n, 0xEE);
    auto& x = h.at(i);
    int ra = x.sdfs ? x.m->File::read(a.data(), n) : x.m->read(a.data(), n);
    int rb = r.read(x.r, b.data(), n);
    std::string s = "read " + std::to_string(n) + " at handle " + std::to_string(i);
    eq(s, ra, rb); same(s);
    if (ra > 0) TEST_ASSERT_EQUAL_MEMORY_MESSAGE(b.data(), a.data(), ra, s.c_str());
    position(i, s);
    return ra;
  }
  bool seek(int i, uint32_t pos) {
    auto& x = h.at(i);
    bool a = x.sdfs ? x.m->File::seek(pos) : x.m->seekSet(pos), b = r.seekSet(x.r, pos);
    std::string s = "seek " + std::to_string(pos) + " at handle " + std::to_string(i);
    eq(s, a, b); same(s); position(i, s);
    return a;
  }
  bool sync(int i) {
    auto& x = h.at(i);
    bool a = x.m->sync(), b = r.sync(x.r);
    std::string s = "sync handle " + std::to_string(i);
    eq(s, a, b); same(s);
    return a;
  }
  bool close(int i) {
    auto& x = h.at(i);
    bool a;
    if (x.sdfs) { x.m->File::close(); a = true; } else a = x.m->close();
    bool b = r.close(x.r);
    std::string s = "close handle " + std::to_string(i);
    if (!x.sdfs) eq(s, a, b);                    // fs::File::close() returns nothing
    same(s);
    return b;
  }
  void position(int i, const std::string& s) {
    auto& x = h.at(i);
    eq(s + " (size)", x.m->size(), r.fileSize(x.r));
    eq(s + " (position)", x.m->position(), r.curPosition(x.r));
  }
  // FatFile::fgetpos on both: the same position and the same cluster cursor.
  struct Pos { fspos_t m; uint32_t rPos, rCluster; };
  Pos fgetpos(int i) {
    auto& x = h.at(i); Pos p{};
    x.m->fgetpos(&p.m); r.fgetpos(x.r, &p.rPos, &p.rCluster);
    std::string s = "fgetpos handle " + std::to_string(i);
    eq(s + " (position)", (uint32_t)p.m.position, p.rPos);
    eq(s + " (cluster)", p.m.cluster, p.rCluster);
    same(s);
    return p;
  }
  void fsetpos(int i, const Pos& p) {
    auto& x = h.at(i);
    x.m->fsetpos(&p.m); r.fsetpos(x.r, p.rPos, p.rCluster);
    std::string s = "fsetpos handle " + std::to_string(i);
    same(s); position(i, s);
  }
  void firstSector(int i) {
    auto& x = h.at(i);
    eq("firstSector handle " + std::to_string(i), x.m->firstSector(), r.firstSector(x.r));
  }
  // Card faults and swaps, on both.
  void readOnly(bool on) { m.readOnly = r.readOnly = on; }
  void failWriteAfter(int n) { m.failWriteAfter = r.failWriteAfter = n; }
  void clock(bool on) { FsDateTime::callback = on ? hostStamp : nullptr; r.clock(on); }
  void swapBlank() { mOld = m.replaceCard(); rOld = r.media; r.media = r.blank(); }
  void swapBack() { mOld = m.replaceCard(mOld); r.media.swap(rOld); }
  // Inspect the ejected media directly, bypassing both caches and the shim's byte store.
  void checkEjected(int i, uint8_t firstHalf, uint8_t rest, unsigned sectors = 1) {
    auto& x = h.at(i);
    // The fixtures fit one cluster. Never silently assume contiguity beyond it.
    TEST_ASSERT_LESS_OR_EQUAL(m.clusterBytes(),sectors * 512);
    TEST_ASSERT_EQUAL(sectors * 512,x.m->size());
    TEST_ASSERT_EQUAL(sectors * 512,r.fileSize(x.r));
    HostSdCard::Sector want;
    for(unsigned j=0; j<sectors; ++j){
      want.fill(rest);
      if(!j) std::fill_n(want.begin(), 256, firstHalf);
      TEST_ASSERT_EQUAL_MEMORY(want.data(), mOld->sectors.at(x.m->firstSector()+j).data(), want.size());
      TEST_ASSERT_EQUAL_MEMORY(want.data(), rOld->sectors.at(r.firstSector(x.r)+j).data(), want.size());
    }
  }
  void remount() {                               // runtime FatVolume::begin(): open handles survive
    TEST_ASSERT_TRUE(m.remount()); TEST_ASSERT_TRUE(r.remount()); same("remount");
  }
};

// Ordinary use: directories, create, growth, overwrite with and without the clock, reopen, multi-sector
// and cluster-crossing reads, seeks backwards, SDFS FILE_WRITE (mkdir of the parent, O_AT_END).
static void test_ordinary_use(void){
  Diff d;
  d.exists("/iotawatt");
  d.mkdir("/iotawatt");
  d.mkdir("/iotawatt");                          // exists: walks, then fails
  int f = d.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL);
  TEST_ASSERT_TRUE(f >= 0);
  d.firstSector(f);
  d.write(f, 1, 256); d.firstSector(f);
  d.sync(f);
  d.write(f, 2, 256);
  d.sync(f);
  d.write(f, 3, 3 * 512 + 100);                  // multi-sector, then a partial sector
  d.seek(f, 0); d.write(f, 4, 256); d.sync(f);   // overwrite with the clock: entry rewritten
  d.clock(false);
  d.seek(f, 512); d.write(f, 5, 512); d.sync(f); // without it: data only
  d.clock(true);
  d.write(f, 6, 2 * d.m.clusterBytes() + 700);   // across two cluster boundaries
  d.sync(f);
  d.seek(f, 100); d.read(f, 3000);
  d.seek(f, d.m.clusterBytes() + 10); d.read(f, 2 * d.m.clusterBytes());
  d.seek(f, 1024); d.read(f, 16);
  d.close(f);
  int g = d.open("/iotawatt/a.log", O_RDONLY);
  d.read(g, 600); d.read(g, 5000); d.close(g);
  int s = d.sdOpen("/iotawatt/b.log", true);
  d.write(s, 7, 300); d.close(s);
  s = d.sdOpen("/iotawatt/b.log", true);         // "a+" opens at the end
  d.write(s, 8, 300); d.close(s);
  s = d.sdOpen("/iotawatt/b.log", false); d.read(s, 1000); d.close(s);
  d.sdOpen("/iotawatt/none.log", false);
  d.exists("/iotawatt/a.log"); d.exists("/IOTAWATT/A.LOG"); d.exists("/iotawatt/a.log/x");
  d.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL);   // exists: refused after the walk
  d.open("/iotawatt", O_RDWR);                   // a directory does not open for writing
}

// Names: LFN slots across a sector boundary, delete and reuse, rename within and across sectors and
// directories, nested mkdir with missing parents (SDFS passes pFlag), rmdir empty and not.
static void test_names_rename_and_directories(void){
  Diff d;
  for (int i = 0; i < 15; i++) {
    char name[16]; snprintf(name, sizeof name, "/F%d.TXT", i);
    int f = d.sdOpen(name, true); d.close(f);
  }
  int f = d.sdOpen("/abcdefghijklmn.log", true); d.write(f, 1, 100); d.close(f);
  d.remove("/F3.TXT");
  f = d.sdOpen("/G.TXT", true); d.close(f);      // reuses the deleted slot
  d.rename("/abcdefghijklmn.log", "/short.log");
  d.rename("/short.log", "/a-much-longer-name.log");
  d.mkdir("/iotawatt/history/old");              // pFlag: parents too
  d.rename("/a-much-longer-name.log", "/iotawatt/history/moved.log");
  d.rename("/F1.TXT", "/F2.TXT");                // the target exists
  d.rename("/nothere", "/x");
  d.rmdir("/iotawatt/history");                  // not empty
  d.rmdir("/iotawatt/history/old");
  d.remove("/iotawatt/history/moved.log");
  d.remove("/iotawatt/history/moved.log");       // gone
  d.rmdir("/iotawatt/history");
  d.rmdir("/");
  d.remove("/iotawatt");                         // a directory: refused
  d.mkdir("/iotawatt/history");                  // the freed clusters and slots again
  f = d.sdOpen("/iotawatt/history/new.log", true); d.write(f, 2, 40000); d.close(f);
  f = d.open("/iotawatt/history/new.log", O_RDONLY); d.read(f, 40000); d.close(f);
}

// Review #70 (2) item 1: a failed close leaves the entry unpublished. A reopen loads size and first
// cluster from the entry (FatFile.cpp:564-579), so it sees an empty file. firstSector() follows the
// allocation, not the size: a rejected first whole-sector write still allocated.
static void test_failed_close_is_not_published(void){
  Diff d;
  int f = d.open("/fresh", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 0x5B, 256);
  d.failWriteAfter(0);
  d.close(f);
  d.failWriteAfter(-1);
  int g = d.open("/fresh", O_RDONLY);
  d.firstSector(g);
  d.read(g, 16);
  d.close(g);
  int e = d.open("/empty", O_RDWR | O_CREAT | O_EXCL);
  d.sync(e);
  d.failWriteAfter(0);
  d.write(e, 1, 512);                            // allocates, then the data write is refused
  d.firstSector(e);
  d.failWriteAfter(-1);
  d.write(e, 2, 512);
  d.close(e);
  g = d.open("/empty", O_RDONLY); d.firstSector(g); d.read(g, 600); d.close(g);
}

// Item 2: a runtime remount does not invalidate open handles; the old handle writes the new card.
static void test_handle_survives_remount(void){
  Diff d;
  int f = d.open("/a.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 512);
  d.sync(f);
  d.seek(f, 0);
  d.swapBlank();
  d.remount();
  unsigned cross = d.m.counts.crossVolume;
  d.write(f, 0x91, 512);
  d.sync(f);                                     // succeeds: two sectors land on the new card
  TEST_ASSERT_EQUAL_UINT(cross + 2, d.m.counts.crossVolume);
  TEST_ASSERT_FALSE(d.exists("/a.log"));         // but the new card has no such name
  d.swapBack();
  d.checkEjected(f, 0x91, 0x91);
}

// Item 3: a dirty cached sector from the old card lands on the new one at the next eviction, and lookups
// read the new card, so the old path is gone.
static void test_card_swapped_without_remount(void){
  Diff d;
  d.mkdir("/iotawatt");
  int f = d.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 512);
  d.sync(f);
  d.seek(f, 0);
  d.write(f, 91, 256);                           // stays in the cache
  d.swapBlank();
  unsigned cross = d.m.counts.crossVolume;
  TEST_ASSERT_FALSE(d.exists("/iotawatt/a.log"));
  TEST_ASSERT_EQUAL_UINT(cross + 1, d.m.counts.crossVolume);
  d.swapBack();
  d.checkEjected(f, 91, 1);
  d.remount();
  TEST_ASSERT_TRUE(d.exists("/iotawatt/a.log"));
}

// #81: A's cached root sends a fresh open to B's unrelated directory at the same cluster.
// Remount drops the cache but not the resulting handle. SdFat really does corrupt B here.
static void test_cached_foreign_parent_survives_remount(void){
  Diff d;
  const char* victim = "/other/iotalog.log";
  const char* log = "/iotawatt/iotalog.log";
  int b = d.sdOpen(victim, true);
  TEST_ASSERT_EQUAL_UINT(1024, d.write(b, 1, 1024)); TEST_ASSERT_TRUE(d.close(b));
  d.swapBlank(); d.remount();
  int a = d.sdOpen(log, true);
  TEST_ASSERT_EQUAL_UINT(1024, d.write(a, 2, 1024)); TEST_ASSERT_TRUE(d.close(a));
  TEST_ASSERT_TRUE(d.exists("/iotawatt"));
  d.swapBack();
  int stale = d.open(log, O_RDWR);
  TEST_ASSERT_TRUE(stale >= 0);
  d.remount();
  TEST_ASSERT_FALSE(d.exists(log));
  TEST_ASSERT_EQUAL_UINT(0, d.m.counts.crossVolume);
  TEST_ASSERT_EQUAL_UINT(256, d.write(stale, 91, 256));
  TEST_ASSERT_TRUE(d.sync(stale));
  d.remount();
  int check = d.open(victim, O_RDONLY);
  TEST_ASSERT_TRUE(check >= 0);
  TEST_ASSERT_EQUAL_INT(512, d.read(check, 512));
  d.swapBack();
  d.checkEjected(check, 91, 1, 2);
  TEST_ASSERT_EQUAL_UINT(2, d.m.counts.crossVolume);  // data and directory entry
  d.remount();                                   // A still has its original bytes
  int local = d.open(log, O_RDWR);
  TEST_ASSERT_TRUE(local >= 0);
  d.swapBack(); d.checkEjected(local, 2, 2, 2);
}

// #66: settings.h must distinguish a missing name from an unreadable parent.
static void test_parent_read_error(void){
  Diff d;
  int root = d.open("/", O_RDONLY);
  TEST_ASSERT_EQUAL_INT(-1, d.openAt(root, "iotawatt", 0));
  TEST_ASSERT_TRUE(d.mkdir("/iotawatt"));
  int dir = d.openAt(root, "iotawatt", 0);
  TEST_ASSERT_TRUE(dir >= 0);
  int f = d.open("/iotawatt/data", O_RDWR | O_CREAT);
  TEST_ASSERT_EQUAL_UINT(512, d.write(f, 1, 512)); TEST_ASSERT_TRUE(d.sync(f));
  TEST_ASSERT_TRUE(d.seek(f, 0));
  TEST_ASSERT_EQUAL_UINT(256, d.write(f, 2, 256));
  d.readOnly(true);
  TEST_ASSERT_FALSE(d.sync(f));
  TEST_ASSERT_EQUAL_INT(-1, d.openAt(root, "iotawatt", 2));
  TEST_ASSERT_EQUAL_UINT8(0, d.h.at(dir).m->getError());
  TEST_ASSERT_EQUAL_INT(-1, d.openAt(dir, "missing", 2));
  d.remount();
  int fresh = d.open("/iotawatt", O_RDONLY);
  TEST_ASSERT_TRUE(fresh >= 0);
  TEST_ASSERT_EQUAL_INT(-1, d.openAt(fresh, "missing", 0));
  TEST_ASSERT_TRUE(d.openAt(fresh, "data", 0) >= 0);
}

// Item 4: refused path operations still walk (and evict); closing a directory syncs the cache.
static void test_refused_paths_and_directory_close(void){
  Diff d;
  d.mkdir("/iotawatt");
  int f = d.open("/iotawatt/a.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 512); d.sync(f);
  d.seek(f, 0); d.write(f, 2, 256);              // dirty data sector
  d.rmdir("/iotawatt");
  d.seek(f, 0); d.write(f, 3, 256);
  d.remove("/iotawatt/missing.log");
  d.seek(f, 0); d.write(f, 4, 256);
  d.rename("/iotawatt/missing.log", "/x");
  int dir = d.sdOpen("/iotawatt", false);
  d.seek(f, 0); d.write(f, 5, 256);
  d.close(dir);                                  // FatFile::close() of a directory: cacheSync
  d.seek(f, 0); d.write(f, 6, 256);
  int fat = d.open("/iotawatt", O_RDONLY);
  d.seek(f, 0); d.write(f, 7, 256);
  d.close(fat);
  d.close(f);
}

// Item 5: one 64 KiB write crosses two clusters; the next write continues where it ended.
static void test_bulk_write_then_continue(void){
  Diff d;
  int f = d.open("/bulk.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 65536);
  d.sync(f);
  d.write(f, 0x91, 256);
  d.sync(f);
  d.seek(f, 32768); d.read(f, 16);
  d.seek(f, 65536); d.read(f, 256);
  d.close(f);
  f = d.sdOpen("/bulk2.log", true);
  d.write(f, 2, 3 * d.m.clusterBytes() + 1000);
  d.write(f, 3, 100);
  d.seek(f, 0); d.read(f, 4 * d.m.clusterBytes());
  d.close(f);
}

// #66: a card that refuses writes keeps the dirty sector cached; every other sector then fails.
static void test_read_only_card(void){
  Diff d;
  d.mkdir("/iotawatt");
  int f = d.open("/iotawatt/b.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 1024); d.close(f);
  d.readOnly(true);
  f = d.open("/iotawatt/b.log", O_RDWR);
  d.write(f, 2, 256);
  d.sync(f);
  d.seek(f, 512); d.read(f, 16);
  d.exists("/iotawatt/b.log");
  d.open("/iotawatt/b.log", O_RDONLY);
  d.sdOpen("/iotawatt", false);
  d.exists("/");
  d.readOnly(false);
  d.sync(f);
  d.read(f, 16);
  d.close(f);
}

// A failed write part way through a multi-sector run keeps its progress, and the size is unpublished.
static void test_failed_write_progress(void){
  Diff d;
  int f = d.open("/p.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 1000);
  d.failWriteAfter(3);
  d.write(f, 2, 8192);
  d.failWriteAfter(-1);
  d.sync(f);
  d.write(f, 3, 100);
  d.close(f);
  f = d.open("/p.log", O_RDONLY); d.read(f, 20000); d.close(f);
}

// Review #70 (3) Codex P2: a read that completes a chunk and then fails keeps the completed chunk's
// progress (FatFile.cpp:824-835 advance m_curPosition per chunk; fail: does not restore it). Here the
// dirty first sector is served from the cache, then the next sector needs an eviction the card refuses.
// The retry continues from 512, through FatFile and through fs::File.
static void test_failed_read_keeps_chunk_progress(void){
  Diff d;
  int f = d.open("/r.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, 1024); d.sync(f);
  d.seek(f, 0); d.write(f, 2, 256);              // dirty in the cache, unsynced
  d.seek(f, 0);
  d.readOnly(true);
  TEST_ASSERT_EQUAL_INT(-1, d.read(f, 513));    // position(): 512 on both
  d.readOnly(false);
  d.read(f, 16);                                 // the retry reads from 512
  d.close(f);
  int s = d.sdOpen("/r.log", true);
  d.seek(s, 0); d.write(s, 3, 256);
  d.seek(s, 0);
  d.readOnly(true);
  TEST_ASSERT_EQUAL_INT(-1, d.read(s, 513));
  d.readOnly(false);
  d.read(s, 16);
  d.close(s);
}

// Review #70 (3) Codex P2: a boundary read that fails after stepping the cluster cursor, with no bytes
// read, leaves the cursor on the next cluster; fsetpos() restores both position and cursor (FatFile.cpp:
// 254-257), so the retry reads the second cluster, not the third.
static void test_fsetpos_restores_cluster_cursor(void){
  Diff d;
  uint32_t cb = d.m.clusterBytes();
  int f = d.open("/c.log", O_RDWR | O_CREAT | O_EXCL);
  d.write(f, 1, cb); d.write(f, 2, cb); d.write(f, 3, cb); d.sync(f);
  d.seek(f, 0); d.write(f, 4, 256);              // a dirty cached sector
  d.seek(f, cb);
  Diff::Pos saved = d.fgetpos(f);
  d.failWriteAfter(0);
  TEST_ASSERT_EQUAL_INT(-1, d.read(f, 1));      // steps to the second cluster, then the eviction fails
  d.fsetpos(f, saved);
  TEST_ASSERT_EQUAL_INT(1, d.read(f, 1));       // the second cluster's byte
  d.fgetpos(f);
  d.close(f);
}
#else
static void test_sdfat_sources_missing(void){
  TEST_IGNORE_MESSAGE("ESP8266SdFat 3.1.2 sources not installed (build core3 first)");
}
#endif

int main(int, char**){
  UNITY_BEGIN();
#ifdef IOTA_TEST_SDFAT
  RUN_TEST(test_probe_stepup_to_failed_rate);
  RUN_TEST(test_slow_probe);
  RUN_TEST(test_legacy_probes);
  RUN_TEST(test_programming_timeout);
  RUN_TEST(test_probe_full_directory);
  RUN_TEST(test_cleanup_busy_card);
  RUN_TEST(test_padding_limit);
  RUN_TEST(test_probe_readonly_thrash);
  RUN_TEST(test_landed_snapshot);
  RUN_TEST(test_first_snapshot);
  RUN_TEST(test_cached_pair);
  RUN_TEST(test_partial_reject);
  RUN_TEST(test_probe_rolling_limit);
  RUN_TEST(test_probe_power_cut);
  RUN_TEST(test_probe_cleanup);
  RUN_TEST(test_probe_card_swap);
  RUN_TEST(test_probe_ignored_write);
  RUN_TEST(test_blocked_baseline);
  RUN_TEST(test_wired_remounts);
  RUN_TEST(test_interrupted_mkdir);
  RUN_TEST(test_runtime_images);
  RUN_TEST(test_private_expiry);
  RUN_TEST(test_reset_transport);
  RUN_TEST(test_intermittent_bus);
  RUN_TEST(test_rate_needs_a_streak);
  RUN_TEST(test_rolling_remount_limit);
  RUN_TEST(test_bad_sector_ahead);
  RUN_TEST(test_bad_sector_hides_newest);
  RUN_TEST(test_bad_sector_power_cut);
  RUN_TEST(test_bad_sector_with_card_fault);
  RUN_TEST(test_bad_sector_given_up);
  RUN_TEST(test_bad_sector_boundaries);
  RUN_TEST(test_bad_sector_silent_card);
  RUN_TEST(test_damaged_history);
  RUN_TEST(test_bad_sector_stock_ring);
  RUN_TEST(test_bad_sector_newest);
  RUN_TEST(test_bad_sector_unreadable_current);
  RUN_TEST(test_bad_sector_integration);
  RUN_TEST(test_bad_sector_history);
  RUN_TEST(test_io_threshold);
  RUN_TEST(test_stuck_and_slow);
  RUN_TEST(test_ordinary_use);
  RUN_TEST(test_names_rename_and_directories);
  RUN_TEST(test_failed_close_is_not_published);
  RUN_TEST(test_handle_survives_remount);
  RUN_TEST(test_card_swapped_without_remount);
  RUN_TEST(test_cached_foreign_parent_survives_remount);
  RUN_TEST(test_parent_read_error);
  RUN_TEST(test_refused_paths_and_directory_close);
  RUN_TEST(test_bulk_write_then_continue);
  RUN_TEST(test_read_only_card);
  RUN_TEST(test_failed_write_progress);
  RUN_TEST(test_failed_read_keeps_chunk_progress);
  RUN_TEST(test_fsetpos_restores_cluster_cursor);
#else
  RUN_TEST(test_sdfat_sources_missing);
#endif
  return UNITY_END();
}
