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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"

namespace hardware::amd_polaris {
namespace {

using Grbm = AmdPolarisAccess::GrbmSelection;
using Srbm = AmdPolarisAccess::SrbmSelection;
constexpr uint32_t kAll = AmdPolarisAccess::kAll;

uint32_t low_bits(uint32_t count) { return count >= 32 ? 0xFFFFFFFFu : (1u << count) - 1; }

}  // namespace

const char* gfx_status_name(GfxStatus status) {
  switch (status) {
    case GfxStatus::Done: return "done";
    case GfxStatus::BadConfig: return "bad configuration";
    case GfxStatus::SerdesTimeout: return "RLC SERDES timeout";
    case GfxStatus::TooSmall: return "buffer too small";
  }
  return "unknown";
}

bool gfx_config_valid(const GfxConfig& c) {
  const bool engines = c.shader_engines >= 1 && c.shader_engines <= kMaxShaderEngines && c.sh_per_se >= 1 && c.sh_per_se <= kMaxShPerSe;
  if (!engines) [[unlikely]] return false;
  // Backends divide over the SHs, and one SH's share fits BACKEND_DISABLE (8 bits); the whole bitmap fits 32 bits.
  const bool backends = c.backends_per_se >= c.sh_per_se && c.backends_per_se % c.sh_per_se == 0 && c.backends_per_se / c.sh_per_se <= 8 &&
                        c.backends_per_se * c.shader_engines <= 32;
  const bool cus = c.cu_per_sh >= 1 && c.cu_per_sh <= kMaxCuPerSh;
  return backends & cus & (c.hw_contexts >= 1);
}

// ------------------------------------------------------------------------------------------------------------------- 7.4.3, 7.4.4

RasterPair default_raster_config(Chip chip) {
  using namespace reg;
  RasterPair pair;
  switch (chip) {
    case Chip::Fiji:
    case Chip::VegaM:
      pair.config = kPaScRasterConfig_RbMapPkr0.place(2) | kPaScRasterConfig_RbMapPkr1.place(2) | kPaScRasterConfig_RbXsel2.place(1) |
                    kPaScRasterConfig_PkrMap.place(2) | kPaScRasterConfig_PkrXsel.place(1) | kPaScRasterConfig_PkrYsel.place(1) |
                    kPaScRasterConfig_SeMap.place(2) | kPaScRasterConfig_SeXsel.place(2) | kPaScRasterConfig_SeYsel.place(3);
      pair.config_1 = kPaScRasterConfig1_SePairMap.place(2) | kPaScRasterConfig1_SePairXsel.place(3) | kPaScRasterConfig1_SePairYsel.place(2);
      break;
    case Chip::Tonga:
    case Chip::Polaris10:
      pair.config = kPaScRasterConfig_RbMapPkr0.place(2) | kPaScRasterConfig_RbXsel2.place(1) | kPaScRasterConfig_SeMap.place(2) |
                    kPaScRasterConfig_SeXsel.place(1) | kPaScRasterConfig_SeYsel.place(1);
      pair.config_1 = kPaScRasterConfig1_SePairMap.place(2) | kPaScRasterConfig1_SePairXsel.place(2) | kPaScRasterConfig1_SePairYsel.place(2);
      break;
    case Chip::Topaz:
    case Chip::Carrizo:
      pair.config = kPaScRasterConfig_RbMapPkr0.place(2);
      break;
    case Chip::Polaris11:
    case Chip::Polaris12:
      pair.config = kPaScRasterConfig_RbMapPkr0.place(2) | kPaScRasterConfig_RbXsel2.place(1) | kPaScRasterConfig_SeMap.place(2) |
                    kPaScRasterConfig_SeXsel.place(1) | kPaScRasterConfig_SeYsel.place(1);
      break;
    default:   // Stoney
      break;
  }
  return pair;
}

bool harvested_raster_config(uint32_t rb_mask, uint32_t num_rb, uint32_t num_se, uint32_t sh_per_se, RasterPair defaults,
                             HarvestedRaster* out) {
  if (num_se < 1 || num_se > kMaxShaderEngines || sh_per_se < 1 || num_rb < num_se || num_rb > kMaxRenderBackends) [[unlikely]] return false;
  const uint32_t rb_per_se = num_rb / num_se;
  const uint32_t per_pkr = num_rb / num_se / sh_per_se;
  const uint32_t rb_per_pkr = per_pkr < 2 ? per_pkr : 2;
  uint32_t se_mask[kMaxShaderEngines] = {};
  for (uint32_t i = 0; i < num_se; ++i) se_mask[i] = (rb_mask >> (i * rb_per_se)) & low_bits(rb_per_se);

  // Step 1: a whole SE pair off.
  uint32_t config_1 = defaults.config_1;
  const bool pair0_off = se_mask[0] == 0 && se_mask[1] == 0, pair1_off = se_mask[2] == 0 && se_mask[3] == 0;
  if (num_se > 2 && (pair0_off || pair1_off)) {
    config_1 = (config_1 & ~reg::kPaScRasterConfig1_SePairMap.mask()) | reg::kPaScRasterConfig1_SePairMap.place(pair0_off ? 3 : 0);
  }
  // Step 2: per SE.
  for (uint32_t se = 0; se < num_se; ++se) {
    uint32_t config = defaults.config;
    const uint32_t idx = (se / 2) * 2;
    const uint32_t other = idx + 1 < kMaxShaderEngines ? se_mask[idx + 1] : 0;
    if (num_se > 1 && (se_mask[idx] == 0 || other == 0)) {
      config = (config & ~reg::kPaScRasterConfig_SeMap.mask()) | reg::kPaScRasterConfig_SeMap.place(se_mask[idx] == 0 ? 3 : 0);
    }
    const uint32_t pkr0 = low_bits(rb_per_pkr) << (se * rb_per_se);
    const uint32_t pkr1 = pkr0 << rb_per_pkr;
    if (rb_per_se > 2 && ((rb_mask & pkr0) == 0 || (rb_mask & pkr1) == 0)) {
      config = (config & ~reg::kPaScRasterConfig_PkrMap.mask()) | reg::kPaScRasterConfig_PkrMap.place((rb_mask & pkr0) == 0 ? 3 : 0);
    }
    if (rb_per_se >= 2) {
      uint32_t rb0 = 1u << (se * rb_per_se);
      uint32_t rb1 = rb0 << 1;
      if ((rb_mask & rb0) == 0 || (rb_mask & rb1) == 0) {
        config = (config & ~reg::kPaScRasterConfig_RbMapPkr0.mask()) | reg::kPaScRasterConfig_RbMapPkr0.place((rb_mask & rb0) == 0 ? 3 : 0);
      }
      if (rb_per_se > 2) {
        rb0 = 1u << (se * rb_per_se + rb_per_pkr);
        rb1 = rb0 << 1;
        if ((rb_mask & rb0) == 0 || (rb_mask & rb1) == 0) {
          config = (config & ~reg::kPaScRasterConfig_RbMapPkr1.mask()) | reg::kPaScRasterConfig_RbMapPkr1.place((rb_mask & rb0) == 0 ? 3 : 0);
        }
      }
    }
    out->se[se] = {config, config_1};
  }
  return true;
}

GfxStatus setup_render_backends(AmdPolarisAccess& access, const GfxConfig& config, RasterState* out) {
  if (!gfx_config_valid(config)) [[unlikely]] return GfxStatus::BadConfig;
  RasterState state;
  const uint32_t width = config.backends_per_se / config.sh_per_se;
  state.backends_per_sh = width;
  const uint32_t total = config.backends_per_se * config.shader_engines;
  state.num_rb = total < kMaxRenderBackends ? total : kMaxRenderBackends;
  // Step 1.
  {
    Grbm selection(access, 0, 0);
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
        selection.select(se, sh);
        const uint32_t disabled = reg::kCcRbBackendDisable_BackendDisable.take(access.read(reg::kCcRbBackendDisable) |
                                                                                access.read(reg::kGcUserRbBackendDisable));
        state.backend_enable_mask |= (~disabled & low_bits(width)) << ((se * config.sh_per_se + sh) * width);
      }
    }
  }
  // Steps 2 and 3.
  const RasterPair defaults = default_raster_config(access.info().chip);
  const uint32_t active = static_cast<uint32_t>(__builtin_popcount(state.backend_enable_mask));
  if (state.backend_enable_mask == 0 || active >= state.num_rb) {
    Grbm selection(access, kAll, kAll);
    access.write(reg::kPaScRasterConfig, defaults.config);
    access.write(reg::kPaScRasterConfig1, defaults.config_1);
  } else {
    HarvestedRaster harvested;
    if (!harvested_raster_config(state.backend_enable_mask, state.num_rb, config.shader_engines, config.sh_per_se, defaults, &harvested))
        [[unlikely]] {
      return GfxStatus::BadConfig;
    }
    state.harvested = true;
    Grbm selection(access, 0, kAll);
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      selection.select(se, kAll);
      access.write(reg::kPaScRasterConfig, harvested.se[se].config);
      access.write(reg::kPaScRasterConfig1, harvested.se[se].config_1);
    }
  }   // the selection's end writes broadcast back (7.4.4 step 3)
  // Step 4.
  {
    Grbm selection(access, 0, 0);
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
        selection.select(se, sh);
        RasterState::Readback& r = state.readback[se][sh];
        r.cc_rb_backend_disable = access.read(reg::kCcRbBackendDisable);
        r.gc_user_rb_backend_disable = access.read(reg::kGcUserRbBackendDisable);
        r.raster_config = access.read(reg::kPaScRasterConfig);
        r.raster_config_1 = access.read(reg::kPaScRasterConfig1);
      }
    }
  }
  *out = state;
  return GfxStatus::Done;
}

