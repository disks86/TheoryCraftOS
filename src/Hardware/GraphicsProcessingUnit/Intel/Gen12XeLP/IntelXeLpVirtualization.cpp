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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpVirtualization.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

bool sriov_capable(const XeLpFeatures& features) { return features.sriov; }

bool sriov_usable(const XeLpFeatures& features, bool guc_submission) { return features.sriov && guc_submission; }

MemStatus read_vf_capability(intel_mem::IntelMemUncore& uncore, bool* virtual_function) {
  if (virtual_function == nullptr) [[unlikely]] return MemStatus::BadArgument;
  uint32_t value = 0;
  if (!uncore.read32(kVfCapReg, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *virtual_function = (value & 1u) != 0;
  return MemStatus::Ok;
}

MemStatus ggtt_entry_for_function(const XeLpFeatures& features, uint64_t entry, uint32_t function, uint64_t* out) {
  if (out == nullptr || function > kMaxFunctionId || !features.sriov) [[unlikely]] return MemStatus::BadArgument;
  *out = (entry & ~(uint64_t{kMaxFunctionId} << 2)) | (uint64_t{function} << 2);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
