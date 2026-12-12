// spiffs.cpp: the ESP flash filesystem layer behind the Files page's /esp_spiffs/ entries (write, read,
// remove, pseudo-directory listing), on a flat in-memory SPIFFS stand-in (test/shim/FS.h).
#include <unity.h>
#include "Arduino.h"
#include "spiffs.cpp"

void setUp(void){ mountState = 0; SPIFFS.autoFormat = true; SPIFFS.files.clear(); }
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
  TEST_ASSERT_EQUAL_UINT(0, wrote);
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_mount_failure_preserves_calibration);
  RUN_TEST(test_write_read_append);
  RUN_TEST(test_remove_is_name_exact);
  RUN_TEST(test_remove_missing_file);
  RUN_TEST(test_remove_folder);
  RUN_TEST(test_directory_listing);
  return UNITY_END();
}