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
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/Aie2pIsa.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::aie {

// Turns instructions in program order into bundles for a compute tile: it finds the cycle each can start in, given the pipeline's timing (which the
// hardware does not enforce), and overlaps the iterations of loops.
//
// Straight-line code is collected with add() and scheduled as one block by flush(), loop() and the jumps. Two rules are the caller's: within a block (and
// within a loop's body) no load may read what a store of the same block writes, since the order of loads and stores is not kept; and code only jumps
// backwards, to an address here() gave. At the end of a block everything has arrived in its register or in memory.
//
// Errors (out of memory, an operand that cannot be encoded, a loop that cannot be scheduled) are kept: everything after one does nothing, and ok() is false.
class CodeBuilder {
 public:
  // Cycles between a memory access and a lock instruction, in both directions, and between two lock instructions. The pipeline needs at most 7.
  static constexpr uint32_t kLockDistance = 8;
  static constexpr uint32_t kMostInBlock = 96;

  explicit CodeBuilder(allocators::IAllocator& allocator) : allocator_(allocator), code_(allocator), block_(allocator) {}

  void add(const Instruction& i);
  void flush();
  // The address of the next bundle; ends the current block.
  uint32_t here();
  // Runs `body` `iterations` times, overlapped. `first`, when not empty, is as long as `body` and takes its place in the first iteration (with the same
  // operands read and written, or fewer read): the kernels start their sums with it. `zero` is a scalar register that holds 0.
  void loop(uint32_t iterations, ArrayView<const Instruction> body, ArrayView<const Instruction> first, Register zero);
  void jump(uint32_t target);
  void jump_if_not_zero(Register value, uint32_t target);

  bool ok() const { return ok_; }
  ConstByteView code() const { return code_.view(); }
  // Bundles between the starts of two iterations of the last loop().
  uint32_t last_interval() const { return last_interval_; }

 private:
  void put(const Bundle& bundle);
  void jump_with(const Instruction& i);
  void fail() { ok_ = false; }

  allocators::IAllocator& allocator_;
  ByteBuffer code_;
  List<Instruction> block_;
  bool ok_ = true;
  uint32_t last_interval_ = 0;
};

// Places the instructions of a loop's body so that a new iteration can start every `interval` cycles: start[i] is the cycle instruction i starts in. False
// when this order of placing does not fit. Exposed for the tests.
[[nodiscard]] bool schedule_loop(ArrayView<const Instruction> body, uint32_t interval, ArrayView<uint32_t> start);
// Whether every read of the overlapped loop gets the value it would get if the instructions ran one after the other, and no slot is used twice.
[[nodiscard]] bool loop_schedule_valid(ArrayView<const Instruction> body, uint32_t interval, ArrayView<const uint32_t> start);

}  // namespace hardware::aie
