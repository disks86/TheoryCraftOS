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
#include "Utility/ArrayView.hpp"

// A compiler for Intel's NPUs with one program in mind: a kept matrix of 8-bit numbers times a few vectors. It writes what Intel's own compiler would hand to the
// NPU's firmware (a "host parsed inference"): lists of copies for the DMA engine, convolutions for the DPUs (the tiles' arrays of multipliers) and the barriers
// that order them. docs/IntelNpu.md describes the program.
//
// The matrix is cut into strips of kDepth columns and chunks of up to kChunkRows rows. One step multiplies one chunk of one strip by all vectors, as a 1x1
// convolution: the vectors are the pixels of the input, their kDepth numbers its channels, and every row is a filter whose sums are an output channel. Steps go
// round the tiles, and each tile has two sets of buffers, so that it computes one step while the next one's numbers are copied in and the last one's out.
namespace hardware::vpu {

enum class Generation : uint8_t {
  V37xx,  // Meteor Lake, Arrow Lake
  V40xx,  // Lunar Lake
};

struct MatmulShape {
  static constexpr uint32_t kDepth = 256;
  static constexpr uint32_t kChunkRows = 1024;
  static constexpr uint32_t kRowUnit = 16;   // a DPU makes output channels in groups of 16
  static constexpr uint32_t kMostVectors = 64;
  static constexpr uint32_t kMostSteps = 1u << 16;
  static constexpr uint32_t kBuffers = 2;    // sets of buffers on each tile
  static constexpr uint32_t kMostTiles = 6;
  static constexpr uint32_t kImageWidth = 4; // vectors are arranged as an image this wide, which is how the multipliers take them

  Generation generation = Generation::V37xx;
  uint32_t tiles = 1;
  uint32_t strips = 0;
  uint32_t rows = 0;     // padded to a multiple of kRowUnit
  uint32_t vectors = 0;

  // Whether a program can be made for it. Everything below is meaningful, and cannot overflow, only then.
  [[nodiscard]] bool valid() const;

  uint32_t width() const { return vectors < kImageWidth ? vectors : kImageWidth; }
  uint32_t height() const { return (vectors + kImageWidth - 1) / kImageWidth; }
  uint32_t positions() const { return width() * height(); }  // the vectors and the ones made up to fill the image's last line
  uint32_t chunks() const { return (rows + kChunkRows - 1) / kChunkRows; }
  uint32_t steps() const { return strips * chunks(); }
  uint32_t chunk_rows(uint32_t chunk) const { return rows - chunk * kChunkRows < kChunkRows ? rows - chunk * kChunkRows : kChunkRows; }

  // The matrix: [strip][row][kDepth], 8 bits each. The same for every generation and number of vectors.
  uint64_t weights_bytes() const { return uint64_t{strips} * rows * kDepth; }
  uint64_t weights_offset(uint32_t strip, uint32_t row) const { return (uint64_t{strip} * rows + row) * kDepth; }
  // The vectors: [strip][position][kDepth].
  uint64_t inputs_bytes() const { return uint64_t{strips} * positions() * kDepth; }
  uint64_t inputs_offset(uint32_t strip, uint32_t position) const { return (uint64_t{strip} * positions() + position) * kDepth; }
  // The sums: [strip][chunk][position][row of the chunk], 32 bits each. The offset is in bytes.
  uint64_t results_bytes() const { return uint64_t{strips} * rows * positions() * 4; }
  uint64_t results_offset(uint32_t strip, uint32_t chunk, uint32_t position) const {
    return ((uint64_t{strip} * rows + uint64_t{chunk} * kChunkRows) * positions() + uint64_t{position} * chunk_rows(chunk)) * 4;
  }
  uint64_t program_bytes() const;
};

// What every multiplication on a generation needs besides its own numbers: for each set of buffers, where each row's weights are.
constexpr uint64_t kWeightTableBytes = uint64_t{MatmulShape::kChunkRows} * 16;
constexpr uint64_t kTablesBytes = kWeightTableBytes * MatmulShape::kBuffers;
[[nodiscard]] bool write_weight_tables(ArrayView<uint8_t> out);

// Where the NPU sees the parts. The program must be a multiple of 64; the others of kDataAlignment. On V37xx the program must be below 4 GB, where the firmware's
// processors look.
struct MatmulAddresses {
  static constexpr uint64_t kDataAlignment = 64;
  uint64_t program = 0, tables = 0, weights = 0, inputs = 0, results = 0;
};

// Writes the program, which begins with the command buffer to submit. False if the shape, an address or the size of `out` will not do.
[[nodiscard]] bool build_matmul_program(const MatmulShape& shape, const MatmulAddresses& at, ArrayView<uint8_t> out);

}  // namespace hardware::vpu
