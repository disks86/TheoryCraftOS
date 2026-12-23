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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t kGucBaseMask = 0xFFFFC000;   // DMA_GUC_WOPCM_OFFSET 31:14
constexpr uint32_t kGucSizeMask = 0xFFFFF000;   // GUC_WOPCM_SIZE 31:12
constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
}  // namespace

const char* uc_wopcm_error_name(UcWopcmError error) {
  switch (error) {
    case UcWopcmError::None: return "ok";
    case UcWopcmError::NoRoom: return "WOPCM layout does not fit";
    case UcWopcmError::SizeWriteFailed: return "GUC_WOPCM_SIZE did not lock";
    case UcWopcmError::OffsetWriteFailed: return "DMA_GUC_WOPCM_OFFSET did not lock";
  }
  return "unknown";
}

uint32_t uc_wopcm_size(const UcPlatform& p) {
  // xe's order: Lunar Lake or later first (so Battlemage gets 8 MiB, not the discrete 4 MiB), then discrete, then Meteor Lake.
  if (p.graphics_ip >= 2000) return 8 * kMiB;
  if (p.discrete) return 4 * kMiB;
  if (p.platform == UcPlatformId::MeteorLake || p.platform == UcPlatformId::ArrowLake) return 4 * kMiB;
  if (uc_is_gen9(p)) return 1 * kMiB;
  return 2 * kMiB;
}

uint32_t uc_wopcm_locked_size(const UcPlatform& p, bool guc_is_privileged) {
  if (!uc_follows_i915(p)) return p.platform == UcPlatformId::NovaLakeP ? 16 * kMiB : 8 * kMiB;
  // i915: the maximum only where the GuC is deprivileged; otherwise the table size.
  return guc_is_privileged ? uc_wopcm_size(p) : 8 * kMiB;
}

uint32_t uc_wopcm_context_reserved(const UcPlatform& p) {
  if (!uc_is_gen9(p)) return 36 * kKiB;
  return uc_is_gen9_lp(p) ? 24 * kKiB : 0;
}

bool uc_wopcm_valid(const UcPlatform& platform, const UcWopcmLayout& layout, uint32_t guc_upload, uint32_t huc_upload) {
  const uint32_t reserved = uc_wopcm_context_reserved(platform);
  if (layout.wopcm_size <= reserved) [[unlikely]] return false;
  const uint32_t usable = layout.wopcm_size - reserved;
  if (layout.guc_base >= usable || layout.guc_size > usable - layout.guc_base) [[unlikely]] return false;
  // (64-bit sums: an upload size near 4 GiB must fail the check, not wrap past it)
  if (uint64_t{layout.guc_size} < uint64_t{guc_upload} + kWopcmGucReserved + kWopcmGucStackReserved) [[unlikely]] return false;
  if (uint64_t{layout.guc_base} < uint64_t{huc_upload} + kWopcmReservedHead) [[unlikely]] return false;
  if (uc_is_gen9(platform)) {
    // "guc_base + 144 KiB must leave at least 4 bytes inside guc_size", and the HuC must fit the GuC part less its reserve.
    if (uint64_t{layout.guc_size} < uint64_t{layout.guc_base} + kWopcmGen9GucOffset + 4) [[unlikely]] return false;
    if (huc_upload > layout.guc_size - kWopcmGucReserved) [[unlikely]] return false;   // (guc_size >= 24 KiB from the check above)
  }
  return true;
}

UcWopcmError uc_wopcm_compute(const UcPlatform& platform, uint32_t wopcm_size, uint32_t guc_upload, uint32_t huc_upload, UcWopcmLayout* out) {
  const uint32_t reserved = uc_wopcm_context_reserved(platform);
  if (wopcm_size <= reserved || huc_upload > wopcm_size) [[unlikely]] return UcWopcmError::NoRoom;
  const uint32_t usable = wopcm_size - reserved;
  UcWopcmLayout layout;
  layout.wopcm_size = wopcm_size;
  uint32_t base = align_up(huc_upload + kWopcmReservedHead, kWopcmGucOffsetAlignment);   // (huc_upload <= wopcm_size: no wrap)
  base = base < usable ? base : usable;
  layout.guc_base = base;
  layout.guc_size = (usable - base) & kGucSizeMask;
  layout.huc_loading_agent = huc_upload != 0;
  if (!uc_wopcm_valid(platform, layout, guc_upload, huc_upload)) [[unlikely]] return UcWopcmError::NoRoom;
  *out = layout;
  return UcWopcmError::None;
}

UcWopcmError uc_wopcm_program(driver::IRegisterSpace& gt, const UcPlatform& platform, uint32_t guc_upload, uint32_t huc_upload, UcWopcmLayout* out) {
  const uint32_t offset_reg = gt.read32(reg::kDmaGucWopcmOffset);
  const uint32_t size_reg = gt.read32(reg::kGucWopcmSize);
  const bool valid = reg::kDmaGucWopcmOffset_Valid.take(offset_reg) != 0;
  const bool locked = reg::kGucWopcmSize_Locked.take(size_reg) != 0;
  if (valid && locked) {
    // Step 1: a layout is fixed until the next function-level reset. Take it, with the size the platform allows at most, and only validate.
    const bool privileged = reg::kGucShimControl2_GucIsPrivileged.take(gt.read32(reg::kGucShimControl2)) != 0;
    UcWopcmLayout layout;
    layout.wopcm_size = uc_wopcm_locked_size(platform, privileged);
    layout.guc_base = offset_reg & kGucBaseMask;
    layout.guc_size = size_reg & kGucSizeMask;
    layout.was_locked = true;
    layout.huc_loading_agent = reg::kDmaGucWopcmOffset_HucLoadingAgent.take(offset_reg) != 0;
    if (!uc_wopcm_valid(platform, layout, guc_upload, huc_upload)) [[unlikely]] return UcWopcmError::NoRoom;
    *out = layout;
    return UcWopcmError::None;
  }

  UcWopcmLayout layout;
  const UcWopcmError error = uc_wopcm_compute(platform, uc_wopcm_size(platform), guc_upload, huc_upload, &layout);
  if (error != UcWopcmError::None) [[unlikely]] return error;
  // Step 4: both registers are write-once; read each back to see the value and the lock took.
  const uint32_t size_value = layout.guc_size | reg::kGucWopcmSize_Locked.mask();
  gt.write32(reg::kGucWopcmSize, size_value);
  const uint32_t size_back = gt.read32(reg::kGucWopcmSize);
  if ((size_back & (kGucSizeMask | reg::kGucWopcmSize_Locked.mask())) != size_value) [[unlikely]] return UcWopcmError::SizeWriteFailed;
  const uint32_t offset_value =
      layout.guc_base | (layout.huc_loading_agent ? reg::kDmaGucWopcmOffset_HucLoadingAgent.mask() : 0) | reg::kDmaGucWopcmOffset_Valid.mask();
  gt.write32(reg::kDmaGucWopcmOffset, offset_value);
  const uint32_t offset_back = gt.read32(reg::kDmaGucWopcmOffset);
  constexpr uint32_t kOffsetBits = kGucBaseMask | reg::kDmaGucWopcmOffset_HucLoadingAgent.mask() | reg::kDmaGucWopcmOffset_Valid.mask();
  if ((offset_back & kOffsetBits) != offset_value) [[unlikely]] return UcWopcmError::OffsetWriteFailed;
  *out = layout;
  return UcWopcmError::None;
}

}  // namespace hardware::intel_uc