// ------------------------------------------------------------------------------------------------------------------- 7.4.2

uint32_t active_cu_bitmap(uint32_t cc, uint32_t user, uint32_t cu_per_sh) {
  const uint32_t inactive = reg::kCcGcShaderArrayConfig_InactiveCus.take(cc | user);
  return ~inactive & low_bits(cu_per_sh < kMaxCuPerSh ? cu_per_sh : kMaxCuPerSh);
}

uint32_t always_on_cu_bitmap(uint32_t active_bitmap, uint32_t always_on_limit) {
  uint32_t result = 0, taken = 0;
  for (uint32_t bit = 0; bit < kMaxCuPerSh; ++bit) {
    const uint32_t mask = 1u << bit;
    if ((active_bitmap & mask) == 0) continue;
    if (taken < always_on_limit) result |= mask;
    ++taken;
  }
  return result;
}

uint32_t sh_mem_config_vmid0() {
  return reg::kShMemConfig_DefaultMtype.place(kMtypeUc) | reg::kShMemConfig_Ape1Mtype.place(kMtypeUc) |
         reg::kShMemConfig_AlignmentMode.place(kShMemAlignmentUnaligned);
}

uint32_t sh_mem_config_vmid() {
  return reg::kShMemConfig_DefaultMtype.place(kMtypeNc) | reg::kShMemConfig_Ape1Mtype.place(kMtypeUc) |
         reg::kShMemConfig_AlignmentMode.place(kShMemAlignmentUnaligned);
}

