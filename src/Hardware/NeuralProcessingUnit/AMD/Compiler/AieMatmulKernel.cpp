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

#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulKernel.hpp"

namespace hardware::aie {

namespace {
// What the registers hold for the whole program.
constexpr Register kZero = r(0), kOne = r(1), kMinusOne = r(2), kMode = r(3), kObject = r(4), kRingMask = r(5), kInputBase = r(6), kOutputBase = r(7);
constexpr Register kInputOffset = r(8), kOutputOffset = r(9), kTilesPerStrip = r(10), kStripsLeft = r(11), kTilesLeft = r(12), kAddress = r(13);
constexpr Register kA = p(0), kB = p(1), kC = p(2), kHeader = p(3), kTo = p(4);
static_assert(TileMemory::kInputObjects == TileMemory::kOutputObjects, "both rings share the mask");

constexpr Instruction load_a(Register to, Register from) { return {Op::LoadVectorA, to, from, kNoRegister, kNoRegister, 0, 64}; }
constexpr Instruction load_b(Register to, Register from) { return {Op::LoadVectorB, to, from, kNoRegister, kNoRegister, 0, 64}; }
constexpr Instruction set(Register to, uint32_t value) { return {Op::MoveImmediate, to, kNoRegister, kNoRegister, kNoRegister, 0, static_cast<int32_t>(value)}; }
constexpr Instruction lock(Op op, uint32_t which, Register amount) {
  return {op, kNoRegister, amount, kNoRegister, kNoRegister, 0, static_cast<int32_t>(kOwnLocks + which)};
}

class MatmulProgram {
 public:
  MatmulProgram(allocators::IAllocator& allocator, const MatmulKernel& kernel) : code_(allocator), kernel_(kernel) {}

  bool build(ByteBuffer& out) {
    setup();
    const uint32_t next_run = code_.here();
    read_header();
    const uint32_t next_strip = code_.here();
    receive_b();
    code_.add({Op::Move, kTilesLeft, kTilesPerStrip});
    const uint32_t next_tile = code_.here();
    multiply_tile();
    code_.add({Op::AddImmediateTo, kTilesLeft, kTilesLeft, kNoRegister, kNoRegister, 0, -1});
    code_.jump_if_not_zero(kTilesLeft, next_tile);
    code_.add({Op::AddImmediateTo, kStripsLeft, kStripsLeft, kNoRegister, kNoRegister, 0, -1});
    code_.jump_if_not_zero(kStripsLeft, next_strip);
    code_.jump(next_run);
    return code_.ok() && code_.code().size() <= kProgramMemoryBytes && out.append(code_.code());
  }

 private:
  void setup() {
    code_.add(set(kZero, 0));
    code_.add(set(kOne, 1));
    code_.add(set(kMinusOne, ~0u));
    code_.add(set(kMode, kMultiply8x8));
    code_.add(set(kObject, MatmulKernel::kObjectBytes));
    code_.add(set(kRingMask, TileMemory::kInputObjects * MatmulKernel::kObjectBytes - 1));
    code_.add(set(kInputBase, TileMemory::kCoreView + TileMemory::kInput));
    code_.add(set(kOutputBase, TileMemory::kCoreView + TileMemory::kOutput));
    code_.add(set(kInputOffset, 0));
    code_.add(set(kOutputOffset, 0));
  }
  // `to` = the address of the ring's current object.
  void point_at(Register to, Register base, Register offset) {
    code_.add({Op::Add, kAddress, base, offset});
    code_.add({Op::Move, to, kAddress});
  }
  void advance(Register offset) {
    code_.add({Op::Add, offset, offset, kObject});
    code_.add({Op::And, offset, offset, kRingMask});
  }
  void wait_input() {
    code_.add(lock(Op::Acquire, TileLocks::kInputFull, kMinusOne));
    point_at(kA, kInputBase, kInputOffset);
  }
  void done_with_input() {
    code_.add(lock(Op::Release, TileLocks::kInputFree, kOne));
    advance(kInputOffset);
  }

