// spiffs.cpp: the ESP flash filesystem layer behind the Files page's /esp_spiffs/ entries (write, read,
// remove, pseudo-directory listing), on a flat in-memory SPIFFS stand-in (test/shim/FS.h).
#include <unity.h>
#include "Arduino.h"
// esp12e, eagle.flash.4m1m.ld. Model flash separately from mount success:
// core 3.1.2 silently repairs a single missing block on begin().
constexpr uint32_t FS_PHYS_ADDR = 0x300000, FS_PHYS_SIZE = 0xfa000;
constexpr uint32_t FS_PHYS_BLOCK = 8192, FS_PHYS_PAGE = 256;
struct Flash {
  uint8_t bytes[FS_PHYS_SIZE];
  uint32_t failAt;
  uint32_t getFlashChipRealSize() { return 0x400000; }
  bool flashRead(uint32_t addr, uint32_t* dst, size_t len){
    if(addr < FS_PHYS_ADDR || addr + len > 0x3fa000 || addr + len > failAt) return false;
    memcpy(dst, bytes + (addr - FS_PHYS_ADDR), len);
    return true;
  }
} ESP;
#include <ArduinoJson.h>
#define log(...) ((void)0)
#include "spiffs.cpp"
#undef log

void setUp(void){
  mountState = 0;
  SPIFFS = HostSpiffs{};
  ESP.failAt = 0x3fa000;
  memset(ESP.bytes, 0xff, sizeof ESP.bytes);
  for(size_t i = 252; i < sizeof ESP.bytes; i += 8192){
    ESP.bytes[i] = 0x29;
    ESP.bytes[i+1] = 0x04;
  }
}
void tearDown(void){}

static void test_write_read_append(void){
  TEST_ASSERT_EQUAL_INT(5, spiffsWrite("/a.txt", String("hello")));
  TEST_ASSERT_EQUAL_INT(6, spiffsWrite("/a.txt", String(" world"), true));
  TEST_ASSERT_EQUAL_STRING("hello world", spiffsRead("/a.txt").c_str());
  spiffsWrite("/a.txt", String("new"));                          // not appending: replaced
  TEST_ASSERT_EQUAL_STRING("new", spiffsRead("/a.txt").c_str());
  TEST_ASSERT_EQUAL_STRING("", spiffsRead("/missing").c_str());
  TEST_ASSERT_TRUE(spiffsFileExists("/a.txt"));
  TEST_ASSERT_FALSE(spiffsFileExists("/missing"));
}

// B140: removing a file removed every file whose name started with it (SPIFFS.openDir() matches a
// prefix), so deleting /table.txt on the Files page also deleted /table.txt.bak.
static void test_remove_is_name_exact(void){
  spiffsWrite("/table.txt", String("a"));
  spiffsWrite("/table.txt.bak", String("b"));
  spiffsWrite("/tables/x", String("c"));
  TEST_ASSERT_TRUE(spiffsRemove("/table.txt"));
  TEST_ASSERT_FALSE(spiffsFileExists("/table.txt"));
  TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/table.txt.bak"), "a file sharing the prefix was removed");
  TEST_ASSERT_TRUE(spiffsFileExists("/tables/x"));
}

static void test_edit_boot_cleanup(){
  for(auto path : {"/.edit-0123abcd", "/.edit-00000000.old", "/.edit-deadbeef.old.bak",
                   "/.edit-0123abcd/child", "/.edit-nothex00", "/other.old"}) SPIFFS.files[path] = "old";
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_FALSE(SPIFFS.exists("/.edit-0123abcd"));
  TEST_ASSERT_TRUE(SPIFFS.exists("/.edit-00000000.old")); // whose file it was isn't known: never the only copy
  TEST_ASSERT_EQUAL(5,SPIFFS.files.size());
  spiffsWrite("/.edit-00000001", String("active"));
  TEST_ASSERT_TRUE(spiffsFileExists("/.edit-00000001")); // no sweep on subsequent calls
  mountState = 0;
  SPIFFS.files.clear();
  for(int i=0; i<40; ++i) SPIFFS.files["/.edit-000000" + std::to_string(10+i)] = "";
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_EQUAL(8,SPIFFS.files.size()); // bounded even with many leftovers
}

