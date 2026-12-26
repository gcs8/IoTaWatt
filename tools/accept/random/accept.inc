// Acceptance tool. Drives the firmware's own IotaLog on the real SdFat through scripts of failing and returning sectors.
// One process per boot; a power cut ends the process at the n-th card write. Truth lives in shared memory. See README.md.
enum Op { DIE, DIEM, BACK, BACKM, REMOUNT, RESTART, OPEN, ROWS, CLOCK, WAIT, END };   // DIE a,n: n sectors from newest+a. DIEM: from the first given-up row + a rows
enum How { hHeals, hTakes, hDrops, hRefuses, hReverts, hMixed, hWays };
static const char* const hows[] = {"heals","takes, unreadable","drops","refuses","reverts later","first heals, others drop"};
struct Step1 { int op, a, n; };
struct Bad { uint32_t s; bool unread, wrote, on, quiet; double since; uint8_t old[512]; };
constexpr int MaxRows = 2600;
struct Truth { uint8_t b[256]; uint32_t key; double wh; char st; };            // st: 0 never, 'A' acknowledged, 'G' given up, 'X' lost by the card itself, 'S' not part of the log (images)
struct Sh {
  Step1 ops[60]; int n, pc, left; int how, size, step, days, pre; char path[40]; double wall, metered, ram; int ring[8], at[8], slots[8], last[8], top[8], gen, mark;
  Bad bad[90]; int nBad; bool armed, booted, done; int cutAt, cutKind, writes, flaky, failed; bool wasCut; double lastAck, clock;
  int held, heldLast, setting; int over, behind, gave, early, asides, asideReadable, high, low, boots, stuck; double finalWh; Truth t[8][MaxRows]; char note[200]; int openAt; double openAfter; bool image;
};
static Sh* S; static int aFd; static double (*unsaved)();                        // Wh that only RAM has
static uint32_t aNow(){ return epoch + uint32_t(S->wall); }
static Bad* badAt(uint32_t s){ for(int i=0;i<S->nBad;++i) if(S->bad[i].on && S->bad[i].s == s) return &S->bad[i]; return nullptr; }
static uint32_t aSec(int g, int i){ return S->at[g] + (S->ring[g] ? i % S->ring[g] : i)*S->size/512; }
static bool aBad(uint32_t s){ auto b = badAt(s); if(b && b->quiet){ b->quiet = b->on = false; return false; } if(!b || !b->unread) return false; if(S->flaky >= 0 && S->wall - b->since >= 600 && S->failed++ == S->flaky) for(int i=0;i<S->nBad;++i) if(S->bad[i].on){ S->bad[i].unread = false; S->bad[i].quiet = true; } return true; }   // kind 3: this read still fails, the next one doesn't
static bool unhold(){ if(!S->held) return false; S->last[S->gen] = S->heldLast; S->held = 0; return true; }   // reopened, restarted or cut before a row: the rows are still the log's end
static void onCard(){ unhold(); for(int g=0;g<=S->gen;++g) for(int i=std::max(0,S->last[g]-40);i<=S->last[g];++i){ Truth& t = S->t[g][i]; if(t.st != 'A' || !S->at[g] || aSec(g,i) != aSec(g,S->last[g])) continue; uint8_t b[256]; const int R = S->ring[g]; pread(aFd,b,S->size,off_t(S->at[g])*512 + off_t(R ? i % R : i)*S->size); if(memcmp(b,t.b,S->size)){ t.st = 'C'; } } int& l = S->last[S->gen]; while(l > 0 && S->t[S->gen][l].st == 'C') --l; }
static void giveUpBy(Bad* b, uint32_t s, const uint8_t* src){
  // Writing into a sector that can't be read gives up what it held, unless the same row is written back.
  for(int g=S->gen, i=std::max(0,S->last[g]-(S->ring[g] ? S->ring[g] : MaxRows)+1); i<=S->last[g]; ++i) if(S->at[g] && S->t[g][i].st == 'A' && aSec(g,i) == s && memcmp(S->t[g][i].b,src + (S->ring[g] ? i % S->ring[g] : i)*S->size % 512,S->size)){ if(S->ring[g] && i <= S->last[g] - S->ring[g] + 70) { S->t[g][i].st = 'C'; continue; } S->t[g][i].st = 'G'; ++S->gave; if(S->wall - b->since < 600) ++S->early; }
}
static int aWrite(uint32_t s, const uint8_t* src){                                // 0 store, 1 say yes but lose it, 2 refuse
  if(S->armed && S->cutAt >= 0 && S->writes++ == S->cutAt){
    auto b = badAt(s); if(S->cutKind && !(b && b->unread && (S->how == hDrops || S->how == hRefuses || S->how == hMixed))){ if(b && b->unread){ giveUpBy(b,s,src); b->wrote = true; if(S->how == hHeals) b->on = false; if(S->how == hReverts) b->unread = false; } pwrite(aFd,src,S->cutKind == 2 ? 256 : 512,off_t(s)*512); }
    S->wasCut = true; S->ram += unsaved(); onCard(); fflush(nullptr); _exit(99); }
  auto b = badAt(s); if(b && b->quiet){ giveUpBy(b,s,src); b->quiet = b->on = false; return 0; } if(!b || !b->unread){ if(b) b->wrote = true; return 0; }
  b->wrote = true;
  giveUpBy(b,s,src);
  switch(S->how){ case hHeals: b->on = false; return 0; case hTakes: return 0; case hDrops: return 1; case hMixed: { for(int i=0;i<S->nBad;++i) if(S->bad[i].on && S->bad[i].unread && S->bad[i].s < s) return 1; b->on = false; return 0; } case hRefuses: return 2; default: b->unread = false; return 0; }
}
static void die(uint32_t s){ if(badAt(s) || S->nBad >= 90) return; Bad& b = S->bad[S->nBad++]; b.s = s; b.unread = b.on = true; b.wrote = b.quiet = false; b.since = S->wall; pread(aFd,b.old,512,off_t(s)*512); S->armed = true; }
static void back(uint32_t s){ auto b = badAt(s); if(!b) return; if(S->how == hReverts && b->wrote){ pwrite(aFd,b->old,512,off_t(s)*512); for(int i=0;i<=S->last[0];++i) if(aSec(0,i) == s && S->t[0][i].st == 'A' && memcmp(S->t[0][i].b,b->old + (S->ring[0] ? i % S->ring[0] : i)*S->size % 512,S->size)) S->t[0][i].st = 'X'; } b->on = false; }
struct SetLog : IotaLog { using IotaLog::IotaLog; void rows(uint32_t n){ _maxFileSize = n*_recordSize; } };   // any setting, not only whole days
struct Owner {
  Reader r; std::unique_ptr<SetLog> log; double tot = 0, base = 0, since = 0; bool fresh = true, have = false; uint32_t pend = 0, pendFill = 0; IotaLogRecord lastRec; double remountAt = 0; int opens = 0; bool moved = false;
  bool current() const { return S->step == 5 && S->size == 256; }
  static double truthAt(uint32_t key){ return double(key) - (epoch - 1000000); }
  void make(){ log.reset(new SetLog(S->size,S->step,S->days,S->pre)); if(!S->days) log->setDays(0); if(S->setting) log->rows(S->setting); }
  Owner(){ r.fat.image = aFd; SdMedia::phase = SdMedia::Offline; hasSD = mountSD(); make(); since = S->metered; }
  void remount(){ SdMedia::quiesce(); log->detachMedia(false); SdMedia::phase = SdMedia::Offline; hasSD = mountSD(); r.fat.discardCache(); }
  void place(int g){ SdMedia::Fat f; if(f.open(S->path,O_RDONLY)){ S->at[g] = f.firstSector(); S->slots[g] = f.fileSize()/S->size; f.close(); } }
  void aside(){ S->asides++; bool any = false; for(int i=0;i<S->nBad;++i) any |= S->bad[i].on && S->bad[i].unread; S->asideReadable += !any; if(S->gen < 7) ++S->gen; S->last[S->gen] = -1; S->ring[S->gen] = 0; moved = true; }
  bool opened(){
    { SdMedia::Fat f; uint32_t fs = 0; if(!f.open(S->path,O_RDONLY)) return false; fs = f.firstSector(); f.close(); if(S->at[S->gen] && fs != S->at[S->gen]) aside(); }
    const int g = S->gen, e = log->lastSerial(); Truth* t = S->t[g]; int& last = S->last[g]; const int shown = last; const bool again = unhold(); if(!S->openAfter) S->openAfter = S->wall; S->openAt = e - last;
    if(e >= 0){ IotaLogRecord q; if(log->readSerial(&q,e)) return false; uint8_t b[256] = {}; memcpy(b,&q,S->size);
      if(e < last){ for(int i=e+1;i<=last;++i) if(t[i].st == 'A'){ auto x = badAt(aSec(g,i)); if(x && (x->unread || x->quiet)){ t[i].st = 'G'; ++S->gave; if(S->wall - x->since < 600) ++S->early; } else { ++S->held; S->heldLast = last; } } if(S->mark < 0) S->mark = e + 1; }
      else if(e > last && e < MaxRows && t[e].st == 'G' && !memcmp(b,t[e].b,S->size)){ uint32_t top = 0; for(int i=std::max(0,e-140);i<=last;++i) if(t[i].st == 'A') top = std::max(top,t[i].key); if(top > t[e].key) ++S->high; else for(int i=last+1;i<=e;++i) if(t[i].st == 'G'){ uint8_t c[256]; const int R = S->ring[g]; pread(aFd,c,S->size,off_t(S->at[g])*512 + off_t(R ? i % R : i)*S->size); t[i].st = memcmp(c,t[i].b,S->size) ? 'C' : 'A'; } }
      else if(e > last && e < MaxRows){ memcpy(t[e].b,b,256); t[e].key = q.UNIXtime; t[e].wh = q.accum1[0]; t[e].st = 'A'; if(e > last + 1) ++S->high; }
      const int was = again ? shown : last; last = e; if(have && !fresh){ if(e > was) tot = q.accum1[0] + (tot - base); } else { tot = q.accum1[0] + (S->metered - since); if(e < was && was < MaxRows && !S->held) S->ram += std::max(0.0,t[was].wh - q.accum1[0]); } base = q.accum1[0]; lastRec = q; pend = 0; }
    else if(!have && current()){ base = tot = (S->image ? 0 : S->t[g ? g-1 : 0][std::max(0,S->last[g ? g-1 : 0])].wh); base = tot = base - std::fmod(base,60) ; tot += S->metered - since; pend = 0; }
    fresh = false; have = true; ++opens; if(log->firstSerial() > 0) S->ring[g] = log->lastSerial() + 1 - log->firstSerial(); return true;   // linear again: known at the first row
  }
  bool row(uint32_t key, double wh){
    IotaLogRecord q; q.UNIXtime = key; q.logHours = S->size == 32 ? 5000 : wh/3600; q.accum1[0] = wh; if(S->size == 256) for(int i=1;i<15;++i){ q.accum1[i] = wh*i; q.accum2[i] = -wh*i; } else q.Export = -wh;
    if(!log->write(&q,current() && log->lastSerial() >= 0 ? &lastRec : nullptr)){ const int g = S->gen, i = q.serial; if(S->held){ S->behind += S->held; ++S->low; S->held = 0; } if(i < MaxRows){ Truth& t = S->t[g][i]; if(t.st == 'A' && t.key != key){ ++S->over; if(!S->note[0]) snprintf(S->note,200,"file %d serial %d key %+ld",g,i,long(t.key)-long(epoch)); } memset(t.b,0,256); memcpy(t.b,&q,S->size); t.key = key; t.wh = wh; t.st = 'A'; S->last[g] = i; S->top[g] = std::max(S->top[g],i); } if(getenv("ACCEPT_TRACE") && atoi(getenv("ACCEPT_TRACE")) > 1 && S->armed) printf("  %6.0f ack %d %+ld\n",S->wall,i,long(key)-long(epoch)); lastRec = q; base = wh; S->lastAck = S->metered; if(i == 0 || moved || g){ if(i < 40) place(g); moved = false; } if(log->lastSerial() >= 0) S->ring[g] = log->firstSerial() > 0 ? log->lastSerial() + 1 - log->firstSerial() : 0; if(S->ring[g] && i - S->ring[g] >= 0) S->t[g][i - S->ring[g]].st = 'X'; return true; }
    return false;
  }
  int tick(){                                                                     // 5 s of the logger. Returns the rows acknowledged
    advance(5000); S->wall += 5; S->metered += 5; tot += 5; int n = 0;
    if(!SdMedia::canWrite()){ if(S->wall < remountAt) return 0; remountAt = S->wall + 60; remount(); }
    if(log->closed()){ bool q = false; const int rc = log->begin(S->path,&q); if(getenv("ACCEPT_TRACE")) printf("  %6.0f begin %d end %d\n",S->wall,rc,log->lastSerial()); if(getenv("ACCEPT_DUMP") && fabs(S->wall - atof(getenv("ACCEPT_DUMP"))) < 1){ const int R = S->ring[S->gen]; for(int i=S->last[S->gen]-24;i<=S->last[S->gen]+8;++i){ uint32_t h[2]; const int sl = R ? i % R : i; pread(aFd,h,8,off_t(S->at[S->gen])*512 + off_t(sl)*256); printf("    row %d slot %d: %s serial %u key %+ld truth %c\n",i,sl,aBad(aSec(S->gen,i)) ? "DEAD" : "ok  ",h[1],h[0] ? long(h[0]) - long(epoch) : 0L,S->t[S->gen][i].st ? S->t[S->gen][i].st : '-'); } } if(rc) return 0; if(!opened()){ log->detachMedia(false); return 0; } }
    if(!have && !opened()) return 0;
    const uint32_t now = aNow() + uint32_t(S->clock), lk = log->lastKey();
    if(current()){
      if(!pend) pend = lk && now - lk <= 600 && now > lk ? lk + 5 : now/5*5;
      if(lk && pend <= lk) pend = lk + 5;
      for(int i=0; i<130 && pend <= now; ++i){ if(!row(pend,pend + 5 > now ? tot : base)) break; pend += 5; ++n; }
    } else { uint32_t k = lk ? lk + S->step : now/S->step*S->step; for(int i=0;i<10 && k <= now;++i, k += S->step){ if(!row(k,truthAt(k))) break; ++n; } }
    return n;
  }
};
static void settle(Owner& o){ o.r.fat.discardCache(); }
static void aBoot(){
  ::reviewBad = aBad; ::reviewWrite = aWrite; static Owner* op; static Owner o; op = &o; unsaved = []{ return op->have ? op->tot - op->base : S->metered - op->since; }; ++S->boots;
  for(; S->pc < S->n; ++S->pc, S->left = -1){
    Step1& p = S->ops[S->pc]; if(getenv("ACCEPT_TRACE")) printf("  %6.0f op %d (%d,%d) last %d mark %d bad %d over %d\n",S->wall,p.op,p.a,p.n,S->last[S->gen],S->mark,int(std::count_if(S->bad,S->bad+S->nBad,[](Bad& b){ return b.on && b.unread; })),S->over); const int newest = S->last[S->gen];
    if(p.op != ROWS && p.op != OPEN && p.op != WAIT) IotaLog::syncAll();   // a fault, not a lost cache
    if(p.op == ROWS || p.op == OPEN){ if(S->left < 0) S->left = p.op == ROWS ? p.a : 0; const double t0 = S->wall; const int o0 = o.opens - (o.have && !o.log->closed()); bool ok = false;
      while(S->wall - t0 < 9000){ const int k = o.tick(); if(p.op == OPEN && o.opens > o0){ ok = true; break; } S->left -= k; if(p.op == ROWS && S->left <= 0){ ok = true; break; } }
      if(!ok) ++S->stuck; }
    else if(p.op == DIE){ const uint32_t s = aSec(S->gen,newest); const int R = S->ring[S->gen], per = 512/S->size; for(int i=0;i<p.n;++i){ int row = (newest/per + p.a + i)*per; if(!R && row >= S->slots[S->gen]) break; if(row >= 0) die(aSec(S->gen,row)); } settle(o); (void)s; }
    else if(p.op == DIEM){ if(S->mark >= 0 && !S->gen) for(int i=0;i<p.n;++i) die(aSec(0,S->mark + p.a) + i); settle(o); }
    else if(p.op == BACK){ for(int i=0;i<S->nBad;++i) if(S->bad[i].on) back(S->bad[i].s); settle(o); }
    else if(p.op == BACKM){ const uint32_t keep = S->mark < 0 ? 0 : aSec(0,S->mark + p.a); for(int i=0;i<S->nBad;++i) if(S->bad[i].on && (p.n > 0 ? S->bad[i].s - keep >= uint32_t(p.n) : S->bad[i].s - keep < uint32_t(-p.n))) back(S->bad[i].s); settle(o); }   // n > 0: all but these; n < 0: only these
    else if(p.op == REMOUNT){ o.remount(); }
    else if(p.op == CLOCK) S->clock = p.a;
    else if(p.op == WAIT){ if(S->left < 0) S->left = p.a; while((S->left -= 5) >= 0) o.tick(); }
    else if(p.op == RESTART){ ++S->pc; S->left = -1; IotaLog::syncAll(); o.r.fat.flushed(); S->ram += unsaved(); onCard(); S->wall += 7; fflush(nullptr); _exit(98); }
  }
  // The end: everything answers. Compare what is on the card with what was acknowledged.
  for(int i=0;i<600 && (!o.have || o.log->closed());++i) o.tick();
  IotaLog::syncAll(); o.r.fat.flushed(); S->finalWh = o.base;
  if(o.log->closed()) ++S->stuck;
  for(int g=0;g<=S->gen;++g) for(int i=0;i<=std::min(MaxRows-1,std::max(S->last[g],g ? -1 : MaxRows-1));++i){ Truth& t = S->t[g][i]; if(t.st != 'A' || !S->at[g]) continue; const int R = S->ring[g]; if(R && i <= S->top[g] - R) continue; uint8_t b[256]; pread(aFd,b,S->size,off_t(S->at[g])*512 + off_t(R ? i % R : i)*S->size); if(memcmp(b,t.b,S->size)){ ++S->over; if(!S->note[0]) snprintf(S->note,200,"file %d serial %d key %+ld",g,i,long(t.key)-long(epoch)); } }
  S->done = true;
}
struct Shape2 { const char* n; const char* path; int size, step, days, pre, fill; };
static const Shape2 shapes2[] = {{"Current linear",IOTA_CURRENT_LOG_PATH,256,5,0,24,500},{"Current linear odd",IOTA_CURRENT_LOG_PATH,256,5,0,24,501},{"Current ring",IOTA_CURRENT_LOG_PATH,256,5,0,24,1000},{"Current at wrap",IOTA_CURRENT_LOG_PATH,256,5,0,24,1443},{"Current before wrap",IOTA_CURRENT_LOG_PATH,256,5,0,24,1437},
  {"Current first wrap",IOTA_CURRENT_LOG_PATH,256,5,0,32,719},{"Current just wrapped",IOTA_CURRENT_LOG_PATH,256,5,0,32,723},
  {"History preformatted",IOTA_HISTORY_LOG_PATH,256,60,1,48,701},{"History linear",IOTA_HISTORY_LOG_PATH,256,60,1,0,701},{"History ring",IOTA_HISTORY_LOG_PATH,256,60,1,0,2000},{"History at wrap",IOTA_HISTORY_LOG_PATH,256,60,1,0,1444},
  {"Integration linear","/iotawatt/Net.log",32,5,0,32,500},{"Integration ring","/iotawatt/Net.log",32,5,0,32,1008},{"Integration at wrap","/iotawatt/Net.log",32,5,0,32,1445}};
