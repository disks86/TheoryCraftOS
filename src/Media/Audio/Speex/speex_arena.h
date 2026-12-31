#pragma once
#include <stdint.h>

// A bump allocator for one Speex encoder or decoder state. The state is
// released as a whole when the caller releases the arena.
struct SpeexArena {
  uint8_t* base;
  uint32_t size;
  uint32_t used;
};

void* speex_arena_alloc(SpeexArena* arena, int size);
