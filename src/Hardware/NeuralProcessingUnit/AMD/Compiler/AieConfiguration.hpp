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
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

// The two file formats the NPU's firmware takes: a PDI, which sets an array of tiles up (programs, routes, descriptors), and a transaction, the list of
// register writes and waits that moves the data of one run. Both are lists of writes to the array's registers.
namespace hardware::aie {

// The array's address space: each tile has 1 MiB, columns are 32 MiB apart. Row 0 is the shim (host memory), row 1 the memory tile, rows 2 to 5 compute.
constexpr uint32_t tile_address(uint32_t column, uint32_t row, uint32_t offset) { return (column << 25) | (row << 20) | offset; }
constexpr uint32_t kShimRow = 0, kMemoryRow = 1, kFirstCoreRow = 2, kRows = 6;

// Collects configuration commands (a "CDO") and wraps them as a PDI. Failures (out of memory) are kept; finish() reports them.
class ConfigurationWriter {
 public:
  explicit ConfigurationWriter(allocators::IAllocator& allocator) : commands_(allocator) {}
  void write(uint32_t address, uint32_t value);
  void write_masked(uint32_t address, uint32_t mask, uint32_t value);
  // Consecutive words from `address`; a whole number of words.
  void write_block(uint32_t address, ConstByteView data);
  // Marks a point in the list, as AMD's tools do between the parts.
  void mark();
  // Appends the PDI to `out` (whose size is a multiple of 4).
  [[nodiscard]] bool finish(ByteBuffer& out) const;

 private:
  void put(uint32_t value) { ok_ = ok_ && commands_.put32(value); }
  ByteBuffer commands_;
  bool ok_ = true;
};

// A range of the memory a shim descriptor moves: bytes `offset`.. of argument `argument` of the run. After each time it ran, the start moves on by `step`
// bytes, `times` times in all.
struct ShimTransfer {
  uint32_t argument = 0;
  uint64_t offset = 0;
  uint32_t bytes = 0;
  uint32_t step = 0;
  uint32_t times = 1;
};

// Writes the run-time instructions.
class TransactionWriter {
 public:
  static constexpr uint32_t kMostTimes = 64, kMostStep = 4u << 20;  // of a ShimTransfer
  TransactionWriter(allocators::IAllocator& allocator, uint32_t columns) : operations_(allocator), columns_(columns) {}
  // Sets descriptor `bd` of the column's shim; with `next` below 16, that one runs right after it.
  void describe(uint32_t column, uint32_t bd, const ShimTransfer& transfer, uint32_t next = 16);
  // Starts a chain of descriptors on a channel `times` times: to the array, or from it. Transfers from the array report their end, for wait().
  void send(uint32_t column, uint32_t channel, uint32_t bd, uint32_t times);
  void receive(uint32_t column, uint32_t channel, uint32_t bd);
  void wait(uint32_t column, uint32_t channel);
  [[nodiscard]] bool finish(ByteBuffer& out) const;

 private:
  void put(uint32_t value) { ok_ = ok_ && operations_.put32(value); }
  void write(uint32_t address, uint32_t value);
  ByteBuffer operations_;
  uint32_t columns_, count_ = 0;
  bool ok_ = true;
};

}  // namespace hardware::aie
