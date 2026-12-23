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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// Registers both generations have at the same offset.
static_assert(g6::kGbAddrConfig == g7::kGbAddrConfig && g6::kGbTileMode0 == g7::kGbTileMode0 && g6::kHdpAddrConfig == g7::kHdpAddrConfig);
static_assert(g6::kCcRbBackendDisable == g7::kCcRbBackendDisable && g6::kGcUserRbBackendDisable == g7::kGcUserRbBackendDisable);
static_assert(g6::kCcGcShaderArrayConfig == g7::kCcGcShaderArrayConfig && g6::kPaScRasterConfig == g7::kPaScRasterConfig);
static_assert(g6::kGrbmCntl == g7::kGrbmCntl && g6::kSrbmIntCntl == g7::kSrbmIntCntl && g6::kBifFbEn == g7::kBifFbEn);

// Registers of the second DMA / SDMA engine are those of the first plus DMA1_REGISTER_OFFSET / SDMA1_REGISTER_OFFSET (Registers companion).
constexpr uint32_t kSecondEngineOffset = 0x800;
constexpr uint32_t kTileSplitShift = 11;
constexpr uint32_t kTileSplitMask = 7u << kTileSplitShift;
constexpr uint32_t kRbValid = 1u << 0;   // CC_RB_BACKEND_DISABLE bit 0
constexpr uint32_t kRbDisableBits = 0x00FF0000;

// 7.6 step 5: RB_MAP value for an RB pair (index = the two enabled bits).
constexpr uint32_t kRbMapForPair[4] = {g6::kPaScRasterConfig_RasterConfigRbMap2,   // empty pair, GFX6 (GFX7 uses PKR_MAP instead)
                                       g6::kPaScRasterConfig_RasterConfigRbMap0, g6::kPaScRasterConfig_RasterConfigRbMap3,
                                       g6::kPaScRasterConfig_RasterConfigRbMap2};

uint32_t low_mask(uint32_t bits) { return bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1; }

}  // namespace

const tables::TileModeTable& tile_mode_table(Chip chip) {
  switch (chip) {
    case Chip::Tahiti:
    case Chip::Pitcairn: return tables::kGfx6TahitiPitcairn;
    case Chip::CapeVerde: return tables::kGfx6CapeVerde;
    case Chip::Oland: return tables::kGfx6Oland;
    case Chip::Hainan: return tables::kGfx6Hainan;
    case Chip::Bonaire: return tables::kGfx7Bonaire;
    case Chip::Hawaii: return tables::kGfx7Hawaii;
    case Chip::Kaveri:
    case Chip::Kabini:
    case Chip::Mullins:
    case Chip::Count: break;
  }
  return tables::kGfx7KabiniKaveriMullins;
}

uint32_t row_tile_split_code(uint32_t mc_arb_ramcfg) {
  const uint32_t kib = row_size_kib(mc_arb_ramcfg);
  return kib >= 4 ? 6 : kib >= 2 ? 5 : 4;
}

TileModes resolve_tile_modes(const tables::TileModeTable& table, uint32_t mc_arb_ramcfg) {
  TileModes out;
  const uint32_t split = row_tile_split_code(mc_arb_ramcfg) << kTileSplitShift;
  for (uint32_t i = 0; i < kTileModeCount; ++i) {
    const uint32_t row = 0u - ((table.row_split >> i) & 1);   // all ones for a ROW entry
    out.modes[i] = (table.modes[i] & ~(kTileSplitMask & row)) | (split & row);
  }
  out.has_macro = table.has_macro;
  for (uint32_t i = 0; i < kMacroTileModeCount; ++i) out.macro[i] = table.macro[i];
  return out;
}

uint32_t rb_disabled_bits(const ChipInfo& info, uint32_t cc_rb_backend_disable, uint32_t gc_user_rb_backend_disable) {
  uint32_t data = (cc_rb_backend_disable & kRbValid) != 0 ? cc_rb_backend_disable & kRbDisableBits : 0;
  data |= gc_user_rb_backend_disable;
  data >>= 16;
  return data & low_mask(rb_bits_per_sh(info));
}

