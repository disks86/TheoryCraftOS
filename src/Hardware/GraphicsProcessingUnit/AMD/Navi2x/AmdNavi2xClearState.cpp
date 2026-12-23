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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"

namespace hardware::amd_navi2x {
namespace {

// A type-3 header: `count` = words after the header - 1.
constexpr uint32_t type3(uint8_t opcode, uint32_t count) { return (3u << 30) | ((count & 0x3FFFu) << 16) | (uint32_t{opcode} << 8); }

constexpr uint32_t buffer_words() {
  uint32_t words = 2 + 3 + 3 + 2 + 2;
  for (const ClearStateExtent& extent : kClearStateExtents) words += 2 + extent.count;
  return words;
}
static_assert(buffer_words() == 949, "Navi2x.ClearState.md: 937 extent words plus 12");

// Writes the buffer; the caller has checked the room.
uint32_t emit_buffer(ArrayView<uint32_t> out) {
  uint32_t at = 0;
  auto put = [&](uint32_t word) { out[at++] = word; };
  put(type3(kOpcodePreambleCntl, 0));
  put(kPreambleBeginClearState);
  put(type3(kOpcodeContextControl, 1));
  put(kContextControlLoad);
  put(kContextControlLoad);
  uint32_t value = 0;
  for (const ClearStateExtent& extent : kClearStateExtents) {
    put(type3(kOpcodeSetContextReg, extent.count));
    put(extent.first - kContextRegBase);
    for (uint32_t i = 0; i < extent.count; ++i) put(kClearStateValues[value++]);
  }
  put(type3(kOpcodeSetContextReg, 1));
  put(kPaScTileSteeringOverride - kContextRegBase);
  put(0);   // 7.5 step 7: 0 on GFX10.3
  put(type3(kOpcodePreambleCntl, 0));
  put(kPreambleEndClearState);
  put(type3(kOpcodeClearState, 0));
  put(0);
  return at;
}

}  // namespace

uint32_t clear_state_buffer_words() { return buffer_words(); }
uint32_t clear_state_ring_words() { return buffer_words() + 4; }

bool build_clear_state_buffer(ArrayView<uint32_t> out) {
  if (out.size() < buffer_words()) [[unlikely]] return false;
  emit_buffer(out);
  return true;
}

bool build_clear_state_ring_stream(ArrayView<uint32_t> out) {
  if (out.size() < clear_state_ring_words()) [[unlikely]] return false;
  uint32_t at = emit_buffer(out);
  out[at++] = type3(kOpcodeSetBase, 2);
  out[at++] = kSetBaseCePartition;
  out[at++] = kCePartitionBase;
  out[at++] = kCePartitionBase;
  return true;
}

bool copy_cleaner_shader(ArrayView<uint32_t> out) {
  if (out.size() < kCleanerShaderWords) [[unlikely]] return false;
  return out.copy_from(ArrayView<const uint32_t>(kCleanerShader));
}

bool cleaner_shader_address(uint64_t gpu_address, CleanerShaderAddress* out) {
  if ((gpu_address & (kCleanerShaderAlignment - 1)) != 0) [[unlikely]] return false;
  const uint64_t shifted = gpu_address >> 8;
  out->low = static_cast<uint32_t>(shifted);
  out->high = static_cast<uint32_t>(shifted >> 32);
  return true;
}

bool build_run_cleaner_shader(ArrayView<uint32_t> out) {
  if (out.size() < 2) [[unlikely]] return false;
  out[0] = type3(kOpcodeRunCleanerShader, 0);
  out[1] = 0;
  return true;
}

}  // namespace hardware::amd_navi2x
