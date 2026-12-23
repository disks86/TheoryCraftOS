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

// The graphics block configuration of docs/Hardware/AMD/SouthernSeaIslands.md section 7.6:
//   1. the HDP surface slots, GRBM_CNTL, SRBM interrupts, BIF_FB_EN;
//   2-3. GB_ADDR_CONFIG with the run-time row size and its copies (DMIF, HDP, both DMA / SDMA engines, UVD);
//   4. the tile-mode and macro-tile tables of the TileModes companion (generated into AmdSiTileModes.hpp), ROW tile splits resolved;
//   5. render-backend discovery and PA_SC_RASTER_CONFIG per SE (the radeon algorithm);
//   6. shader-array discovery (active CUs) and GFX6's SPI_STATIC_THREAD_MGMT_3 bit;
//   7. the constants table; 8. the 50 us settle.
// What it found (tile tables, RB masks, CU bitmaps, raster configurations) is kept for user space (section 17).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiTileModes.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kTileModeCount = 32;
inline constexpr uint32_t kMacroTileModeCount = 16;
inline constexpr uint32_t kMaxShaderEngines = 4;
inline constexpr uint32_t kMaxShPerSe = 2;

// The amdgpu table of the chip (TileModes companion sections 1 and 2; Tahiti and Pitcairn share one, so do Kabini, Kaveri and Mullins).
const tables::TileModeTable& tile_mode_table(Chip chip);
// 9.8 TILE_SPLIT code of the memory row size (1, 2, 4 KiB = 4, 5, 6).
uint32_t row_tile_split_code(uint32_t mc_arb_ramcfg);

struct TileModes {
  uint32_t modes[kTileModeCount] = {};
  uint32_t macro[kMacroTileModeCount] = {};
  bool has_macro = false;
};
// The words written to GB_TILE_MODE0..31 (and GB_MACROTILE_MODE0..15): the table with the row-size tile split placed in the ROW entries.
TileModes resolve_tile_modes(const tables::TileModeTable& table, uint32_t mc_arb_ramcfg);

// 7.6 step 5. `disabled_per_sh[se][sh]` are the low (RBs per SE / SHs per SE) bits read for that SE / SH; the disabled mask places them at
// (se * SHs + sh) * slot width; the enabled mask is the complement over RBs per SE * SEs bits.
struct RbConfig {
  uint32_t disabled_mask = 0;
  uint32_t enabled_mask = 0;
  uint32_t raster_config[kMaxShaderEngines] = {};
};
uint32_t rb_disabled_bits(const ChipInfo& info, uint32_t cc_rb_backend_disable, uint32_t gc_user_rb_backend_disable);
RbConfig compute_rb_config(const ChipInfo& info, const uint32_t (&disabled_per_sh)[kMaxShaderEngines][kMaxShPerSe]);
// 7.6 step 6: the active CUs of one SH from the two shader-array registers.
uint32_t active_cu_bitmap(const ChipInfo& info, uint32_t cc_gc_shader_array_config, uint32_t gc_user_shader_array_config);
// GFX6: the SPI_STATIC_THREAD_MGMT_3 bit to clear (bit positions 0, 1, 3, 6, 10, 15 tried in order), or 0 when none of them is active.
uint32_t spi_static_thread_bit(uint32_t active_cus);

struct GfxConfig {
  uint32_t gb_addr_config = 0;
  TileModes tiles;
  RbConfig rbs;
  uint32_t active_cus[kMaxShaderEngines][kMaxShPerSe] = {};
  uint32_t active_cu_count = 0;
};

class AmdSiGfx {
 public:
  AmdSiGfx(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  AmdSiGfx(const AmdSiGfx&) = delete;
  AmdSiGfx& operator=(const AmdSiGfx&) = delete;

  // 7.6 steps 1 to 8 with the memory controller's MC_ARB_RAMCFG (row size).
  GfxConfig configure(uint32_t mc_arb_ramcfg);
  // The steps on their own (configure calls them in order).
  void write_tile_modes(const TileModes& tiles);
  RbConfig setup_render_backends();
  void setup_shader_arrays(GfxConfig* config);
  void write_constants();

 private:
  AmdSiRegisterAccess& access_;
  Chip chip_;
};

}  // namespace hardware::amd_si
