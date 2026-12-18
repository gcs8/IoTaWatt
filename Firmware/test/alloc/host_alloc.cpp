#include "host_alloc.h"
#include <cstdlib>

extern "C" {
void* __real_malloc(size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
}

namespace Alloc {
static Scope* active;
Scope::Scope(Counter& c, size_t k, size_t n) : counter(c), kth(k), limit(n){
  if(active) std::abort(); // overlapping counters would silently miss calls
  c.last = c.lastBytes = 0;
  active = this;
}
Scope::~Scope(){ active = nullptr; }

#ifdef IOTA_TEST_UMM
extern "C" {
void umm_init();
void* umm_realloc(void*, size_t);
void umm_free(void*);
size_t umm_free_heap_size();
size_t umm_max_block_size();
int umm_fragmentation_metric();
}

// One real UMM allocation of exactly the requested size per live object.
// Keep payloads on ASan's heap: UMM's 4-byte alignment is insufficient on
// the host. No padding charged to the device and no lost ASan red zones.
struct Pair { uintptr_t key; void* block; };
static Pair live[arenaBytes / 8]; // upper bound: one 8-byte UMM block each
static size_t used;
static bool arena;
Arena::Arena(){
  if(arena || used) std::abort(); // never reset a heap with live pointers
  umm_init();
  arena = true;
}
Arena::~Arena(){ arena = false; }
size_t Arena::freeBytes() const { return umm_free_heap_size(); }
size_t Arena::maxBlock() const { return umm_max_block_size(); }
int Arena::fragmentation() const { return umm_fragmentation_metric(); }

// Invert the address so the bookkeeping table isn't a LeakSanitizer root.
static uintptr_t key(void* p){ return ~reinterpret_cast<uintptr_t>(p); }
static size_t find(void* p){
  if(p) for(size_t i = 0; i < used; ++i) if(live[i].key == key(p)) return i;
  return used;
}
#endif

static void release(void* p){
#ifdef IOTA_TEST_UMM
  size_t i = find(p);
  if(i < used){
    umm_free(live[i].block);
    live[i] = live[--used];
  }
#endif
  __real_free(p);
}

static void* resize(void* p, size_t n){
#ifdef IOTA_TEST_UMM
  size_t i = find(p);
  if(arena || i < used){
    // umm_realloc(nullptr, n) calls umm_malloc. A failed growth keeps both
    // the old reservation and the host pointer intact.
    void* block = umm_realloc(i < used ? live[i].block : nullptr, n);
    if(!block) return nullptr;
    void* host = __real_realloc(p, n);
    if(!host) std::abort(); // host unavailable even for a <=30 KiB payload
    if(i == used) ++used;
    live[i] = {key(host), block};
    return host;
  }
#endif
  return p ? __real_realloc(p, n) : __real_malloc(n);
}

static void* allocate(void* p, size_t n){
  if(!n){ release(p); return nullptr; }
  if(!active) return resize(p, n);
  auto& c = active->counter;
  ++c.total;
  ++c.last;
  c.lastBytes = n;
  void* result = c.last == active->kth || n > active->limit ? nullptr : resize(p, n);
  if(!result) ++c.failures;
  return result;
}

// Core 3.1.2 abi.cpp calls __unhandled_exception("OOM") on nonzero
// throwing-new failures. Record the panic before unwinding to the test.
static void* checked(size_t n){
  if(!n){
    // Core abi.cpp excludes zero from the panic path. Supply a non-null
    // host token for C++ without consuming a device allocation or fault.
    if(void* p = __real_malloc(1)) return p;
    throw std::bad_alloc{};
  }
  if(void* p = allocate(nullptr, n)) return p;
  if(active){
    ++active->counter.panics;
    active->counter.panicBytes = n;
  }
  throw Panic{};
}
}

extern "C" void* __wrap_malloc(size_t n){ return Alloc::allocate(nullptr, n); }
extern "C" void* __wrap_realloc(void* p, size_t n){ return Alloc::allocate(p, n); }
extern "C" void __wrap_free(void* p){ Alloc::release(p); }

void* operator new(size_t n){ return Alloc::checked(n); }
void* operator new[](size_t n){ return Alloc::checked(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return Alloc::allocate(nullptr, n); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return Alloc::allocate(nullptr, n); }
void operator delete(void* p) noexcept { Alloc::release(p); }
void operator delete[](void* p) noexcept { Alloc::release(p); }
void operator delete(void* p, size_t) noexcept { Alloc::release(p); }
void operator delete[](void* p, size_t) noexcept { Alloc::release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { Alloc::release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { Alloc::release(p); }