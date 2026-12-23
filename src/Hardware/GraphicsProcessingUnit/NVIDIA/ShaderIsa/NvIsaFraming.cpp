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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"

namespace hardware::nv_isa {
namespace {

constexpr uint8_t kKeplerPadByte = 0x20;   // stall 1: what NAK gives the NOPs that pad the last group

}  // namespace

bool kepler_stall_byte(uint32_t cycles, bool after_attribute_store, uint8_t* out) {
  if (cycles < 1 || cycles > kKeplerMaxStall) [[unlikely]] return false;
  *out = static_cast<uint8_t>((after_attribute_store ? 0x40u : 0x20u) | (cycles - 1));
  return true;
}

uint32_t kepler_byte_cost(uint8_t byte) {
  if ((byte & 0x80) != 0) return (byte & 0x0fu) * 2 + 1;
  if ((byte & 0x60) != 0) return (byte & 0x1fu) + 1;
  if (byte == kKeplerDualIssue) return 0;
  return 32;
}

bool kepler_sched_word(Framing framing, ArrayView<const uint8_t> bytes, uint64_t* out) {
  if ((framing != Framing::KeplerSm30 && framing != Framing::KeplerSm32) || bytes.size() > kKeplerGroupInstructions) [[unlikely]] return false;
  const bool sm30 = framing == Framing::KeplerSm30;
  uint64_t word = sm30 ? kKeplerSm30SchedBase : kKeplerSm32SchedBase;
  const uint32_t first = sm30 ? 4 : 2;
  for (uint32_t i = 0; i < kKeplerGroupInstructions; ++i) {
    const uint8_t byte = i < bytes.size() ? bytes[i] : kKeplerPadByte;
    word |= uint64_t{byte} << (first + 8 * i);
  }
  *out = word;
  return true;
}

bool kepler_frame(Framing framing, ArrayView<const uint64_t> instructions, ArrayView<const uint8_t> bytes, uint64_t nop, ArrayView<uint64_t> out,
                  uint64_t* written) {
  *written = 0;
  if ((framing != Framing::KeplerSm30 && framing != Framing::KeplerSm32) || instructions.size() != bytes.size()) [[unlikely]] return false;
  const uint64_t words = kepler_framed_words(instructions.size());
  if (out.size() < words) [[unlikely]] return false;
  uint64_t at = 0;
  for (uint64_t first = 0; first < instructions.size(); first += kKeplerGroupInstructions) {
    const uint64_t left = instructions.size() - first;
    const uint64_t count = left < kKeplerGroupInstructions ? left : kKeplerGroupInstructions;
    uint64_t sched = 0;
    if (!kepler_sched_word(framing, bytes.subview(first, count), &sched)) [[unlikely]] return false;
    out[at++] = sched;
    for (uint64_t i = 0; i < kKeplerGroupInstructions; ++i) out[at++] = i < count ? instructions[first + i] : nop;
  }
  *written = at;
  return true;
}

bool encode_control(const ControlFields& fields, uint32_t* out) {
  const bool barrier_ok = (fields.write_barrier < kScoreboards || fields.write_barrier == kNoBarrier) &
                          (fields.read_barrier < kScoreboards || fields.read_barrier == kNoBarrier);
  if (fields.stall > 15 || !barrier_ok || fields.wait_mask > 0x3f || fields.reuse > 0xf) [[unlikely]] return false;
  *out = uint32_t{fields.stall} | (uint32_t{fields.yield} << 4) | (uint32_t{fields.write_barrier} << 5) | (uint32_t{fields.read_barrier} << 8) |
         (uint32_t{fields.wait_mask} << 11) | (uint32_t{fields.reuse} << 17);
  return true;
}

ControlFields decode_control(uint32_t field) {
  ControlFields fields;
  fields.stall = static_cast<uint8_t>(field & 0xf);
  fields.yield = ((field >> 4) & 1) != 0;
  fields.write_barrier = static_cast<uint8_t>((field >> 5) & 7);
  fields.read_barrier = static_cast<uint8_t>((field >> 8) & 7);
  fields.wait_mask = static_cast<uint8_t>((field >> 11) & 0x3f);
  fields.reuse = static_cast<uint8_t>((field >> 17) & 0xf);
  return fields;
}

bool maxwell_control_word(ArrayView<const ControlFields> fields, uint64_t* out) {
  if (fields.size() > kMaxwellBundleInstructions) [[unlikely]] return false;
  uint64_t word = 0;
  for (uint32_t i = 0; i < kMaxwellBundleInstructions; ++i) {
    uint32_t field = 0;
    if (!encode_control(i < fields.size() ? fields[i] : ControlFields{}, &field)) [[unlikely]] return false;
    word |= uint64_t{field} << (21 * i);
  }
  *out = word;
  return true;
}

bool maxwell_frame(ArrayView<const uint64_t> instructions, ArrayView<const ControlFields> fields, uint64_t nop, ArrayView<uint64_t> out,
                   uint64_t* written) {
  *written = 0;
  if (instructions.size() != fields.size()) [[unlikely]] return false;
  if (out.size() < maxwell_framed_words(instructions.size())) [[unlikely]] return false;
  uint64_t at = 0;
  for (uint64_t first = 0; first < instructions.size(); first += kMaxwellBundleInstructions) {
    const uint64_t left = instructions.size() - first;
    const uint64_t count = left < kMaxwellBundleInstructions ? left : kMaxwellBundleInstructions;
    uint64_t control = 0;
    if (!maxwell_control_word(fields.subview(first, count), &control)) [[unlikely]] return false;
    out[at++] = control;
    for (uint64_t i = 0; i < kMaxwellBundleInstructions; ++i) out[at++] = i < count ? instructions[first + i] : nop;
  }
  *written = at;
  return true;
}

bool volta_set_control(InstructionBits& instruction, const Generation& generation, const ControlFields& fields) {
  if (instruction.bits() != 128 || generation.framing != Framing::Volta) [[unlikely]] return false;
  ControlFields written = fields;
  if (!generation.control_yield_reuse) {   // SM 12.x dropped both bits (6.5)
    written.yield = false;
    written.reuse = 0;
  }
  uint32_t field = 0;
  if (!encode_control(written, &field)) [[unlikely]] return false;
  // The 21-bit field has the Maxwell layout and starts at bit 105 (stall 108:105 ... reuse 125:122).
  return instruction.set(105, 21, field);
}

ControlFields volta_control(const InstructionBits& instruction) { return decode_control(static_cast<uint32_t>(instruction.get(105, 21))); }

bool nv50_set_branch_target(InstructionBits& instruction, uint64_t target) {
  if ((target & 3) != 0 || instruction.bits() != 64) [[unlikely]] return false;
  const uint64_t units = target >> 2;
  if (units >= (uint64_t{1} << 22)) [[unlikely]] return false;
  return instruction.set(11, 16, units & 0xffff) && instruction.set(46, 6, units >> 16);
}

bool set_branch_offset(InstructionBits& instruction, const Generation& generation, BranchKind kind, uint64_t branch_address, uint64_t target) {
  const uint32_t step = generation.instruction_bytes;
  if (instruction.bits() != step * 8u || ((target | branch_address) & 3) != 0) [[unlikely]] return false;
  const int64_t delta = static_cast<int64_t>(target - (branch_address + step));
  switch (generation.encoder) {
    case Encoder::Nv50: return false;   // absolute targets: nv50_set_branch_target
    case Encoder::Sm20:
      if (kind != BranchKind::Bra) [[unlikely]] return false;
      return instruction.set_signed(26, 24, delta);
    case Encoder::Sm32:
      if (kind != BranchKind::Bra || (delta & 7) != 0) [[unlikely]] return false;
      return instruction.set_signed(23, 24, delta);
    case Encoder::Sm50:
      if (kind != BranchKind::Bra) [[unlikely]] return false;
      return instruction.set_signed(20, 24, delta);
    case Encoder::Sm70: {
      const int64_t words = delta / 4;   // delta is a multiple of 4: both addresses are
      if (kind == BranchKind::Bssy) return instruction.set_signed(34, 30, words);
      if (!generation.wide_uniform_registers) return instruction.set_signed(34, 48, words);
      // SM 10.0 and later: 56 bits, bits 7:0 at 23:16 and bits 55:8 at 81:34.
      constexpr int64_t kLimit = int64_t{1} << 55;
      if (words < -kLimit || words >= kLimit) [[unlikely]] return false;
      const uint64_t bits = static_cast<uint64_t>(words) & ((uint64_t{1} << 56) - 1);
      return instruction.set_split(16, 8, 34, 48, bits);
    }
  }
  return false;
}

}  // namespace hardware::nv_isa
