#pragma once
#include "sdMedia.h"

// FAT rename and remove can leave two names for one chain, or a name
// pointing at free clusters. Never unlink, rename or truncate either slot.
// All names are 8.3 inside the protected system directory.
namespace Settings {
enum Kind { Config, Auth, Trust };
constexpr uint32_t ConfigMagic = 0x31435749;
// Auth record magics, COMMITTED "IWA2" and STAGING. They differ only in
// byte 0 (complemented: 8 bits), so each switch is a single one-byte write
// and even a write torn at byte granularity leaves one class or the other.
constexpr uint32_t AuthCommitted = 0x32415749, AuthStaging = 0x324157b6;

// Auth slot classes. Empty is an unfinished first allocation: a zero-length
// file (FAT leaves one between creating a slot and its first sync) or a
// short one whose header is a prefix of the allocation tag or zeros. Both
// slots are fully allocated before any record is committed and are never
// unlinked, so a committed record next to an empty or missing peer means
// the peer was lost, not yet created. Any other size is Damaged.
// A lookup error leaves existence unknown. A failed read of an open slot
// is evidence of a file even if a later lookup no longer finds it.
enum class State : uint8_t { Missing, Empty, Staging, Valid, Damaged, LookupError, Unreadable };
struct AuthSlot { State state; uint32_t generation; };   // generation only if Valid
enum class Choice : uint8_t { Locked, Fresh, Migrate, A, B };

// The whole credential policy (DESIGN.md "Auth state policy"). Pure, so the
// table test can enumerate every slot x slot x marker x legacy combination.
inline Choice decide(AuthSlot a, AuthSlot b, bool marker, bool legacy){
  for(State s : {a.state, b.state})
    if(s == State::Damaged || s == State::LookupError || s == State::Unreadable) return Choice::Locked;
  bool va = a.state == State::Valid, vb = b.state == State::Valid;
  if(va || vb){
    // The lost peer may have held the newer credential (or replaced an
    // older "disabled" record): never fall back to its twin.
    for(State s : {a.state, b.state}) if(s == State::Missing || s == State::Empty) return Choice::Locked;
    return vb && (!va || b.generation > a.generation) ? Choice::B : Choice::A;
  }
  if(marker) return Choice::Locked;              // a password existed; its record is gone
  return legacy ? Choice::Migrate : Choice::Fresh;
}
constexpr size_t ConfigMax = 16384, AuthMax = 1024;
struct Header { uint32_t magic, generation, length, crc; };
static_assert(sizeof(Header) == 16, "slot format");

inline uint32_t crc32(uint32_t crc, const void* bytes, size_t length){
  auto data = static_cast<const uint8_t*>(bytes);
  while(length--){
    crc ^= *data++;
    for(int i=0; i<8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
  }
  return crc;
}

// SDFS installs a global clock callback. SdFat marks even a same-size
// overwrite directory-dirty if that callback is set (FatFile::write).
// Suppress it only during the synchronous overwrite; restore on every exit.
struct NoTimestamp {
  decltype(FsDateTime::callback) saved = FsDateTime::callback;
  explicit NoTimestamp(bool suppress = true){ if(suppress) FsDateTime::callback = nullptr; }
  ~NoTimestamp(){ FsDateTime::callback = saved; }
};

class Slots {
  SdMedia::Fat out;
  // finish() closes the staging file before publish() reopens it.
  uint32_t owner = SdMedia::generation;
  int target = -1;
  uint32_t written = 0, payloadCRC = ~0u;
  Kind kind;
  bool auth; // Auth and update trust both require strict peer classification.
  uint32_t magic() const {
    return kind == Trust ? 0x31545749 : auth ? AuthCommitted : ConfigMagic;
  }
  uint32_t stagingMagic() const { return magic() ^ 0xff; }
  // Auth: generation, length and payload (the spec'd record). The magic is
  // left out so the STAGING -> COMMITTED switch cannot change the check.
  uint32_t headerCRC(const Header& h) const {
    return auth ? crc32(~0u, &h.generation, 8) : crc32(~0u, &h, offsetof(Header, crc));
  }
  State state[2] = {State::Missing, State::Missing};
  size_t capacity() const { return auth ? AuthMax : ConfigMax; }
  PGM_P nameP(int i) const {
    if(kind == Trust) return i ? PSTR("trust.b") : PSTR("trust.a");
    if(auth) return i ? PSTR("auth.b") : PSTR("auth.a");
    return i ? PSTR("config.b") : PSTR("config.a");
  }
  uint32_t generation[2] = {};
  uint32_t damaged = 0;
  // A single-byte staging tag distinguishes an interrupted write from
  // a committed record that later failed its checksum.
  static constexpr uint8_t Staging = 0xa5;
  bool allocated[2] = {};

  // Complete interrupted initial allocation by extending only. Never
  // advertise a record until the full allocation has been synced.
  bool allocate(int i){
    SdMedia::Fat file;
    if(!open(file, i, O_RDWR | O_CREAT)) return false;
    const size_t end = sizeof(Header) + capacity();
    size_t size = file.fileSize();
    // Auth rewrites an unfinished allocation from byte 0 (it holds no
    // record): extending a zero prefix would leave a zero header.
    if(auth) size = 0;
    bool ok = file.fileSize() <= end && file.seekSet(size);
    // Even a partial first allocation that reaches header size must be
    // distinguishable from a truncated publication after a reset.
    // Auth tags with its whole magic (always from byte 0, above).
    uint8_t zeros[256] = {}, tag[4] = {Staging};
    uint32_t mark = stagingMagic();
    if(auth) memcpy(tag, &mark, sizeof tag);
    if(size < sizeof tag) memcpy(zeros, tag + size, sizeof tag - size);
    while(ok && size < end){
      size_t n = MIN(end - size, sizeof zeros);
      ok = file.write(zeros, n) == n;
      memset(zeros, 0, sizeof tag);
      size += n;
    }
    return file.close() && ok;
  }

  bool open(SdMedia::Fat& file, int i, int flags){
    if(!SdMedia::current(owner)){ ioError = true; return false; }
    SdMedia::Fat root, dir;
    char d[10];
    strcpy_P(d, PSTR("iotawatt"));
    if(!root.open("/", O_RDONLY)){ ioError = true; return false; }
    if(!dir.open(&root, d, O_RDONLY)){
      if(root.getError()) ioError = true;
      else if(auth) state[i] = State::Missing;
      return false;
    }
    // During a private remount writes are fenced. Report a retryable
    // lookup error until the published mount can finish mkdir.
    if(!dir.isDir() && !dir.fileSize() && !dir.firstSector()){
      if(!dir.close() || !SdMedia::ensureLogDir(F("/iotawatt")) || !dir.open(&root, d, O_RDONLY)){
        ioError = true; return false;
      }
    }
    char nm[10];
    strcpy_P(nm, nameP(i));
    if(dir.isDir() && !file.open(&dir, nm, flags)){
      if(dir.getError()) ioError = true;
      else if(auth) state[i] = State::Missing;
      return false;
    }
    if(!dir.isDir() || file.isDir()){
      if(auth) state[i] = State::Damaged;
      ioError = true; return false;
    }
    return true;
  }

  // Auth: never rank a slot by a header that has not passed its check.
  uint32_t classify(int i, String* text){
    SdMedia::Fat file;
    state[i] = State::LookupError;
    if(!open(file, i, O_RDONLY)) return 0;
    state[i] = State::Damaged;
    Header h{};
    size_t size = file.fileSize();
    allocated[i] = size == capacity() + sizeof h;
    if(!size){ state[i] = State::Empty; return 0; }
    if(size > capacity() + sizeof h) return 0;
    size_t n = MIN(size, sizeof h);
    if(file.read((uint8_t*)&h,n) != (int)n){ state[i] = State::Unreadable; ioError = true; return 0; }
    if(!allocated[i]){
      // Allocation writes the tag, then zeros: a short file holding a prefix
      // of that (or only zeros) is unfinished. Anything else was truncated.
      Header tag{stagingMagic(),0,0,0}, zero{};
      if(!memcmp(&h, &tag, n) || !memcmp(&h, &zero, n)) state[i] = State::Empty;
      return 0;
    }
    if(h.magic == stagingMagic()){ state[i] = State::Staging; return 0; }   // a save in progress
    if(h.magic != magic() || !h.generation || !h.length || h.length > capacity()) return 0;
    uint32_t crc = headerCRC(h);
    uint8_t buf[256];
    for(size_t left=h.length; left; ){
      size_t n = MIN(left, sizeof buf);
      if(file.read(buf,n) != (int)n || (text && !text->concat((const char*)buf,n))){
        state[i] = State::Unreadable;
        ioError = true;
        return 0;
      }
      crc = crc32(crc, buf, n);
      left -= n;
    }
    if(~crc != h.crc) return 0;
    state[i] = State::Valid;
    return h.generation;
  }

  uint32_t check(int i, String* text){
    if(auth) return classify(i, text);
    SdMedia::Fat file;
    if(!open(file, i, O_RDONLY)) return 0;
    Header h{};
    size_t size = file.fileSize();
    allocated[i] = size == capacity() + sizeof h;
    size_t n = MIN(size, sizeof h);
    if(n && file.read((uint8_t*)&h,n) != (int)n){ ioError = true; return 0; }
    if((h.magic & 255) == Staging) return 0;
    // Preserve a partial committed prefix as history even without a peer.
    // An empty prefix or an old, fully preallocated blank is not a record.
    if((n < sizeof h || allocated[i]) && !(h.magic | h.generation | h.length | h.crc)) return 0;
    hasRecord = true;
    if(!allocated[i] || h.magic != magic() || !h.generation || !h.length || h.length > capacity()){
      damaged = UINT32_MAX;
      return 0;
    }
    uint32_t crc = headerCRC(h);
    uint8_t buf[256];
    for(size_t left=h.length; left; ){
      size_t n = MIN(left, sizeof buf);
      if(file.read(buf,n) != (int)n || (text && !text->concat((const char*)buf,n))){
        ioError = true;
        return 0;
      }
      crc = crc32(crc, buf, n);
      left -= n;
    }
    if(~crc == h.crc) return h.generation;
    if(h.generation > damaged) damaged = h.generation;
    return 0;
  }

public:
  bool ioError = false, hasRecord = false;
  explicit Slots(Kind kind) : kind(kind), auth(kind != Config){
    for(int i=0; i<2; ++i) generation[i] = check(i, nullptr);
    // Both files are allocated before publishing. A missing or truncated
    // peer might have held a newer record, not an interrupted setup.
    if(hasRecord && (!allocated[0] || !allocated[1])) damaged = UINT32_MAX;
  }
  AuthSlot slot(int i) const { return {state[i], generation[i]}; }
  bool lostNewest() const {
    return damaged && damaged >= generation[0] && damaged >= generation[1];
  }
  int newest() const {
    if(!generation[0] && !generation[1]) return -1;
    return generation[1] > generation[0] ? 1 : 0;
  }
  bool read(int i, String& text){
    text = String();
    return i >= 0 && i <= 1 && generation[i] && check(i, &text) == generation[i];
  }
  int staging() const { return target; }
  size_t length() const { return written; }
  bool begin(int keep = -1){
    if(!SdMedia::canWrite() || !SdMedia::current(owner) || ioError || target >= 0) return false;
    // Never overwrite credential evidence the policy locks on.
    if(auth && decide(slot(0), slot(1), false, false) == Choice::Locked) return false;
    if(!allocated[0] || !allocated[1]){
      if(!SdMedia::ensureLogDir(F("/iotawatt"))) return false;
      for(int i=0; i<2; ++i) if(!allocated[i] && !allocate(i)) return false;
    }
    int current = newest();
    uint32_t next = current < 0 ? 1 : generation[current] + 1;
    if(!next) return false; // never wrap into an older generation
    // Config can reject the newest CRC-valid record on JSON validation.
    // In that case keep the older usable record, not the rejected one.
    if(keep >= 0 && (keep > 1 || !generation[keep])) return false;
    target = (keep < 0 ? current : keep) == 0 ? 1 : 0;
    if(!open(out, target, O_RDWR) || out.fileSize() != capacity()+sizeof(Header) ||
       !out.seekSet(out.fileSize()) || !out.seekSet(0)) return false;
    NoTimestamp guard;
    Header empty{Staging,0,0,0};
    if(auth){
      // STAGING header (sync), payload (sync), COMMITTED header (sync).
      // Byte 0 first: from then on the slot is STAGING, whatever follows.
      empty.magic = stagingMagic();
      const uint8_t* bytes = (const uint8_t*)&empty;
      return out.write(bytes, 1) == 1 && out.write(bytes+1, sizeof empty-1) == sizeof empty-1 && out.sync();
    }
    return out.write((const uint8_t*)&empty, sizeof empty) == sizeof empty;
  }
  bool append(const uint8_t* data, size_t n){
    NoTimestamp guard;
    if(n > capacity()-written || out.write(data,n) != n) return false;
    written += n;
    payloadCRC = crc32(payloadCRC, data, n);
    return true;
  }
  bool finish(){
    bool ok = out.sync();
    return out.close() && ok && written;
  }
  void abandon(){ if(out) out.close(); }

  bool publish(uint32_t floor = 0){
    int current = newest();
    // Reserve generation 1 for the seed copy, so damage to that copy
    // cannot be mistaken for loss of the most recent password.
    uint32_t previous = current < 0 ? 1u : generation[current];
    if(floor > previous) previous = floor; // auth: the mirror may be newer than a restored card
    if(previous == UINT32_MAX || !commit(previous + 1)) return false;
    // The first copy is already durable. Failure to seed its twin must
    // not report the whole operation as failed and undo a password in RAM.
    if(current < 0 && !seedTwin()) log("Settings: only one initial copy saved.");
    return true;
  }
  bool save(const String& text, int keep = -1){
    if(!text.length() || text.length() > capacity() || !begin(keep)) return false;
    if(!append((const uint8_t*)text.c_str(), text.length())){ abandon(); return false; }
    return finish() && publish();
  }
private:
  // No commit until the staged file has passed the caller's validation.
  // Recheck the received bytes, not just the checksum of the SD readback.
  bool commit(uint32_t next){
    if(!written || target < 0 || out || !open(out, target, O_RDWR)) return false;
    Header h{magic(), next, written, 0};
    uint32_t crc = headerCRC(h), received = ~0u;
    if(out.fileSize() != capacity()+sizeof h || !out.seekSet(sizeof h)) return false;
    uint8_t buf[256];
    for(size_t left=written; left; ){
      size_t n = MIN(left, sizeof buf);
      if(out.read(buf,n) != (int)n) return false;
      crc = crc32(crc, buf, n);
      received = crc32(received, buf, n);
      left -= n;
    }
    if(received != payloadCRC) return false;
    h.crc = ~crc;
    const uint8_t* bytes = (const uint8_t*)&h;
    NoTimestamp guard;
    bool ok = out.seekSet(1) && out.write(bytes+1, sizeof h-1) == sizeof h-1 &&
              out.seekSet(0) && out.write(bytes,1) == 1 && out.sync();
    if(!out.close() || !ok || check(target, nullptr) != h.generation) return false;
    generation[target] = h.generation;
    return true;
  }
  bool seedTwin(){
    SdMedia::Fat first;
    if(!open(first,target,O_RDONLY) || !first.seekSet(sizeof(Header))) return false;
    Slots twin(kind);
    if(twin.newest() != target || !twin.begin(target)) return false;
    uint8_t buf[256];
    for(size_t left=written; left; ){
      size_t n = MIN(left, sizeof buf);
      if(first.read(buf,n) != (int)n || !twin.append(buf,n)){ twin.abandon(); return false; }
      left -= n;
    }
    if(!twin.finish() || twin.payloadCRC != payloadCRC || !twin.commit(1)) return false;
    generation[twin.target] = 1;
    return true;
  }
};
}
