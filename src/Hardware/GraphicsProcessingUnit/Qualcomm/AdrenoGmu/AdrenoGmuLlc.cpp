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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// `scid` repeated in `count` fields of `width` bits from bit 0.
constexpr uint32_t repeat(uint32_t scid, uint32_t width, uint32_t count) {
  const uint32_t field = scid & ((1u << width) - 1);
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) value |= field << (i * width);
  return value;
}

// SYSTEM_CACHE_CNTL_0 low nibble: write-no-alloc and its override enable (section 9.5).
constexpr uint32_t kWriteNoAllocate = 0x3;

}  // namespace

uint32_t llc_a6xx_system_cache_cntl1(const LlcScids& scids) {
  uint32_t value = 0;
  if (scids.gpu >= 0) value = repeat(static_cast<uint32_t>(scids.gpu), 5, 5);
  if (scids.htw >= 0) value |= (static_cast<uint32_t>(scids.htw) & 0x1f) << 25;
  return value;
}

uint32_t llc_gbif_scache_cntl1(Generation generation, const LlcScids& scids) {
  if (scids.gpu < 0) return 0;
  const auto scid = static_cast<uint32_t>(scids.gpu);
  switch (generation) {
    case Generation::A6xx: {
      uint32_t value = repeat(scid, 5, 5);
      if (scids.gpu_mv >= 0) value = (value & ~(0x1fu << 15)) | ((static_cast<uint32_t>(scids.gpu_mv) & 0x1f) << 15);
      return value;
    }
    case Generation::A7xx: return repeat(scid, 5, 6);
    case Generation::A8xx: return repeat(scid, 6, 5);
  }
  return 0;
}

uint32_t llc_gbif_scache_cntl0(Generation generation, uint32_t scid) {
  if (generation == Generation::A8xx) return (repeat(scid, 6, 3) << 10) | kLlcGfoEnable;
  return ((scid & 0x1f) << 10) | kLlcGfoEnable;
}

void AdrenoGmuLlc::bind(IAdrenoGmuLlcc* llcc, const ChipInfo& chip, PowerControl power, bool mmu500) {
  llcc_ = llcc;
  chip_ = &chip;
  power_ = power;
  mmu500_ = mmu500;
  active_ = LlcScids{};
}

LlcScids AdrenoGmuLlc::activate(AdrenoGmuRegisterMap& map) {
  active_ = LlcScids{};
  if (!llcc_ || !chip_ || power_ == PowerControl::Wrapper) return active_;
  uint32_t scid = 0;
  if (llcc_->activate(LlcSlice::Gpu, &scid)) active_.gpu = static_cast<int32_t>(scid & 0xff);
  if (llcc_->activate(LlcSlice::GpuHtw, &scid)) active_.htw = static_cast<int32_t>(scid & 0xff);
  const Generation g = generation(*chip_);
  if (g == Generation::A6xx && mmu500_ && llcc_->activate(LlcSlice::GpuMv, &scid)) active_.gpu_mv = static_cast<int32_t>(scid & 0xff);

  using namespace reg::gpu;
  if (g == Generation::A6xx && !mmu500_) {
    const uint32_t cntl1 = llc_a6xx_system_cache_cntl1(active_);
    if (cntl1 == 0 || !map.has_cx_misc()) return active_;
    map.cx_misc_write(reg::cx_misc::kSystemCacheCntl1, cntl1);
    const uint32_t cntl0 = map.cx_misc_read(reg::cx_misc::kSystemCacheCntl0);
    map.cx_misc_write(reg::cx_misc::kSystemCacheCntl0, (cntl0 & ~0xfu) | kWriteNoAllocate);
    return active_;
  }
  if (active_.gpu < 0) return active_;   // the HTW slice is only activated on these generations
  const auto gpu_scid = static_cast<uint32_t>(active_.gpu);
  if (g == Generation::A6xx) {
    const uint32_t cntl1 = map.gpu_read(kGbifScacheCntl1);
    map.gpu_write(kGbifScacheCntl1, (cntl1 & ~kLlcA6xxCntl1Mask) | llc_gbif_scache_cntl1(g, active_));
    if (is_a660_family(*chip_)) {
      const uint32_t cntl0 = map.gpu_read(kGbifScacheCntl0);
      map.gpu_write(kGbifScacheCntl0, (cntl0 & ~kLlcA660Cntl0Mask) | llc_gbif_scache_cntl0(g, gpu_scid));
    }
    return active_;
  }
  map.gpu_write(kGbifScacheCntl1, llc_gbif_scache_cntl1(g, active_));
  map.gpu_write(kGbifScacheCntl0, llc_gbif_scache_cntl0(g, gpu_scid));
  return active_;
}

void AdrenoGmuLlc::deactivate() {
  if (!llcc_) return;
  if (active_.gpu >= 0) llcc_->deactivate(LlcSlice::Gpu);
  if (active_.htw >= 0) llcc_->deactivate(LlcSlice::GpuHtw);
  if (active_.gpu_mv >= 0) llcc_->deactivate(LlcSlice::GpuMv);
  active_ = LlcScids{};
}

}  // namespace hardware::adreno_gmu