  void read_header() {
    wait_input();
    code_.add({Op::Move, kHeader, kAddress});
    code_.add({Op::LoadScalar, kTilesPerStrip, kHeader, kNoRegister, kNoRegister, 0, 0});
    code_.add({Op::LoadScalar, kStripsLeft, kHeader, kNoRegister, kNoRegister, 0, 4});
    done_with_input();
  }

  void receive_b() {
    const Instruction copy[] = {load_a(x(0), kA), {Op::StoreVector, kNoRegister, x(0), kTo, kNoRegister, 0, 64}};
    code_.add(set(kTo, TileMemory::kCoreView + TileMemory::kB));
    for (uint32_t i = 0; i < kernel_.b_objects(); ++i) {
      wait_input();
      code_.loop(MatmulKernel::kObjectBytes / 64, copy, {}, kZero);
      done_with_input();
    }
  }

  void multiply_tile() {
    constexpr uint32_t kSteps = MatmulKernel::kDepth / MatmulKernel::kBlock;
    static_assert(MatmulKernel::kRows == 2 * MatmulKernel::kBlock, "the loops below do two block rows");
    const uint32_t pair = kernel_.columns == 8 ? 1 : 2;  // block columns per pass
    wait_input();
    code_.add(lock(Op::Acquire, TileLocks::kOutputFree, kMinusOne));
    point_at(kC, kOutputBase, kOutputOffset);
    code_.add(set(kB, TileMemory::kCoreView + TileMemory::kB));
    for (uint32_t column = 0; column < kernel_.columns; column += pair * MatmulKernel::kBlock) {
      if (column != 0) point_at(kA, kInputBase, kInputOffset);
      if (pair == 2) two_by_two(kSteps);
      else two_by_one(kSteps);
      for (uint32_t i = 0; i < 2 * pair; ++i)
        for (uint8_t part = 0; part < 4; ++part) code_.add({Op::StoreAccumulator, kNoRegister, dm(i), kC, kNoRegister, part, 64});
    }
    code_.flush();
    code_.add(lock(Op::Release, TileLocks::kOutputFull, kOne));
    advance(kOutputOffset);
    done_with_input();
  }

  // Two block rows by two block columns: four multiplications per step of the depth, one every cycle, with the sums of each 3 or more cycles apart.
  void two_by_two(uint32_t steps) {
    const auto body = [](Op op, Instruction (&out)[8]) {
      const Instruction list[8] = {load_a(x(0), kA),          load_b(x(2), kB),          load_a(x(1), kA),          load_b(x(3), kB),
                                   {op, dm(0), x(0), x(2), kMode}, {op, dm(1), x(0), x(3), kMode}, {op, dm(2), x(1), x(2), kMode}, {op, dm(3), x(1), x(3), kMode}};
      for (uint32_t i = 0; i < 8; ++i) out[i] = list[i];
    };
    Instruction add[8], first[8];
    body(Op::MultiplyAdd, add);
    body(Op::Multiply, first);
    code_.loop(steps, add, first, kZero);
  }
  void two_by_one(uint32_t steps) {
    const Instruction add[] = {load_a(x(0), kA), load_b(x(2), kB), load_a(x(1), kA), {Op::MultiplyAdd, dm(0), x(0), x(2), kMode}, {Op::MultiplyAdd, dm(1), x(1), x(2), kMode}};
    const Instruction first[] = {load_a(x(0), kA), load_b(x(2), kB), load_a(x(1), kA), {Op::Multiply, dm(0), x(0), x(2), kMode}, {Op::Multiply, dm(1), x(1), x(2), kMode}};
    code_.loop(steps, add, first, kZero);
  }

  CodeBuilder code_;
  const MatmulKernel kernel_;
};
}  // namespace

bool build_matmul_program(allocators::IAllocator& allocator, const MatmulKernel& kernel, ByteBuffer& code) {
  if (!kernel.valid()) [[unlikely]] return false;
  MatmulProgram program(allocator, kernel);
  return program.build(code);
}

}  // namespace hardware::aie