struct Script { const char* n; std::vector<Step1> s; bool cuts; };
static std::vector<Script> scripts(int g){ const int per = 0; (void)per; std::vector<Script> v; auto add = [&](std::string n, std::vector<Step1> s, bool cuts=false){ s.insert(s.begin(),{{DIE,1-g,g},{RESTART,0,0},{OPEN,0,0}}); s.insert(s.end(),{{BACK,0,0},{RESTART,0,0},{ROWS,75,0},{RESTART,0,0},{ROWS,5,0},{END,0,0}}); v.push_back({strdup(n.c_str()),s,cuts}); };
  add("no new row, all back, restart",{{RESTART,0,0}},true);
  for(int n : {1,2,3,4,9}) add(std::to_string(n) + " rows, all back, restart",{{ROWS,n,0}},n == 3);
  add("H1: 2 rows, next sector back, later ones dead, remount",{{ROWS,2,0},{BACKM,2,-1},{REMOUNT,0,0},{ROWS,20,0}},true);
  add("H1 with restart",{{ROWS,2,0},{BACKM,2,-1},{RESTART,0,0},{ROWS,20,0}});
  add("H2: 14 rows, 12 unreadable for one scan, restart",{{ROWS,14,0},{DIEM,2,6},{RESTART,0,0},{OPEN,0,0},{ROWS,3,0}});
  add("H2: 14 rows, 12 unreadable for 5 s, others back",{{ROWS,14,0},{BACK,0,0},{DIEM,2,6},{RESTART,0,0},{ROWS,0,0},{BACK,0,0},{ROWS,3,0}});
  for(int c : {0,3600}) for(int m : {0,1,5,40}) add("N2, clock +" + std::to_string(c) + ", " + std::to_string(m) + " rows after",{{CLOCK,c,0},{ROWS,1,0},{CLOCK,0,0},{BACKM,0,1},{REMOUNT,0,0},{ROWS,m,0}},!c && m == 5);
  add("twice: 3 rows, 14 more die, restart, 1 row, all back",{{ROWS,3,0},{BACK,0,0},{DIE,-6,8},{RESTART,0,0},{OPEN,0,0},{ROWS,1,0}},true);
  add("twice without restart",{{ROWS,3,0},{DIE,-6,8},{REMOUNT,0,0},{OPEN,0,0},{ROWS,1,0}});
  add("restart after 6 minutes of the wait",{{ROWS,2,0}});
  return v; }