RbConfig compute_rb_config(const ChipInfo& info, const uint32_t (&disabled_per_sh)[kMaxShaderEngines][kMaxShPerSe]) {
  RbConfig out;
  const Geometry& g = info.geometry;
  const uint32_t ses = g.shader_engines < kMaxShaderEngines ? g.shader_engines : kMaxShaderEngines;
  const uint32_t shs = g.shs_per_se < kMaxShPerSe ? g.shs_per_se : kMaxShPerSe;
  const uint32_t slot = rb_slot_width(info);
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sh = 0; sh < shs; ++sh) out.disabled_mask |= disabled_per_sh[se][sh] << ((se * shs + sh) * slot);
  }
  out.enabled_mask = ~out.disabled_mask & low_mask(uint32_t{g.rbs_per_se} * g.shader_engines);
  const bool gfx7 = info.generation == Generation::Gfx7;
  uint32_t enabled = out.enabled_mask;
  for (uint32_t se = 0; se < ses; ++se) {
    uint32_t data = 0;
    for (uint32_t sh = 0; sh < shs; ++sh) {
      const uint32_t pair = enabled & 3;
      if (pair == 0 && gfx7) {
        // GFX7: an empty pair sets PKR_MAP 3 for the first SH and 0 for the second.
        data |= (sh == 0 ? 3u : 0u) << g7::kPaScRasterConfig_PkrMapShift;
      } else {
        data |= kRbMapForPair[pair] << (2 * (se * shs + sh));
      }
      enabled >>= 2;
    }
    out.raster_config[se] = data;
  }
  return out;
}

uint32_t active_cu_bitmap(const ChipInfo& info, uint32_t cc_gc_shader_array_config, uint32_t gc_user_shader_array_config) {
  const uint32_t inactive = (cc_gc_shader_array_config | gc_user_shader_array_config) >> g6::kCcGcShaderArrayConfig_InactiveCusShift;
  return ~inactive & low_mask(info.geometry.cus_per_sh);
}

uint32_t spi_static_thread_bit(uint32_t active_cus) {
  uint32_t mask = 1;
  for (uint32_t k = 0; k < 6; ++k) {
    mask <<= k;   // positions 0, 1, 3, 6, 10, 15
    if ((active_cus & mask) != 0) return mask;
  }
  return 0;
}

void AmdSiGfx::write_tile_modes(const TileModes& tiles) {
  for (uint32_t i = 0; i < kTileModeCount; ++i) access_.write(g6::kGbTileMode0 + 4 * i, tiles.modes[i]);
  if (access_.generation() == Generation::Gfx7 && tiles.has_macro) {
    for (uint32_t i = 0; i < kMacroTileModeCount; ++i) access_.write(g7::kGbMacrotileMode0 + 4 * i, tiles.macro[i]);
  }
}

RbConfig AmdSiGfx::setup_render_backends() {
  const ChipInfo& info = chip_info(chip_);
  const Geometry& g = info.geometry;
  uint32_t disabled[kMaxShaderEngines][kMaxShPerSe] = {};
  {
    AmdSiRegisterAccess::GrbmSelection selection(access_, 0, 0);
    for (uint32_t se = 0; se < g.shader_engines && se < kMaxShaderEngines; ++se) {
      for (uint32_t sh = 0; sh < g.shs_per_se && sh < kMaxShPerSe; ++sh) {
        selection.select(se, sh);
        const uint32_t cc = access_.read(g6::kCcRbBackendDisable);
        const uint32_t user = access_.read(g6::kGcUserRbBackendDisable);
        disabled[se][sh] = rb_disabled_bits(info, cc, user);
      }
    }
  }
  const RbConfig config = compute_rb_config(info, disabled);
  {
    AmdSiRegisterAccess::GrbmSelection selection(access_, 0, AmdSiRegisterAccess::kAll);
    for (uint32_t se = 0; se < g.shader_engines && se < kMaxShaderEngines; ++se) {
      selection.select(se, AmdSiRegisterAccess::kAll);
      access_.write(g6::kPaScRasterConfig, config.raster_config[se]);
    }
  }
  return config;
}

