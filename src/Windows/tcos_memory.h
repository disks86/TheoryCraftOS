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

/* memcpy, memmove and memset for the system DLLs that import no C library (built -ffreestanding -fno-builtin: the compiler calls these for every copy or fill
 * it cannot do inline, and the DLLs' own code calls them for every buffer they move). Included once by each such DLL; the definitions are the DLL's own.
 *
 * On x86 they are the string instructions: `rep movsb` / `rep stosb` move a cache line a cycle or so on every CPU of the last decade (ERMSB), where the byte
 * loops these replace moved a byte - Direct3D 12's upload copies alone were a seventh of a game's frame. Elsewhere a byte loop (the compiler is kept from
 * making it a call of itself: -fno-tree-loop-distribute-patterns). */
#ifndef TCOS_MEMORY_H
#define TCOS_MEMORY_H

#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dest, const void *source, size_t n) {
#if defined(__i386__) || defined(__x86_64__)
  void *d = dest;
  const void *s = source;
  __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
#else
  unsigned char *d = dest;
  const unsigned char *s = source;
  while (n--) *d++ = *s++;
#endif
  return dest;
}

void *memmove(void *dest, const void *source, size_t n) {
  const uintptr_t d0 = (uintptr_t)dest, s0 = (uintptr_t)source;
  if (d0 == s0 || n == 0) return dest;
#if defined(__i386__) || defined(__x86_64__)
  if (d0 < s0 || d0 - s0 >= n) {
    /* (the destination starts before the source, or past its end: a forward copy never overwrites what it has still to read) */
    void *d = dest;
    const void *s = source;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  } else {
    /* (the destination overlaps the source's end: backwards, from the last byte; the direction flag is set for the copy alone) */
    unsigned char *d = (unsigned char *)dest + n - 1;
    const unsigned char *s = (const unsigned char *)source + n - 1;
    __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(d), "+S"(s), "+c"(n) : : "memory", "cc");
  }
#else
  unsigned char *d = dest;
  const unsigned char *s = source;
  if (d0 < s0) { while (n--) *d++ = *s++; }
  else { d += n; s += n; while (n--) *--d = *--s; }
#endif
  return dest;
}

void *memset(void *dest, int value, size_t n) {
#if defined(__i386__) || defined(__x86_64__)
  void *d = dest;
  __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(value) : "memory");
#else
  volatile unsigned char *d = dest;
  while (n--) *d++ = (unsigned char)value;
#endif
  return dest;
}

#endif
