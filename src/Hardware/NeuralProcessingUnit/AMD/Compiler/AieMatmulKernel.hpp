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
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieCodeBuilder.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::aie {

// The program of one compute tile: it multiplies blocks of a matrix of signed bytes, A [rows x depth], by a block of another, B [depth x columns], into sums
// of 32 bits, C [rows x columns], as long as the array is configured.
//
// What arrives, always in objects of kObjectBytes:
//   one header object: two words, how many tiles of A each strip has (at least 1) and how many strips follow (at least 1)
//   for every strip: the B of the strip (kernel.b_objects() objects), then its tiles of A, one object each
// and for every tile of A one C leaves, c_bytes() long. Then the next header.
//
// Everything is in 8x8 blocks stored row by row. A: for each 8 of the depth, the blocks of all rows. B: for each pair of block columns, for each 8 of the
// depth, the two blocks (with one block column: one block). C: for each pair of block columns, for each block row, the two blocks.
struct MatmulKernel {
  static constexpr uint32_t kBlock = 8;
  static constexpr uint32_t kRows = 16, kDepth = 256;
  static constexpr uint32_t kObjectBytes = kRows * kDepth;  // one tile of A
  uint32_t columns = 64;                                    // 8, or a multiple of 16 up to 64

  constexpr bool valid() const { return columns == 8 || (columns != 0 && columns % 16 == 0 && columns <= 64); }
  constexpr uint32_t b_bytes() const { return kDepth * columns; }
  constexpr uint32_t b_objects() const { return (b_bytes() + kObjectBytes - 1) / kObjectBytes; }
  constexpr uint32_t c_bytes() const { return kRows * columns * 4; }
};

// The tile's data memory, as offsets in its 64 KiB: the two matrices being read and the results each have their own 16 KiB bank, so that the two load units
// and the store unit do not wait for each other.
struct TileMemory {
  static constexpr uint32_t kB = 0x0000;              // the strip's B
  static constexpr uint32_t kInput = 0x4000;          // a ring of objects the stream fills
  static constexpr uint32_t kInputObjects = 4;
  static constexpr uint32_t kOutput = 0x8000;         // a ring of results the stream empties, at steps of kObjectBytes
  static constexpr uint32_t kOutputObjects = 4;
  static constexpr uint32_t kCoreView = 0x70000;      // where the core sees its own memory
};
// The tile's locks: how many objects of each ring are free and how many hold data.
struct TileLocks {
  static constexpr uint32_t kInputFree = 0, kInputFull = 1, kOutputFree = 2, kOutputFull = 3, kCount = 4;
};
constexpr uint32_t kProgramMemoryBytes = 16384;

// Generates the program. False when out of memory or the kernel is not valid.
[[nodiscard]] bool build_matmul_program(allocators::IAllocator& allocator, const MatmulKernel& kernel, ByteBuffer& code);

}  // namespace hardware::aie