uint32_t sh_mem_config_compute_vmid() {
  return reg::kShMemConfig_AddressMode.place(kShMemAddressHsa64) | reg::kShMemConfig_AlignmentMode.place(kShMemAlignmentUnaligned) |
         reg::kShMemConfig_DefaultMtype.place(kMtypeCc) | reg::kShMemConfig_PrivateAtc.mask();
}

GfxStatus gfx_constants_init(AmdPolarisAccess& access, const GfxConfig& config, const GfxConstantsOptions& options, GfxConstants* out) {
  const ChipInfo& info = access.info();
  if (!gfx_config_valid(config) || info.tile_table == nullptr) [[unlikely]] return GfxStatus::BadConfig;
  GfxConstants result;
  // Step 1.
  access.update(reg::kGrbmCntl, reg::kGrbmCntl_ReadTimeout.mask(), reg::kGrbmCntl_ReadTimeout.place(0xFF));
  // Step 2.
  result.row_size_kib = info.apu ? row_size_kib_apu(access.read(reg::kMcFusDram0BankAddrMapping), access.read(reg::kMcFusDram1BankAddrMapping))
                                 : row_size_kib_discrete(access.read(reg::kMcArbRamcfg));
  result.gb_addr_config = gb_addr_config(config.gb_addr_config_base, result.row_size_kib);
  access.write(reg::kGbAddrConfig, result.gb_addr_config);
  access.write(reg::kHdpAddrConfig, result.gb_addr_config);
  access.write(reg::kDmifAddrCalc, result.gb_addr_config);
  // Step 3.
  const tables::TileTable& tiles = *info.tile_table;
  for (uint32_t i = 0; i < 32; ++i) {
    if (tiles.tile_written & (1u << i)) access.write(reg::kGbTileMode0 + i, tiles.tile[i]);
  }
  for (uint32_t i = 0; i < 16; ++i) {
    if (tiles.macro_written & (1u << i)) access.write(reg::kGbMacrotileMode0 + i, tiles.macro[i]);
  }
  result.tiles = &tiles;
  // Step 4.
  const GfxStatus rb = setup_render_backends(access, config, &result.raster);
  if (rb != GfxStatus::Done) [[unlikely]] return rb;
  // Step 5.
  {
    const uint32_t always_on_limit = info.apu ? 2 : config.cu_per_sh;
    Grbm selection(access, 0, 0);
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
        selection.select(se, sh);
        const uint32_t disable = options.user_cu_disable[se][sh] & low_bits(kMaxCuPerSh);
        if (disable != 0) access.write(reg::kGcUserShaderArrayConfig, reg::kGcUserShaderArrayConfig_InactiveCus.place(disable));
        const uint32_t bitmap = active_cu_bitmap(access.read(reg::kCcGcShaderArrayConfig), access.read(reg::kGcUserShaderArrayConfig),
                                                 config.cu_per_sh);
        const uint32_t always_on = always_on_cu_bitmap(bitmap, always_on_limit);
        result.cu.bitmap[se][sh] = bitmap;
        result.cu.active += static_cast<uint32_t>(__builtin_popcount(bitmap));
        result.cu.always_on += static_cast<uint32_t>(__builtin_popcount(always_on));
        if (se < 2 && sh < 2) result.cu.always_on_mask |= always_on << (se * 16 + sh * 8);
      }
    }
  }
  // Step 6.
  access.write(reg::kShStaticMemConfig, reg::kShStaticMemConfig_SwizzleEnable.place(1) | reg::kShStaticMemConfig_ElementSize.place(1) |
                                            reg::kShStaticMemConfig_IndexStride.place(3));
  // Steps 7 and 8.
  {
    Srbm selection(access, 0, 0, 0, 0);
    const uint32_t shared_base = static_cast<uint32_t>(kSharedApertureStart >> 48);
    for (uint32_t vmid = 0; vmid < kVmidCount; ++vmid) {
      selection.select(0, 0, 0, vmid);
      access.write(reg::kShMemConfig, vmid == 0 ? sh_mem_config_vmid0() : sh_mem_config_vmid());
      access.write(reg::kShMemBases, vmid == 0 ? 0 : shared_base);
      access.write(reg::kShMemApe1Base, 1);
      access.write(reg::kShMemApe1Limit, 0);
    }
    for (uint32_t vmid = kFirstComputeVmid; vmid < kVmidCount; ++vmid) {
      selection.select(0, 0, 0, vmid);
      access.write(reg::kShMemConfig, sh_mem_config_compute_vmid());
      access.write(reg::kShMemApe1Base, 1);
      access.write(reg::kShMemApe1Limit, 0);
      access.write(reg::kShMemBases, kComputeVmidShMemBases);
    }
  }
  // Step 9: GDS_VMIDn_BASE / _SIZE are pairs from 0x3300, GDS_GWS_VMIDn from 0x3320, GDS_OA_VMIDn from 0x3330.
  static_assert(reg::kGdsVmid1Base == reg::kGdsVmid0Base + 2 && reg::kGdsVmid0Size == reg::kGdsVmid0Base + 1);
  static_assert(reg::kGdsGwsVmid15 == reg::kGdsGwsVmid0 + 15 && reg::kGdsOaVmid15 == reg::kGdsOaVmid0 + 15);
  for (uint32_t vmid = 1; vmid < kVmidCount; ++vmid) {
    access.write(reg::kGdsVmid0Base + 2 * vmid, 0);
    access.write(reg::kGdsVmid0Size + 2 * vmid, 0);
    access.write(reg::kGdsGwsVmid0 + vmid, 0);
    access.write(reg::kGdsOaVmid0 + vmid, 0);
  }
  // Step 10.
  {
    Grbm selection(access, kAll, kAll);
    access.write(reg::kPaScFifoSize, reg::kPaScFifoSize_ScFrontendPrimFifoSize.place(config.sc_prim_fifo_frontend) |
                                         reg::kPaScFifoSize_ScBackendPrimFifoSize.place(config.sc_prim_fifo_backend) |
                                         reg::kPaScFifoSize_ScHizTileFifoSize.place(config.sc_hiz_tile_fifo) |
                                         reg::kPaScFifoSize_ScEarlyzTileFifoSize.place(config.sc_earlyz_tile_fifo));
    access.write(reg::kSpiArbPriority, reg::kSpiArbPriority_PipeOrderTs0.place(2) | reg::kSpiArbPriority_PipeOrderTs1.place(2) |
                                           reg::kSpiArbPriority_PipeOrderTs2.place(2) | reg::kSpiArbPriority_PipeOrderTs3.place(2));
  }
  *out = result;
  return GfxStatus::Done;
}

