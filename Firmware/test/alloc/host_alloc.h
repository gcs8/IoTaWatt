#pragma once
#include <cstddef>
#include <cstdint>
#include <new>

// Single-threaded, like the dispatcher. One Counter per service or request.
namespace Alloc {
struct Panic : std::bad_alloc {
  const char* what() const noexcept override { return "OOM"; }
};

struct Counter {
  size_t total = 0, last = 0, failures = 0, panics = 0;
  size_t lastBytes = 0, panicBytes = 0;
  template<class Block> auto dispatch(Block& service);
};

// Count attempts, including failures, not outstanding allocations. Scope must
// end before Unity assertions (their longjmp skips C++ destructors).
struct Scope {
  Counter& counter;
  const size_t kth, limit;
  explicit Scope(Counter& c, size_t failKth = 0, size_t failAbove = SIZE_MAX);
  Scope(const Scope&) = delete;
  ~Scope();
};

template<class Block> auto Counter::dispatch(Block& service){
  Scope measure(*this);
  return service.service(&service);
}

#ifdef IOTA_TEST_UMM
constexpr size_t arenaBytes = 30 * 1024;
struct Arena {
  Arena();
  Arena(const Arena&) = delete;
  ~Arena();
  size_t freeBytes() const;
  size_t maxBlock() const;
  int fragmentation() const;
};
#endif
}