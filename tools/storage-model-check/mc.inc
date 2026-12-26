// Randomized model check of the three IoTaWatt logs over the real SdFat.
//
// Built and run by mcheck.py. README.md states the contract behind every class.
//   mc SEED [COUNT]          run seeds, print one FAIL line per class and seed
//   MASK=hex mc -r SEED      replay one seed with the firmware's log (VV=1 every write)
//   mc -s SEED CLASS         shrink to a minimal event list
//   MC_SHAPE/MC_ONLY/MC_FAMILY  force a file shape / keep only some event kinds / one family
// Random draws rely on g++'s order of evaluation: the same seeds with another compiler are other runs.
//
// The reference model is outside the firmware process: every boot is a fork, the
// card is a file, and the model lives in shared memory. It learns rows from
// IotaLog::write()'s acknowledgements and watches every physical sector write.
#include <sys/mman.h>
#include <sys/wait.h>
#include <algorithm>
#include <set>
extern "C" { __attribute__((weak)) void __gcov_dump(void); }
extern "C" const char* __asan_default_options(){ return "detect_leaks=0:exitcode=55"; }
namespace MC {
using namespace Image;
struct Peek : IotaLog {
  static uint32_t cap(IotaLog& l){ return l.*(&Peek::_capacity); }
  static uint32_t phys(IotaLog& l){ return l.*(&Peek::_physicalSize); }
#ifdef MC_GAP                      // designs that leave serial gaps
  static uint32_t gap(IotaLog& l){ return l.*(&Peek::_gap); }
#else
  static uint32_t gap(IotaLog&){ return 0; }
#endif
};
enum Kind : uint8_t { Bad, ReadOnce, WriteOnce, LostAck, Cut, Reset, Pull, Swap, ReadOnly, Clock, NoMem, Slow, Junk, DirRead, Kinds };
static const char* kindName[] = {"bad","readonce","refuseonce","lostack","cut","reset","pull","swap","readonly","clock","nomem","8MHz","junk","dirread"};
enum Where : uint8_t { Ahead, Newest, Oldest, Slot0, Eof, Cluster, Random, Wheres };
static const char* whereName[] = {"ahead","newest","oldest","slot0","eof","cluster","random"};
enum OnWrite : uint8_t { Heals, Lands, Drops, Refuses };
static const char* onWriteName[] = {"heals","lands-unreadable","dropped","refused"};
struct Ev { uint8_t kind, log, where, onWrite; int32_t a, n; uint32_t t, dur; };
struct Fault { uint32_t from, count; uint8_t disk, onWrite, log, epoch, lost; int32_t left; uint64_t since, until; uint64_t healedAt[256]; };
struct Row { uint64_t hash; int32_t serial; uint32_t key; uint8_t used, log, disk, epoch, landed, dropped; double total; uint32_t ackAt, sector; };
struct Viol { char cls[24], text[220]; };
static constexpr uint32_t tableSize = 1u << 16;
static constexpr uint32_t year = 365*17280, padding = 32;
struct Shared {
  uint32_t rtc[128];
  uint64_t elapsed;               // simulated ms before this boot
  double powered;                 // seconds metered, all boots
  int32_t clockOff;
  int boots, restarts, remounts, next, nEv, phase;
  uint64_t phaseAt;
  bool power, over;
  Ev ev[24];
  Fault f[24]; int nf;
  int32_t skipReads, failReads, skipWrites, refuse, skipLost, lose; bool loseSync;
  int32_t cutSkip; uint8_t cutMode; uint32_t cutOff;
  Row row[tableSize]; uint32_t rows;
  uint8_t epoch[2][3];
  struct Last { int32_t serial; uint32_t key; uint64_t hash; } last[2][3];
  struct New { int32_t serial; uint32_t key; double total; uint32_t sector; bool acked; } durable[2], sure[2];   // the newest minute that ever landed; the same, acknowledged
  double base, baseUp, baseTotal; // expected total minus uptime; uptime and newest total when it was set
  double loss, maxLoss; double lastTotal;
  uint32_t excuse[256]; int excuses; uint64_t durableAt; double unsaved; uint64_t dwell, liveAt, hisAt, wholeAt;
  uint64_t healthyAt; double resume;
  uint32_t fileAt[2][3], wasAt[2][3]; // first cluster of each log; the same of the file set aside last
  struct { int n, epoch; double cur, net; } cutNet[2];   // Current was set aside n times: its and the integration's newest totals on the card then
  int32_t skipMeta, failMeta;
  int asides[3]; bool junked, reasoned[2]; int unreadableNotes;
  uint32_t longest;
  Viol v[24]; int nv;
  uint32_t cnt[Kinds], writes, reads, badReads, healed, served;
  uint32_t hugeAt, hugeSec, hugeRows; uint64_t hugeWritten[(year+padding)/2/64+1];
  uint32_t turn; int32_t hidden; double worst; bool tableFull; struct { uint64_t from, to; } off[64]; int nOff; uint32_t onCards; uint32_t faultLogs;
  uint64_t onCard[tableSize*2];     // hashes of rows that physically landed
  uint32_t onSector[tableSize*2];   // and where
};
static Shared* sh; static Disk* disks[2];
enum : uint64_t { KeepReader = 1ull<<63, KeepNet = 1ull<<62, KeepCost = 1ull<<61, KeepSlow = 1ull<<60, KeepSize = 1ull<<59, KeepPersist = 1ull<<58 };
static bool halfMade(bool net);
static double maxLossAllowed = 75, intLoss = 75, maxStop = 3660, deadLog = 75, deadOther = 120, waitShort = 600, waitLong = 2100; static int shortRows = 64;
static int verbose; static uint64_t mask = ~0ull; static uint32_t seedNo;

static uint64_t rng;
static uint32_t rnd(uint32_t n){ rng += 0x9E3779B97F4A7C15ull; uint64_t z = rng; z = (z^(z>>30))*0xBF58476D1CE4E5B9ull; z = (z^(z>>27))*0x94D049BB133111EBull; z ^= z>>31; return n ? uint32_t(z>>16) % n : 0; }
static bool oneIn(uint32_t n){ return rnd(n) == 0; }

struct Cfg {                      // drawn from the seed before the events
  uint8_t cur, his, intl;         // shapes: 0 none 1 linear 2 ring 3 stock padded ring 4 full stock year
                                  // 5 a stock year about to wrap for the first time 6 the same with one hour
  uint32_t hisCap, netCap;        // 0: linear, else a ring
  uint32_t curRows, curCap, turn, hisRows, hisPad, hisLag; uint32_t readCost; bool slow, persist; uint32_t netRows, netPad, netLag; bool reader; const char* family;
} cfg;

static uint64_t hash(const void* p, size_t n){ auto b = (const uint8_t*)p; uint64_t h = 1469598103934665603ull; for(size_t i=0;i<n;++i) h = (h^b[i])*1099511628211ull; return h ? h : 1; }
static uint64_t simNow(){ return sh->elapsed + hostMillis; }
static uint32_t secs(){ return uint32_t(simNow()/1000); }
static int curDisk(int fd){ return fd == disks[1]->fd; }
static void violation(const char* cls, const char* fmt, ...){
  char b[220]; va_list a; va_start(a,fmt); vsnprintf(b,sizeof b,fmt,a); va_end(a);
  if(verbose) printf("  !! %7.1fs %s: %s\n",simNow()/1000.0,cls,b);
  for(int i=0;i<sh->nv;++i) if(!strcmp(sh->v[i].cls,cls)) return;
  if(sh->nv < 24){ snprintf(sh->v[sh->nv].cls,24,"%s",cls); snprintf(sh->v[sh->nv].text,220,"%.0fs %s",simNow()/1000.0,b); ++sh->nv; }
}
static uint32_t cardSector;         // of the last hit
static bool onCard(uint64_t h, int disk, bool add, uint32_t sector = 0){
  if(sh->tableFull) return true;
  h ^= disk; if(!h) h = 1;
  for(uint32_t i = h % (tableSize*2); ; i = (i+1) % (tableSize*2)){ uint64_t& x = sh->onCard[i]; if(x == h){ if(sector) sh->onSector[i] = sector; cardSector = sh->onSector[i]; return true; } if(!x){ if(add){ x = h; cardSector = sh->onSector[i] = sector; if(++sh->onCards > tableSize*3/2) sh->tableFull = true; } return add; } }
}
static Row* find(uint64_t h, int disk, bool add){
  for(uint32_t i = h % tableSize; ; i = (i+1) % tableSize){
    Row& r = sh->row[i];
    if(!r.used) return add ? &r : nullptr;
    if(r.hash == h && r.disk == disk) return &r;
  }
}
static Row* addRow(const void* bytes, size_t size, int log, int disk, bool landed, uint32_t sector = 0){
  IotaLogRecord m; memcpy((void*)&m,bytes,size);
  const uint64_t h = hash(bytes,size);
  Row* r = find(h,disk,true);
  if(!r->used){ if(sh->rows > tableSize*3/4){ sh->tableFull = true; return nullptr; } ++sh->rows; }
  cardSector = 0; landed |= onCard(h,disk,landed,sector); if(!sector) sector = cardSector;
  *r = {h,m.serial,m.UNIXtime,1,uint8_t(log),uint8_t(disk),sh->epoch[disk][log],uint8_t(landed || (r->used && r->landed)),0,m.accum1[0],secs(),sector};
  return r;
}
static bool validHead(const uint8_t* b){ IotaLogRecord m; memcpy((void*)&m,b,16); return m.UNIXtime && m.UNIXtime % 5 == 0 && m.serial >= 0 && std::isfinite(m.logHours) && m.logHours >= 0; }

// ---- made-up rows: 1 Wh a second, all fields consistent ----
static IotaLogRecord rowAt(uint32_t key, int32_t serial, double base){
  IotaLogRecord m; m.UNIXtime = key; m.serial = serial;
  const double t = double(key) - double(epoch);
  m.logHours = 20000 + t/3600; m.accum1[0] = base + t; m.accum2[0] = base + t;
  return m;
}
static constexpr double total0 = 50e6;
static bool hugeRow(uint32_t slot, IotaLogRecord& m){
  if(slot >= sh->hugeRows){ m = IotaLogRecord(); return true; }
  const uint32_t serial = slot < sh->turn ? year + slot : slot, age = sh->hugeRows + sh->turn - 1 - serial;
  m = rowAt(epoch - 5 - 5*age,serial,total0);
  return true;
}
static bool hugeSector(uint32_t s, uint8_t* dst){
  if(!sh->hugeAt || s - sh->hugeAt >= sh->hugeSec) return false;
  const uint32_t k = s - sh->hugeAt;
  if(sh->hugeWritten[k/64] >> (k%64) & 1) return false;
  IotaLogRecord m;
  for(int i=0;i<2;++i){ hugeRow(k*2+i,m); memcpy(dst + 256*i,&m,256); }
  return true;
}
static void rawSector(int fd, uint32_t s, uint8_t* dst){
  if(fd == disks[0]->fd && hugeSector(s,dst)) return;
  if(pread(fd,dst,512,off_t(s)*512) != 512) memset(dst,0,512);
}

// ---- raw FAT reader: never goes through the firmware's one-sector cache ----
struct RawFat {
  int fd; static constexpr uint32_t data = 32 + 2*513;
  uint32_t next(uint32_t c){ uint32_t v = 0; if(pread(fd,&v,4,off_t(32)*512 + c*4) != 4) return 0; return v & 0x0FFFFFFF; }
  std::vector<uint32_t> chain(uint32_t c){ std::vector<uint32_t> r; while(c >= 2 && c < 0x0FFFFFF0 && r.size() < 70000){ r.push_back(c); c = next(c); } return r; }
  static uint32_t sector(uint32_t c){ return data + (c-2)*64; }
  struct Entry { uint32_t cluster = 0, size = 0; bool ok = false, dir = false; };
  Entry look(uint32_t dir, const char* name){
    for(uint32_t c : chain(dir)){
      uint8_t b[32768]; if(pread(fd,b,sizeof b,off_t(sector(c))*512) != sizeof b) break;
      for(int i=0;i<1024;++i){ uint8_t* e = b + 32*i; if(!e[0]) return {}; if(e[0] == 0xE5 || e[11] == 15) continue;
        if(!memcmp(e,name,11)){ Entry r; r.ok = true; r.dir = e[11] & 16; r.cluster = (e[20]|e[21]<<8)<<16 | e[26] | e[27]<<8; memcpy(&r.size,e+28,4); return r; } }
    }
    return {};
  }
  Entry log(int id){
    Entry d = look(2,"IOTAWATT   "); if(!d.ok) return {};
    if(id < 2) return look(d.cluster,id ? "HISTLOG LOG" : "IOTALOG LOG");
    for(const char* n : {"INTEGR~1   ","INTEGRATION"}){ Entry i = look(d.cluster,n); if(i.ok) return look(i.cluster,"NET     LOG"); }
    // any subdirectory holding NET.LOG
    for(uint32_t c : chain(d.cluster)){ uint8_t b[32768]; if(pread(fd,b,sizeof b,off_t(sector(c))*512) != sizeof b) break;
      for(int i=0;i<1024;++i){ uint8_t* e = b + 32*i; if(!e[0]) return {}; if(e[0] == 0xE5 || e[11] == 15 || !(e[11] & 16) || e[0]=='.') continue;
        Entry r = look((e[20]|e[21]<<8)<<16 | e[26] | e[27]<<8,"NET     LOG"); if(r.ok) return r; } }
    return {};
  }
  // mkdir interrupted: the name exists, but not as a usable directory. exists() then
  // stops every later mkdir. Both branches had this before #173; it is only a note.
  bool halfMade(bool net){
    Entry d = look(2,"IOTAWATT   "); if(!d.ok) return false;
    if(!d.dir || !d.cluster) return true;
    if(!net) return false;
    Entry i = look(d.cluster,"INTEGR~1   "); return i.ok && (!i.dir || !i.cluster);
  }
  std::vector<uint32_t> sectors(int id, uint32_t* size = nullptr){
    Entry e = log(id); std::vector<uint32_t> r; if(size) *size = e.size;
    if(!e.ok || !e.cluster) return r;
    const uint32_t n = (e.size + 511)/512;
    for(uint32_t c : chain(e.cluster)) for(int i=0;i<64 && r.size() < n;++i) r.push_back(sector(c)+i);
    return r;
  }
};

static int curDisk(int fd); static bool halfMade(bool net){ return RawFat{hostCard ? static_cast<Reader*>(hostCard)->fat.image : -1}.halfMade(net); }
static const char* logName[] = {"Current","History","Net"};
static integrator* net;
static IotaLog* logOf(int id){ return id == 0 ? &Current_log : id == 1 ? &History_log : net && integrations->first() && integrations->first()->getParm() == net ? net->get_log() : nullptr; }
static uint32_t rowSize(int id){ return id == 2 ? 32 : 256; }

// ---- the card ----
struct McReader : Reader {
  bool noMem = false;
  // As on the device (sdMedia.h): the probe drops the one cached sector, written or not.
  bool probeRead() override { fat.discardCache(); return Reader::probeRead(); }
};
static McReader* rd;
static void excuse(){ if(!sh->excuses || sh->excuse[(sh->excuses-1)%256] != secs()) sh->excuse[sh->excuses++ % 256] = secs(); }
static Fault* faultAt(uint32_t s, int disk){
  const uint64_t t = simNow();
  for(int i=sh->nf-1;i>=0;--i){ Fault& f = sh->f[i];
    if(f.disk != disk || s - f.from >= f.count || t >= f.until || !f.left) continue;
    const uint32_t k = s - f.from; if(k < 256 && f.healedAt[k]) continue;
    return &f; }
  return nullptr;
}
static void unsaved(){ sh->unsaved += (simNow() - std::max(sh->durableAt,sh->elapsed))/1000.0; }   // metered, and the firmware restarts without storing it
[[noreturn]] static void leave(int code);
// Waiting for the card feeds the ESP8266's watchdog: every byte goes through SdSpiArduinoDriver
// (core 3.1.2, SdSpiESP.cpp), and that calls optimistic_yield(100 ms).
static void spend(uint32_t ms){ for(;ms;){ const uint32_t part = std::min(ms,100u); advance(part); ::yield(); ms -= part; } }
static int mcRead(uint32_t s, uint8_t* dst){
  ++sh->reads;
  const int fd = rd->fat.image;
  if(sh->failMeta > 0 && rd->fat.meta && (rd->fat.meta == 1 || s < RawFat::data)){
    if(sh->skipMeta > 0) --sh->skipMeta;
    else { --sh->failMeta; ++sh->badReads; spend(cfg.readCost); if(verbose) printf("     %8.1fs %s read %u failed once\n",simNow()/1000.0,s < RawFat::data ? "FAT" : "directory",s); return -1; } }
  if(sh->failReads > 0){ if(sh->skipReads > 0) --sh->skipReads; else { --sh->failReads; ++sh->badReads; spend(cfg.readCost); return -1; } }
  if(Fault* f = faultAt(s,curDisk(fd))){
    if(f->left > 0) --f->left;
    ++sh->badReads; spend(cfg.readCost);
    if(verbose > 1) printf("     %8.1fs read %u failed\n",simNow()/1000.0,s);
    return -1;
  }
  if(!curDisk(fd) && hugeSector(s,dst)) return 1;
  return 0;
}
static void cutAsides();
[[noreturn]] static void leave(int code){
  cutAsides();
  sh->elapsed += hostMillis;
  memcpy(sh->rtc,RTC_USER_MEM,sizeof sh->rtc);
  sh->remounts += SdMedia::remounts;
  fflush(stdout); if(__gcov_dump) __gcov_dump();
  _exit(code);
}
// ---- how long could nobody read a sector? ----
// The longest unbroken time, up to `end`, in which the card refused to read it.
static double darkFor(uint32_t s, int disk, uint64_t end = ~0ull){
  if(!s) return 0;
  end = std::min(end,simNow()); std::pair<uint64_t,uint64_t> v[24]; int n = 0;
  for(int i=0;i<sh->nf;++i){ const Fault& f = sh->f[i]; const uint32_t k = s - f.from; if(f.disk != disk || k >= f.count) continue;
    uint64_t to = std::min(f.until,end); if(k < 256 && f.healedAt[k]) to = std::min(to,f.healedAt[k] - 1);
    if(to > f.since) v[n++] = {f.since,to}; }
  std::sort(v,v+n); uint64_t best = 0, from = 0, to = 0;
  for(int i=0;i<n;++i){ if(v[i].first > to) from = v[i].first; to = std::max(to,v[i].second); best = std::max(best,to - from); }
  return best/1000.0;
}
// The documented, allowed loss: a row that nobody could read for 35 minutes, or for
// 10 minutes when the unreadable tail is short (at most shortRows rows). Returns 35, 10 or 0.
static int gaveUp(int id, int disk, int32_t serial, uint32_t sector){
  const double dark = darkFor(sector,disk);
  if(dark >= waitLong - 10) return 35;
  if(dark < waitShort - 10) return 0;
  int n = 0; std::set<uint32_t> seen;
  for(auto& r : sh->row) if(r.used && r.log == id && r.disk == disk && r.sector && abs(r.serial - serial) < 600 && darkFor(r.sector,disk) >= waitShort - 10){ ++n; seen.insert(r.sector); }
  if(!id && !disk && sh->hugeAt) for(int i=0;i<sh->nf;++i) for(uint32_t k=0;k<sh->f[i].count;++k){ const uint32_t q = sh->f[i].from + k;
    if(q - sh->hugeAt >= sh->hugeSec || seen.count(q) || darkFor(q,disk) < waitShort - 10) continue;
    IotaLogRecord m; hugeRow((q - sh->hugeAt)*2,m); if(m.UNIXtime && abs(m.serial - serial) < 600){ n += 2; seen.insert(q); } }
  return n <= shortRows ? 10 : 0;
}
static bool gaveUpNote(int id, int disk, int32_t serial, uint32_t sector, const char* what){
  const int w = gaveUp(id,disk,serial,sector); if(!w) return false;
  violation(w == 35 ? "gave_up_35min" : "gave_up_10min","%s serial %d %s; nobody could read it for %.0fs",logName[id],serial,what,darkFor(sector,disk)); return true;
}
static bool excused(double from, double to){ if(sh->excuses > 256) return true; for(int i=0;i<sh->excuses;++i) if(sh->excuse[i] >= from && sh->excuse[i] <= to) return true; return false; }
static bool ackedIn(int id, const IotaLogRecord& m){ for(auto& r : sh->row) if(r.used && r.log == id && r.serial == m.serial && r.key == m.UNIXtime) return true; return false; }
// What does this write do to rows the card already holds?
static void inspect(uint32_t s, const uint8_t* src, int disk){
  uint8_t old[512]; rawSector(rd->fat.image,s,old);
  const bool faulty = faultAt(s,disk);
  for(int size : {256,32}) for(int o=0;o<512;o+=size){
    if(!memcmp(old+o,src+o,size)) continue;
    if(!validHead(old+o)) continue;
    IotaLogRecord was, now; memcpy((void*)&was,old+o,size); memcpy((void*)&now,src+o,size);
    int id = -1;
    if(Row* r = find(hash(old+o,size),disk,false)) id = r->log;
    else if(size == 256 && !disk && sh->hugeAt && s - sh->hugeAt < sh->hugeSec){ IotaLogRecord m; hugeRow((s - sh->hugeAt)*2 + o/256,m); if(!memcmp(&m,old+o,256)) id = 0; }
    if(id < 0) continue;
    if((id == 2) != (size == 32)) continue;
    // The same minute can have the same bytes in both logs: any owner that may drop it will do.
    bool fine = false; int owner = -1;
    auto may = [&](int id){
      IotaLog* l = logOf(id); const uint32_t cap = l ? Peek::cap(*l) : 0;
      uint32_t c = cap; if(!c && l && l->lastSerial() >= 0 && id == 0 && l->fileSize() >= (cfg.cur == 6 ? 720 : year)*256u) c = l->lastSerial()+1;   // first wrap: only a full file
      // Serial about to be written: from the sector itself, else the log's next.
      int64_t w = -1; for(int q=0;q<512;q+=size){ IotaLogRecord n; memcpy((void*)&n,src+q,16); if(validHead(src+q)) w = std::max<int64_t>(w,n.serial); }
      if(w < 0 && l) w = int64_t(l->lastSerial())+1+Peek::gap(*l);
      const bool lap = c && int64_t(was.serial) + c <= w + 512/size - 1 && int64_t(was.serial) + c > w - 64;
      const bool lapOld = c && int64_t(was.serial) + c <= w;
      // Given-up sectors are cleared before the first new row: the oldest rows among them up to 64 rows early.
      const bool zeros = std::all_of(src,src+512,[](uint8_t b){ return !b; });
      const bool early = zeros && faulty && c && int64_t(was.serial) + c <= w + 64;
      return lap || lapOld || early;
    };
    if(may(id)) continue;
    { RawFat fat{rd->fat.image}; for(int k=0;k<3 && owner<0;++k){ if(!k && !disk && sh->hugeAt && s - sh->hugeAt < sh->hugeSec){ owner = 0; break; } auto v = fat.sectors(k); if(std::binary_search(v.begin(),v.end(),s) || std::find(v.begin(),v.end(),s) != v.end()) owner = k; } }
    if(owner >= 0 && owner != id && (owner == 2 || id == 2 || may(owner) || !ackedIn(owner,was))) fine = true;
    if(fine) continue;
    if(gaveUpNote(id,disk,was.serial,s,"written over")) continue;
    if(validHead(src+o) && now.UNIXtime == was.UNIXtime && now.serial == was.serial){
      const double d = now.accum1[0] - was.accum1[0];
      violation(faulty ? "REWRITE_FAULTY" : "REWRITE","%s serial %d key -%lds same minute rewritten, total %+.0f",logName[id],was.serial,long(epoch+sh->elapsed/1000)-long(was.UNIXtime),d);
      continue;
    }
    violation(faulty ? "OVERWRITE_FAULTY" : "OVERWRITE","%s serial %d key %u%+ld (newest %d key %+ld) replaced by serial %d key %+ld in %s sector %u",logName[id],was.serial,epoch,long(was.UNIXtime)-long(epoch),
      sh->last[disk][id].serial,long(sh->last[disk][id].key)-long(epoch),validHead(src+o)?now.serial:-1,validHead(src+o)?long(now.UNIXtime)-long(epoch):0,faulty?"unreadable":"good",s);
  }
}
static IotaLogRecord pending;     // the Current row being written
static void landed(uint32_t s, const uint8_t* src, int disk){
  for(int o=0;o<512;o+=256) if(validHead(src+o)){
    IotaLogRecord m; memcpy((void*)&m,src+o,256);
    const uint64_t h = hash(src+o,256); const bool before = onCard(h,disk,false); onCard(h,disk,true,s);
    Row* r = find(h,disk,false); if(r){ r->landed = 1; r->sector = s; }
    const bool pend = pending.UNIXtime == m.UNIXtime && pending.accum1[0] == m.accum1[0] && pending.logHours == m.logHours;
    if(r ? r->log == 0 : pend) sh->durableAt = simNow();
    if(!before && (r ? r->log == 0 : pend) && m.UNIXtime > sh->durable[disk].key) { sh->durable[disk] = {m.serial,m.UNIXtime,m.accum1[0],s,r != nullptr}; if(r) sh->sure[disk] = sh->durable[disk]; }
  }
  for(int o=0;o<512;o+=32) if(validHead(src+o)){ const uint64_t h = hash(src+o,32); onCard(h,disk,true,s); if(Row* r = find(h,disk,false)){ r->landed = 1; r->sector = s; } }
}
static int mcWrite(uint32_t s, const uint8_t* src){
  const int fd = rd->fat.image, disk = curDisk(fd);
  ++sh->writes;
  if(rd->absent) violation("WRITE_ABSENT","sector %u written without a card",s);
  if(SdMedia::phase == SdMedia::Ready && SdMedia::identity != uint32_t(fd)) violation("WRITE_SWAPPED","sector %u written to a card not yet identified",s);
  if(rd->fat.readOnly){ excuse(); return -1; }
  if(sh->refuse > 0){ if(sh->skipWrites > 0) --sh->skipWrites; else { --sh->refuse; excuse(); if(verbose) printf("     %8.1fs write %u refused once\n",simNow()/1000.0,s); return -1; } }
  Fault* f = faultAt(s,disk);
  if(verbose > 1){ IotaLogRecord a,b; memcpy((void*)&a,src,16); memcpy((void*)&b,src+256,16); printf("     %8.1fs write %u [%d %+ld | %d %+ld]%s\n",simNow()/1000.0,s,a.serial,long(a.UNIXtime)-long(epoch),b.serial,long(b.UNIXtime)-long(epoch),f?" faulty":""); }
  if(f && f->onWrite == Refuses){ excuse(); return -1; }
  if(sh->cutSkip >= 0 && sh->cutSkip-- == 0 && sh->cutMode == 0){ sh->power = true; leave(0); }
  const bool cutAfter = sh->cutMode && sh->cutSkip == -1; 
  if(f && f->onWrite == Drops){
    f->lost = 1;
    for(int size : {256,32}) for(int o=0;o<512;o+=size) if(validHead(src+o)) if(Row* r = find(hash(src+o,size),disk,false)) r->dropped = 1;
    excuse();                     // rows acknowledged into this sector next are gone too
  } else {
    inspect(s,src,disk);
    landed(s,src,disk);
    if(!disk && sh->hugeAt && s - sh->hugeAt < sh->hugeSec){
      const uint32_t k = s - sh->hugeAt; sh->hugeWritten[k/64] |= 1ull << (k%64);
    }
    if(pwrite(fd,src,512,off_t(s)*512) != 512) _exit(4);
    if(f && f->onWrite == Heals){ const uint32_t k = s - f->from; if(k < 256) f->healedAt[k] = simNow() + 1; ++sh->healed; }
  }
  if(cutAfter){ sh->cutMode = 0; sh->power = true; leave(0); }
  if(sh->lose > 0){ if(sh->skipLost > 0) --sh->skipLost; else { --sh->lose; excuse(); if(verbose) printf("     %8.1fs write %u landed, reply lost\n",simNow()/1000.0,s); return -1; } }
  return 1;
}

// ---- acknowledgements ----
static void baseline(){           // what the totals must go on from
  const int disk = curDisk(rd->fat.image); auto& d = sh->durable[disk];
  // A row that landed while the file grew counts only if it was acknowledged or the file reached it.
  if(d.sector && !d.acked && !(!disk && sh->hugeAt && d.sector - sh->hugeAt < sh->hugeSec)){ const auto v = RawFat{rd->fat.image}.sectors(0); if(std::find(v.begin(),v.end(),d.sector) == v.end()) d = sh->sure[disk]; }
  sh->baseUp = sh->powered + hostMillis/1000.0; sh->baseTotal = d.total; sh->base = d.total - sh->baseUp;
}
static size_t logs; static uint32_t medium;
static void setAside(int d, int id, const char* text){
  RawFat fat{disks[d]->fd}; const uint32_t at = sh->fileAt[d][id];
  std::set<uint32_t> mine; if(at) for(uint32_t c : fat.chain(at)) mine.insert(c);
  // Allowed: over 64 dead rows, ten minutes of an unreadable sector, or damage (dropped writes, junk).
  // A sector counts when it is in this file, or was made bad where this file was going to grow.
  double dark = 0; std::set<uint32_t> dead; bool damage = sh->junked && id == 2;
  auto inFile = [&](uint32_t q){ return q >= RawFat::data && mine.count((q - RawFat::data)/64 + 2); };
  for(int i=0;i<sh->nf;++i) if(sh->f[i].disk == d && sh->f[i].lost) for(uint32_t k=0;k<sh->f[i].count;++k) damage |= inFile(sh->f[i].from + k);
  for(int i=0;i<sh->nf;++i){ const Fault& f = sh->f[i]; if(f.disk != d || simNow() >= f.until) continue;
    for(uint32_t k=0;k<f.count;++k){ const uint32_t q = f.from + k; if(k < 256 && f.healedAt[k]) continue;
      if(!(f.log == id && f.epoch == sh->epoch[d][id]) && !inFile(q)) continue;
      dead.insert(q); dark = std::max(dark,(simNow() - f.since)/1000.0); } }
  for(auto& r : sh->row) if(r.used && r.log == id && r.disk == d && r.dropped && !r.landed) damage = true;
  const uint32_t rows = dead.size()*(512/rowSize(id));
  static const char* healthy[] = {"ASIDE_HEALTHY_CUR","ASIDE_HEALTHY_HIS","ASIDE_HEALTHY_INT"}; static const char* early[] = {"ASIDE_EARLY_CUR","ASIDE_EARLY_HIS","ASIDE_EARLY_INT"}; static const char* note[] = {"aside_cur","aside_his","aside_int"};
  const bool reason = damage || rows > uint32_t(shortRows) || dark >= waitShort - 10;
  if(!id) sh->reasoned[d] = reason;
  if(reason) violation(note[id],"%s",text);
  else if(!rows) violation(healthy[id],"%s set aside with every sector readable: %s",logName[id],text);
  else violation(early[id],"%s set aside for %u unreadable rows after %.0fs: %s",logName[id],rows,dark,text);
  if(++sh->asides[id] == 4) violation("ASIDE_LOOP","%s set aside for the fourth time",logName[id]);
  if(!id){                          // what the integration has to go on from
    auto& c = sh->cutNet[d]; int32_t top = -1; double sum = 0;
    for(uint32_t q : fat.sectors(2)){ uint8_t b[512]; rawSector(disks[d]->fd,q,b); for(int o=0;o<512;o+=32) if(validHead(b+o)){ IotaLogRecord m; memcpy((void*)&m,b+o,32); if(m.serial > top){ top = m.serial; sum = m.accum1[1]; } } }
    if(top >= 0 && (!c.n || c.epoch != sh->epoch[d][2])) c = {0,sh->epoch[d][2],sh->durable[d].total,sum};
    if(top >= 0) ++c.n;
  }
  ++sh->epoch[d][id]; sh->last[d][id] = {-1,0,0}; sh->wasAt[d][id] = at; sh->fileAt[d][id] = 0;
}
// The end of a boot can come between the rename and the firmware's message: ask the card.
static void cutAsides(){
  for(int d=0;d<2;++d) for(int id=0;id<3;++id) if(sh->fileAt[d][id] && RawFat{disks[d]->fd}.log(id).cluster != sh->fileAt[d][id]) setAside(d,id,"renamed on the card, no message before the boot ended");
}
static void drain(){
  for(;logs<hostLog.size();++logs){ auto& l = hostLog[logs];
    if(verbose) printf("       b%d %8.1fs %s\n",sh->boots,simNow()/1000.0,l.c_str());
    if(l.find("unreadable sector in") != l.npos) ++sh->unreadableNotes;
    if(l.find("damaged log saved") != l.npos) setAside(curDisk(rd->fat.image),l.find("iotalog") != l.npos ? 0 : l.find("histlog") != l.npos ? 1 : 2,l.c_str());
  }
}
static bool failedWrite;
static void acknowledged(IotaLog* log, const IotaLogRecord* rec){
  drain();
  if(medium != SdMedia::medium){ medium = SdMedia::medium; baseline(); }
  const int disk = curDisk(rd->fat.image);
  const int id = log == &Current_log ? 0 : log == &History_log ? 1 : 2;
  if(id == 2 && log != logOf(2)) return;
  if(!sh->fileAt[disk][id]){ const uint32_t c = RawFat{rd->fat.image}.log(id).cluster; if(c != sh->wasAt[disk][id]) sh->fileAt[disk][id] = c; }
  auto& last = sh->last[disk][id];
  if(verbose > 1) printf("     %8.1fs ack %s serial %d key %+ld total %.0f\n",simNow()/1000.0,logName[id],rec->serial,long(rec->UNIXtime)-long(epoch),id==2?rec->logHours:rec->accum1[0]);
  if(rec->serial == last.serial && rec->UNIXtime == last.key){ addRow(rec,rowSize(id),id,disk,false); return; }
  if(last.key && rec->UNIXtime <= last.key && rec->serial > last.serial && (!last.hash || onCard(last.hash,disk,false))) violation(id==0?"KEY_ORDER_CUR":id==1?"KEY_ORDER_HIS":"KEY_ORDER_INT","%s acknowledged key %+ld serial %d after key %+ld serial %d",logName[id],long(rec->UNIXtime)-long(epoch),rec->serial,long(last.key)-long(epoch),last.serial);
  last = {rec->serial,rec->UNIXtime,hash(rec,rowSize(id))};
  { Row* r = addRow(rec,rowSize(id),id,disk,false); auto& n = sh->durable[disk]; if(!id && r && r->landed && n.key == rec->UNIXtime && !n.acked){ n.acked = true; sh->sure[disk] = n; } }
  if(id || sh->tableFull) return;
  const double up = sh->powered + hostMillis/1000.0, expect = sh->base + up, d = expect - rec->accum1[0];
  if(d < -7) violation("COUNTED_TWICE","Current serial %d holds %.0f Wh more than was metered",rec->serial,-d);
  if(UTCtime() - rec->UNIXtime < 5 && d > sh->worst) sh->worst = d;
  // Energy metered after a time must not be stored at that time or before.
  const double age = double(UTCtime()) - rec->UNIXtime, most = expect - std::min(age,up - sh->baseUp) + 12;
  if(!sh->cnt[Clock] && rec->accum1[0] > most) violation("TIME_WRONG","Current serial %d key %+ld holds %.0f Wh that were metered later",rec->serial,long(rec->UNIXtime)-long(epoch),rec->accum1[0]-most+12);
  static int short_; short_ = d > maxLossAllowed && UTCtime() - rec->UNIXtime < 5 ? short_ + 1 : 0;   // one row can hold an older snapshot
  if(short_ == 3){
    // Is the newest row at power-up itself given up? Or was it in a log set aside for a good reason? Then the totals
    // go on from the newest row that may not be given up, of Current or of History. Both can happen in turn.
    bool gone = false, aside = false;
    for(auto& r : sh->row) if(r.used && r.log < 2 && r.disk == disk && r.landed && fabs(r.total - sh->baseTotal) < 0.01){
      if(gaveUp(r.log,disk,r.serial,r.sector)) gone = true;
      if(!r.log && sh->reasoned[disk] && r.epoch != sh->epoch[disk][0]) aside = true; }
    auto huge = [&](uint32_t i, IotaLogRecord& m){ const uint32_t slot = (sh->hugeRows + sh->turn - 1 - i) % year; hugeRow(slot,m); return m.UNIXtime && gaveUp(0,disk,m.serial,sh->hugeAt + slot/2); };
    const bool big = !disk && sh->hugeAt; IotaLogRecord m;
    if(big){ const bool dark = huge(0,m); if(fabs(m.accum1[0] - sh->baseTotal) < 0.01){ gone |= dark; aside |= sh->reasoned[0] && sh->asides[0]; } }
    double given = 0;
    for(int log=0;log<2;++log) if(log ? aside : gone){
      double kept = -1;
      for(auto& r : sh->row) if(r.used && r.log == log && r.disk == disk && r.landed && r.total <= sh->baseTotal && r.total > kept && !gaveUp(log,disk,r.serial,r.sector)) kept = r.total;
      if(big && !log) for(uint32_t i=0;i<500;++i){ if(huge(i,m) || !m.UNIXtime) continue; if(m.accum1[0] <= sh->baseTotal) kept = std::max(kept,m.accum1[0]); break; }
      if(kept >= 0) given = std::max(given,sh->baseTotal - kept);
    }
    if(d - given > maxLossAllowed) violation("LOST","Current serial %d: %.0f Wh (= s) metered since power-up are missing",rec->serial,d - given);
    else violation("gave_up_energy","%.0f Wh were in rows that nobody could read or in a log set aside",given);
  }
  sh->loss = d;
}
static void before(IotaLog* log, const IotaLogRecord* rec){ if(log == &Current_log) pending = *rec; }
static void seen(IotaLog* log, IotaLogRecord* rec, int rc){ if(rc) failedWrite = true; else acknowledged(log,rec); }
}
MC_WRAPPER
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return MC::rd && MC::rd->noMem ? nullptr : ::operator new[](n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return MC::rd && MC::rd->noMem ? nullptr : ::operator new(n); }
namespace MC {

// ---- files as other firmware left them ----
static void makeFile(const char* path, int id, int disk, const std::vector<IotaLogRecord>& rows, uint32_t slots){
  const uint32_t rs = rowSize(id);
  SdMedia::Fat f; TEST_ASSERT_TRUE(f.open(path,O_RDWR|O_CREAT|O_EXCL));
  std::vector<uint8_t> b(slots*rs);
  for(size_t i=0;i<rows.size() && i<slots;++i) memcpy(&b[i*rs],&rows[i],rs);
  for(size_t i=0;i<b.size();i+=4096) TEST_ASSERT_EQUAL(std::min<size_t>(4096,b.size()-i),f.write(&b[i],std::min<size_t>(4096,b.size()-i)));
  TEST_ASSERT_TRUE(f.close());
  int32_t top = -1; uint32_t key = 0; double tot = 0;
  const auto at = RawFat{disks[disk]->fd}.sectors(id); sh->fileAt[disk][id] = RawFat{disks[disk]->fd}.log(id).cluster;
  for(auto& r : rows) if(r.UNIXtime){ const size_t k = (&r - rows.data())*rs/512; addRow(&r,rs,id,disk,true,k < at.size() ? at[k] : 0); if(r.serial > top){ top = r.serial; key = r.UNIXtime; tot = r.accum1[0]; } }
  sh->last[disk][id] = {top,key,0};
  if(!id) sh->sure[disk] = sh->durable[disk] = {top,key,tot,0,true};
}
static void build(int disk){
  const double base = disk ? 7e6 : total0;
  const bool cur = disk ? oneIn(2) : cfg.cur, his = disk ? cur : cfg.his;
  if(cur || his) TEST_ASSERT_TRUE(SdMedia::exists("/iotawatt") || SdMedia::mkdir("/iotawatt"));
  if(!disk && (cfg.cur == 4 || cfg.cur == 5)){
    sh->hugeSec = (year + (cfg.cur == 4 ? padding : 0))/2; sh->hugeRows = cfg.cur == 4 ? year : year - cfg.turn;
    int f = rd->fat.open(IOTA_CURRENT_LOG_PATH,RealSd::RDWR | RealSd::CREAT);
    TEST_ASSERT_TRUE(rd->fat.preallocate(f,sh->hugeSec*512u) && rd->fat.sync(f));
    sh->hugeAt = rd->fat.firstSector(f); sh->turn = cfg.cur == 4 ? cfg.turn : 0;
    IotaLogRecord m; hugeRow(sh->turn ? sh->turn-1 : sh->hugeRows-1,m);
    sh->fileAt[0][0] = RawFat{disks[0]->fd}.log(0).cluster; sh->last[0][0] = {m.serial,m.UNIXtime,0}; sh->sure[0] = sh->durable[0] = {m.serial,m.UNIXtime,m.accum1[0],0,true};
  } else if(cur){
    const int shape = disk ? 1 : cfg.cur; const uint32_t n = disk ? 900 : cfg.curRows;
    std::vector<IotaLogRecord> rows;
    if(shape == 1 || shape == 6){ for(uint32_t i=0;i<n;++i) rows.push_back(rowAt(epoch - 5*(n-i),i,base)); makeFile(IOTA_CURRENT_LOG_PATH,0,disk,rows,n + (disk ? 0 : cfg.turn)); }
    else {
      const uint32_t cap = cfg.curCap, last = n - 1;    // n rows were ever written
      rows.resize(cap);
      for(uint32_t s = n - cap; s <= last; ++s) rows[s % cap] = rowAt(epoch - 5*(n - s),s,base);
      makeFile(IOTA_CURRENT_LOG_PATH,0,disk,rows,cap + (shape == 3 ? padding : 0));
    }
  }
  if(his){
    const uint32_t n = disk ? 100 : cfg.hisRows, lag = disk ? 0 : cfg.hisLag, cap = disk ? 0 : cfg.hisCap; std::vector<IotaLogRecord> rows(cap ? cap : n);
    for(uint32_t i = cap ? n - cap : 0; i<n; ++i) rows[cap ? i % cap : i] = rowAt(epoch - 60*(n - i + lag),i,base);
    makeFile(IOTA_HISTORY_LOG_PATH,1,disk,rows,cap ? cap : n + (disk ? 0 : cfg.hisPad));
  }
  if(!disk && cfg.intl == 2 && cur){       // an integration log that already follows Current
    const uint32_t n = cfg.netRows, cap = cfg.netCap; std::vector<IotaLogRecord> rows(cap ? cap : n);
    for(uint32_t i = cap ? n - cap : 0; i<n; ++i){ IotaLogRecord m; const double v = 1000 + 5.0*i; m.UNIXtime = epoch - 5*(n-i+cfg.netLag); m.serial = i; m.logHours = v; m.accum1[0] = 0; m.accum1[1] = v; rows[cap ? i % cap : i] = m; }
    TEST_ASSERT_TRUE(SdMedia::mkdir("/iotawatt/integrations"));
    makeFile("/iotawatt/integrations/Net.log",2,disk,rows,cap ? cap : n + cfg.netPad);
  }
  if(!cur && his) sh->sure[disk] = sh->durable[disk] = {-1,sh->last[disk][1].key,base + (double(sh->last[disk][1].key) - epoch),0,true};
}

static void drawBase(uint32_t seed){
  rng = seed*7919ull + 12345;
  static const uint8_t shapes[] = {0,1,1,2,2,2,3,3,3,4,5,6};
  cfg = {};
  const char* only = getenv("MC_SHAPE");
  cfg.cur = only ? atoi(only) : shapes[rnd(sizeof shapes)];
  cfg.curCap = 720 + 2*rnd(100);
  cfg.curRows = cfg.cur == 1 ? 20 + rnd(1500) : cfg.curCap*(1+rnd(3)) + (oneIn(3) ? rnd(12) : oneIn(3) ? cfg.curCap - 1 - rnd(70) : rnd(cfg.curCap));
  cfg.turn = cfg.cur == 4 ? (oneIn(8) ? 1 + rnd(6) : oneIn(6) ? year - 1 - rnd(200) : 1000 + rnd(6000000)) : rnd(33);   // or padding slots of a linear file
  if(cfg.cur == 5) cfg.turn = 1 + rnd(32);     // rows still free before the first wrap
  if(cfg.cur == 6){ cfg.curRows = 719 - rnd(40); cfg.turn = std::min(rnd(33),720 - cfg.curRows); }
  if((cfg.cur == 1 || cfg.cur == 6) && (cfg.curRows + cfg.turn) % 2) ++cfg.turn;
  cfg.his = cfg.cur ? 1 : rnd(2); cfg.hisRows = 5 + rnd(600); cfg.hisPad = oneIn(4) ? 0 : rnd(49);
  if(!oneIn(5) && (cfg.hisRows + cfg.hisPad) % 2) ++cfg.hisPad;
  cfg.hisLag = oneIn(4) ? rnd(12) : 0;
  cfg.intl = !oneIn(3);
  cfg.readCost = oneIn(2) ? 300 : oneIn(2) ? 30 : 0;
  cfg.slow = oneIn(5); cfg.persist = oneIn(3); cfg.reader = !oneIn(4);
  cfg.intl = !cfg.intl ? 0 : cfg.cur && !oneIn(3) ? 2 : 1;
  cfg.netRows = 20 + rnd(1200); cfg.netPad = oneIn(3) ? 0 : rnd(33); cfg.netLag = oneIn(4) ? rnd(40) : 0;
  if(oneIn(4)){ cfg.hisCap = 80 + 2*rnd(100); cfg.hisRows = cfg.hisCap*(1 + rnd(2)) + 1 + rnd(cfg.hisCap - 1); }
  if(oneIn(4)){ cfg.netCap = 720 + 16*rnd(20); cfg.netRows = cfg.netCap*(1 + rnd(2)) + 1 + rnd(cfg.netCap - 1); }
  sh->nEv = 0; cfg.family = "random";
  auto put = [&](Ev e){ if(!getenv("MC_ONLY") || strstr(getenv("MC_ONLY"),kindName[e.kind])) sh->ev[sh->nEv++] = e; };
  const char* want = getenv("MC_FAMILY");
  static const char* families[] = {"hidden","hidden","hidden","dead","dead","heal","oldback","rebuild","lostack","edge","fresh"};
  const char* fam = want ? want : oneIn(2) ? "random" : families[rnd(11)];
  cfg.family = fam;
  if(!strcmp(fam,"none")) return;
  if(strcmp(fam,"random")){
    static const uint32_t back[] = {1,3,8,20,26,40,60,120,300,600,1200,1800,2090,2150,2400,0};
    const uint32_t t0 = oneIn(2) ? 0 : 20000 + rnd(300000);
    auto bad = [&](uint32_t at, int log, int where, int a, int n, int onWrite, uint32_t dur){ Ev e{}; e.kind = Bad; e.t = at; e.log = log; e.where = where; e.a = a; e.n = n; e.onWrite = onWrite; e.dur = dur; put(e); };
    auto reset = [&](uint32_t at){ Ev e{}; e.t = at; if(oneIn(2)){ e.kind = Reset; e.dur = 5000; } else { e.kind = Cut; e.a = 0; e.n = oneIn(2); e.dur = 1000 + rnd(20000); } put(e); };
    static const uint32_t later[] = {2,10,40,120,280,400,900,2400,3500,4200};
    const int log = oneIn(2) ? 0 : 1 + rnd(2); const bool drop = oneIn(2);
    if(!strcmp(fam,"giveup")){             // rows are given up, a few new ones follow, then: restart or remount, a gap in the new ones, a dead tail, lost replies
      static const uint8_t ns[] = {2,3,4,6,8,16,24,31}; const int n = ns[rnd(8)], lg = oneIn(3) ? 1 : 0; cfg.persist = oneIn(3);
      const uint32_t t1 = 700000 + rnd(lg ? 400000 : 160000);
      bad(0,lg,Newest,0 - int(rnd(n)),n,oneIn(4) ? Lands : Heals,oneIn(4) ? 0 : t1 + rnd(120000));
      if(oneIn(3)) { Ev e{}; e.kind = oneIn(2) ? Reset : Pull; e.t = 60000 + rnd(600000); e.dur = 5000; put(e); }      // in the middle of the 11 minutes
      if(oneIn(2)) { Ev e{}; e.kind = oneIn(3) ? WriteOnce : LostAck; e.t = t1 + rnd(60000); e.a = rnd(4); e.n = 1; e.where = oneIn(2); put(e); }
      const uint32_t t2 = t1 + rnd(150000), d = oneIn(4) ? 0 : 5000 + rnd(oneIn(2) ? 60000 : 580000);
      bad(t2,lg,Newest,-int(rnd(5)),1 + rnd(4),rnd(4),d);
      if(oneIn(2)) bad(t2 + 10,lg,Ahead,1 + rnd(8),1 + rnd(20),rnd(4),oneIn(2) ? 0 : d + rnd(300000));
      { Ev e{}; e.t = t2 + 20; e.kind = oneIn(3) ? Pull : oneIn(2) ? Cut : Reset; e.dur = 2000 + rnd(8000); e.n = oneIn(2); put(e); }
      if(oneIn(3)) reset(t2 + 30000 + rnd(900000));
      if(oneIn(4)) bad(t2 + 700000 + rnd(200000),lg,Newest,-int(rnd(3)),1 + rnd(3),rnd(4),rnd(400000)), reset(t2 + 1000000 + rnd(100000));
      std::stable_sort(sh->ev,sh->ev + sh->nEv,[](const Ev& x, const Ev& y){ return x.t < y.t; });
    } else if(!strcmp(fam,"hidden")){            // the newest rows can't be read at boot, and come back
      const uint32_t d = back[rnd(16)]*1000; static const uint8_t ns[] = {1,1,1,2,2,3,4,16,31,40};
      // exactly one or both rows of the last sector
      if(oneIn(2)){ if(cfg.cur == 1){ cfg.curRows ^= 1; if((cfg.curRows + cfg.turn) % 2) ++cfg.turn; } if(!oneIn(4)){ cfg.hisRows ^= !cfg.hisCap; if((cfg.hisRows + cfg.hisPad) % 2) ++cfg.hisPad; } }
      bad(t0,log,Newest,0,ns[rnd(10)],oneIn(3) ? rnd(4) : Lands,d);
      sh->ev[0].dur += (sh->nEv && d && t0) ? 300 : 0;
      if(t0) { Ev e{}; e.kind = Reset; e.t = t0 + 200; e.dur = 2000; put(e); }
      if(!oneIn(3)) reset(t0 + d + later[rnd(10)]*1000);
    } else if(!strcmp(fam,"dead")){       // it never works again
      static const uint8_t ns[] = {1,1,2,3,4,8,31,33,64,120};
      const int where = cfg.cur > 4 && oneIn(2) ? Eof : oneIn(4) ? Newest : Ahead, a = where == Ahead ? 1 + rnd(oneIn(2) ? 3 : 30) : 0, n = ns[rnd(10)];
      bad(t0,log,where,a,n,1 + rnd(3),0);
      if(!oneIn(3)) reset(t0 + later[rnd(10)]*1000); cfg.persist = !oneIn(3);
    } else if(!strcmp(fam,"heal") && oneIn(4)){     // a repair lands but can't be checked, and the write after it is refused
      const uint32_t d = 60000 + rnd(oneIn(2) ? 300000 : 2000000);
      bad(t0,log,Newest,oneIn(2),1 + rnd(2),Lands,d);
      Ev e{}; e.kind = WriteOnce; e.t = t0 + rnd(20000); e.a = rnd(4); e.n = 1; put(e); if(oneIn(2)) reset(t0 + d + later[rnd(10)]*1000);
    } else if(!strcmp(fam,"heal")){
      const int where = oneIn(2) ? Newest : Ahead, a = where == Ahead ? 1 + rnd(oneIn(2) ? 3 : 30) : 0, n = 1 + rnd(oneIn(3) ? 200 : 4);
      bad(t0,log,where,a,n,Heals,0);
      if(oneIn(2)){ Ev e{}; e.kind = LostAck; e.t = t0 + rnd(200000); e.where = 1; e.n = 1; put(e); }   // the next sync lands, its reply is lost
      if(!oneIn(3)) reset(t0 + later[rnd(10)]*1000);
    } else if(!strcmp(fam,"oldback")){    // writes are lost, and later the old contents read again
      const uint32_t d = 20000 + rnd(oneIn(2) ? 200000 : 3000000);
      bad(t0,log,Ahead,1 + rnd(4),1 + rnd(8),Drops,d); const uint32_t back2 = t0 + d + later[rnd(10)]*1000, d2 = back[rnd(16)]*1000;
      if(oneIn(2)) bad(back2 - 100,log,Newest,0,1 + rnd(3),Lands,d2);       // and at that boot the newest rows can't be read
      reset(back2);
    } else if(!strcmp(fam,"rebuild")){    // the integration log is lost: sums start again and must match Current
      cfg.intl = 2; if(!cfg.cur) cfg.cur = 1;
      if(oneIn(2)){ Ev e{}; e.kind = Junk; e.log = 2; e.t = t0; e.n = 3 + rnd(60); put(e); e = {}; e.kind = Reset; e.t = t0 + 100; e.dur = 2000; put(e); }
      else bad(t0,2,Slot0,0,250,1 + rnd(3),0), reset(t0 + 1000);
      if(oneIn(2)) reset(t0 + 60000 + rnd(3000000));
    } else if(!strcmp(fam,"lostack")){    // the row landed, the meter doesn't know, then its sector can't be read
      Ev e{}; e.kind = LostAck; e.t = t0; e.a = rnd(3); e.n = 1; e.where = oneIn(2); put(e);
      e = {}; e.kind = ReadOnce; e.t = t0 + 1 + rnd(6000); e.a = rnd(40); e.n = 1 + rnd(3); if(drop) put(e); else bad(t0 + 1 + rnd(6000),0,Newest,0,1,Lands,1000 + rnd(40000));
    } else if(!strcmp(fam,"fresh")){      // a new card, and the power or the card fails while the files are made
      cfg.cur = cfg.his = 0; cfg.intl = !!cfg.intl; Ev e{}; e.t = rnd(3) ? 0 : rnd(90000); e.a = rnd(40); e.n = 1;
      switch(rnd(4)){ case 0: e.kind = LostAck; break; case 1: e.kind = WriteOnce; break; default: e.kind = Cut; e.n = oneIn(2); e.dur = 1000 + rnd(20000); }
      put(e);
    } else if(!strcmp(fam,"edge")){       // the newest row is in the ring's first sector
      if(cfg.cur < 2) cfg.cur = 2 + rnd(2); if(cfg.cur > 4) ; else if(cfg.cur == 4) cfg.turn = 1 + rnd(4); else cfg.curRows = cfg.curCap*(1 + rnd(3)) + 1 + rnd(4);
      bad(0,0,Slot0,0,1 + rnd(2),rnd(4),back[rnd(16)]*1000);
    }
    return;
  }
  const int n = 1 + rnd(oneIn(3) ? 12 : 4); uint32_t t = oneIn(3) ? 0 : rnd(400000);
  for(int i=0;i<n;++i){
    Ev e{}; e.t = t; const uint32_t k = rnd(100);
    e.kind = k < 45 ? Bad : k < 55 ? ReadOnce : k < 60 ? WriteOnce : k < 65 ? LostAck : k < 77 ? Cut : k < 82 ? Reset : k < 85 ? Pull : k < 87 ? Swap : k < 90 ? ReadOnly : k < 94 ? Clock : k < 97 ? NoMem : Slow;
    e.log = oneIn(2) ? 0 : oneIn(3) ? 2 : 1;
    switch(e.kind){
      case Bad: {
        static const uint8_t w[] = {Ahead,Ahead,Ahead,Newest,Newest,Newest,Newest,Oldest,Slot0,Eof,Cluster,Random};
        e.where = w[rnd(sizeof w)]; e.onWrite = oneIn(2) ? Heals : rnd(4);
        e.n = oneIn(2) ? 1 : oneIn(2) ? 2 + rnd(6) : 2 + rnd(199);
        e.a = e.where == Ahead ? (oneIn(2) ? 1 : 1 + rnd(40)) : e.where == Newest ? (oneIn(2) ? 0 : -int(rnd(4))) : rnd(1000000);
        const uint32_t d = rnd(8); e.dur = d == 0 ? 1000 + rnd(9000) : d == 1 ? 10000 + rnd(30000) : d == 2 ? 30000 + rnd(300000) : d == 3 ? 300000 + rnd(2400000) : 0;
        break; }
      case ReadOnce: e.a = oneIn(2) ? rnd(8) : rnd(120); e.n = 1 + (oneIn(4) ? rnd(4) : 0); break;
      case WriteOnce: e.a = rnd(20); e.n = 1; break;
      case LostAck: e.a = rnd(12); e.n = 1; e.where = oneIn(3); break;
      case Cut: e.a = oneIn(3) ? rnd(3) : rnd(60); e.n = oneIn(2); e.dur = oneIn(2) ? 1000 : oneIn(2) ? rnd(120000) : rnd(8000000); break;
      case Reset: e.dur = 5000; break;
      case Pull: case ReadOnly: e.dur = 5000 + rnd(oneIn(2) ? 60000 : 1200000); break;
      case Swap: e.dur = 60000 + rnd(900000); break;
      case Clock: e.a = oneIn(2) ? int(rnd(40)) - 20 : int(rnd(4000)) - 2000; break;
      case Junk: break;
      case NoMem: e.dur = 5000 + rnd(120000); break;
      default: break;
    }
    if(!getenv("MC_ONLY") || strstr(getenv("MC_ONLY"),kindName[e.kind])) sh->ev[sh->nEv++] = e;
    t += oneIn(3) ? rnd(3000) : oneIn(2) ? rnd(60000) : rnd(600000);
  }
}
// A family with its own random numbers, so that the other seeds stay what they were: one read of
// a directory or the FAT fails while a log is set aside or files are made.
static void draw(uint32_t seed){
  drawBase(seed);
  const uint64_t keep = rng; rng = seed*104729ull + 777;
  const char* want = getenv("MC_FAMILY"); const bool mine = want ? !strcmp(want,"dirread") : oneIn(10);
  if(mine){
    cfg.family = "dirread"; cfg.persist = true; sh->nEv = 0;
    auto put = [&](Ev e){ if(!getenv("MC_ONLY") || strstr(getenv("MC_ONLY"),kindName[e.kind])) sh->ev[sh->nEv++] = e; };
    const uint32_t t0 = oneIn(2) ? 0 : rnd(100000); const int log = oneIn(2) ? 0 : 1 + rnd(2);
    Ev d{}; d.kind = DirRead; d.t = t0; d.a = rnd(oneIn(2) ? 6 : 25); d.n = 1;
    if(oneIn(3) || !cfg.cur){ cfg.cur = cfg.his = 0; cfg.intl = !!cfg.intl; put(d); }        // new files
    else {
      put(d); Ev e{}; e.t = t0; e.log = log;
      if(log == 2){ cfg.intl = 2; e.kind = Junk; e.n = 3 + rnd(60); }
      else { e.kind = Bad; e.n = 33 + rnd(90); e.where = Newest; e.a = 1 - e.n; e.onWrite = 1 + rnd(3);     // the newest rows
        if(oneIn(3)){ e.where = Ahead; e.a = 1 + rnd(4); e.n = 1 + rnd(60); } }                              // or the next ones
      put(e); e = {}; e.kind = Reset; e.t = t0 + 100; e.dur = 2000; put(e);
    }
  }
  rng = keep;
}
static void show(const Ev& e, int i){
  printf("    [%2d] %7.1fs %-10s ",i,e.t/1000.0,kindName[e.kind]);
  if(e.kind == Junk) printf("%d sectors at the end of %s",e.n,logName[e.log]);
  else if(e.kind == Bad) printf("%s %s%+d, %d sectors, %s, %s",logName[e.log],whereName[e.where],e.a,e.n,onWriteName[e.onWrite],e.dur ? "" : "until the end");
  else if(e.kind == Cut) printf("at write %d from now, %s, off %.0fs",e.a,e.n?"landed":"lost",e.dur/1000.0);
  else if(e.kind == Clock) printf("%+d s",e.a);
  else if(e.a || e.n) printf("skip %d, %d times%s",e.a,e.n,e.kind==LostAck && e.where?" (sync)":"");
  if(e.dur && e.kind != Cut) printf(" for %.1fs",e.dur/1000.0);
  puts("");
}

// ---- events ----
static void fire(const Ev& e){
  const int disk = curDisk(rd->fat.image);
  ++sh->cnt[e.kind]; if((e.kind == Bad && !e.log) || e.kind == ReadOnce) sh->faultLogs |= 1; else if(e.kind != Bad) sh->faultLogs |= 2;
  if(verbose){ printf("  >> %8.1fs",simNow()/1000.0); show(e,int(&e - sh->ev)); }
  switch(e.kind){
    case Bad: {
      RawFat fat{disks[disk]->fd}; uint32_t size = 0;
      Fault f{}; f.disk = disk; f.log = e.log; f.epoch = sh->epoch[disk][e.log]; f.onWrite = e.onWrite; f.left = -1; f.since = simNow(); f.until = e.dur ? simNow() + e.dur : ~0ull; f.count = e.n;
      IotaLog* l = logOf(e.log); const uint32_t rs = rowSize(e.log);
      std::vector<uint32_t> s; uint32_t secs = 0;
      const bool huge = !disk && !e.log && sh->hugeAt && !sh->asides[0];
      if(huge) secs = sh->hugeSec; else { s = fat.sectors(e.log,&size); secs = s.size(); }
      if(!secs) return;
      const int32_t last = l && l->lastSerial() >= 0 ? l->lastSerial() : sh->last[disk][e.log].serial;
      const uint32_t cap = l && l->isOpen() ? Peek::cap(*l) : disk || sh->asides[e.log] ? 0 : e.log == 1 ? cfg.hisCap : e.log == 2 ? cfg.netCap : cfg.cur == 4 ? year : cfg.cur == 2 || cfg.cur == 3 ? cfg.curCap : 0;
      const uint32_t slot = last < 0 ? 0 : cap ? last % cap : last, ns = slot*rs/512;
      const uint32_t ring = cap ? cap*rs/512 : secs;
      int64_t k = 0;
      switch(e.where){
        case Ahead: k = ns + e.a; if(cap) k %= ring; break;
        case Newest: k = int64_t(ns) + e.a - (e.n > 1 && e.dur % 3 ? e.n - 1 : 0); if(k < 0){ if(cap) k += ring; else k = 0; } break;
        case Oldest: k = cap ? (slot+1) % cap * rs / 512 : 0; break;
        case Slot0: k = 0; break;
        case Eof: k = int64_t(secs) - e.n; if(k < 0) k = 0; break;
        case Cluster: k = (e.a % (secs/64 + 1))*64 - (e.n > 1); if(k < 0) k = 0; break;
        case Random: k = e.a % secs; break;
      }
      uint32_t beyond = 0;            // the file still has to grow into it
      if(k >= secs){
        if(huge || e.where != Ahead) return;
        const auto chain = fat.chain(fat.log(e.log).cluster); uint32_t c = k/64;
        if(c < chain.size()) c = chain[c];
        else { uint32_t left = c - chain.size() + 1, q = chain.back(); while(left && ++q < 65000) if(!fat.next(q)) --left; c = q; }
        beyond = RawFat::sector(c) + k%64;
      }
      if(cfg.persist){                // stay long enough for the writer to reach these sectors and pass them
        const uint64_t need = ((cap ? (k - ns + ring) % ring : k > ns ? k - ns : 0) + std::min(e.n,40) + 2)*uint64_t(512/rs)*(e.log == 1 ? 60 : 5);
        sh->dwell = std::max(sh->dwell,simNow() + std::min<uint64_t>(need,5400)*1000);
      }
      f.from = beyond ? beyond : huge ? sh->hugeAt + k : s[k];
      // Writes of rows already in the cache land first: the fault hits the card, not RAM.
      if(rd->fat.image >= 0 && SdMedia::canWrite()) IotaLog::syncAll();
      rd->fat.discardCache();
      if(sh->nf < 24) sh->f[sh->nf++] = f;
      if(verbose) printf("        sectors %u+%u of %s (file sector %lld of %u, newest %d in %u)\n",f.from,f.count,logName[e.log],(long long)k,secs,last,ns);
      break; }
    case Junk: {                  // readable nonsense over the end of a log
      sh->junked = true; IotaLog::syncAll(); rd->fat.discardCache();
      auto s = RawFat{disks[disk]->fd}.sectors(e.log); const int32_t last = sh->last[disk][e.log].serial; const int at = std::max(0,int(last*rowSize(e.log)/512) - e.n + 1);
      uint8_t junk[512]; memset(junk,0xA5,512); for(int i=at; i<at+e.n && i<int(s.size()); ++i) if(pwrite(disks[disk]->fd,junk,512,off_t(s[i])*512) != 512) _exit(4);
      break; }
    case ReadOnce: sh->skipReads = e.a; sh->failReads = e.n; break;
    case DirRead: sh->skipMeta = e.a; sh->failMeta = e.n; break;
    case WriteOnce: sh->skipWrites = e.a; sh->refuse = e.n; break;
    case LostAck: if(e.where){ rd->loseAck = true; excuse(); } else { sh->skipLost = e.a; sh->lose = e.n; } break;
    case Cut: sh->cutSkip = e.a; sh->cutMode = e.n; sh->cutOff = e.dur; break;
    case Reset: excuse(); if(SdMedia::ready()) IotaLog::syncAll(); sh->cutOff = e.dur; sh->power = false; leave(0);
    default: break;
  }
}
// Conditions with a duration, recomputed on every tick so that they survive a boot.
static void conditions(){
  bool absent = false, ro = false, mem = false; int img = 0;
  for(int i=0;i<sh->next;++i){ const Ev& e = sh->ev[i]; const uint64_t t = simNow();
    if(t >= uint64_t(e.t) + e.dur || sh->over) continue;
    if(e.kind == Pull) absent = true; if(e.kind == ReadOnly) ro = true; if(e.kind == NoMem) mem = true; if(e.kind == Swap) img = 1; }
  if(absent || SdMedia::phase == SdMedia::Stopped) excuse();
  rd->absent = absent; rd->fat.readOnly = ro; rd->noMem = mem;
  if(rd->fat.image != disks[img]->fd){ rd->fat.image = disks[img]->fd; excuse(); }
}

static uint32_t reader(serviceBlock*){
  if(!SdMedia::ready() || !Current_log.isOpen() || !Current_log.lastKey()) return 700;
  static int32_t follow = -1; IotaLogRecord m;
  auto known = [&](IotaLogRecord& r, const char* who){
    ++sh->served;
    const int disk = curDisk(rd->fat.image); if(!disk && sh->hugeAt && r.serial <= int32_t(sh->hugeRows + sh->turn)) return;
    static std::set<uint64_t> payloads; static uint32_t at = 0;
    if(at != sh->rows){ payloads.clear(); for(auto& x : sh->row) if(x.used) payloads.insert(x.hash); at = sh->rows; }
    if(!payloads.count(hash(&r,256))){
      // rows that landed without an acknowledgement are fine if the total is plausible
      const double t = sh->base + sh->powered + hostMillis/1000.0;
      if(!sh->tableFull && r.accum1[0] > t + 7) violation("SERVED_WRONG","%s got serial %d with %.0f Wh too many",who,r.serial,r.accum1[0]-t);
    }
  };
  switch(rand() % 3){
    case 0: if(follow < 0 || follow > Current_log.lastSerial()) follow = std::max(0,Current_log.lastSerial() - rand()%300);
      m.serial = follow; if(!Current_log.readNext(&m)){ follow = m.serial; known(m,"uploader"); } else if(rand()%4 == 0) follow = -1; break;
    case 1: { const uint32_t a = Current_log.firstKey(), b = Current_log.lastKey(); m.UNIXtime = b - 5*(rand() % ((std::min(b-a,36000u))/5 + 1)); m.UNIXtime -= m.UNIXtime % 5; const uint32_t want = m.UNIXtime;
      IotaLogRecord q; q.UNIXtime = want; if(!Current_log.readKey(&q)){ if(q.UNIXtime != want) violation("SERVED_WRONG","query key"); IotaLogRecord w; if(q.serial >= 0 && !Current_log.readSerial(&w,q.serial)) known(w,"query"); } break; }
    case 2: if(History_log.isOpen() && History_log.lastKey()){ m.UNIXtime = History_log.firstKey() + 60*(rand() % ((History_log.lastKey()-History_log.firstKey())/60 + 1)); History_log.readKey(&m); } break;
  }
  return 200 + rand() % 3000;
}

static void audit(){               // every row on the healthy card against the logs' own view
  IotaLog::syncAll();
  const int disk = curDisk(rd->fat.image);
  RawFat fat{disks[disk]->fd};
  std::map<uint32_t,std::pair<double,uint64_t>> truth; bool falls = false;   // Current's rows: key, total and hash
  for(int id=0; id<3; ++id){
    IotaLog* l = logOf(id); if(!l || !l->isOpen() || l->lastSerial() < 0) continue;
    const uint32_t rs = rowSize(id); const bool huge = !disk && !id && sh->hugeAt && !sh->asides[0];
    std::vector<uint32_t> s; uint32_t size = 0; if(huge){ size = sh->hugeSec*512; } else s = fat.sectors(id,&size);
    const uint32_t slots = size/rs; uint32_t cap = Peek::cap(*l);
    const uint32_t n = huge ? l->lastSerial() % year : 0;       // of a year, look near the writer and at both ends
    auto skip = [&](uint32_t i){ return huge && i >= 1000 && i < year - 1000 && (i + 3000 < n || i > n + 3000); };
    uint8_t b[512]; uint32_t have = ~0u; IotaLogRecord raw, got;
    for(uint32_t i=0;i<slots;++i){ if(skip(i)){ i += 499; continue; }
      const uint32_t k = i*rs/512; if(k != have){ rawSector(disks[disk]->fd,huge ? sh->hugeAt + k : s[k],b); have = k; }
      const uint8_t* p = b + i*rs%512; if(!validHead(p)) continue; memset((void*)&raw,0,sizeof raw); memcpy((void*)&raw,p,rs);
      Row* r = find(hash(p,rs),disk,false); if(!r && !huge) continue;
      if(r && r->epoch != sh->epoch[disk][id]) continue;
      if(raw.serial > l->lastSerial()){ if(gaveUpNote(id,disk,raw.serial,huge ? sh->hugeAt + k : s[k],"left behind")) continue; if(!cap || uint32_t(raw.serial) % cap == i) violation(id==0?"NEWER_BEYOND_CUR":id==1?"NEWER_BEYOND_HIS":"NEWER_BEYOND_INT","%s ends at serial %d but the card holds acknowledged serial %d",logName[id],l->lastSerial(),raw.serial); continue; }
      if(raw.serial < l->firstSerial()) continue;
      if((cap ? uint32_t(raw.serial) % cap : raw.serial) != i) continue;
      memset((void*)&got,0,sizeof got);
      int rc = l->readSerial(&got,raw.serial);
      if(rc || memcmp(&got,p,rs)){
        if(raw.UNIXtime < l->firstKey() && raw.serial <= l->firstSerial() + 80) continue;   // oldest edge, still being swept
        if(gaveUpNote(id,disk,raw.serial,huge ? sh->hugeAt + k : s[k],"left behind")) continue;
        violation(id==0?"UNREADABLE_CUR":id==1?"UNREADABLE_HIS":"UNREADABLE_INT","%s serial %d key %+ld is on the card but reads rc=%d (first %d key %+ld, last %d key %+ld)",logName[id],raw.serial,long(raw.UNIXtime)-long(epoch),rc,l->firstSerial(),long(l->firstKey())-long(epoch),l->lastSerial(),long(l->lastKey())-long(epoch));
      }
    }
    // Order and totals over what a client can read.
    Row* before = nullptr; uint32_t key = 0; double tot = -1, hrs = -1; int32_t prev = -1; const int32_t start = std::max(l->firstSerial(),l->lastSerial() - 4000);
    for(int32_t q = start; q <= l->lastSerial(); ++q){
      memset((void*)&got,0,sizeof got); if(l->readSerial(&got,q)) continue;
      const double v = id == 2 ? got.logHours : got.accum1[0];
      if(key && got.UNIXtime <= key) violation(id==0?"KEYS_CUR":id==1?"KEYS_HIS":"KEYS_INT","%s serial %d key %+ld follows serial %d key %+ld",logName[id],q,long(got.UNIXtime)-long(epoch),prev,long(key)-long(epoch));
      const uint64_t mine = hash(&got,rs); Row* const row = find(mine,disk,false);
      if(tot >= 0 && v < tot - 0.01){ const double d = tot - v; if(before && gaveUpNote(id,disk,before->serial,before->sector,"came back, totals had gone on without it")) ; else if(id == 1 && d <= 75 && sh->excuses){ violation("down_his_cut","History total falls by %.0f Wh at serial %d after a cut or remount",d,q); } else violation(d > 340 ? (id==0?"DOWN_BIG_CUR":id==1?"DOWN_BIG_HIS":"DOWN_BIG_INT") : id==0?"DOWN_CUR":id==1?"DOWN_HIS":"DOWN_INT","%s total falls by %.0f Wh at serial %d key %+ld",logName[id],d,q,long(got.UNIXtime)-long(epoch)); }
      if(id == 1 && truth.count(got.UNIXtime) && fabs(v - truth[got.UNIXtime].first) > 0.01){     // a History row is Current's row of that minute
        const auto& c = truth[got.UNIXtime]; Row* cr = find(c.second,disk,false); const double at = row ? row->ackAt : 0;
        const bool filled = cr && row && darkFor(cr->sector,disk,(row->ackAt + 5)*1000ull) >= waitLong - 10;
        violation(filled ? "his_filled" : !row || excused(at - 10,at + 140) ? "his_vs_cut" : "HIS_WRONG","History serial %d key %+ld holds %.0f Wh, Current's row %.0f",q,long(got.UNIXtime)-long(epoch),v,c.first);
      }
      if(!id){ truth[got.UNIXtime] = {v,mine}; if(tot >= 0 && v < tot - 0.01) falls = true; }
      if(id < 2){ if(got.logHours < hrs - 1e-6 && !(before && gaveUp(id,disk,before->serial,before->sector)) && !(id == 1 && (hrs - got.logHours)*3600 <= 75 && sh->excuses)) violation(id?"HOURS_BACK_HIS":"HOURS_BACK_CUR","%s serial %d key %+ld logHours fall by %.0fs",logName[id],q,long(got.UNIXtime)-long(epoch),(hrs - got.logHours)*3600); hrs = got.logHours; }
      before = row; key = got.UNIXtime; tot = v; prev = q;
    }
    if(id == 2 && !falls && !sh->clockOff){       // the integral must be Current's own difference
      IotaLogRecord a, z; bool haveA = false, haveZ = false;
      for(int32_t q = start; q <= l->lastSerial(); ++q){ memset((void*)&got,0,sizeof got); if(l->readSerial(&got,q) || !truth.count(got.UNIXtime)) continue; if(!haveA){ a = got; haveA = true; } z = got; haveZ = true; }
      if(haveA && haveZ && z.UNIXtime > a.UNIXtime){
        const double sums = z.accum1[1] - a.accum1[1], real = truth[z.UNIXtime].first - truth[a.UNIXtime].first;
        double most = double(z.UNIXtime - a.UNIXtime);
        for(int i=0;i<sh->nOff;++i){ const double f = std::max(double(a.UNIXtime) - epoch,sh->off[i].from/1000.0), t = std::min(double(z.UNIXtime) - epoch,sh->off[i].to/1000.0); if(t > f) most -= t - f; }
        if(sums > std::max(real,most) + 11) violation("NET_SUM_OVER","Net gained %.0f Wh from key %+ld to %+ld, metered at most %.0f",sums,long(a.UNIXtime)-long(epoch),long(z.UNIXtime)-long(epoch),std::max(real,most));
        // Current was set aside: the integration goes on from its old sum, and what was metered since is in it.
        const auto& c = sh->cutNet[disk]; const double low = std::max(0.0,real - sums);
        if(c.n && c.epoch == sh->epoch[disk][2]){ const double gone = truth[z.UNIXtime].first - c.cur - (z.accum1[1] - c.net) - low;
          if(gone > 11) violation(gone > intLoss*c.n ? "INT_LOST_ASIDE" : "int_lost_aside","Current was set aside %d times: since then it gained %.0f Wh, Net %.0f",c.n,truth[z.UNIXtime].first - c.cur - low,z.accum1[1] - c.net); }
        if(sums < real - 6) violation(sh->faultLogs & 1 ? "net_sum_under" : "NET_SUM_UNDER","Net gained %.0f Wh from key %+ld to %+ld, Current %.0f",sums,long(a.UNIXtime)-long(epoch),long(z.UNIXtime)-long(epoch),real);
      }
    }
  }
  // Acknowledged, never on the card, and nothing that explains it?
  for(auto& r : sh->row) if(r.used && !r.landed && !r.dropped && r.disk == disk){
    bool ok = false; for(int i=0;i<std::min(sh->excuses,256);++i) if(sh->excuse[i] + 1 >= r.ackAt && sh->excuse[i] <= r.ackAt + 75 + (r.log ? 65 : 0)) ok = true;
    if(sh->excuses > 256) ok = true;
    if(!ok && !sh->tableFull){ IotaLog* l = logOf(r.log); IotaLogRecord m; if(l && l->isOpen() && r.epoch == sh->epoch[disk][r.log] && !l->readSerial(&m,r.serial) && m.UNIXtime == r.key){ violation("ACK_WRONG","%s serial %d key %+ld acknowledged with total %.0f, but the card's row holds %.0f",logName[r.log],r.serial,long(r.key)-long(epoch),r.total,m.accum1[0]); continue; } }
    if(!ok && !sh->tableFull) violation("NEVER_LANDED","%s serial %d key %+ld acknowledged at %us never reached the card",logName[r.log],r.serial,long(r.key)-long(epoch),r.ackAt);
  }
}

}
static void mcStart(){ NewService(dataLog,T_datalog); NewService(historyLog,T_history); }
namespace MC {
static void boot(){
  srand(seedNo*31 + sh->boots);
  memcpy(RTC_USER_MEM,sh->rtc,sizeof sh->rtc);
  static McReader r; rd = &r; r.fat.mcRead = nullptr;
  const bool first = !sh->boots;
  sh->cutSkip = -1; 
  Boot::begin(sh->boots++ && !sh->power ? Boot::Software : Boot::PowerOn,"warp");
  ESP.restarts = 0;
  if(first){
    uint64_t keep = rng;
    r.mount(*disks[1]); build(1); SdMedia::quiesce(); SdMedia::phase = SdMedia::Offline;
    r.mount(*disks[0]); build(0); SdMedia::quiesce(); SdMedia::phase = SdMedia::Offline;
    rng = keep; SdMedia::generation = 1; hostLog.clear(); LogIO::reset();
    for(auto& e : LogIO::errors) e = 0;
    sh->elapsed = 0; hostMillis = 0;
  }
  r.fat.trace.clear();
  conditions();
  if(cfg.slow) r.stuck = 1;
  r.fat.mcRead = mcRead; r.fat.mcWrite = mcWrite;
  SdMedia::phase = SdMedia::Offline; hasSD = false; SdMedia::attached = false;
  hasSD = mountSD();
  step(epoch + sh->elapsed/1000 + sh->clockOff);
  static IotaInputChannel power(0); static IotaInputChannel* channels[] = {&power};
  power.active(true); power._type = channelTypePower; maxInputs = 1; inputChannel = channels;
  integrations = new ScriptSet; outputs = new ScriptSet;
  if(cfg.intl){
    JsonDocument json; deserializeJson(json,R"([{"name":"Net","units":"Wh","script":"@0"}])");
    integrations = new ScriptSet(json.as<JsonArray>()); net = new integrator; integrations->first()->setParm(net); net->config(integrations->first());
  }
  if(cfg.cur == 6){ Current_log.setDays(0); if(cfg.persist && !sh->dwell) sh->dwell = 3900000; }   // the shortest ring: one hour, wrap twice
  if(hasSD){ NewService(dataLog,T_datalog); NewService(historyLog,T_history); }
  else { NewService(probeSD); }
  NewService(SdRecovery::dispatch);
  if(cfg.reader) NewService(reader);
  baseline();
  medium = SdMedia::medium; int ticks = 0; bool mountedOnce = hasSD;
  uint64_t lastSup = 0;
  for(;;){
    // the next instant anything can happen, 20 to 250 ms away
    uint32_t dt = 250; if(serviceQueue){ const uint64_t now = monotonicMillis(); dt = serviceQueue->scheduleTime <= now ? 7 : std::min<uint64_t>(250,serviceQueue->scheduleTime - now); }
    advance(dt);
    while(sh->next < sh->nEv && simNow() >= sh->ev[sh->next].t){ const int i = sh->next++; if(!(mask >> i & 1)) { sh->ev[i].dur = 0; sh->ev[i].kind = Kinds; continue; } Ev& e = sh->ev[i]; e.t = simNow();
      if(e.kind == Clock){ ++sh->cnt[Clock]; if(verbose) show(e,i); sh->clockOff += e.a; step(epoch + simNow()/1000 + sh->clockOff); }
      else if(e.kind == Slow){ ++sh->cnt[Slow]; r.stuck = 1; SdMedia::quiesce(); excuse(); if(verbose) show(e,i); }
      else fire(e); }
    conditions();
    const auto start = hostMillis; const bool mounted = SdMedia::ready();
    loop();
    if(cfg.reader && failedWrite){ failedWrite = false; for(int i = rand()%4; i > 0; --i) reader(nullptr); }
    if(mounted && SdMedia::ready() && Current_log.isOpen()) sh->longest = std::max(sh->longest,uint32_t(hostMillis - start));
    if(medium != SdMedia::medium){ medium = SdMedia::medium; baseline(); }
    if(hasSD && !mountedOnce){ mountedOnce = true; baseline(); }    // booted without a card: metering starts now
    if(hostMillis - lastSup >= 2000){ lastSup = hostMillis; Boot::supervise(); }
    drain();
    if(ESP.restarts){
      ++sh->restarts; unsaved(); sh->elapsed += 5000; sh->power = false; sh->powered += hostMillis/1000.0; excuse();
      if(verbose) printf("  ** %8.1fs restart (%d)\n",simNow()/1000.0,int(Boot::ledger.intent));
      if(sh->restarts > 3) violation(halfMade(false) ? "HALFMADE_DIR" : "RESTART_LOOP","%d restarts",sh->restarts);
      leave(0);
    }
    // ---- phases ----
    const uint64_t t = simNow(); const uint32_t now = UTCtime();
    if(sh->phase == 0 && sh->next == sh->nEv){
      uint64_t quietAt = 0; for(int i=0;i<sh->nEv;++i) quietAt = std::max<uint64_t>(quietAt,uint64_t(sh->ev[i].t) + sh->ev[i].dur);   // a bad sector without a duration stays to the end
      if(t >= quietAt + 1000 && (sh->cutSkip < 0 || t > quietAt + 200000)){ sh->cutSkip = -1; sh->failReads = sh->refuse = sh->lose = 0; sh->phase = cfg.persist ? 1 : 2; sh->phaseAt = t; if(verbose) printf("  == %8.1fs events done, sectors %s\n",t/1000.0,cfg.persist?"stay bad":"clear"); }
      else if(t > quietAt + 200000 && sh->cutSkip < 0) {}
    }
    const bool live = Current_log.isOpen() && Current_log.lastKey() && now - Current_log.lastKey() <= 10 && !Boot::progress.logPending;
    const bool clockWait = Current_log.lastKey() > now;
    const bool his = (History_log.isOpen() && History_log.lastKey() + 125 > now) || Current_log.lastKey() - Current_log.firstKey() < 130;
    const bool whole = !cfg.intl || !logOf(2) || (logOf(2)->isOpen() && logOf(2)->lastKey() + 15 > now);
    if(sh->phase == 1){            // dead sectors stay: every log must go on, Current within deadLog minutes, the others within deadOther
      if(live || clockWait) sh->liveAt = t; if((live && his) || clockWait) sh->hisAt = t; if((live && whole) || clockWait) sh->wholeAt = t;
      auto stuck = [&](uint64_t at, double minutes){ return t > std::max(at,sh->phaseAt) + uint64_t(minutes*60000); };
      const char* what = stuck(sh->liveAt,deadLog) ? "DEAD_STOPS_LOG" : stuck(sh->hisAt,deadOther) ? "DEAD_STOPS_HIS" : stuck(sh->wholeAt,deadOther) ? "DEAD_STOPS_INT" : nullptr;
      if(what) violation(halfMade(what[11] == 'I') ? "HALFMADE_DIR" : what,"dead sectors stay, and %s has no new rows for %.0f min",logName[what[11] == 'L' ? 0 : what[11] == 'H' ? 1 : 2],what[11] == 'L' ? deadLog : deadOther);
      if(what || ((clockWait || (live && his && whole)) && t > std::max(sh->phaseAt + 60000,sh->dwell))){ sh->phase = 2; sh->phaseAt = t; }
    }
    if(sh->phase == 2){ for(int i=0;i<sh->nf;++i) sh->f[i].until = std::min(sh->f[i].until,simNow()); sh->over = true; sh->failMeta = 0; conditions(); sh->phase = 3; sh->phaseAt = t; }
    if(sh->phase == 3){
      if(live && !sh->resume) sh->resume = (t - sh->phaseAt)/1000.0 + 0.001;
      if((live && his && whole && t > sh->phaseAt + 70000) || (clockWait && t > sh->phaseAt + 70000) || t > sh->phaseAt + 65*60000){
        if(!live && !clockWait) violation(halfMade(false) ? "HALFMADE_DIR" : "NOT_LOGGING","healthy card for 65 min and no current rows (last %lds ago, open %d)",long(now)-long(Current_log.lastKey()),Current_log.isOpen());
        else if(!clockWait && !his) violation("HISTORY_STUCK","healthy card for 65 min, History %lds behind (open %d)",long(now)-long(History_log.lastKey()),History_log.isOpen());
        else if(!clockWait && !whole) violation(halfMade(true) ? "HALFMADE_DIR" : "INTEGRATION_STUCK","healthy card for 65 min, Net behind");
        if(sh->resume > maxStop) violation("SLOW","logging again after %.0fs",sh->resume); else if(sh->resume > 120) violation("slow>2min","logging again after %.0fs",sh->resume);
        audit();
        sh->phase = 4; sh->phaseAt = t; sh->elapsed += 5000; sh->power = oneIn(2); IotaLog::syncAll(); sh->powered += hostMillis/1000.0; excuse(); leave(0);     // clean restart, healthy card
      }
    }
    if(sh->phase == 4 && t > sh->phaseAt + 150000){ audit(); sh->phase = 5; leave(0); }
    if(++ticks > 20000000) { violation("HANG","ticks"); sh->phase = 5; leave(0); }
  }
}

static bool isolatedBoot(){
  fflush(nullptr); pid_t child = fork();
  if(!child){ alarm(verbose ? 600 : 120); if(TEST_PROTECT()){ start(); Boot::begin(Boot::PowerOn,"warp"); sampling = RTCrunning = false; boot(); } _exit(78); }
  int st; while(waitpid(child,&st,0) < 0 && errno == EINTR);
  if(WIFEXITED(st) && WEXITSTATUS(st) == 0) return true;
  violation("CRASH","boot %d ended with status %x",sh->boots,st);
  return false;
}
static void runSeed(uint32_t seed){
  seedNo = seed; memset(sh,0,offsetof(Shared,row)); memset(sh->row,0,sizeof sh->row); memset((char*)sh + offsetof(Shared,rows),0,sizeof *sh - offsetof(Shared,rows));
  sh->cutSkip = -1; for(auto& d : sh->last) for(auto& l : d) l = {-1,0,0};
  draw(seed);
  if(!(mask & KeepReader)) cfg.reader = false;
  if(!(mask & KeepNet)) cfg.intl = 0;
  if(!(mask & KeepCost)) cfg.readCost = 0;
  if(!(mask & KeepSlow)) cfg.slow = false;
  if(!(mask & KeepPersist)) cfg.persist = false;
  if(!(mask & KeepSize)) for(int i=0;i<sh->nEv;++i) if(sh->ev[i].kind == Bad) sh->ev[i].n = 1;
  if(verbose){ printf("seed %u: Current shape %d rows=%u cap=%u turn/pad=%u, History %d rows=%u pad=%u cap=%u lag=%u, Net %d rows=%u cap=%u, %s, readCost=%u slow=%d persist=%d\n",seed,cfg.cur,cfg.curRows,cfg.curCap,cfg.turn,cfg.his,cfg.hisRows,cfg.hisPad,cfg.hisCap,cfg.hisLag,cfg.intl,cfg.netRows,cfg.netCap,cfg.family,cfg.readCost,cfg.slow,cfg.persist);
    for(int i=0;i<sh->nEv;++i) if(mask >> i & 1) show(sh->ev[i],i); }
  Disk a, b; disks[0] = &a; disks[1] = &b;
  while(sh->phase < 5 && sh->boots < 60){
    const int before = sh->boots; const uint64_t e0 = sh->elapsed; const double p0 = sh->powered;
    if(!isolatedBoot()) break;
    if(sh->phase < 4 && sh->cutOff){            // a cut or reset: the time off isn't metered
      sh->powered = p0 + (sh->elapsed - e0)/1000.0; sh->excuse[sh->excuses++ % 256] = uint32_t(sh->elapsed/1000); if(sh->nOff < 64) sh->off[sh->nOff++] = {sh->elapsed,sh->elapsed + sh->cutOff}; sh->elapsed += sh->cutOff; sh->cutOff = 0;
    }
    if(verbose) printf("  -- boot %d ended at %.1fs phase %d\n",before+1,sh->elapsed/1000.0,sh->phase);
  }
  if(sh->boots >= 60) violation(RawFat{a.fd}.halfMade(false) ? "HALFMADE_DIR" : "RESTART_LOOP","%d boots",sh->boots);
}
static bool has(const char* cls){ for(int i=0;i<sh->nv;++i) if(!strcmp(sh->v[i].cls,cls)) return true; return false; }
}
int main(int argc, char** argv){
  using namespace MC;
  setvbuf(stdout,nullptr,_IOLBF,0);
  UNITY_BEGIN();
  sh = (Shared*)mmap(nullptr,sizeof *sh,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
  if(getenv("MC_MAXLOSS")) maxLossAllowed = atof(getenv("MC_MAXLOSS"));
  if(getenv("MC_INTLOSS")) intLoss = atof(getenv("MC_INTLOSS"));
  if(getenv("MC_MAXSTOP")) maxStop = atof(getenv("MC_MAXSTOP"));
  if(getenv("MC_DEAD")) sscanf(getenv("MC_DEAD"),"%lf,%lf",&deadLog,&deadOther);
  if(getenv("MC_WAIT")) sscanf(getenv("MC_WAIT"),"%lf,%lf,%d",&waitShort,&waitLong,&shortRows);
  if(getenv("MASK")) mask = strtoull(getenv("MASK"),nullptr,16);
  if(argc > 2 && !strcmp(argv[1],"-r")){
    verbose = 1 + (getenv("VV") != nullptr); runSeed(atoi(argv[2]));
    for(int i=0;i<sh->nv;++i) printf("FAIL seed=%s %s: %s\n",argv[2],sh->v[i].cls,sh->v[i].text);
    printf("loss=%.0f resume=%.0f asides=%d/%d/%d restarts=%d remounts=%d longest=%u unsaved=%.0f\n",sh->worst,sh->resume,sh->asides[0],sh->asides[1],sh->asides[2],sh->restarts,sh->remounts,sh->longest,sh->unsaved);
    return 0;
  }
  if(argc > 3 && !strcmp(argv[1],"-s")){
    const uint32_t seed = atoi(argv[2]); uint64_t m = mask; runSeed(seed); const int n = sh->nEv; m &= ((1ull << n) - 1) | 63ull << 58;
    if(!has(argv[3])){ printf("seed %u doesn't show %s\n",seed,argv[3]); return 1; }
    for(bool again = true; again; ){ again = false; for(int i=0;i<64;++i) if(m >> i & 1){ mask = m & ~(1ull << i); runSeed(seed); if(has(argv[3])){ m = mask; again = true; } } }
    mask = m; runSeed(seed); char text[220] = ""; for(int i=0;i<sh->nv;++i) if(!strcmp(sh->v[i].cls,argv[3])) strcpy(text,sh->v[i].text);
    printf("MIN seed=%u mask=%llx %s: %s\n",seed,(unsigned long long)m,argv[3],text);
    printf("    %s; Current shape %d rows=%u cap=%u turn/pad=%u; History %s rows=%u pad=%u cap=%u lag=%u; Net %d rows=%u pad=%u cap=%u; readCost=%u reader=%d persist=%d\n",cfg.family,cfg.cur,cfg.curRows,cfg.cur==4?year:cfg.curCap,cfg.turn,cfg.his?"yes":"no",cfg.hisRows,cfg.hisPad,cfg.hisCap,cfg.hisLag,cfg.intl,cfg.netRows,cfg.netPad,cfg.netCap,cfg.readCost,cfg.reader,cfg.persist);
    draw(seed); if(!(m & KeepSize)) for(int i=0;i<n;++i) if(sh->ev[i].kind == Bad) sh->ev[i].n = 1;
    for(int i=0;i<n;++i) if(m >> i & 1) show(sh->ev[i],i);
    return 0;
  }
  const uint32_t from = argc > 1 ? atoi(argv[1]) : 1, count = argc > 2 ? atoi(argv[2]) : 1;
  uint64_t tot[Kinds] = {}, writes = 0, reads = 0, bad = 0, healed = 0, notes = 0, served = 0, boots = 0, rows = 0; double hours = 0, lost = 0; uint32_t longest = 0, shapes[7] = {}, evs = 0;
  for(uint32_t s = from; s < from + count; ++s){
    runSeed(s);
    for(int i=0;i<sh->nv;++i) printf("FAIL seed=%u %s: %s\n",s,sh->v[i].cls,sh->v[i].text);
    printf("SEED %u %s shape=%d ev=%d loss=%.0f resume=%.0f aside=%d/%d/%d rst=%d rm=%d longest=%u unsaved=%.0f hours=%.2f\n",s,cfg.family,cfg.cur,sh->nEv,sh->worst,sh->resume,sh->asides[0],sh->asides[1],sh->asides[2],sh->restarts,sh->remounts,sh->longest,sh->unsaved,sh->elapsed/3.6e6);
    for(int k=0;k<Kinds;++k){ tot[k] += sh->cnt[k]; evs += sh->cnt[k]; }
    writes += sh->writes; reads += sh->reads; bad += sh->badReads; healed += sh->healed; notes += sh->unreadableNotes; served += sh->served; boots += sh->boots; rows += sh->rows; hours += sh->elapsed/3.6e6; ++shapes[cfg.cur]; longest = std::max(longest,sh->longest); lost += sh->unsaved;
  }
  printf("TOTAL seeds=%u events=%u hours=%.0f boots=%llu rows=%llu writes=%llu reads=%llu badReads=%llu healed=%llu stepped=%llu served=%llu shapes=%u/%u/%u/%u/%u/%u/%u unsavedSeconds=%.0f",count,evs,hours,(unsigned long long)boots,(unsigned long long)rows,(unsigned long long)writes,(unsigned long long)reads,(unsigned long long)bad,(unsigned long long)healed,(unsigned long long)notes,(unsigned long long)served,shapes[0],shapes[1],shapes[2],shapes[3],shapes[4],shapes[5],shapes[6],lost);
  for(int k=0;k<Kinds;++k) printf(" %s=%llu",kindName[k],(unsigned long long)tot[k]); puts("");
}