// ------------------------------------------------------------------------------------------------------------------- 7.4.6

uint32_t clear_state_dwords() {
  uint32_t count = 2 + 3;   // PREAMBLE_CNTL begin, CONTEXT_CONTROL
  for (const tables::ClearStateExtent& extent : tables::kClearStateExtents) count += 2 + extent.count;
  return count + 4 + 2 + 2;   // the raster pair, PREAMBLE_CNTL end, CLEAR_STATE
}

bool build_clear_state(AmdPolarisCommandWriter& writer, RasterPair raster) {
  const uint64_t start = writer.size();
  if (!writer.room(clear_state_dwords())) [[unlikely]] return false;
  writer.put(pm4_type3(pm4::kOpPreambleCntl, 1));
  writer.put(pm4::kPreambleBeginClearState);
  writer.put(pm4_type3(pm4::kOpContextControl, 2));
  writer.put(0x80000000u);
  writer.put(0x80000000u);
  const ArrayView<const uint32_t> values(tables::kClearStateValues, tables::kClearStateValueCount);
  bool ok = true;
  for (const tables::ClearStateExtent& extent : tables::kClearStateExtents) {
    ArrayView<const uint32_t> run;
    if (!values.try_subview(extent.offset, extent.count, &run)) [[unlikely]] {
      ok = false;
      break;
    }
    ok = ok && pm4_set_registers(writer, extent.first, run);
  }
  const uint32_t pair[] = {raster.config, raster.config_1};
  ok = ok && pm4_set_registers(writer, reg::kPaScRasterConfig, ArrayView<const uint32_t>(pair, 2));
  if (!ok) [[unlikely]] {
    writer.abandon(start);
    return false;
  }
  writer.put(pm4_type3(pm4::kOpPreambleCntl, 1));
  writer.put(pm4::kPreambleEndClearState);
  writer.put(pm4_type3(pm4::kOpClearState, 1));
  writer.put(0);
  return true;
}

