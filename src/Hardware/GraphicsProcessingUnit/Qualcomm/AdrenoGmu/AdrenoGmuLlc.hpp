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

// The GPU's last-level-cache (system cache) slices (docs/Hardware/Qualcomm/AdrenoGmu.md section 9.5): activated, and their slice ids
// programmed, at the end of every GMU resume; deactivated first thing at every suspend (the registers do not survive a collapse).
//
// The slices belong to the SoC's LLCC, which a Qualcomm SoC support unit drives; this unit reaches it through IAdrenoGmuLlcc. A slice that does
// not activate is skipped: its fields are not written. GMU-wrapper chips do not use the LLC. Not locked: the GMU instance calls these from its
// resume and suspend paths.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_gmu {

enum class LlcSlice : uint8_t {
  Gpu,      // the GPU's slice
  GpuHtw,   // the GPU page-table walker's slice
  GpuMv,    // KGSL's optional "GPU MV" slice for the CCU (A6xx with an MMU-500, when the device tree provides it)
};

class IAdrenoGmuLlcc {
 public:
  // Activates the slice and gives its slice id (SCID). False when the SoC has no such slice or it did not activate.
  [[nodiscard]] virtual bool activate(LlcSlice slice, uint32_t* scid) = 0;
  virtual void deactivate(LlcSlice slice) = 0;

 protected:
  IAdrenoGmuLlcc() = default;
  ~IAdrenoGmuLlcc() = default;
};

// The register values of section 9.5 for the SCIDs that activated (-1: none).
struct LlcScids {
  int32_t gpu = -1, htw = -1, gpu_mv = -1;
};
// A6xx without an MMU-500: SYSTEM_CACHE_CNTL_1 (0: write nothing).
uint32_t llc_a6xx_system_cache_cntl1(const LlcScids& scids);
// The GPU SCID in the GBIF_SCACHE_CNTL1 fields of the generation (A6xx with an MMU-500: five 5-bit fields, the GPU MV SCID at 19:15 when present;
// A7xx six 5-bit fields; A8xx five 6-bit fields), and the CNTL0 value (A660 family / A7xx: SCID << 10 | bit 8; A8xx three 6-bit fields | bit 8).
uint32_t llc_gbif_scache_cntl1(Generation generation, const LlcScids& scids);
uint32_t llc_gbif_scache_cntl0(Generation generation, uint32_t scid);
// The mask of the CNTL1 fields an A6xx MMU-500 read-modify-write replaces (bits 24:0), and of the A660 CNTL0 update (14:10 and 8).
inline constexpr uint32_t kLlcA6xxCntl1Mask = 0x01ffffff;
inline constexpr uint32_t kLlcA660Cntl0Mask = (0x1fu << 10) | (1u << 8);
inline constexpr uint32_t kLlcGfoEnable = 1u << 8;

class AdrenoGmuLlc {
 public:
  // `mmu500`: the GPU's SMMU is an MMU-500 (page-table attributes then decide the write-allocate policy).
  void bind(IAdrenoGmuLlcc* llcc, const ChipInfo& chip, PowerControl power, bool mmu500);
  // End of resume (section 7.2 step 13): activates the slices and programs the SCIDs. Returns the SCIDs that activated.
  LlcScids activate(AdrenoGmuRegisterMap& map);
  // Start of suspend: deactivates every slice activated before.
  void deactivate();
  const LlcScids& active() const { return active_; }

 private:
  IAdrenoGmuLlcc* llcc_ = nullptr;
  const ChipInfo* chip_ = nullptr;
  PowerControl power_ = PowerControl::Wrapper;
  bool mmu500_ = false;
  LlcScids active_{};
};

}  // namespace hardware::adreno_gmu
