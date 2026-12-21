#include "host_alloc.h"
#include <cstdlib>
#include <cstring>
#include <malloc.h>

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

static size_t reservations;
static bool arena;
Arena::Arena(Profile profile){
  if(arena || reservations) std::abort();
  umm_init();
  if(profile == Occupied){
    // Synthetic steady state: long-lived allocations around one freed
    // transient. UMM extents include a 4-byte header. No host payloads.
    held[0] = umm_realloc(nullptr, 2048-4);
    void* transient = umm_realloc(nullptr, 8192-4);
    held[1] = umm_realloc(nullptr, 2048-4);
    if(!held[0] || !held[1] || !transient) std::abort();
    umm_free(transient);
  }
  arena = true;
}
Arena::~Arena(){
  arena = false;
  for(void* p : held) if(p) umm_free(p);
}
size_t Arena::freeBytes() const { return umm_free_heap_size(); }
size_t Arena::maxBlock() const { return umm_max_block_size(); }
int Arena::fragmentation() const { return umm_fragmentation_metric(); }
#endif

// Every C++ payload uses ASan's malloc storage, so check the family here,
// even outside a Scope or Arena. Untracked pointers belong to C (including
// libc allocations). Keep metadata off both measured heaps and invert the
// pointer so the registry cannot hide a leak from LSan.
enum Family { C, Scalar, Array };
struct Entry { uintptr_t key; Family family; size_t alignment; void* block; Entry* next; };
static Entry* buckets[1024];
static Entry*& lookup(void* p){
  uintptr_t key = ~reinterpret_cast<uintptr_t>(p);
  Entry** link = &buckets[(key >> 4) % 1024];
  while(*link && (*link)->key != key) link = &(*link)->next;
  return *link;
}

static void release(void* p, Family family = C, size_t alignment = 0){
  if(!p) return;
  auto& link = lookup(p);
  Entry* e = link;
  if((e ? e->family : C) != family || (e && e->alignment != alignment)) std::abort();
  if(e){
#ifdef IOTA_TEST_UMM
    if(e->block){ umm_free(e->block); --reservations; }
#endif
    link = e->next;
    __real_free(e);
  }
  __real_free(p);
}

static void* resize(void* p, size_t n, Family family, size_t alignment, Entry* old = nullptr){
  void* block = nullptr;
#ifdef IOTA_TEST_UMM
  // A pre-arena allocation already owns its bytes. A shrink must not
  // suddenly need a new reservation on a possibly full test heap.
  if(n && (old || (arena && (!p || n > malloc_usable_size(p))))){
    block = umm_realloc(old ? old->block : nullptr, n);
    if(!block) return nullptr; // growth failure keeps both reservations
    if(!old) ++reservations;
  }
#endif
  // Detach before realloc can invalidate p. Keep ASan red zones and host
  // alignment without charging padding or side-table bytes to the device.
  if(old) lookup(p) = old->next;
  if(!n) n = 1; // host-only throwing-new token
  void* host = nullptr;
  if(alignment){
    if(posix_memalign(&host, alignment, n)) host = nullptr;
  } else host = p ? __real_realloc(p,n) : __real_malloc(n);
  if(!host){
    if(block) std::abort(); // UMM succeeded but the host ran out of memory
    return nullptr;
  }
  if(block || family != C){
    auto& link = lookup(host);
    if(!old) old = static_cast<Entry*>(__real_malloc(sizeof(Entry)));
    if(!old) std::abort();
    link = new(old) Entry{~reinterpret_cast<uintptr_t>(host), family, alignment, block, link};
  }
  return host;
}

