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

// PM4 packet words of the R600/R700 command processor (docs/Hardware/AMD/R600R700.md sections 10.1 to 10.3): the three header
// types, the register-space offsets of the SET_* packets, and a bounded writer over an indirect buffer. The kernel's own packets
// (ring start, IBs, fences, semaphores) are built from these in AmdR600Cp.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600::pm4 {

inline constexpr uint32_t kType2 = 0x80000000u;   // filler

// Type 0: `count` values to consecutive registers from `reg` (a byte offset below 0x40000).
constexpr uint32_t type0(uint32_t reg, uint32_t count) { return ((count - 1) & 0x3FFF) << 16 | ((reg >> 2) & 0xFFFF); }
// Type 3: opcode with `count` payload words; `predicate` makes it conditional (11.13).
constexpr uint32_t type3(uint32_t opcode, uint32_t count, bool predicate = false) {
  return 3u << 30 | ((count - 1) & 0x3FFF) << 16 | (opcode & 0xFF) << 8 | (predicate ? 1u : 0u);
}
constexpr uint32_t header_type(uint32_t header) { return header >> 30; }
constexpr uint32_t header_count(uint32_t header) { return ((header >> 16) & 0x3FFF) + 1; }   // payload words (type 0 and 3)
constexpr uint32_t header_opcode(uint32_t header) { return (header >> 8) & 0xFF; }
constexpr uint32_t type0_register(uint32_t header) { return (header & 0xFFFF) << 2; }

// 10.2 / 10.3: the register spaces of the SET_* packets: [start, end) byte offsets.
struct RegisterSpace {
  uint32_t opcode;
  uint32_t start;
  uint32_t end;
};
inline constexpr RegisterSpace kConfigSpace{0x68, 0x8000, 0xAC00};
inline constexpr RegisterSpace kContextSpace{0x69, 0x28000, 0x29000};
inline constexpr RegisterSpace kAluConstSpace{0x6A, 0x30000, 0x32000};
inline constexpr RegisterSpace kBoolConstSpace{0x6B, 0x3E380, 0x40000};
inline constexpr RegisterSpace kLoopConstSpace{0x6C, 0x3E200, 0x3E380};
inline constexpr RegisterSpace kResourceSpace{0x6D, 0x38000, 0x3C000};
inline constexpr RegisterSpace kSamplerSpace{0x6E, 0x3C000, 0x3CFF0};
inline constexpr RegisterSpace kCtlConstSpace{0x6F, 0x3CFF0, 0x3E200};
// Whether `count` registers from `reg` lie inside the space (no wrap for any value).
constexpr bool inside(const RegisterSpace& space, uint32_t reg, uint32_t count) {
  return reg >= space.start && reg < space.end && (reg & 3) == 0 && count <= (space.end - reg) / 4;
}

// The opcodes the kernel emits (10.2).
inline constexpr uint32_t kNop = 0x10;
inline constexpr uint32_t kIndirectBuffer = 0x32;
inline constexpr uint32_t kMemSemaphore = 0x39;
inline constexpr uint32_t kMemWrite = 0x3D;
inline constexpr uint32_t kCpDma = 0x41;
inline constexpr uint32_t kSurfaceSync = 0x43;
inline constexpr uint32_t kMeInitialize = 0x44;
inline constexpr uint32_t kEventWrite = 0x46;
inline constexpr uint32_t kEventWriteEop = 0x47;
inline constexpr uint32_t kSetConfigReg = 0x68;

// A bounded writer over an IB: words past the end are refused and remembered (ok() turns false), never written.
class IbWriter {
 public:
  explicit IbWriter(ArrayView<uint32_t> words) : words_(words) {}
  void write(uint32_t word) {
    if (used_ >= words_.size()) [[unlikely]] {
      overflow_ = true;
      return;
    }
    words_[used_++] = word;
  }
  bool ok() const { return !overflow_; }
  uint32_t used() const { return static_cast<uint32_t>(used_); }

 private:
  ArrayView<uint32_t> words_;
  uint64_t used_ = 0;
  bool overflow_ = false;
};

// SET_CONFIG_REG of one register (3 words) into anything with write(uint32_t).
template <typename Sink>
void set_config_reg(Sink& sink, uint32_t reg, uint32_t value) {
  sink.write(type3(kSetConfigReg, 2));
  sink.write((reg - kConfigSpace.start) >> 2);
  sink.write(value);
}

}  // namespace hardware::amd_r600::pm4