void AmdSiGfx::setup_shader_arrays(GfxConfig* config) {
  const ChipInfo& info = chip_info(chip_);
  const Geometry& g = info.geometry;
  const bool gfx6 = info.generation == Generation::Gfx6;
  config->active_cu_count = 0;
  AmdSiRegisterAccess::GrbmSelection selection(access_, 0, 0);
  for (uint32_t se = 0; se < g.shader_engines && se < kMaxShaderEngines; ++se) {
    for (uint32_t sh = 0; sh < g.shs_per_se && sh < kMaxShPerSe; ++sh) {
      selection.select(se, sh);
      const uint32_t cc = access_.read(g6::kCcGcShaderArrayConfig);
      const uint32_t user = access_.read(g6::kGcUserShaderArrayConfig);
      const uint32_t active = active_cu_bitmap(info, cc, user);
      config->active_cus[se][sh] = active;
      config->active_cu_count += static_cast<uint32_t>(__builtin_popcount(active));
      if (gfx6) {
        const uint32_t bit = spi_static_thread_bit(active);
        if (bit != 0) {
          const uint32_t value = access_.read(g6::kSpiStaticThreadMgmt3);
          access_.write(g6::kSpiStaticThreadMgmt3, value & ~bit);
        }
      }
    }
  }
}

void AmdSiGfx::write_constants() {
  const ChipInfo& info = chip_info(chip_);
  const bool gfx7 = info.generation == Generation::Gfx7;
  if (!gfx7) {
    access_.write(g6::kCpQueueThresholds,
                  0x16u << g6::kCpQueueThresholds_RoqIb1StartShift | 0x2Bu << g6::kCpQueueThresholds_RoqIb2StartShift);
  }
  access_.write(g6::kCpMeqThresholds, 0x30u << g6::kCpMeqThresholds_Meq1StartShift | 0x60u << g6::kCpMeqThresholds_Meq2StartShift);
  if (gfx7) {
    access_.write(g7::kSxDebug1, 0x20);
    access_.write(g7::kTaCntlAux, 0x00010000);
    (void)access_.update(g7::kSpiConfigCntl, 0x03000000, 0x03000000);
  }
  access_.write(g6::kSpiConfigCntl1, 4u << g6::kSpiConfigCntl1_VtxDoneDelayShift);
  access_.write(g6::kSqConfig, gfx7 ? 1 : 0);
  if (gfx7) {
    access_.write(g7::kDbDebug, 0);
    (void)access_.update(g7::kDbDebug2, 0xF00FFFFFu, 0x00000400);
    (void)access_.update(g7::kDbDebug3, 0x0002021Cu, 0x00020200);
    (void)access_.update(g7::kCbHwControl, 0x00010000u | 0x00018208u, 0x00018208);
  }
  access_.write(g6::kPaScFifoSize, uint32_t{kScFrontEndFifo} << g6::kPaScFifoSize_ScFrontendPrimFifoSizeShift |
                                       uint32_t{info.geometry.sc_back_end_fifo} << g6::kPaScFifoSize_ScBackendPrimFifoSizeShift |
                                       uint32_t{kScHizTileFifo} << g6::kPaScFifoSize_ScHizTileFifoSizeShift |
                                       uint32_t{kScEarlyzTileFifo} << g6::kPaScFifoSize_ScEarlyzTileFifoSizeShift);
  access_.write(gfx7 ? g7::kVgtNumInstances : g6::kVgtNumInstances, 1);
  access_.write(gfx7 ? g7::kCpPerfmonCntl : g6::kCpPerfmonCntl, 0);
  access_.write(g6::kPaScForceEovMaxCnts,
                4095u << g6::kPaScForceEovMaxCnts_ForceEovMaxClkCntShift | 255u << g6::kPaScForceEovMaxCnts_ForceEovMaxRezCntShift);
  access_.write(g6::kVgtCacheInvalidation, g6::kVgtCacheInvalidation_VcAndTc << g6::kVgtCacheInvalidation_CacheInvalidationShift |
                                               g6::kVgtCacheInvalidation_EsAndGsAuto << g6::kVgtCacheInvalidation_AutoInvldEnShift);
  access_.write(g6::kVgtGsVertexReuse, 16);
  access_.write(gfx7 ? g7::kPaScLineStippleState : g6::kPaScLineStippleState, 0);
  if (!gfx7) {
    // The GFX7 CB performance-counter selects are not in the Registers companion (open gap); GFX6 clears all eight.
    for (uint32_t r = g6::kCbPerfcounter0Select0; r <= g6::kCbPerfcounter3Select1; r += 4) access_.write(r, 0);
  }
  (void)access_.update(g6::kHdpMiscCntl, g6::kHdpMiscCntl_HdpFlushInvalidateCache.mask(), g6::kHdpMiscCntl_HdpFlushInvalidateCache.mask());
  access_.write(g6::kHdpHostPathCntl, access_.read(g6::kHdpHostPathCntl));
  access_.write(g6::kPaClEnhance, g6::kPaClEnhance_ClipVtxReorderEna.mask() | 3u << g6::kPaClEnhance_NumClipSeqShift);
  if (gfx7) (void)access_.update(g7::kPaScEnhance, g7::kPaScEnhance_EnablePaScOutOfOrder.mask(), g7::kPaScEnhance_EnablePaScOutOfOrder.mask());
}