static void test_edit_publish(){
  spiffsWrite("/dest", String("old"));
  spiffsWrite("/dest.prev", String("keep"));
  spiffsWrite("/stage/child", String("keep"));
  TEST_ASSERT_FALSE(spiffsRemove("/stage",false));
  TEST_ASSERT_TRUE(spiffsFileExists("/stage/child"));
  TEST_ASSERT_FALSE(spiffsPublishEdit("/stage","/dest")); // missing stage: restore destination
  TEST_ASSERT_EQUAL_STRING("old",spiffsRead("/dest").c_str());
  spiffsWrite("/stage", String("new"));
  TEST_ASSERT_TRUE(spiffsPublishEdit("/stage","/dest"));
  TEST_ASSERT_EQUAL_STRING("new",spiffsRead("/dest").c_str());
  TEST_ASSERT_EQUAL_STRING("keep",spiffsRead("/dest.prev").c_str());
  TEST_ASSERT_FALSE(spiffsFileExists("/~/dest"));
}

// A power cut between the two renames lost both the old and the new file: the boot sweep removed them. So
// did a full flash, where neither the second rename nor the way back has room.
static void test_edit_interrupted(){
  const char *path = "/config/device/burden.txt", *stage = "/.edit-0123abcd";
  for(int cut = 0; cut < 3; ++cut){
    setUp();
    spiffsWrite(path, String("old"));
    spiffsWrite(stage, String("new"));
    SPIFFS.cutAfterRename = cut;
    try { spiffsPublishEdit(stage, path); } catch(int){}
    SPIFFS.cutAfterRename = -1;
    mountState = 0;                                              // the next boot
    TEST_ASSERT_EQUAL_STRING(cut < 2 ? "old" : "new", spiffsRead(path).c_str());
    TEST_ASSERT_EQUAL(1, SPIFFS.files.size());
  }
  spiffsWrite("/~/config/device/burden.txt", String("old"));     // parked, then no room for the new one
  SPIFFS.remove(path);
  spiffsWrite(stage, String("new"));
  mountState = 0;
  SPIFFS.full = true;
  TEST_ASSERT_EQUAL_STRING("old", spiffsRead(path).c_str());
  spiffsWrite("/~/config/device/burden.txt", String("old"));     // the power fails again while it's put back
  SPIFFS.remove(path);
  SPIFFS.full = false;
  mountState = 0;
  SPIFFS.cutAfterRename = 0;
  try { spiffsBegin(); } catch(int){}
  SPIFFS.cutAfterRename = -1;
  TEST_ASSERT_TRUE(SPIFFS.exists("/.edit-00000000"));            // still there: the mark for the case below
  mountState = 0;
  TEST_ASSERT_EQUAL_STRING("old", spiffsRead(path).c_str());
  // Cut inside a rename, both names have the same data: removing either one would lose it.
  spiffsWrite("/~/config/device/burden.txt", String("old"));
  spiffsWrite(stage, String("new"));
  mountState = 0;
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_EQUAL(3, SPIFFS.files.size());
}

// One parked copy that wasn't removed, or a user's file named like a stage, stopped the clean-up at the
// first name: another file wasn't put back, and a deleted one returned at the next boot.
static void test_edit_settles_every_file(){
  SPIFFS.files = {{"/.edit-notes.txt","mine"}, {"/.edit-0123abcd.old","orphan"},
                  {"/a.txt","new"}, {"/~/a.txt","old"}, {"/~/b.txt","only"}, {"/~/c.txt","only"}};
  TEST_ASSERT_EQUAL_STRING("only", spiffsRead("/b.txt").c_str());
  TEST_ASSERT_EQUAL_STRING("only", spiffsRead("/c.txt").c_str());
  TEST_ASSERT_EQUAL_STRING("new", spiffsRead("/a.txt").c_str());
  TEST_ASSERT_EQUAL(5, SPIFFS.files.size());
  // A stage next to a parked copy: kept, but the others still go back, and a deleted file stays deleted.
  SPIFFS.files = {{"/.edit-00000000",""}, {"/d/a.txt","new"}, {"/~/d/a.txt","old"}, {"/~/b.txt","only"}};
  mountState = 0;
  TEST_ASSERT_EQUAL_STRING("only", spiffsRead("/b.txt").c_str());
  TEST_ASSERT_TRUE(SPIFFS.exists("/.edit-00000000") && SPIFFS.exists("/~/d/a.txt"));
  auto files = SPIFFS.files;
  for(const char* gone : {"/d/a.txt", "/d"}){
    SPIFFS.files = files;
    TEST_ASSERT_TRUE(spiffsRemove(gone));
    mountState = 0;
    TEST_ASSERT_FALSE(spiffsFileExists("/d/a.txt"));
    TEST_ASSERT_EQUAL(1, SPIFFS.files.size());
  }
}

