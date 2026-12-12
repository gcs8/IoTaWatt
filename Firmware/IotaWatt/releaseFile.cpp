// unpackUpdate() and copyUpdate(): release-file checking, unpacking and installing (from updater.cpp; host
// tested in test/test_release).
#ifdef IOTAWATT_HOST_TEST
#include "host_release_deps.h"          // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "releaseVersion.h"
#include "settings.h"
#include "configFile.h"
#include "releaseKey.h"
#ifdef IOTAWATT_LOCAL_RELEASE_KEY
#error "IOTAWATT_LOCAL_RELEASE_KEY is now IOTAWATT_RELEASE_KEY (releaseKey.h)"
#endif

/**************************************************************************************************
 * bool unpackUpdate(String version)
 *
 * Unpack the release file download/<version>.bin into the directory <version>: support files to be
 * installed at the next restart, and iotawatt.bin with its MD5 appended for installUpdate().
 *
 * Release file: "IotaWatt" + 8-byte version, then records ("FILE", uint32 length, 24-byte
 * null-terminated name, data padded to a multiple of 8), then a 64-byte Ed25519 signature of the
 * SHA-256 of everything before it, made with the release key (releaseKey.h).
 *
 * Nothing is written until the whole file has been checked (S5): pass 1 validates the structure
 * (lengths within the file, names that are plain file names) and verifies the signature; only then
 * does pass 2 create the files. Returns true if the release verified and contains iotawatt.bin.
 *************************************************************************************************/

struct releaseRecordHeader {
  char     file[4];
  uint32_t len;
  char     name[24];
};

        // A release may only name plain files: letters, digits, '.', '_' and '-', not starting with
        // '.', null-terminated within the 24 bytes.

