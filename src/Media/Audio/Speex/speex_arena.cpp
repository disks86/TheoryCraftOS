/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Bump allocator for the fixed-point Speex reference port (libspeex, BSD-3-Clause, see the copyright headers in
// this directory). Each encoder or decoder state owns one arena so it can be created and destroyed without locking.
#include "Media/Audio/Speex/speex_arena.h"
#include <string.h>

void* speex_arena_alloc(SpeexArena* arena, int size) {
  if (!arena || size <= 0) return nullptr;
  const uint32_t bytes = static_cast<uint32_t>(size);
  const uint32_t count = (bytes + 15u) & ~15u;
  if (count < bytes || count > arena->size - arena->used) return nullptr;
  void* memory = arena->base + arena->used;
  arena->used += count;
  memset(memory, 0, bytes);
  return memory;
}