// Images: files an older firmware or damage left. rows: serial, key offset, total, state
static void aImage(int kind){ auto put = [&](int s, long key, double wh, char st){ IotaLogRecord q; q.serial = s; q.UNIXtime = key; q.logHours = S->size == 32 ? 5000 : wh/3600; q.accum1[0] = wh; if(S->size == 32) q.Export = -wh; Truth& t = S->t[0][s]; memset(t.b,0,256); memcpy(t.b,&q,S->size); t.key = key; t.wh = wh; t.st = st; const int R = S->ring[0]; pwrite(aFd,t.b,S->size,off_t(S->at[0])*512 + off_t(R ? s % R : s)*S->size); };
  const int L = S->last[0], st = S->step; const long K = S->t[0][L].key; const double H = S->t[0][L].wh; auto shift = [&](int s, long dk, double wh, char c){ put(s,S->t[0][s].key + dk,wh,c); };
  S->image = true;
  if(kind < 3){ shift(L - (kind == 0 ? 1 : kind == 1 ? 30 : 64),100L*st,S->t[0][L-(kind == 0 ? 1 : kind == 1 ? 30 : 64)].wh,'S'); return; }        // item 7
  if(kind == 3){ for(int i=0;i<4;++i) put(L-9+i,K + 750 + 5*i + (i == 3 ? 5 : 0),S->t[0][L-10].wh + 10 + i,'A'); for(int i=L-5;i<=L;++i) put(i,S->t[0][i].key,H + 2000 + i - L,'G'); S->last[0] = L - 6; return; }      // Neon A
  if(kind == 4){ put(L-9,K + 750,S->t[0][L-10].wh + 10,'A'); for(int i=1;i<=6;++i) put(L-9+i,K + 450 + 5*i,H + 2000 + i,'G'); for(int i=7;i<=9;++i) S->t[0][L-9+i].st = 'G'; S->last[0] = L - 9; return; }                // Neon B
  if(kind == 5){ for(int i=0;i<2;++i) put(L-9+i,K + 700 + st*i,S->t[0][L-10].wh + 700 + st*i,'A'); for(int i=2;i<10;++i) S->t[0][L-9+i].st = 'G'; S->last[0] = L - 8; for(int i=0;i<2;++i) die(aSec(0,L) - i); return; }      // H1 left by a73ca763
  if(kind == 6){ for(int i=0;i<14;++i) put(L-19+i,K + 700 + st*i,S->t[0][L-20].wh + 700 + st*i,'A'); for(int i=14;i<20;++i) S->t[0][L-19+i].st = 'G'; S->last[0] = L - 6; for(int i=2;i<14;++i) die(aSec(0,L-19+i)); return; } // H2 left by a73ca763
  if(kind == 7){ put(L-9,K + 700,S->t[0][L-10].wh + 700,'S'); return; }                                                      // N2 before the next row was written behind it
  if(kind == 8){ put(L-9,K + 3600,S->t[0][L-10].wh + 700,'S'); put(L-8,K + 3605,S->t[0][L-10].wh + 705,'S'); return; }        // two rows ahead of the clock
}
static const char* const images[] = {"item 7: time in the future at last-1","item 7: at last-30","item 7: at last-64","Neon A: gap before the newest row, old rows with more hours behind","Neon B: two give-ups, two steps down behind the newest row","H1 left by a73ca763","H2 left by a73ca763","N2 stray, old rows behind it","two stray rows ahead of the clock"};
static void aRunCase(const Shape2& s, const std::vector<uint8_t>& disk, const Sh& start, const char* name, const std::vector<Step1>& ops, int how, int cut, int kind, int image, long id, bool& reached){
  { static const char* one = getenv("ACCEPT_CASE"); if(one){ char me[300]; snprintf(me,300,"%s|%s|%s|%s|cut=%d.%d",s.n,image >= 0 ? "image" : "script",name,image >= 0 ? "-" : hows[how],cut,kind); if(strcmp(one,me)){ reached = cut < 200; return; } } }
  std::string nm = std::string(getenv("TMPDIR")) + "/acc-XXXXXX"; aFd = mkstemp(nm.data()); unlink(nm.c_str()); pwrite(aFd,disk.data(),disk.size(),0); ftruncate(aFd,off_t(32 + 2*513 + Clusters*64)*512);
  memcpy(S,&start,sizeof(Sh)); S->how = how; S->n = ops.size(); std::copy(ops.begin(),ops.end(),S->ops); S->pc = 0; S->left = -1; S->cutAt = kind == 3 ? -1 : cut; S->flaky = kind == 3 ? cut : -1; S->failed = 0; S->cutKind = kind; S->mark = -1; if(image >= 0) aImage(image);
  bool dead = false; int st = 0; for(int b=0;b<12 && !S->done && !dead;++b){ fflush(nullptr); pid_t c = fork(); if(!c){ alarm(20); if(TEST_PROTECT()){ Warp::start(); Boot::begin(Boot::PowerOn,"accept"); aBoot(); fflush(nullptr); _exit(0); } _exit(77); } waitpid(c,&st,0); const int x = WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st); if(x == 99){ S->cutAt = -1; S->wall += 15; } else if(x != 98 && x != 0) dead = true; }
  close(aFd); reached = kind == 3 ? S->failed > cut : S->wasCut; if(cut >= 0 && !reached) return;
  const double shortBy = S->step == 5 && S->size == 256 && !dead && S->done ? (image < 0) * (1000 + 5.0*start.last[0] + S->metered - S->finalWh) : 0;
  printf("A|%s|%s|%s|%s|cut=%d.%d|over=%d high=%d low=%d behind=%d gave=%d early=%d aside=%d readable=%d stuck=%d short=%.0f ram=%.0f boots=%d crash=%d|%s\n",s.n,image >= 0 ? "image" : "script",name,image >= 0 ? "-" : hows[how],cut,kind,S->over,S->high,S->low,S->behind,S->gave,S->early,S->asides,S->asideReadable,S->stuck,shortBy,S->ram,S->boots,int(dead || !S->done),S->note); (void)id;
}
// Random shapes (any ring size, several laps, real padding) and random scripts. One line per seed.
static const char* const settingNames[] = {"=","lower","higher"};
static void randomShape(Shape2& s, int& R, int& set, int& mode, std::mt19937& any){ auto rnd = [&](int n){ return int(any() % n); };
  const bool cur = rnd(3); R = 720 + (rnd(2) ? 2*rnd(6) : rnd(500)); mode = rnd(3) ? 0 : 1 + rnd(2); const int k = rnd(5);
  int fill = k == 0 ? 90 + rnd(R - 170) : k == 1 ? R - rnd(80) : k == 2 ? R + rnd(80) : k == 3 ? R*(1 + rnd(2)) + R - 70 + rnd(140) : R + rnd(R); while(fill > 2350) fill -= R;
  set = R; if(mode == 1){ set = max(720,R - 1 - rnd(120)); if(set == R) mode = 0; else if(fill <= R) fill = set + 1 + rnd(R - set); } if(mode == 2) set = R + 1 + rnd(3000);      // the setting was changed after the file was filled
  static char nm[90]; snprintf(nm,90,"%s R=%d set%s fill=%d",cur ? "Current" : "History",R,settingNames[mode],fill); s = {nm,cur ? IOTA_CURRENT_LOG_PATH : IOTA_HISTORY_LOG_PATH,256,cur ? 5 : 60,1,rnd(2) ? (cur ? 32 : 48) : 0,fill}; }
