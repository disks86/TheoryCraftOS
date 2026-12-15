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
#include "Utility/Optional.hpp"

// The instructions of an XDNA 2 compute tile (AMD calls the core "AIE2P") that the NPU compiler uses: what they are, how long they take and how they
// are written as bits. Encodings and pipeline timing follow AMD's published compiler description (the AIE2P target of llvm-aie).
//
// The core is a VLIW machine with an exposed pipeline. Each cycle it starts one bundle of up to seven instructions, one per slot, and it does NOT wait
// for results: an instruction that reads a register before the result has arrived gets the old value. The compiler has to place everything correctly,
// which is what AieScheduler does with the timing below.
namespace hardware::aie {

// One number for every register: r0..r31 (32 bits), p0..p7 (20-bit addresses), x0..x11 (512-bit vectors), dm0..dm4 (2048-bit accumulators: 64 sums of
// 32 bits) and the three registers of the hardware loop.
using Register = uint8_t;
constexpr Register kNoRegister = 0xFF;
constexpr uint32_t kScalarRegisters = 32, kPointerRegisters = 8, kVectorRegisters = 12, kAccumulators = 5;
constexpr Register r(uint32_t i) { return static_cast<Register>(i); }
constexpr Register p(uint32_t i) { return static_cast<Register>(32 + i); }
constexpr Register x(uint32_t i) { return static_cast<Register>(40 + i); }
constexpr Register dm(uint32_t i) { return static_cast<Register>(52 + i); }
constexpr Register kLoopCount = 57, kLoopStart = 58, kLoopEnd = 59;
constexpr uint32_t kRegisterCount = 60;
constexpr bool is_scalar(Register v) { return v < 32; }
constexpr bool is_pointer(Register v) { return v >= 32 && v < 40; }
constexpr bool is_vector(Register v) { return v >= 40 && v < 52; }
constexpr bool is_accumulator(Register v) { return v >= 52 && v < 57; }

// Where an instruction sits in the bundle. Long takes the place of both Alu and Move.
enum class Slot : uint8_t { LoadA, LoadB, Store, Alu, Move, Long, Vector, Count };

enum class Op : uint8_t {
  LoadVectorA,        // dst: x, a: p, imm: step in bytes        dst = 64 bytes at a; a += imm
  LoadVectorB,        // the same through the second load unit
  StoreVector,        // a: x, b: p, imm: step                   64 bytes at b = a; b += imm
  StoreAccumulator,   // a: dm, b: p, part: 0..3, imm: step      64 bytes at b = a quarter of a; b += imm
  LoadScalar,         // dst: r, a: p, imm: offset in bytes      dst = the word at a + imm
  Multiply,           // dst: dm, a: x, b: x, c: r (the mode)    dst = a * b (see kMultiply8x8)
  MultiplyAdd,        // the same, added to dst
  MoveImmediate,      // dst: r, p or loop register, imm         dst = imm
  Move,               // dst: r or p, a: r or p
  AddImmediateTo,     // dst: r, p or the loop count, a: r, imm: -128..127      dst = a + imm
  Add,                // dst, a, b: r
  And,
  Or,
  Acquire,            // imm: lock, a: r with minus the amount: waits until the lock holds at least that much and takes it
  Release,            // imm: lock, a: r with the amount to give
  Jump,               // imm: target address. The five bundles after a jump still run.
  JumpIfNotZero,      // a: r, imm: target address
  Count
};

constexpr uint32_t kDelaySlots = 5;
constexpr uint32_t kBundleBytes = 16;
// The loop registers must be written at least this many bundles before the loop's last one starts.
constexpr uint32_t kLoopSetupDistance = 7;
// Locks of the tile's own memory are numbered from here in lock instructions.
constexpr uint32_t kOwnLocks = 48;
// The mode word of Multiply: 8x8 by 8x8 matrices of signed bytes into 8x8 sums of 32 bits, each stored row by row.
constexpr uint32_t kMultiply8x8 = 0x308;

struct Instruction {
  Op op = Op::Count;
  Register dst = kNoRegister, a = kNoRegister, b = kNoRegister, c = kNoRegister;
  uint8_t part = 0;
  int32_t imm = 0;
  constexpr bool valid() const { return op < Op::Count; }
};

// A register an instruction reads or writes, and in which cycle after its start. A value written in cycle w of one instruction is seen by reads in
// later cycles only.
struct Access {
  Register reg = kNoRegister;
  uint8_t cycle = 0;
};
struct Accesses {
  static constexpr uint32_t kMost = 4;
  Access reads[kMost], writes[2];
  uint8_t read_count = 0, write_count = 0;
};

Slot slot_of(Op op);
Accesses accesses_of(const Instruction& i);
constexpr bool is_load(Op op) { return op == Op::LoadVectorA || op == Op::LoadVectorB || op == Op::LoadScalar; }
constexpr bool is_store(Op op) { return op == Op::StoreVector || op == Op::StoreAccumulator; }
constexpr bool is_lock(Op op) { return op == Op::Acquire || op == Op::Release; }
constexpr bool is_jump(Op op) { return op == Op::Jump || op == Op::JumpIfNotZero; }
// Whether the operands are ones the encoding can express (register kinds, ranges and steps of the immediates).
[[nodiscard]] bool encodable(const Instruction& i);

struct Bundle {
  Instruction slots[static_cast<uint8_t>(Slot::Count)];
  // False when the instruction's place is taken.
  [[nodiscard]] bool place(const Instruction& i);
  bool free(Op op) const;
};

// The 16 bytes of a bundle. Every bundle is written in the full 128-bit format, with explicit no-operations in the empty slots: the shorter formats only
// save program memory, and full bundles meet the alignment rules of jump targets and loops by themselves. Empty when an instruction is not encodable.
struct EncodedBundle {
  uint64_t low = 0, high = 0;
};
[[nodiscard]] Optional<EncodedBundle> encode(const Bundle& bundle);

}  // namespace hardware::aie