bool pm4_set_ce_partition(AmdPolarisCommandWriter& writer) {
  const uint32_t body[] = {kCePartitionBaseIndex, kCePartitionBytes, kCePartitionBytes};
  return pm4_packet(writer, pm4::kOpSetBase, body);
}

// ------------------------------------------------------------------------------------------------------------------- 7.4.5

RlcPgForm rlc_pg_form(Chip chip) {
  switch (chip) {
    case Chip::Carrizo:
    case Chip::Stoney: return RlcPgForm::Apu;
    case Chip::Polaris11:
    case Chip::Polaris12:
    case Chip::VegaM: return RlcPgForm::Polaris;
    default: return RlcPgForm::None;
  }
}

uint32_t idle_busy_interrupt_bits() {
  return reg::kCpIntCntlRing0_CntxBusyIntEnable.mask() | reg::kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
         reg::kCpIntCntlRing0_CmpBusyIntEnable.mask() | reg::kCpIntCntlRing0_GfxIdleIntEnable.mask();
}

void set_idle_busy_interrupts(AmdPolarisAccess& access, bool enable) {
  access.update(reg::kCpIntCntlRing0, idle_busy_interrupt_bits(), enable ? idle_busy_interrupt_bits() : 0);
}

bool rlc_stop(AmdPolarisAccess& access, const GfxConfig& config) {
  access.update(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32.mask(), 0);
  set_idle_busy_interrupts(access, false);
  return access.serdes_wait_idle(config.shader_engines, config.sh_per_se);
}

