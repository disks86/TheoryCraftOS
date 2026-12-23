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

// The register source of the READ_MMR_REG query for GFX9 (docs/Hardware/AMD/Vega.md 6.4, 17): the allow list of 17 (GRBM_STATUS,
// GRBM_STATUS2, GRBM_STATUS_SE0..3, SDMA0/SDMA1_STATUS_REG, CP_STAT, CP_STALLED_STAT1..3, CP_CPF_BUSY_STAT, CP_CPF_STALLED_STAT1,
// CP_CPF_STATUS, CP_CPC_BUSY_STAT, CP_CPC_STALLED_STAT1, CP_CPC_STATUS, GB_ADDR_CONFIG, DB_DEBUG2), every other offset refused;
// GB_ADDR_CONFIG and DB_DEBUG2 answered from the values cached at init, the others read live under the GRBM_GFX_INDEX selection the
// request names. AmdgpuCore's read_mmr_run walks the request and AmdCoreInfo holds the reset domain and GFXOFF around it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"

namespace hardware::amd_gfx9 {

class AmdGfx9ReadMmr final : public amd_core::IReadMmrSource {
 public:
  // Reads the two cached values (refresh_cache) at once.
  explicit AmdGfx9ReadMmr(AmdGfx9Gc& gc);
  AmdGfx9ReadMmr(const AmdGfx9ReadMmr&) = delete;
  AmdGfx9ReadMmr& operator=(const AmdGfx9ReadMmr&) = delete;

  // GB_ADDR_CONFIG (the 5.3 value) and DB_DEBUG2, read again (at init and after a reset).
  void refresh_cache();
  uint32_t cached_gb_addr_config() const { return gb_addr_config_; }
  uint32_t cached_db_debug2() const { return db_debug2_; }

  // Whether a dword offset is on the allow list.
  bool allowed(uint32_t dword_offset) const;

  // IReadMmrSource. `se` / `sh` are kReadMmrBroadcast or an index (checked by read_mmr_decode).
  [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

  static constexpr uint32_t kListedRegisters = 20;

 private:
  enum class Kind : uint8_t { kLive, kGbAddrConfig, kDbDebug2 };
  struct Entry {
    uint32_t word;
    Kind kind;
  };
  [[nodiscard]] const Entry* find(uint32_t dword_offset) const;

  AmdGfx9Gc& gc_;
  Entry entries_[kListedRegisters] = {};
  uint32_t count_ = 0;
  uint32_t gb_addr_config_ = 0;
  uint32_t db_debug2_ = 0;
};

}  // namespace hardware::amd_gfx9