static void test_remove_missing_file(void){
  spiffsWrite("/nope2", String("keep"));
  TEST_ASSERT_FALSE(spiffsRemove("/nope"));                     // nothing by that name: says so
  TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/nope2"), "a file sharing the prefix was removed");
}

// ... but a folder (a name the Files page shows as one) still takes everything in it, and only that.
static void test_remove_folder(void){
  spiffsWrite("/dir/a", String("1"));
  spiffsWrite("/dir/sub/b", String("2"));
  spiffsWrite("/dir2/c", String("3"));
  spiffsWrite("/dir.txt", String("4"));
  TEST_ASSERT_TRUE_MESSAGE(spiffsRemove("/dir"), "a folder delete removed nothing");
  TEST_ASSERT_FALSE(spiffsFileExists("/dir/a"));
  TEST_ASSERT_FALSE(spiffsFileExists("/dir/sub/b"));
  TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/dir2/c"), "a folder sharing the prefix was removed");
  TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/dir.txt"), "a file sharing the prefix was removed");
}

// The Files page names the whole file system /esp_spiffs. That must not delete every file in it.
static void test_whole_file_system_stays(void){
  spiffsWrite("/config/device/burden.txt", String("[0,24]"));
  TEST_ASSERT_FALSE(spiffsRemove(""));
  TEST_ASSERT_FALSE(spiffsRemove("/"));
  TEST_ASSERT_TRUE(spiffsFileExists("/config/device/burden.txt"));
}

// With too little memory for a copy of the name, less is deleted, never more. Try it at every copy.
static void test_remove_without_memory(void){
  for(int n = 0; n < 12; ++n){
    spiffsWrite("/config/device/burden.txt", String("[0,24]"));
    spiffsWrite("/some/folder/a", String("1"));
    spiffsWrite("/some/folder2", String("2"));
    spiffsWrite(EDIT_PARKED "/other", String("3"));
    String::failBuild = n;
    spiffsRemove("/some/folder");
    String::failBuild = -1;
    TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/config/device/burden.txt"), "everything was deleted");
    TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists("/some/folder2"), "a neighbour was deleted");
    TEST_ASSERT_TRUE_MESSAGE(spiffsFileExists(EDIT_PARKED "/other"), "another parked file was deleted");
  }
  TEST_ASSERT_FALSE(spiffsFileExists("/some/folder/a"));
}

// The Files page lists the flat names as directories: "/a/x" and "/a/y" are one "a" dir entry.
static void test_directory_listing(void){
  spiffsWrite("/a/x", String("1"));
  spiffsWrite("/a/y", String("2"));
  spiffsWrite("/b", String("3"));
  TEST_ASSERT_EQUAL_STRING("[{\"type\":\"dir\",\"name\":\"a\"},{\"type\":\"file\",\"name\":\"b\"}]", spiffsDirectory(String("")).c_str());
  TEST_ASSERT_EQUAL_STRING("[{\"type\":\"file\",\"name\":\"x\"},{\"type\":\"file\",\"name\":\"y\"}]", spiffsDirectory(String("/a")).c_str());
}

static void test_mount_failure_preserves_calibration(){
  SPIFFS.files["/config/device/burden.txt"] = "[0,24]";
  SPIFFS.damaged = true;
  bool mounted = spiffsBegin();
  size_t wrote = spiffsWrite("/new", String("x"));
  SPIFFS.damaged = false;
  TEST_ASSERT_EQUAL_STRING("[0,24]", SPIFFS.files["/config/device/burden.txt"].c_str());
  TEST_ASSERT_FALSE(mounted);
  TEST_ASSERT_TRUE(spiffsUnavailable());
  TEST_ASSERT_EQUAL_UINT(0, wrote);
}

static void test_blank_formats_once(){
  memset(ESP.bytes, 0xff, sizeof ESP.bytes);
  SPIFFS.damaged = true;
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_EQUAL_UINT(1, SPIFFS.formats);
}

static void test_factory_image_requires_checksum_and_erased_tail(){
  // Synthetic ESP8266 E9 boot image, not a dump of a particular board.
  const uint8_t image[32] = {0xe9,1,2,0x40, 0,0,0x10,0x40, 0,0,0x10,0x40, 4,0,0,0,
                             1,2,3,4, 0,0,0,0, 0,0,0,0, 0,0,0,0xeb};
  memset(ESP.bytes, 0xff, sizeof ESP.bytes);
  memcpy(ESP.bytes, image, sizeof image);
  ESP.bytes[31] ^= 1;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  ESP.bytes[31] ^= 1;
  ESP.bytes[sizeof ESP.bytes - 1] = 0;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  ESP.bytes[sizeof ESP.bytes - 1] = 0xff;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Fresh);

  // Extend the segment to 256 bytes, including a live data page header.
  ESP.bytes[12] = 0;
  ESP.bytes[13] = 1;
  memset(ESP.bytes + 20, 0, 267);
  ESP.bytes[256] = 1;
  ESP.bytes[260] = 0xfc;
  ESP.bytes[287] = 0xeb ^ 1 ^ 0xfc;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
}