void rlc_reset(AmdPolarisAccess& access) {
  access.update(reg::kGrbmSoftReset, reg::kGrbmSoftReset_SoftResetRlc.mask(), reg::kGrbmSoftReset_SoftResetRlc.mask());
  access.time().delay_us(kRlcResetDelayUs);
  access.update(reg::kGrbmSoftReset, reg::kGrbmSoftReset_SoftResetRlc.mask(), 0);
  access.time().delay_us(kRlcResetDelayUs);
}

namespace {

bool setup_has_lists(const RlcSetup& s) {
  return s.rlc != nullptr && s.layout != nullptr && s.format.size() == word_count(s.rlc->format) && s.clear_state_address != 0 &&
         (s.clear_state_address & 3) == 0 && s.clear_state_dwords != 0;
}

void program_clear_state_pointer(AmdPolarisAccess& access, const RlcSetup& s) {
  access.write(reg::kRlcCsibAddrHi, static_cast<uint32_t>(s.clear_state_address >> 32));
  access.write(reg::kRlcCsibAddrLo, static_cast<uint32_t>(s.clear_state_address) & 0xFFFFFFFCu);
  access.write(reg::kRlcCsibLength, s.clear_state_dwords);
}

void program_pg_timing(AmdPolarisAccess& access) {
  access.update(reg::kCpRbWptrPollCntl, reg::kCpRbWptrPollCntl_IdlePollCount.mask(), reg::kCpRbWptrPollCntl_IdlePollCount.place(kIdlePollCount));
  access.write(reg::kRlcPgDelay, reg::kRlcPgDelay_PowerUpDelay.place(kPgDelay) | reg::kRlcPgDelay_PowerDownDelay.place(kPgDelay) |
                                     reg::kRlcPgDelay_CmdPropagateDelay.place(kPgDelay) | reg::kRlcPgDelay_MemSleepDelay.place(kPgDelay));
  access.update(reg::kRlcPgDelay2, reg::kRlcPgDelay2_SerdesCmdDelay.mask(), reg::kRlcPgDelay2_SerdesCmdDelay.place(kSerdesCmdDelay));
  access.update(reg::kRlcAutoPgCtrl, reg::kRlcAutoPgCtrl_GrbmRegSaveGfxIdleThreshold.mask(),
                reg::kRlcAutoPgCtrl_GrbmRegSaveGfxIdleThreshold.place(kGrbmRegSaveGfxIdleThreshold));
}

}  // namespace

GfxStatus rlc_resume(AmdPolarisAccess& access, const GfxConfig& config, const RlcSetup& setup) {
  const RlcPgForm form = rlc_pg_form(access.info().chip);
  if (!gfx_config_valid(config)) [[unlikely]] return GfxStatus::BadConfig;
  if (form != RlcPgForm::None && !setup_has_lists(setup)) [[unlikely]] return GfxStatus::BadConfig;
  if (form == RlcPgForm::Apu && (setup.jump_table_address == 0 || (setup.jump_table_address & 0xFF) != 0)) [[unlikely]] {
    return GfxStatus::BadConfig;
  }
  // Step 1.
  if (!rlc_stop(access, config)) [[unlikely]] return GfxStatus::SerdesTimeout;
  // Step 2.
  rlc_reset(access);
  // Step 3.
  if (form != RlcPgForm::None) {
    program_clear_state_pointer(access, setup);
    upload_rlc_lists(access, *setup.rlc, setup.format, *setup.layout);
    access.update(reg::kRlcSrmCntl, reg::kRlcSrmCntl_SrmEnable.mask(), reg::kRlcSrmCntl_SrmEnable.mask());
    if (form == RlcPgForm::Apu) access.write(reg::kRlcJumpTableRestore, static_cast<uint32_t>(setup.jump_table_address >> 8));
    program_pg_timing(access);
    if (form == RlcPgForm::Apu) access.write(reg::kRlcPgAlwaysOnCuMask, setup.always_on_cu_mask);
  }
  // Step 4.
  access.update(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32.mask(), reg::kRlcCntl_RlcEnableF32.mask());
  if (!access.info().apu) set_idle_busy_interrupts(access, true);
  access.time().delay_us(kRlcStartDelayUs);
  return GfxStatus::Done;
}

