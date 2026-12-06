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

#pragma once
#include <stddef.h>

// Cache-line sizes for data layout (see "Cache-friendly code" in CLAUDE.md). Use these instead of spelling 64 or 128 in a file.
//
// The values are fixed for every target rather than taken from std::hardware_{constructive,destructive}_interference_size: those
// differ between compilers and compiler versions (GCC gives 256 for destructive on AArch64), and GCC warns that they are not ABI
// stable, while a structure's layout here must be the same in the kernel, the host tests and every build.

// The line size of current x86-64 cores and of most ARM, RISC-V and LoongArch cores. Use it to keep data that is used together in one
// line (alignas for a structure read as a unit, static_assert that a hot structure fits), and as the step of cache maintenance on
// targets whose smallest data line is 64 bytes. Memory the allocators hand out for metadata is aligned to this, not to more.
inline constexpr size_t kCacheLineBytes = 64;

// The distance that keeps data written by different cores from false sharing: 128 bytes, because some ARM cores (Apple M-series,
// some Neoverse parts) have 128-byte lines and x86 cores prefetch the adjacent line in pairs. Use it for per-CPU slots, queue heads
// and tails and lock words that different cores write. An object aligned to it must live in static storage or in memory allocated
// with that alignment.
inline constexpr size_t kCacheLineSeparation = 128;

static_assert((kCacheLineBytes & (kCacheLineBytes - 1)) == 0, "the cache-line size must be a power of two");
static_assert((kCacheLineSeparation & (kCacheLineSeparation - 1)) == 0, "the separation must be a power of two");
static_assert(kCacheLineSeparation % kCacheLineBytes == 0, "the separation must be a whole number of lines");

// Rounds `bytes` up to a whole number of lines. `bytes` must be at most SIZE_MAX - (kCacheLineBytes - 1).
constexpr size_t cache_line_round_up(size_t bytes) { return (bytes + (kCacheLineBytes - 1)) & ~(kCacheLineBytes - 1); }

// The start of the line holding `address`.
constexpr size_t cache_line_round_down(size_t address) { return address & ~(kCacheLineBytes - 1); }
