// Port boundary for core 3.1.2 umm_malloc_cfg.h (UMM_CFGFILE). One DRAM
// heap, default best fit and realloc policy. No ISR or flash on the host.
#define UMM_NUM_HEAPS 1
#define UMM_HEAP_DRAM 0
#define UMM_INFO 1
#define UMM_STATS 1
#define UMM_MALLOC_CFG_HEAP_ADDR storage
#define UMM_MALLOC_CFG_HEAP_SIZE sizeof(storage)
#define DEBUG_ESP_OOM // keep the umm_* names instead of aliasing libc
static inline void ets_uart_printf(const char*, ...) {}
#define ICACHE_FLASH_ATTR
#define xt_rsil(level) 0
#define xt_wsr_ps(saved) ((void)(saved))
#define ets_memcpy memcpy
#define ets_memmove memmove
#define ets_memset memset
#define strlen_P strlen
#define strcpy_P strcpy
#define ets_vprintf(putc, fmt, args) 0