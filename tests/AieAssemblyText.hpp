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
#include <string>
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/Aie2pIsa.hpp"

// Writes bundles of the NPU compiler in the syntax of AMD's assembler (llvm-aie's clang --target=aie2p-none-unknown-elf), for checking the encoder against it.
namespace aie_text {

inline std::string name(hardware::aie::Register v) {
  using namespace hardware::aie;
  if (is_scalar(v)) return "r" + std::to_string(v);
  if (is_pointer(v)) return "p" + std::to_string(v - p(0));
  if (is_vector(v)) return "x" + std::to_string(v - x(0));
  if (is_accumulator(v)) return "dm" + std::to_string(v - dm(0));
  return v == kLoopCount ? "lc" : v == kLoopStart ? "ls" : "le";
}

inline std::string text(const hardware::aie::Instruction& i) {
  using hardware::aie::Op;
  const std::string d = i.dst == hardware::aie::kNoRegister ? "" : name(i.dst), a = i.a == hardware::aie::kNoRegister ? "" : name(i.a), b = i.b == hardware::aie::kNoRegister ? "" : name(i.b), n = "#" + std::to_string(i.imm);
  static const char* const kParts[] = {"bmll", "bmlh", "bmhl", "bmhh"};
  switch (i.op) {
    case Op::LoadVectorA: return "vlda " + d + ", [" + a + "], " + n;
    case Op::LoadVectorB: return "vldb " + d + ", [" + a + "], " + n;
    case Op::StoreVector: return "vst " + a + ", [" + b + "], " + n;
    case Op::StoreAccumulator: return std::string("vst ") + kParts[i.part] + std::to_string(i.a - hardware::aie::dm(0)) + ", [" + b + "], " + n;
    case Op::LoadScalar: return "lda " + d + ", [" + a + ", " + n + "]";
    case Op::Multiply: return "vmul " + d + ", " + a + ", " + b + ", " + name(i.c);
    case Op::MultiplyAdd: return "vmac " + d + ", " + d + ", " + a + ", " + b + ", " + name(i.c);
    case Op::MoveImmediate: return "movxm " + d + ", " + n;
    case Op::Move: return "mov " + d + ", " + a;
    case Op::AddImmediateTo: return "add.nc " + d + ", " + a + ", " + n;
    case Op::Add: return "add " + d + ", " + a + ", " + b;
    case Op::And: return "and " + d + ", " + a + ", " + b;
    case Op::Or: return "or " + d + ", " + a + ", " + b;
    case Op::Acquire: return "acq " + n + ", " + a;
    case Op::Release: return "rel " + n + ", " + a;
    case Op::Jump: return "j " + n;
    case Op::JumpIfNotZero: return "jnz " + a + ", " + n;
    case Op::Count: break;
  }
  return "";
}

inline std::string text(const hardware::aie::Bundle& bundle) {
  using hardware::aie::Slot;
  const auto& s = bundle.slots;
  const auto at = [&](Slot slot, const char* empty) { const auto& i = s[static_cast<uint8_t>(slot)]; return i.valid() ? text(i) : std::string(empty); };
  const bool split = s[static_cast<uint8_t>(Slot::Alu)].valid() || s[static_cast<uint8_t>(Slot::Move)].valid();
  return at(Slot::LoadA, "nopa") + "; " + at(Slot::LoadB, "nopb") + "; " + at(Slot::Store, "nops") + "; " +
         (split ? at(Slot::Alu, "nopx") + "; " + at(Slot::Move, "nopm") : at(Slot::Long, "nopxm")) + "; " + at(Slot::Vector, "nopv");
}

}  // namespace aie_text