GfxConfig AmdSiGfx::configure(uint32_t mc_arb_ramcfg) {
  GfxConfig config;
  const ChipInfo& info = chip_info(chip_);
  const bool gfx7 = info.generation == Generation::Gfx7;
  // 1.
  clear_hdp_surfaces(access_);
  access_.write(g6::kGrbmCntl, 0xFFu << g6::kGrbmCntl_GrbmReadTimeoutShift);
  access_.write(g6::kSrbmIntCntl, 1);
  access_.write(g6::kSrbmIntAck, 1);
  access_.write(g6::kBifFbEn, g6::kBifFbEn_FbReadEn.mask() | g6::kBifFbEn_FbWriteEn.mask());
  // 2-3.
  config.gb_addr_config = gb_addr_config(info, mc_arb_ramcfg);
  const uint32_t addr = config.gb_addr_config;
  access_.write(g6::kGbAddrConfig, addr);
  if (!gfx7) access_.write(g6::kDmifAddrConfig, addr);   // GFX7 has no DMIF_ADDR_CONFIG in the Registers companion (open gap)
  access_.write(g6::kDmifAddrCalc, addr);
  access_.write(g6::kHdpAddrConfig, addr);
  if (gfx7) {
    access_.write(g7::kSdma0TilingConfig, addr & 0x70);
    access_.write(g7::kSdma0TilingConfig + kSecondEngineOffset, addr & 0x70);
  } else {
    access_.write(g6::kDmaTilingConfig, addr);
    access_.write(g6::kDmaTilingConfig + kSecondEngineOffset, addr);
  }
  if (has_uvd(info)) {
    access_.write(g6::kUvdUdecAddrConfig, addr);
    access_.write(g6::kUvdUdecDbAddrConfig, addr);
    access_.write(g6::kUvdUdecDbwAddrConfig, addr);
  }
  // 4.
  config.tiles = resolve_tile_modes(tile_mode_table(chip_), mc_arb_ramcfg);
  write_tile_modes(config.tiles);
  // 5, 6.
  config.rbs = setup_render_backends();
  setup_shader_arrays(&config);
  // 7, 8.
  write_constants();
  access_.time().delay_us(50);
  return config;
}

}  // namespace hardware::amd_si
