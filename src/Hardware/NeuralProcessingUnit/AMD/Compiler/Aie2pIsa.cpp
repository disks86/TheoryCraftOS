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

#include "Hardware/NeuralProcessingUnit/AMD/Compiler/Aie2pIsa.hpp"

namespace hardware::aie {

namespace {
// Builds a field list from the most significant end, the way the instruction formats are written down.
class Bits {
 public:
  constexpr Bits& put(uint64_t value, uint32_t width) {
    value_ = (value_ << width) | (value & ((uint64_t{1} << width) - 1));
    return *this;
  }
  constexpr uint64_t value() const { return value_; }

 private:
  uint64_t value_ = 0;
};

// The numbers of registers in the operand fields that take several kinds.
constexpr uint32_t move_register(Register v) {
  if (is_scalar(v)) return (uint32_t{v} << 2) | 0b01;
  if (is_pointer(v)) return ((uint32_t{v} - p(0)) << 4) | 0b0110;
  if (v == kLoopCount) return 0b1010111;
  if (v == kLoopStart) return 0b0001111;
  return 0b0110111;  // the loop end
}
constexpr uint32_t scalar_load_register(Register v) { return (uint32_t{v} << 2) | 0b10; }
constexpr uint32_t pointer(Register v) { return uint32_t{v} - p(0); }
constexpr uint32_t vector(Register v) { return uint32_t{v} - x(0); }
constexpr uint32_t accumulator(Register v) { return uint32_t{v} - dm(0); }

// What an empty slot holds.
constexpr uint64_t kNoLoadA = 0b1011001111, kNoLoadB = 0b100, kNoStore = 0b1010110110, kNoMove = 0b1101001010111, kNoAlu = 0, kNoLong = 0, kNoVector = 0b1110000;

constexpr bool steps(int32_t imm, int32_t step) { return imm % step == 0 && imm >= -8 * step && imm <= 7 * step; }

uint64_t encode_one(const Instruction& i) {
  Bits bits;
  const uint32_t imm = static_cast<uint32_t>(i.imm);
  switch (i.op) {
    case Op::LoadVectorA: return bits.put(pointer(i.a), 3).put(imm >> 6, 4).put(0b11, 2).put(vector(i.dst), 4).put(0b0110111, 7).value();
    case Op::LoadVectorB: return bits.put(pointer(i.a), 3).put(imm >> 6, 4).put(0b11, 2).put(vector(i.dst), 4).put(0b1101, 4).value();
    case Op::StoreVector: return bits.put(pointer(i.b), 3).put(imm >> 6, 4).put(0b11, 2).put(vector(i.a), 4).put(0b0100110, 7).value();
    case Op::StoreAccumulator:
      return bits.put(pointer(i.b), 3).put(imm >> 6, 4).put(0b11, 2).put((accumulator(i.a) << 2) | i.part, 5).put(0b001101, 6).value();
    case Op::LoadScalar: return bits.put(pointer(i.a), 3).put(imm >> 2, 4).put(0b01, 2).put(scalar_load_register(i.dst), 7).put(0b1101, 4).value();
    case Op::Multiply: return bits.put(i.c, 5).put(accumulator(i.dst), 3).put(0b111, 3).put(vector(i.a), 4).put(vector(i.b), 4).put(0b0000100, 7).value();
    case Op::MultiplyAdd:
      return bits.put(i.c, 5).put(accumulator(i.dst), 3).put(accumulator(i.dst), 3).put(vector(i.a), 4).put(vector(i.b), 4).put(0b0000100, 7).value();
    case Op::MoveImmediate: return bits.put(imm >> 12, 20).put(move_register(i.dst), 7).put(imm, 12).put(0b001, 3).value();
    case Op::Move: return bits.put(move_register(i.dst), 7).put(move_register(i.a), 7).put(0b00000111, 8).value();
    case Op::AddImmediateTo: return bits.put(move_register(i.dst), 7).put(i.a, 5).put(imm, 8).put(0b00, 2).value();
    case Op::Add: return bits.put(i.a, 5).put(i.dst, 5).put(i.b, 5).put(0b00000, 4).put(1, 1).value();
    case Op::And: return bits.put(i.a, 5).put(i.dst, 5).put(i.b, 5).put(0b0100, 4).put(1, 1).value();
    case Op::Or: return bits.put(i.a, 5).put(i.dst, 5).put(i.b, 5).put(0b0101, 4).put(1, 1).value();
    case Op::Acquire: return bits.put(imm, 6).put(0b0001, 4).put(i.a, 5).put(0b10000, 5).value();
    case Op::Release: return bits.put(imm, 6).put(0b0000, 4).put(i.a, 5).put(0b10000, 5).value();
    case Op::Jump: return bits.put(0, 5).put(imm, 20).put(0, 14).put(0b010, 3).value();
    case Op::JumpIfNotZero: return bits.put(i.a, 5).put(imm, 20).put(1, 1).put(0, 13).put(0b110, 3).value();
    case Op::Count: break;
  }
  return 0;
}
}  // namespace

Slot slot_of(Op op) {
  constexpr Slot kSlots[] = {Slot::LoadA, Slot::LoadB, Slot::Store, Slot::Store, Slot::LoadA, Slot::Vector, Slot::Vector, Slot::Long, Slot::Move,
                             Slot::Move,  Slot::Alu,   Slot::Alu,   Slot::Alu,   Slot::Alu,   Slot::Alu,    Slot::Long,   Slot::Long};
  static_assert(sizeof(kSlots) / sizeof(kSlots[0]) == static_cast<uint8_t>(Op::Count));
  return op < Op::Count ? kSlots[static_cast<uint8_t>(op)] : Slot::Count;
}

Accesses accesses_of(const Instruction& i) {
  Accesses out;
  const auto reads = [&](Register reg, uint8_t cycle) { out.reads[out.read_count++] = {reg, cycle}; };
  const auto writes = [&](Register reg, uint8_t cycle) { out.writes[out.write_count++] = {reg, cycle}; };
  switch (i.op) {
    case Op::LoadVectorA:
    case Op::LoadVectorB: reads(i.a, 1), writes(i.dst, 7), writes(i.a, 1); break;
    case Op::LoadScalar: reads(i.a, 1), writes(i.dst, 7); break;
    case Op::StoreVector:
    case Op::StoreAccumulator: reads(i.a, 1), reads(i.b, 1), writes(i.b, 1); break;
    case Op::MultiplyAdd: reads(i.dst, 4); [[fallthrough]];
    case Op::Multiply: reads(i.a, 1), reads(i.b, 1), reads(i.c, 1), writes(i.dst, 6); break;
    case Op::MoveImmediate: writes(i.dst, 1); break;
    case Op::Move:
    case Op::AddImmediateTo: reads(i.a, 1), writes(i.dst, 1); break;
    case Op::Add:
    case Op::And:
    case Op::Or: reads(i.a, 1), reads(i.b, 1), writes(i.dst, 1); break;
    case Op::Acquire:
    case Op::Release:
    case Op::JumpIfNotZero: reads(i.a, 1); break;
    case Op::Jump:
    case Op::Count: break;
  }
  return out;
}

bool encodable(const Instruction& i) {
  const bool loop = i.dst == kLoopCount || i.dst == kLoopStart || i.dst == kLoopEnd;
  switch (i.op) {
    case Op::LoadVectorA:
    case Op::LoadVectorB: return is_vector(i.dst) && is_pointer(i.a) && steps(i.imm, 64);
    case Op::StoreVector: return is_vector(i.a) && is_pointer(i.b) && steps(i.imm, 64);
    case Op::StoreAccumulator: return is_accumulator(i.a) && is_pointer(i.b) && i.part < 4 && steps(i.imm, 64);
    case Op::LoadScalar: return is_scalar(i.dst) && is_pointer(i.a) && steps(i.imm, 4);
    case Op::Multiply:
    case Op::MultiplyAdd: return is_accumulator(i.dst) && is_vector(i.a) && is_vector(i.b) && is_scalar(i.c);
    case Op::MoveImmediate: return is_scalar(i.dst) || is_pointer(i.dst) || loop;
    case Op::Move: return (is_scalar(i.dst) || is_pointer(i.dst)) && (is_scalar(i.a) || is_pointer(i.a));
    case Op::AddImmediateTo: return (is_scalar(i.dst) || is_pointer(i.dst) || i.dst == kLoopCount) && is_scalar(i.a) && i.imm >= -128 && i.imm < 128;
    case Op::Add:
    case Op::And:
    case Op::Or: return is_scalar(i.dst) && is_scalar(i.a) && is_scalar(i.b);
    case Op::Acquire:
    case Op::Release: return is_scalar(i.a) && i.imm >= 0 && i.imm < 64;
    case Op::Jump: return i.imm >= 0 && i.imm < (1 << 20) && i.imm % kBundleBytes == 0;
    case Op::JumpIfNotZero: return is_scalar(i.a) && i.imm >= 0 && i.imm < (1 << 20) && i.imm % kBundleBytes == 0;
    case Op::Count: break;
  }
  return false;
}

bool Bundle::free(Op op) const {
  const auto used = [&](Slot s) { return slots[static_cast<uint8_t>(s)].valid(); };
  const Slot slot = slot_of(op);
  if (slot == Slot::Count || used(slot)) return false;
  if (slot == Slot::Long) return !used(Slot::Alu) && !used(Slot::Move);
  return !((slot == Slot::Alu || slot == Slot::Move) && used(Slot::Long));
}

bool Bundle::place(const Instruction& i) {
  if (!free(i.op)) return false;
  slots[static_cast<uint8_t>(slot_of(i.op))] = i;
  return true;
}

Optional<EncodedBundle> encode(const Bundle& bundle) {
  uint64_t field[static_cast<uint8_t>(Slot::Count)] = {kNoLoadA, kNoLoadB, kNoStore, kNoAlu, kNoMove, kNoLong, kNoVector};
  bool used[static_cast<uint8_t>(Slot::Count)] = {};
  for (uint8_t s = 0; s < static_cast<uint8_t>(Slot::Count); ++s) {
    const Instruction& i = bundle.slots[s];
    if (!i.valid()) continue;
    if (static_cast<uint8_t>(slot_of(i.op)) != s || !encodable(i)) [[unlikely]] return {};
    field[s] = encode_one(i);
    used[s] = true;
  }
  const auto at = [&](Slot s) { return field[static_cast<uint8_t>(s)]; };
  const bool split = used[static_cast<uint8_t>(Slot::Alu)] || used[static_cast<uint8_t>(Slot::Move)];
  if (split && used[static_cast<uint8_t>(Slot::Long)]) [[unlikely]] return {};
  // From the top: LoadA 20, LoadB 17, Store 20, 0, Long 42 (or Alu 20, Move 22), which of the two, Vector 26, and 1 for the 128-bit format.
  const uint64_t middle = split ? (at(Slot::Alu) << 22) | at(Slot::Move) : at(Slot::Long);
  EncodedBundle out;
  out.low = 1 | (at(Slot::Vector) << 1) | (uint64_t{split} << 27) | (middle << 28);
  out.high = (middle >> 36) | (at(Slot::Store) << 7) | (at(Slot::LoadB) << 27) | (at(Slot::LoadA) << 44);
  return out;
}

}  // namespace hardware::aie
