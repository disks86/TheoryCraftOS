#ifndef OS_SUPPORT_H
#define OS_SUPPORT_H
#include <stdint.h>
#include <string.h>
static inline void* speex_alloc(int) { return nullptr; }
static inline void* speex_alloc_scratch(int) { return nullptr; }
static inline void* speex_realloc(void*, int) { return nullptr; }
static inline void speex_free(void*) {}
static inline void speex_free_scratch(void*) {}
#define SPEEX_COPY(dst, src, n) (memcpy((dst), (src), (n)*sizeof(*(dst)) + 0*((dst)-(src)) ))
#define SPEEX_MOVE(dst, src, n) (memmove((dst), (src), (n)*sizeof(*(dst)) + 0*((dst)-(src)) ))
#define SPEEX_MEMSET(dst, c, n) (memset((dst), (c), (n)*sizeof(*(dst))))
static inline void speex_warning(const char*) {}
static inline void speex_warning_int(const char*, int) {}
static inline void speex_notify(const char*) {}
static inline void _speex_putc(int, void*) {}
#define speex_fatal(str) do {} while (0)
#define speex_assert(cond) do {} while (0)
#endif