static void randomMain(int from, int to){
  S = (Sh*)mmap(nullptr,sizeof(Sh),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0); static Sh start; const char* show = getenv("ACCEPT_TRACE");
  for(int seed=from; seed<to; ++seed){ std::mt19937 any(seed*7919u + 5); auto rnd = [&](int n){ return int(any() % n); }; Shape2 s; int R, set, mode; randomShape(s,R,set,mode,any);
    memset(S,0,sizeof(Sh)); S->size = 256; S->step = s.step; S->days = s.days; S->pre = s.pre; strcpy(S->path,s.path); S->cutAt = -1; S->last[0] = -1; S->left = -1; S->mark = -1; S->setting = R;
    Disk* d = new Disk; aFd = d->fd; fflush(nullptr); const bool cur = s.step == 5;
    pid_t c = fork(); if(!c){ alarm(60); if(TEST_PROTECT()){ Warp::start(); Boot::begin(Boot::PowerOn,"accept"); ::reviewWrite = nullptr; static Owner o; SdMedia::mkdir("/iotawatt"); bool q; if(o.log->begin(S->path,&q)) _exit(1); o.have = true; o.fresh = false; const uint32_t k0 = (epoch - uint32_t(s.fill)*s.step)/s.step*s.step;
        for(int i=0;i<s.fill;++i){ if(!o.row(k0 + i*s.step,cur ? 1000 + 5.0*i : Owner::truthAt(k0 + i*s.step))) _exit(3); }
        IotaLog::syncAll(); o.r.fat.flushed(); o.place(0); S->metered = S->lastAck = 0; _exit(0); } _exit(77); } int st; waitpid(c,&st,0); if(st){ printf("A|%s|fill failed %d\n",s.n,st); delete d; continue; }
    std::vector<uint8_t> disk(off_t(32 + 2*513 + 40*64)*512); pread(d->fd,disk.data(),disk.size(),0); delete d; S->setting = set; memcpy(&start,S,sizeof(Sh)); bool hit;
    std::vector<Step1> v; std::string n = "r" + std::to_string(seed); char t[60]; auto add = [&](Step1 x, const char* w){ v.push_back(x); snprintf(t,60," %s(%d,%d)",w,x.a,x.n); n += t; };
    const int g = 1 + rnd(rnd(3) ? 8 : 34); add({DIE,1 - g + rnd(2)*rnd(3),g},"die"); if(!rnd(3)) add({DIE,2 + rnd(34),1 + rnd(6)},"old"); if(!rnd(4)) add({DIE,-g - rnd(20),1 + rnd(3)},"gap");
    add({rnd(3) ? RESTART : REMOUNT,0,0},"boot"); if(!rnd(4)){ add({WAIT,5*rnd(140),0},"wait"); add({RESTART,0,0},"boot"); } add({OPEN,0,0},"open");
    for(int k=0, m=2 + rnd(5); k<m; ++k) switch(rnd(9)){ case 0: add({RESTART,0,0},"boot"); break; case 1: add({REMOUNT,0,0},"remount"); break; case 2: add({BACK,0,0},"back"); break; case 3: add({BACKM,rnd(20),rnd(2) ? 1 + rnd(6) : -1 - rnd(6)},"some"); break;
      case 4: add({DIE,-rnd(12),1 + rnd(10)},"die"); add({rnd(2) ? RESTART : REMOUNT,0,0},"boot"); add({OPEN,0,0},"open"); break; default: add({ROWS,1 + rnd(rnd(3) ? 6 : 70),0},"rows"); }
    v.insert(v.end(),{{BACK,0,0},{RESTART,0,0},{ROWS,75,0},{RESTART,0,0},{ROWS,5,0},{END,0,0}}); const int how = rnd(4) ? rnd(3) ? hHeals : rnd(4) : hMixed; const int kind = rnd(4); const int cut = rnd(3) ? rnd(rnd(2) ? 12 : 70) : -1; (void)show;
    aRunCase(s,disk,start,n.c_str(),v,how,-1,0,-1,0,hit); if(cut >= 0) aRunCase(s,disk,start,n.c_str(),v,how,cut,kind,-1,0,hit); }
}
static void acceptMain(int part, int parts, int full){
  S = (Sh*)mmap(nullptr,sizeof(Sh),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0); static Sh start; long id = 0; const char* only = getenv("ACCEPT_ONLY");
  for(auto& s : shapes2){ if(only && !strstr(s.n,only)) continue; if(id++ % parts != part) continue; 
    memset(S,0,sizeof(Sh)); S->size = s.size; S->step = s.step; S->days = s.days; S->pre = s.pre; strcpy(S->path,s.path); S->cutAt = -1; S->last[0] = -1; S->left = -1; S->mark = -1;
    static Disk* d; d = new Disk; aFd = d->fd; fflush(nullptr);
    pid_t c = fork(); if(!c){ alarm(60); if(TEST_PROTECT()){ Warp::start(); Boot::begin(Boot::PowerOn,"accept"); ::reviewWrite = nullptr; static Owner o; SdMedia::mkdir("/iotawatt"); bool q; if(o.log->begin(S->path,&q)){ puts("fill: open failed"); _exit(1); } o.have = true; o.fresh = false; const uint32_t k0 = (epoch - uint32_t(s.fill)*s.step)/s.step*s.step; for(int i=0;i<s.fill;++i) if(!o.row(k0 + i*s.step,o.current() ? 1000 + 5.0*i : Owner::truthAt(k0 + i*s.step))){ printf("fill: row %d failed\n",i); _exit(1); } IotaLog::syncAll(); o.r.fat.flushed(); o.place(0); S->metered = S->lastAck = 0; _exit(0); } _exit(77); } int st; waitpid(c,&st,0); if(st){ printf("A|%s|fill failed %d\n",s.n,st); continue; }
    std::vector<uint8_t> disk(off_t(32 + 2*513 + 40*64)*512); pread(d->fd,disk.data(),disk.size(),0); delete d; memcpy(&start,S,sizeof(Sh)); bool hit;
    for(int i=0;i<(s.size == 32 ? 3 : int(sizeof images/sizeof *images));++i) aRunCase(s,disk,start,images[i],{{ROWS,75,0},{BACK,0,0},{RESTART,0,0},{ROWS,5,0},{END,0,0}},hTakes,-1,0,i,0,hit);
    const int per = 512/s.size; (void)per;
    for(int g : {1,4,31,33}) for(auto& sc : scripts(g)){ std::string n = "g" + std::to_string(g) + " " + sc.n; for(int h=0;h<hWays;++h){ auto ops = sc.s; if(!strncmp(sc.n,"restart after",13)){ ops.insert(ops.begin()+2,{{WAIT,360,0},{RESTART,0,0}}); } aRunCase(s,disk,start,n.c_str(),ops,h,-1,0,-1,0,hit);
        if(sc.cuts && (g == 4 || (full && g == 31 && h != hReverts))) for(int k=0;k<(full ? 200 : 60);++k){ aRunCase(s,disk,start,n.c_str(),ops,h,k,0,-1,0,hit); if(!hit) break; aRunCase(s,disk,start,n.c_str(),ops,h,k,1,-1,0,hit); aRunCase(s,disk,start,n.c_str(),ops,h,k,2,-1,0,hit); }
        if(sc.cuts && h == hHeals && g == 4) for(int k=0;k<60;++k){ aRunCase(s,disk,start,n.c_str(),ops,h,k,3,-1,0,hit); if(!hit) break; } } }
  }
}