void rlc_set_spm_vmid(AmdPolarisAccess& access) {
  access.update(reg::kRlcSpmVmid, reg::kRlcSpmVmid_RlcSpmVmid.mask(), reg::kRlcSpmVmid_RlcSpmVmid.place(kRlcSpmVmid));
}

GfxStatus fill_cp_jump_table(Chip chip, ArrayView<const ConstByteView> tables, ByteView buffer) {
  const uint32_t count = cp_jump_table_count(chip);
  if (count == 0 || tables.size() != count) [[unlikely]] return GfxStatus::BadConfig;
  uint64_t total = 0;
  for (const ConstByteView& table : tables) {
    if ((table.size() & 3) != 0) [[unlikely]] return GfxStatus::BadConfig;
    total += table.size();
  }
  if (total > buffer.size()) [[unlikely]] return GfxStatus::TooSmall;
  uint64_t offset = 0;
  for (const ConstByteView& table : tables) {
    if (!buffer.subview(offset).copy_from(table)) [[unlikely]] return GfxStatus::TooSmall;
    offset += table.size();
  }
  return GfxStatus::Done;
}

// ------------------------------------------------------------------------------------------------------------------- 14.3

uint32_t compute_pipe_int_cntl(uint32_t me, uint32_t pipe) {
  if (pipe > 3) [[unlikely]] return 0;
  if (me == 1) return reg::kCpMe1Pipe0IntCntl + pipe;
  if (me == 2) return reg::kCpMe2Pipe0IntCntl + pipe;
  return 0;
}

bool set_compute_eop_interrupt(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, bool enable) {
  const uint32_t index = compute_pipe_int_cntl(me, pipe);
  if (index == 0) [[unlikely]] return false;
  const uint32_t bit = reg::kCpMe1Pipe0IntCntl_TimeStampIntEnable.mask();
  access.update(index, bit, enable ? bit : 0);
  return true;
}

void set_gfx_interrupt(AmdPolarisAccess& access, GfxInterrupt interrupt, bool enable) {
  static_assert(reg::kCpMe2Pipe0IntCntl == reg::kCpMe1Pipe3IntCntl + 1 && reg::kCpMe2Pipe3IntCntl == reg::kCpMe2Pipe0IntCntl + 3);
  auto set = [&](uint32_t index, uint32_t bits) { access.update(index, bits, enable ? bits : 0); };
  switch (interrupt) {
    case GfxInterrupt::GraphicsEndOfPipe: set(reg::kCpIntCntlRing0, reg::kCpIntCntlRing0_TimeStampIntEnable.mask()); break;
    case GfxInterrupt::PrivilegedRegister: set(reg::kCpIntCntlRing0, reg::kCpIntCntlRing0_PrivRegIntEnable.mask()); break;
    case GfxInterrupt::PrivilegedInstruction: set(reg::kCpIntCntlRing0, reg::kCpIntCntlRing0_PrivInstrIntEnable.mask()); break;
    case GfxInterrupt::EccError: {
      const uint32_t bit = reg::kCpIntCntl_CpEccErrorIntEnable.mask();   // bit 14 in every one of these registers
      set(reg::kCpIntCntl, bit);
      set(reg::kCpIntCntlRing0, bit);
      set(reg::kCpIntCntlRing1, bit);
      set(reg::kCpIntCntlRing2, bit);
      set(reg::kCpcIntCntl, bit);
      for (uint32_t i = 0; i < 8; ++i) set(reg::kCpMe1Pipe0IntCntl + i, bit);
      break;
    }
    case GfxInterrupt::Sq:
      access.update(reg::kSqInterruptMsgCtrl, reg::kSqInterruptMsgCtrl_Stall.mask(), enable ? 0 : reg::kSqInterruptMsgCtrl_Stall.mask());
      break;
    case GfxInterrupt::IdleBusy: set_idle_busy_interrupts(access, enable); break;
  }
}

}  // namespace hardware::amd_polaris
