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

// Writing section 11 state into a command stream (docs/Hardware/AMD/Navi1x.md 11, 5.1): a register value is a byte offset in the register
// BAR and a value; it goes out as SET_SH_REG (0xB000-0xBFFF), SET_CONTEXT_REG (0x28000-0x2FFFF) or SET_UCONFIG_REG (0x30000-0x3FFFF),
// consecutive registers of one range in one packet. Anything else (privileged and config registers, unaligned offsets) is not section 11
// state and makes the writer fail.
//
// Not synchronized: the caller owns the writer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// One register write: byte offset and value.
struct RegisterValue {
  uint32_t offset;
  uint32_t value;
};

// The packet range of a state register, or absent for anything outside the three ranges of 11 (or not 4-byte aligned).
[[nodiscard]] Optional<amd_core::pm4::RegisterSpace> state_space(uint32_t byte_offset);
// The words emit_state() writes for `values` (packet headers and offsets included), or absent when one is not state.
[[nodiscard]] Optional<uint32_t> state_words(ArrayView<const RegisterValue> values);
// Writes `values` in order, merging runs of consecutive registers of one range into one packet.
void emit_state(amd_core::AmdCorePm4Writer& writer, ArrayView<const RegisterValue> values);
// One register.
void emit_state(amd_core::AmdCorePm4Writer& writer, uint32_t byte_offset, uint32_t value);

// A fixed-capacity list of register values that refuses to overflow.
template <uint32_t N>
struct RegisterList {
  RegisterValue values[N] = {};
  uint32_t count = 0;
  bool ok = true;
  void add(uint32_t offset, uint32_t value) {
    if (count >= N) [[unlikely]] {
      ok = false;
      return;
    }
    values[count++] = {offset, value};
  }
  ArrayView<const RegisterValue> view() const { return ArrayView<const RegisterValue>(values, count); }
  [[nodiscard]] Optional<uint32_t> find(uint32_t offset) const {
    for (uint32_t i = 0; i < count; ++i) {
      if (values[i].offset == offset) return values[i].value;
    }
    return {};
  }
};

}  // namespace hardware::amd_navi1x
