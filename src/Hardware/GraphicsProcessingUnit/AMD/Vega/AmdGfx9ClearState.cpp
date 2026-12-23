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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;
namespace p9 = amd_core::packet::pm4_gfx9;
using amd_core::pm4::type3_header;

static_assert(kClearStateWords == 9 + 2 * clear_state::kExtentCount + clear_state::kRegisterCount);
static_assert(clear_state::kContextStart == p9::set_context_reg::kStart && clear_state::kContextEnd == p9::set_context_reg::kEnd);

bool emit_clear_state(amd_core::AmdCorePm4Writer& writer) {
  if (writer.room() < kClearStateWords) [[unlikely]] {
    writer.refuse();
    return false;
  }
  // Step 1.
  writer.word(type3_header(p9::preamble_cntl::kOpcode, 0));
  writer.word(p9::preamble_cntl::kPreambleBeginClearState.place(1));
  // Step 2.
  writer.word(type3_header(p9::context_control::kOpcode, 1));
  writer.word(kCsbContextControl);
  writer.word(kCsbContextControl);
  // Step 3: SET_CONTEXT_REG(count) with the offset from 0xA000 and the values.
  for (const clear_state::Extent& extent : clear_state::kExtents) {
    writer.set_registers(amd_core::pm4::RegisterSpace::kContext, extent.first, extent.values);
  }
  // Steps 4 and 5.
  writer.word(type3_header(p9::preamble_cntl::kOpcode, 0));
  writer.word(p9::preamble_cntl::kPreambleEndClearState);
  writer.word(type3_header(p9::clear_state::kOpcode, 0));
  writer.word(0);
  return writer.ok();
}

uint32_t build_clear_state_buffer(ArrayView<uint32_t> buffer) {
  if (buffer.size() < kClearStateWords) [[unlikely]] return 0;
  amd_core::AmdCorePm4Writer writer(buffer.first(kClearStateWords), amd_core::CpGeneration::kGfx9);
  if (!emit_clear_state(writer)) [[unlikely]] return 0;
  return writer.written();
}

GcStatus start_gfx_preamble(AmdGfx9Gc& gc) {
  if (!chip_info(gc.chip()).graphics) [[unlikely]] return GcStatus::kBadArgument;
  gc.write(kCpMaxContext, kCpMaxContext_MaxContext.place(kMaxHardwareContexts - 1));
  gc.write(kCpDeviceId, 1);
  return gc.cp_gfx_enable(true);
}

bool emit_gfx_preamble(AmdGfx9Gc& gc, amd_core::AmdCorePm4Writer& writer) {
  uint32_t index_type = 0;
  if (!chip_info(gc.chip()).graphics || !gc.gc_word(kVgtIndexType, &index_type) || index_type < p9::set_uconfig_reg::kStart ||
      index_type >= p9::set_uconfig_reg::kEnd || writer.room() < kGfxPreambleWords) [[unlikely]] {
    writer.refuse();
    return false;
  }
  if (!emit_clear_state(writer)) [[unlikely]] return false;
  writer.word(type3_header(p9::set_base::kOpcode, 2));
  writer.word(p9::set_base::kCePartitionBase << p9::set_base::kBaseIndexShift);
  writer.word(kCeRamPartition);
  writer.word(kCeRamPartition);
  writer.word(type3_header(p9::set_uconfig_reg::kOpcode, 1));
  writer.word((index_type - p9::set_uconfig_reg::kStart) | p9::set_uconfig_reg::kIndexType.place(1));
  writer.word(0);
  return writer.ok();
}

}  // namespace hardware::amd_gfx9