static void* allocate(void* p, size_t n, Family family = C, size_t alignment = 0){
  if(!n){ release(p); return nullptr; }
  Entry* entry = p ? lookup(p) : nullptr;
  if(entry && entry->family != C) std::abort();
  if(!active) return resize(p,n,family,alignment,entry);
  auto& c = active->counter;
  ++c.total;
  ++c.last;
  c.lastBytes = n;
  // Linux ASan reports the requested payload size, not allocator padding.
  bool canFail = !p || n > malloc_usable_size(p);
  bool fail = canFail && (c.last == active->kth || n > active->limit);
  void* result = fail ? nullptr : resize(p,n,family,alignment,entry);
  if(!result) ++c.failures;
  return result;
}

static size_t panics;
size_t panicCount(){ return panics; }
static void* checked(size_t n, Family family, size_t alignment = 0){
  if(!n){
    // Core abi.cpp returns null without panic. Throwing host new must
    // supply a token, but charge neither a device block nor an attempt.
    if(void* p = resize(nullptr,0,family,alignment)) return p;
    throw std::bad_alloc{};
  }
  if(void* p = allocate(nullptr,n,family,alignment)) return p;
  ++panics;
  if(active){
    ++active->counter.panics;
    active->counter.panicBytes = n;
  }
  throw Panic{};
}
}

extern "C" void* __wrap_malloc(size_t n){ return Alloc::allocate(nullptr,n); }
extern "C" void* __wrap_realloc(void* p, size_t n){ return Alloc::allocate(p,n); }
extern "C" void __wrap_free(void* p){ Alloc::release(p); }
extern "C" void* __wrap_calloc(size_t count, size_t width){
  if(width && count > SIZE_MAX / width) return nullptr;
  void* p = Alloc::allocate(nullptr,count * width);
  return p ? memset(p,0,count * width) : nullptr;
}
extern "C" char* __wrap_strdup(const char* text){
  size_t n = strlen(text)+1;
  void* p = Alloc::allocate(nullptr,n);
  return p ? static_cast<char*>(memcpy(p,text,n)) : nullptr;
}

void* operator new(size_t n){ return Alloc::checked(n,Alloc::Scalar); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return Alloc::allocate(nullptr,n,Alloc::Scalar); }
void* operator new(size_t n, std::align_val_t a){ return Alloc::checked(n,Alloc::Scalar,size_t(a)); }
void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return Alloc::allocate(nullptr,n,Alloc::Scalar,size_t(a));
}
void operator delete(void* p) noexcept { Alloc::release(p,Alloc::Scalar); }
void operator delete(void* p, size_t) noexcept { Alloc::release(p,Alloc::Scalar); }
void operator delete(void* p, const std::nothrow_t&) noexcept { Alloc::release(p,Alloc::Scalar); }
void operator delete(void* p, std::align_val_t a) noexcept { Alloc::release(p,Alloc::Scalar,size_t(a)); }
void operator delete(void* p, size_t, std::align_val_t a) noexcept { Alloc::release(p,Alloc::Scalar,size_t(a)); }
void operator delete(void* p, std::align_val_t a, const std::nothrow_t&) noexcept { Alloc::release(p,Alloc::Scalar,size_t(a)); }
void* operator new[](size_t n){ return Alloc::checked(n,Alloc::Array); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return Alloc::allocate(nullptr,n,Alloc::Array); }
void* operator new[](size_t n, std::align_val_t a){ return Alloc::checked(n,Alloc::Array,size_t(a)); }
void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return Alloc::allocate(nullptr,n,Alloc::Array,size_t(a));
}
void operator delete[](void* p) noexcept { Alloc::release(p,Alloc::Array); }
void operator delete[](void* p, size_t) noexcept { Alloc::release(p,Alloc::Array); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { Alloc::release(p,Alloc::Array); }
void operator delete[](void* p, std::align_val_t a) noexcept { Alloc::release(p,Alloc::Array,size_t(a)); }
void operator delete[](void* p, size_t, std::align_val_t a) noexcept { Alloc::release(p,Alloc::Array,size_t(a)); }
void operator delete[](void* p, std::align_val_t a, const std::nothrow_t&) noexcept { Alloc::release(p,Alloc::Array,size_t(a)); }