static bool releaseNameValid(const char* name){
  size_t len = strnlen(name, 24);
  if(len == 0 || len == 24 || name[0] == '.') return false;
  for(size_t i=0; i<len; i++){
    char c = name[i];
    if( ! (isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
  }
  return true;
}

static uint32_t releasePadded(uint32_t len){ return len + ((8 - len % 8) % 8); }

        // Pass 1: walk the records within bodySize bytes after the 16-byte header, hashing everything.

static bool releaseCheck(File& releaseFile, uint32_t bodySize, const char* version, uint8_t* sha, bool& binaryFound){
  SHA256 sha256;
  sha256.reset();
  uint8_t header[16];
  if(releaseFile.read(header, 16) != 16) return false;
  if(memcmp(header, "IotaWatt", 8) != 0 || memcmp(header + 8, version, 8) != 0){
    log("Updater: release file header invalid.");
    return false;
  }
  sha256.update(header, 16);
  uint32_t remaining = bodySize - 16;
  uint8_t* buff = new uint8_t[512];
  bool ok = true;
  while(ok && remaining){
    releaseRecordHeader rec;
    if(remaining < sizeof(rec) || releaseFile.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)){ ok = false; break; }
    sha256.update((uint8_t*)&rec, sizeof(rec));
    remaining -= sizeof(rec);
    uint32_t padded = releasePadded(rec.len);
    if(memcmp(rec.file, "FILE", 4) != 0 || ! releaseNameValid(rec.name) || rec.len > remaining || padded > remaining){
      log("Updater: Release file format error.");
      ok = false;
      break;
    }
    if(strcasecmp(rec.name, "iotawatt.bin") == 0) binaryFound = true;
    remaining -= padded;
    while(padded){
      int chunk = MIN(padded, 512);
      if(releaseFile.read(buff, chunk) != chunk){ ok = false; break; }
      sha256.update(buff, chunk);
      padded -= chunk;
    }
  }
  delete[] buff;
  if(ok) sha256.finalize(sha, 32);
  return ok;
}

        // Is the trailer a valid authentication of the body hash? Always: an Ed25519 signature with the
        // release key built into this firmware (releaseKey.h: IoTaWatt Reimagined's, or a fork's own).
        // For uploads (unpackLocalUpdate) also, when the admin allows updates not signed with it
        // ("localupdates"): an HMAC-SHA256 of the hash with the device's update key (first 32 bytes;
        // the other 32 are zero). Official IoTaWatt releases are not accepted. See scripts/make_release.py.

bool readUpdateKey(uint8_t* key);

/**************************************************************************************************
 * releaseCleanup(current): after an update is installed (at boot), remove what updates leave on the
 * SD card: release files in download/ (about 1.2 MB each, kept forever before) and an abandoned
 * upload, and version directories (NN_NN_xx) other than the running version's (a failed install
 * left its unpacked files). Nothing else is touched. Returns the number of entries removed.
 *************************************************************************************************/
int releaseCleanup(const char* current){
  String doomed[24];
  int n = 0;
  File dir = SD.open("download");
  if(dir && dir.isDirectory()){
    File f;
    while(n < 24 && (f = dir.openNextFile())){
      String name = f.name();
      bool isDir = f.isDirectory();
      f.close();
      if( ! isDir && (name.endsWith(".bin") || name.equals("upload.tmp"))) doomed[n++] = String("download/") + name;
    }
  }
  if(dir) dir.close();
  dir = SD.open("/");
  if(dir){
    File f;
    while(n < 24 && (f = dir.openNextFile())){
      String name = f.name();
      bool isDir = f.isDirectory();
      f.close();
      if(isDir && releaseVersionValid(name.c_str()) && ! name.equals(current)) doomed[n++] = name;
    }
    dir.close();
  }
  for(int i = 0; i < n; i++){
    log("Updater: removing %s (left by an earlier update)", doomed[i].c_str());
    deleteRecursive(doomed[i]);
  }
  return n;
}

        // Ed25519 public keys of small order (libsodium's list; the sign bit is ignored). The verifier
        // doesn't reject them, and with one of them a signature can be forged for any release (the
        // identity key {1,0,...} accepts R = identity, S = 0). The release key must not be one (S10).

static const uint8_t smallOrderKeys[7][32] PROGMEM = {
  {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
  {0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
  {0x26,0xe8,0x95,0x8f,0xc2,0xb2,0x27,0xb0,0x45,0xc3,0xf4,0x89,0xf2,0xef,0x98,0xf0,0xd5,0xdf,0xac,0x05,0xd3,0xc6,0x33,0x39,0xb1,0x38,0x02,0x88,0x6d,0x53,0xfc,0x05},
  {0xc7,0x17,0x6a,0x70,0x3d,0x4d,0xd8,0x4f,0xba,0x3c,0x0b,0x76,0x0d,0x10,0x67,0x0f,0x2a,0x20,0x53,0xfa,0x2c,0x39,0xcc,0xc6,0x4e,0xc7,0xfd,0x77,0x92,0xac,0x03,0x7a},
  {0xec,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f},
  {0xed,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f},
  {0xee,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f},
};

static bool releaseKeyUsable(const uint8_t* key){
  uint8_t k[32], bad[32];
  memcpy(k, key, 32);
  k[31] &= 0x7f;
  for(int i = 0; i < 7; i++){
    memcpy_P(bad, smallOrderKeys[i], 32);
    if(memcmp(k, bad, 32) == 0) return false;
  }
  return true;
}

static bool releaseKeyVerifies(const uint8_t* key, const uint8_t* trailer, const uint8_t* sha){
  if( ! releaseKeyUsable(key)){
    log("Updater: this build's release key is unusable (small order); no release is accepted with it.");
    return false;
  }
  return Ed25519::verify(trailer, key, sha, 32);
}

static bool releaseAuthentic(const uint8_t* sha, const uint8_t* trailer, bool allowLocal){
  static const uint8_t releaseKey[] PROGMEM = {IOTAWATT_RELEASE_KEY};
  static_assert(sizeof(releaseKey) == 32, "IOTAWATT_RELEASE_KEY must be the 32 bytes of an Ed25519 public key");
  uint8_t key[32];
  memcpy_P(key, releaseKey, 32);
  if(releaseKeyVerifies(key, trailer, sha)) return true;
  if( ! allowLocal || ! localUpdatesAllowed) return false;
  uint8_t hmacKey[32];
  if( ! readUpdateKey(hmacKey)) return false;
  for(int i=32; i<64; i++) if(trailer[i]) return false;
  SHA256 hmac;
  hmac.resetHMAC(hmacKey, 32);
  hmac.update(sha, 32);
  uint8_t mac[32];
  hmac.finalizeHMAC(hmacKey, 32, mac, 32);
  uint8_t diff = 0;
  for(int i=0; i<32; i++) diff |= mac[i] ^ trailer[i];      // constant time
  if(diff) return false;
  log("Updater: release authenticated with the device's update key (updates not signed with the release key allowed).");
  return true;
}

        // The update key: 32 bytes, stored as 64 hex digits in IOTA_UPDATE_KEY_PATH (never served).

bool readUpdateKey(uint8_t* key){
  Settings::recover(F(IOTA_UPDATE_KEY_PATH));
  File f = SD.open(IOTA_UPDATE_KEY_PATH, FILE_READ);
  if( ! f) return false;
  char hex[65] = {0};
  int n = f.read((uint8_t*)hex, 64);
  f.close();
  if(n != 64) return false;
  for(int i=0; i<64; i++) if( ! isxdigit((unsigned char)hex[i])) return false;
  hex2bin(key, hex, 32);
  return true;
}

static bool unpackRelease(String version, bool allowLocal);
bool unpackUpdate(String version){ return unpackRelease(version, false); }
bool unpackLocalUpdate(String version){ return unpackRelease(version, true); }

static bool unpackRelease(String version, bool allowLocal){
  String filePath = "download/" + version + ".bin";
  File releaseFile = SD.open((char*)filePath.c_str(), FILE_READ);
  if(! releaseFile){
    log("Updater: %s not found", filePath.c_str());
    return false;
  }
  const uint32_t signatureSize = 64;
  if( ! releaseVersionValid(version.c_str()) || releaseFile.size() < 16 + signatureSize){
    log("Updater: Update rejected, file too short or bad version.");
    releaseFile.close();
    return false;
  }
  uint32_t bodySize = releaseFile.size() - signatureSize;

        // Pass 1: structure and signature. Nothing is written.

  bool binaryFound = false;
  uint8_t sha[32];
  if( ! releaseCheck(releaseFile, bodySize, version.c_str(), sha, binaryFound)){
    releaseFile.close();
    return false;
  }
  uint8_t signature[64];
  releaseFile.seek(bodySize);
  if(releaseFile.read(signature, signatureSize) != (int)signatureSize){
    log("Updater: Update rejected, no signature.");
    releaseFile.close();
    return false;
  }
  if( ! releaseAuthentic(sha, signature, allowLocal)){
    log("Updater: Signature does not verify.");
    releaseFile.close();
    return false;
  }
  log("Updater: signature verified");

        // Pass 2: create the files (the content verified above).

  deleteRecursive(String(version));
  if( ! SD.mkdir(version.c_str())){
    log("Updater: Cannot create update directory");
    releaseFile.close();
    return false;
  }
  releaseFile.seek(16);
  uint32_t remaining = bodySize - 16;
  uint8_t* buff = new uint8_t[512];
  bool ok = true;
        // Every read and write is checked (S22): a short write (SD card full) must not leave a
        // truncated file staged, which copyUpdate() would install at the next boot.

  while(ok && remaining){
    releaseRecordHeader rec;
    if(releaseFile.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)){ ok = false; break; }
    remaining -= sizeof(rec);
    bool iotawattBin = strcasecmp(rec.name, "iotawatt.bin") == 0;
    MD5Builder md5;
    if(iotawattBin) md5.begin();
    String outPath = version + "/" + rec.name;
    File outFile = SD.open((char*)outPath.c_str(), FILE_WRITE);
    if( ! outFile){
      log("Updater: unable to create file: %s", outPath.c_str());
      ok = false;
      break;
    }
    uint32_t fileSize = rec.len;
    uint32_t padded = releasePadded(rec.len);
    remaining -= padded;
    while(ok && padded){
      int chunk = MIN(padded, 512);
      if(releaseFile.read(buff, chunk) != chunk){ ok = false; break; }
      int data = MIN((uint32_t)chunk, fileSize);
      if(data){
        if(outFile.write(buff, data) != (size_t)data){ ok = false; break; }
        if(iotawattBin) md5.add(buff, data);
        fileSize -= data;
      }
      padded -= chunk;
    }
    if(ok && iotawattBin){
      md5.calculate();
      char md5Char[33];
      md5.getChars(md5Char);
      if(outFile.write((uint8_t*)md5Char, 32) != 32) ok = false;
    }
    outFile.close();
    if( ! ok) log("Updater: cannot write %s (SD card full?), update abandoned.", outPath.c_str());
  }
  delete[] buff;
  releaseFile.close();
  if( ! ok){
    deleteRecursive(String(version));
    return false;
  }
  return binaryFound;
}

/************************************************************************************************************
 * bool copyUpdate(String version)
 * 
 * Copy release files staged in the update directory to the SD root.
 * Delete the files as they are copied and delete the directory when complete.
 *
 * B148: installUpdate() removes the staged iotawatt.bin once the firmware is flashed, so finding it here means
 * the flash didn't finish (a restart cut it off): the release wasn't installed. None of its files are then
 * (the old code copied iotawatt.bin into the SD root as a plain file and logged "Installation complete").
 *
 ***********************************************************************************************************/

bool copyUpdate(String version){
  File updtDir = SD.open((char*)version.c_str());
  if( ! updtDir) return false;
  if( ! updtDir.isDirectory()){
    updtDir.close();
    SD.remove((char*)version.c_str());
    return false;
  }
  File staged;
  bool flashed = true;
  while(flashed && (staged = updtDir.openNextFile())){
    if(strcmp_ci(staged.name(), "iotawatt.bin") == 0) flashed = false;
    staged.close();
  }
  if( ! flashed){
    updtDir.close();
    log("Updater: the %s release's firmware wasn't installed (its flash didn't finish); its files weren't either.", version.c_str());
    deleteRecursive(version);
    return false;
  }
  updtDir.rewindDirectory();
  log("Updater: Installing update files for version %s", version.c_str());
  int buffSize = 512;
  uint8_t* buff = new uint8_t [buffSize];
  File inFile;
  while(inFile = updtDir.openNextFile()){
    String name = inFile.name();
    name.toLowerCase();
    // A missing config can be the gap between renames. Never seed defaults
    // over a user's settings or recovery files during an upgrade.
    if(name.startsWith(F("config")) || name.startsWith(F("tables.txt."))){
      inFile.close();
      continue;
    }
    if(name == F("tables.txt")){
      bool ok = Settings::stage(name, inFile);
      inFile.close();
      File tmp = SD.open(F("tables.txt.tmp"));
      ConfigFile parsed;
      ok = ok && parsed.parse(tmp) && parsed.tables();
      tmp.close();
      if(!ok || !Settings::publish(name)){
        delete[] buff;
        return false;
      }
      continue;
    }
    log("Updater: Installing %s", inFile.name());
    SD.remove(inFile.name());
    File outFile = SD.open(inFile.name(), FILE_WRITE);
    if( ! outFile){                            // B138: a full card made this null, and every write below
      log("Updater: couldn't create %s, update abandoned.", inFile.name());   // then did nothing, silently
      inFile.close();
      delete[] buff;
      return false;
    }
    uint32_t fileSize = inFile.size();
    bool written = true;
    while(fileSize && written){
      int chunk = MIN(fileSize, buffSize);
      if((int)inFile.read(buff, chunk) != chunk || (int)outFile.write(buff, chunk) != chunk){
        written = false;                       // a short read or write (the card is full): not a valid file
        break;
      }
      fileSize -= chunk;
    }
    inFile.close();
    outFile.close();
    if( ! written){
      log("Updater: couldn't write %s (card full?), update abandoned.", inFile.name());
      SD.remove(inFile.name());                // never leave a truncated file where the device expects one
      delete[] buff;
      return false;
    }
  }
  delete[] buff;
  log("Updater: Installation complete.");
  deleteRecursive(version);
  return true;
}
