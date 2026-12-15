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
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulKernel.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::aie {

// How the array multiplies. Each column has two lanes: a stream from host memory to one compute tile and one back, so that the 16 lanes of an XDNA 2 use
// all of the array's memory bandwidth, which is what limits a multiplication by a large matrix. Every lane has its own rows of A and gets all of B.
//
// A is cut into strips of kDepth columns, and the sums of each strip are given separately (the assistant scales each strip by itself). One run does up to
// kMostStrips strips.
constexpr uint32_t kColumns = 8, kLanesPerColumn = 2, kLanes = kColumns * kLanesPerColumn;

struct MatmulRun {
  static constexpr uint32_t kMostStrips = 64, kMostTilesPerLane = 1024;
  MatmulKernel kernel;
  uint32_t tiles = 0;   // of kernel.kRows rows each
  uint32_t strips = 0;  // of kernel.kDepth columns of A each

  constexpr bool valid() const { return kernel.valid() && tiles != 0 && tiles <= kLanes * kMostTilesPerLane && strips != 0 && strips <= kMostStrips; }
  constexpr uint32_t lane_tiles(uint32_t lane) const { return tiles / kLanes + (lane < tiles % kLanes); }
  constexpr uint32_t lane_first(uint32_t lane) const { return lane * (tiles / kLanes) + (lane < tiles % kLanes ? lane : tiles % kLanes); }
  constexpr uint32_t lane_of(uint32_t tile) const {
    const uint32_t each = tiles / kLanes, longer = tiles % kLanes, in_longer = longer * (each + 1);
    return tile < in_longer ? tile / (each + 1) : longer + (tile - in_longer) / each;  // (with each == 0 all tiles are in the longer lanes)
  }

  // The three arguments of a run: the packed A, the lane headers with the packed Bs, and the sums.
  static constexpr uint32_t kArgumentA = 0, kArgumentB = 1, kArgumentC = 2, kArguments = 3;
  constexpr uint64_t tile_index(uint32_t strip, uint32_t tile) const {
    const uint32_t lane = lane_of(tile);
    return uint64_t{lane_first(lane)} * strips + uint64_t{strip} * lane_tiles(lane) + (tile - lane_first(lane));
  }
  constexpr uint64_t a_offset(uint32_t strip, uint32_t tile) const { return tile_index(strip, tile) * kernel.kObjectBytes; }
  constexpr uint64_t a_size() const { return uint64_t{tiles} * strips * kernel.kObjectBytes; }
  constexpr uint64_t b_stride() const { return uint64_t{kernel.b_objects()} * kernel.kObjectBytes; }
  constexpr uint64_t b_offset(uint32_t strip) const { return uint64_t{kLanes} * kernel.kObjectBytes + strip * b_stride(); }
  constexpr uint64_t b_size() const { return b_offset(strips); }
  constexpr uint64_t c_offset(uint32_t strip, uint32_t tile) const { return tile_index(strip, tile) * kernel.c_bytes(); }
  constexpr uint64_t c_size() const { return uint64_t{tiles} * strips * kernel.c_bytes(); }
};

// The PDI that sets the array up for a kernel: the same for every matrix.
[[nodiscard]] bool build_matmul_array(allocators::IAllocator& allocator, const MatmulKernel& kernel, ByteBuffer& pdi);
// The instructions of one run.
[[nodiscard]] bool build_matmul_instructions(allocators::IAllocator& allocator, const MatmulRun& run, ByteBuffer& out);

// Puts a tile of A into the kernel's order: up to kRows rows of up to kDepth bytes, `stride` bytes apart in `rows`. What is missing is zero. False when
// `rows` or `out` (kObjectBytes) is too small.
[[nodiscard]] bool pack_a_tile(ArrayView<const int8_t> rows, uint32_t row_count, uint32_t depth, uint64_t stride, ByteView out);
// The same for a strip's B: `columns` columns of `depth` bytes each, one column after another, `stride` apart (B by columns, A by rows: both are the
// vectors that get multiplied). `out` is kernel.b_objects() * kObjectBytes long.
[[nodiscard]] bool pack_b(const MatmulKernel& kernel, ArrayView<const int8_t> columns_data, uint32_t columns, uint32_t depth, uint64_t stride, ByteView out);
// The lane headers at the start of argument B.
[[nodiscard]] bool pack_headers(const MatmulRun& run, ByteView out);
// Where the sum for a row and a column is in a tile's C, counted in sums.
constexpr uint32_t c_index(const MatmulKernel& kernel, uint32_t row, uint32_t column) {
  constexpr uint32_t b = MatmulKernel::kBlock;
  const uint32_t pair = kernel.columns == b ? 1 : 2;
  return (((column / b / pair) * (MatmulKernel::kRows / b) + row / b) * pair + column / b % pair) * b * b + row % b * b + column % b;
}

}  // namespace hardware::aie
