// Shared definitions for the Theora decoder port (libtheora, BSD-3-Clause, Copyright (c) Xiph.Org Foundation).
// The original files stay close to upstream; allocation goes through the caller's allocator and libc string calls become builtins.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "Allocators/IAllocator.hpp"

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

typedef struct ogg_packet {
  const unsigned char* packet;
  long bytes;
  long b_o_s;
  long e_o_s;
  ogg_int64_t granulepos;
  ogg_int64_t packetno;
} ogg_packet;

namespace theora_port {

inline void* malloc_bytes(allocators::IAllocator* a, size_t n) {
  if (!a || n == 0) return nullptr;
  void* p = a->allocate(n);
  return p;
}

inline void* calloc_bytes(allocators::IAllocator* a, size_t count, size_t size) {
  if (!a || count == 0 || size == 0) return nullptr;
  if (count > (~size_t{0}) / size) return nullptr;
  void* p = a->allocate(count * size);
  if (p) __builtin_memset(p, 0, count * size);
  return p;
}

inline void free_bytes(allocators::IAllocator* a, const void* p) {
  if (a && p) a->deallocate(const_cast<void*>(p));
}

inline void* aligned_malloc(allocators::IAllocator* a, size_t n, size_t align) {
  if (!a || n == 0 || align == 0 || (align & (align - 1)) != 0) return nullptr;
  return a->allocate_aligned(n, align);
}

inline void aligned_free(allocators::IAllocator* a, const void* p) {
  if (a && p) a->deallocate(const_cast<void*>(p));
}

}  // namespace theora_port

inline int theora_abs(int v) { return v < 0 ? -v : v; }

using namespace theora_port;
