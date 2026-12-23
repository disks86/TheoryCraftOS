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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFields.hpp"

namespace hardware::viv_vip {

using viv_gc::VivGcCommandWriter;

bool instruction_address(uint32_t descriptor_address, uint32_t flags, bool shifted, uint32_t* value) {
  if ((descriptor_address & (kDescriptorAlignment - 1)) != 0 || flags > 0x1F) [[unlikely]] return false;
  if (shifted) {
    // Customer 0x85 (galcore only): bits 25:0 hold the address >> 6; no source shows flag bits in that layout.
    if (flags != 0) [[unlikely]] return false;
    *value = descriptor_address >> 6;
    return true;
  }
  *value = descriptor_address | flags;
  return true;
}

void append_nn_job(VivGcCommandWriter& writer, uint32_t descriptor_address, const JobOptions& options) {
  uint32_t address = 0;
  if (!instruction_address(descriptor_address, 0, options.shifted_instruction_address, &address)) [[unlikely]] {
    writer.fail();
    return;
  }
  const bool vendor = options.form == JobForm::Vendor;
  if (vendor) {
    writer.load_state(reg::kGlSramRemapAddress, options.sram_remap);
    writer.load_state(reg::kGlSramRemapAddress, options.sram_remap);
  }
  writer.load_state(reg::kGlOcbRemapStart, 0);
  writer.load_state(reg::kGlOcbRemapEnd, 0);
  writer.load_state(reg::kGlNnConfig, options.nn_config);
  if (vendor) {
    writer.load_state(reg::kGlUnk03950, 0);
    writer.load_state(reg::kGlShaderIndex, 0);
  }
  writer.load_state(reg::kPsNnInstAddr, address);
  writer.load_state(reg::kPsUnk10a4, 0);
}

void append_tp_job(VivGcCommandWriter& writer, uint32_t descriptor_address, uint32_t index, uint32_t count, bool marks_unk03950,
                   const JobOptions& options) {
  if (count == 0 || index >= count) [[unlikely]] {
    writer.fail();
    return;
  }
  const bool more = index + 1 < count;
  uint32_t address = 0;
  if (!instruction_address(descriptor_address, more ? kTpMoreCores : 0, options.shifted_instruction_address, &address)) [[unlikely]] {
    writer.fail();
    return;
  }
  const bool vendor = options.form == JobForm::Vendor;
  if (vendor) {
    writer.load_state(reg::kGlSramRemapAddress, options.sram_remap);
    if (index == 0) writer.load_state(reg::kGlSramRemapAddress, options.sram_remap);
  }
  writer.load_state(reg::kGlOcbRemapStart, 0);
  writer.load_state(reg::kGlOcbRemapEnd, 0);
  writer.load_state(reg::kGlTpConfig, 0);
  writer.load_state(reg::kGlUnk03950, more && marks_unk03950 ? kUnk03950MoreCores : 0);
  if (vendor) writer.load_state(reg::kGlShaderIndex, 0);
  writer.load_state(reg::kPsTpInstAddr, address);
  if (!more) writer.load_state(reg::kPsUnk10a4, 0);
}

void append_epilogue(VivGcCommandWriter& writer) {
  writer.load_state(reg::kGlFlushCache, kEpilogueFlush);
  writer.load_state(reg::kGlFlushCache, kEpilogueFlush);
}

void append_first_submission(VivGcCommandWriter& writer) {
  writer.load_state(reg::kPaSystemMode, kPaSystemModeValue);
  writer.load_state(reg::kGlApiMode, kGlApiModeOpenCl);
}

}  // namespace hardware::viv_vip
