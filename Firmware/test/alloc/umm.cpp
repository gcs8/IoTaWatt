#ifdef IOTA_TEST_UMM
// MIT, Ralph Hempel; see THIRD-PARTY-NOTICES.md. Include the pinned core
// sources unchanged, bypassing only the SDK-facing public header.
#include "host_alloc.h"
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <math.h>
#include <string.h>

alignas(8) static unsigned char storage[Alloc::arenaBytes];
extern "C" uint32_t sqrt32(uint32_t n){ return uint32_t(sqrt(n)); }
#define UMM_CFGFILE <umm_host.h>
#define UMM_MALLOC_H
// Load the port definitions first so dbglog.h wins over the SDK UART
// formatter, which assumes 32-bit pointers and size_t.
extern "C" {
#include <umm_malloc_cfg.h>
#include <umm_local.h>
}
#include <umm_malloc.cpp>
static_assert(sizeof(umm_block) == 8);
#endif