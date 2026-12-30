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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"

namespace hardware::amd_navi1x {

using amd_core::pm4::RegisterSpace;

Optional<RegisterSpace> state_space(uint32_t byte_offset) {
  if (byte_offset % 4 != 0) [[unlikely]] return {};
  if (byte_offset >= 0xB000 && byte_offset < 0xC000) return RegisterSpace::kSh;
  if (byte_offset >= 0x28000 && byte_offset < 0x30000) return RegisterSpace::kContext;
  if (byte_offset >= 0x30000 && byte_offset < 0x40000) return RegisterSpace::kUconfig;
  return {};
}

namespace {

// Registers per packet: a run longer than this is split (the staging array of emit_state).
constexpr uint64_t kMaxRun = 64;

// The length of the run of consecutive registers of one range starting at `first`.
uint64_t run_length(ArrayView<const RegisterValue> values, uint64_t first, RegisterSpace space) {
  uint64_t n = 1;
  while (first + n < values.size() && n < kMaxRun) {
    const RegisterValue& next = values[first + n];
    Optional<RegisterSpace> s = state_space(next.offset);
    if (!s || *s != space || next.offset != values[first].offset + 4 * n) break;
    ++n;
  }
  return n;
}

}  // namespace

Optional<uint32_t> state_words(ArrayView<const RegisterValue> values) {
  uint64_t words = 0;
  for (uint64_t i = 0; i < values.size();) {
    Optional<RegisterSpace> space = state_space(values[i].offset);
    if (!space) [[unlikely]] return {};
    const uint64_t n = run_length(values, i, *space);
    words += n + 2;
    i += n;
  }
  if (words > 0xFFFFFFFFu) [[unlikely]] return {};
  return static_cast<uint32_t>(words);
}

void emit_state(amd_core::AmdCorePm4Writer& writer, ArrayView<const RegisterValue> values) {
  if (!state_words(values)) [[unlikely]] {
    writer.refuse();
    return;
  }
  uint32_t run[kMaxRun];
  for (uint64_t i = 0; i < values.size() && writer.ok();) {
    const RegisterSpace space = *state_space(values[i].offset);
    const uint64_t n = run_length(values, i, space);
    for (uint64_t k = 0; k < n; ++k) run[k] = values[i + k].value;
    writer.set_registers(space, values[i].offset / 4, ArrayView<const uint32_t>(run, n));
    i += n;
  }
}

void emit_state(amd_core::AmdCorePm4Writer& writer, uint32_t byte_offset, uint32_t value) {
  const RegisterValue one{byte_offset, value};
  emit_state(writer, ArrayView<const RegisterValue>(&one, 1));
}

}  // namespace hardware::amd_navi1x