static void test_preserve_incomplete_evidence(){
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Existing);
  memset(ESP.bytes, 0xff, sizeof ESP.bytes - 8192);
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve); // last block still marked
  memset(ESP.bytes, 0xff, sizeof ESP.bytes);
  ESP.bytes[256] = 1; // no magic, residual page data
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  ESP.bytes[256] = 0xff;
  ESP.bytes[sizeof ESP.bytes - 1] = 0xfe;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  ESP.bytes[sizeof ESP.bytes - 1] = 0xff;
  ESP.failAt -= 4;
  TEST_ASSERT_FALSE(spiffsBegin());
  TEST_ASSERT_EQUAL_UINT(0, SPIFFS.formats);
}

static void test_single_erased_block_mounts_without_format(){
  memset(ESP.bytes + FS_PHYS_BLOCK, 0xff, FS_PHYS_BLOCK);
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_EQUAL_UINT(0, SPIFFS.formats);
}

static void test_unmarked_block_with_data_is_preserved(){
  memset(ESP.bytes + FS_PHYS_BLOCK, 0xff, FS_PHYS_BLOCK);
  ESP.bytes[2 * FS_PHYS_BLOCK - 1] = 0xfe;
  TEST_ASSERT_FALSE(spiffsBegin());
  TEST_ASSERT_EQUAL_UINT(0, SPIFFS.formats);
}

// A GC erase clears the lookup sector first, then the other sector,
// then writes the count and finally the magic (core 3.1.2).
static void test_interrupted_gc(){
  auto block = ESP.bytes + FS_PHYS_BLOCK;
  memset(block, 0xff, FS_PHYS_BLOCK);
  block[252] = 0x29; // partial magic without a count
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  block[252] = 0xff;
  block[254] = 7; block[255] = 0;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Existing);
  block[252] = 0x29; // cut during magic, after the count
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Existing);
  block[252] = 0x28; // not a partial 0x0429
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  block[252] = 0xff;
  auto tail = block + 4096;
  const uint8_t deleted[] = {1,0,2,0,0x7c}; // deleted data page, object 1, span 2
  memcpy(tail, deleted, sizeof deleted);
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve); // count written before second erase is impossible
  block[254] = block[255] = 0xff;
  tail[4] = 0xfc; // live page
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  tail[4] = 0x7c;
  block[4095] = 0;
  TEST_ASSERT_TRUE(inspectSpiffs() == Region::Preserve);
  block[4095] = 0xff;
  TEST_ASSERT_TRUE(spiffsBegin());
  TEST_ASSERT_FALSE(spiffsUnavailable());
  TEST_ASSERT_EQUAL_UINT(0, SPIFFS.formats);
}

static void test_two_erased_blocks_are_preserved(){
  memset(ESP.bytes, 0xff, 2 * FS_PHYS_BLOCK);
  TEST_ASSERT_FALSE(spiffsBegin());
  TEST_ASSERT_EQUAL_UINT(0, SPIFFS.formats);
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_blank_formats_once);
  RUN_TEST(test_factory_image_requires_checksum_and_erased_tail);
  RUN_TEST(test_preserve_incomplete_evidence);
  RUN_TEST(test_single_erased_block_mounts_without_format);
  RUN_TEST(test_unmarked_block_with_data_is_preserved);
  RUN_TEST(test_interrupted_gc);
  RUN_TEST(test_two_erased_blocks_are_preserved);
  RUN_TEST(test_mount_failure_preserves_calibration);
  RUN_TEST(test_write_read_append);
  RUN_TEST(test_remove_is_name_exact);
  RUN_TEST(test_edit_boot_cleanup);
  RUN_TEST(test_edit_publish);
  RUN_TEST(test_edit_interrupted);
  RUN_TEST(test_edit_settles_every_file);
  RUN_TEST(test_remove_missing_file);
  RUN_TEST(test_remove_folder);
  RUN_TEST(test_whole_file_system_stays);
  RUN_TEST(test_remove_without_memory);
  RUN_TEST(test_directory_listing);
  return UNITY_END();
}