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

// Writing the pipeline registers of Navi2x.Registers.md from a command stream (docs/Hardware/AMD/Navi2x.md 11: SET_CONFIG_REG,
// SET_SH_REG, SET_CONTEXT_REG and SET_UCONFIG_REG by the register's offset range) and whole type-3 packets that AmdCorePm4Writer has no
// emitter for. Every helper checks the room first and writes the packet whole or not at all; a failure fails the writer for good, as
// AmdCorePm4Writer's own emitters do.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

using amd_core::AmdCorePm4Writer;

// The packet space of a register; false for a register below 0x8000 (not written by packets).
[[nodiscard]] inline bool pipe_packet_space(pipe::Space space, amd_core::pm4::RegisterSpace* out) {
  switch (space) {
    case pipe::Space::kConfig: *out = amd_core::pm4::RegisterSpace::kConfig; return true;
    case pipe::Space::kSh: *out = amd_core::pm4::RegisterSpace::kSh; return true;
    case pipe::Space::kContext: *out = amd_core::pm4::RegisterSpace::kContext; return true;
    case pipe::Space::kUconfig: *out = amd_core::pm4::RegisterSpace::kUconfig; return true;
    case pipe::Space::kOther: break;
  }
  return false;
}

// One register (SET_*_REG with one value).
inline void set_pipe_reg(AmdCorePm4Writer& w, const pipe::PipeReg& reg, uint32_t value) {
  amd_core::pm4::RegisterSpace space;
  if (!pipe_packet_space(reg.space, &space)) [[unlikely]] {
    w.refuse();
    return;
  }
  w.set_register(space, reg.word(), value);
}

// Consecutive registers from `first` (one SET_*_REG packet).
inline void set_pipe_regs(AmdCorePm4Writer& w, const pipe::PipeReg& first, ArrayView<const uint32_t> values) {
  amd_core::pm4::RegisterSpace space;
  if (!pipe_packet_space(first.space, &space)) [[unlikely]] {
    w.refuse();
    return;
  }
  w.set_registers(space, first.word(), values);
}

// A whole type-3 packet: header (count = body words - 1, the shader-type bit for packets the compute path must see, the predicate bit)
// and the body. An empty body, a body above 0x4000 words, or too little room fails the writer and writes nothing.
inline void emit_type3(AmdCorePm4Writer& w, uint8_t opcode, ArrayView<const uint32_t> body, bool compute = false, bool predicate = false) {
  const uint64_t n = body.size();
  if (!w.ok() || n == 0 || n > 0x4000 || n + 1 > w.room()) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(amd_core::pm4::type3_header(opcode, static_cast<uint32_t>(n - 1), compute, predicate));
  for (uint32_t v : body) w.word(v);
}

}  // namespace hardware::amd_navi2x
