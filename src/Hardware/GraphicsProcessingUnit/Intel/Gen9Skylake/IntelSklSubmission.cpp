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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSubmission.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

MemStatus gen9_descriptor(const IntelSklIdentity& identity, const Gen9DescriptorConfig& config, uint64_t* descriptor) {
  if (!descriptor) [[unlikely]] return MemStatus::BadArgument;
  const intel_mem::IntelMemDevice device = identity.mem_device();
  if (device.graphics_version < 900 || device.graphics_version >= 1000) [[unlikely]] return MemStatus::Unsupported;
  if (config.software_id >= (1u << kSoftwareIdBits)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::DescriptorFields fields;
  fields.context = config.image_ggtt;
  fields.software_id = config.software_id;
  fields.legacy_32bit = config.legacy_32bit;
  fields.privileged = true;          // must be set (10.1 bit 8)
  fields.l3_llc_coherent = false;    // Gen8 only
  fields.force_pd_restore = false;   // never on Gen9 (9.2)
  fields.force_restore = config.force_restore;
  return intel_mem::encode_descriptor(device, fields, descriptor);
}

}  // namespace hardware::intel_skl
