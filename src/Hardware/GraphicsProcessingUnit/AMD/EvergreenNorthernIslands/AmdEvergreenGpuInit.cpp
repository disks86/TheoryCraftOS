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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGpuInit.hpp"
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;

constexpr uint32_t kRcuStrap3 = 0x203, kRcuStrap4 = 0x204;   // 5.3
constexpr uint32_t kInstanceBroadcast = 1u << 30, kSeBroadcast = 1u << 31;
constexpr uint32_t kCcRbDisableMask = 0x00FF0000;

// 1, 2, 4, 8 pipes -> 0, 1, 2, 3 (a power of two up to 8; anything else is clamped into the field).
constexpr uint32_t pipe_code(uint32_t pipes) {
  const uint32_t p = pipes ? pipes : 1;
  const uint32_t log = 31u - static_cast<uint32_t>(__builtin_clz(p));
  return log > 3 ? 3 : log;
}

// NOOFBANK 0, 1, 2 -> 4, 8, 16 banks (codes 0, 1, 2). The field has no fourth encoding; 3 is reported as the largest.
constexpr uint32_t bank_code(uint32_t ramcfg) {
  const uint32_t banks = ramcfg & eg::kMcArbRamcfg_NoofbankMask;
  return banks > 2 ? 2 : banks;
}

void select_se(driver::IRegisterSpace& mmio, uint32_t se) {
  const uint32_t value = kInstanceBroadcast | (se << eg::kGrbmGfxIndex_SeIndexShift);
  mmio.write32(eg::kGrbmGfxIndex, value);
  mmio.write32(eg::kRlcGfxIndex, value);
}

void broadcast(driver::IRegisterSpace& mmio) {
  mmio.write32(eg::kGrbmGfxIndex, kSeBroadcast | kInstanceBroadcast);
  mmio.write32(eg::kRlcGfxIndex, kSeBroadcast | kInstanceBroadcast);
}

uint32_t low_bits(uint32_t count) { return count >= 32 ? 0xFFFFFFFFu : (1u << count) - 1; }

}  // namespace

uint32_t evergreen_tile_config(const AmdEvergreenChip& chip, uint32_t mc_arb_ramcfg, uint32_t gb_addr_config) {
  uint32_t tile = pipe_code(chip.config().max_tile_pipes);
  tile |= (chip.igp() ? 1u : bank_code(mc_arb_ramcfg)) << 4;
  tile |= ((gb_addr_config >> 28) & 3) << 12;
  return tile;
}

uint32_t cayman_tile_config(const AmdEvergreenChip& chip, uint32_t mc_arb_ramcfg, uint32_t gb_addr_config) {
  uint32_t tile = pipe_code(1u << (gb_addr_config & 7));
  tile |= (chip.is(Family::Aruba) ? 1u : bank_code(mc_arb_ramcfg)) << 4;
  tile |= ((gb_addr_config >> 4) & 7) << 8;
  tile |= ((gb_addr_config >> 28) & 3) << 12;
  return tile;
}

bool remap_backends(uint32_t pipes_log2, uint32_t backends, uint32_t disabled, uint32_t* map) {
  if (backends == 0 || backends > 8 || pipes_log2 > 3) [[unlikely]] return false;
  uint32_t d = disabled | ((0xFFu << backends) & 0xFF);
  if ((d & 0xFF) == 0xFF) d = disabled;
  const uint32_t pipes = 1u << pipes_log2;
  const uint32_t usable_raw = 8u - static_cast<uint32_t>(__builtin_popcount(d & 0xFF));
  if (usable_raw == 0 || usable_raw > pipes) [[unlikely]] return false;
  const uint32_t ratio = pipes / usable_raw;
  uint32_t rest = pipes - ratio * usable_raw;
  uint32_t result = 0;
  uint32_t bit = 1u << (backends - 1);
  for (uint32_t i = 0; i < backends; ++i, bit >>= 1) {
    if ((d & bit) != 0) continue;
    const uint32_t value = backends - i - 1;
    uint32_t times = ratio + (rest > 0 ? 1 : 0);
    rest -= rest > 0 ? 1 : 0;
    for (; times > 0; --times) result = (result << 4) | value;
  }
  *map = result;
  return true;
}

bool fix_max_read_request(IAmdEvergreenPcieCapability& pcie) {
  uint32_t bytes = 0;
  if (!pcie.max_read_request(&bytes)) [[unlikely]] return false;
  const int code = __builtin_ffs(static_cast<int>(bytes)) - 8;
  if (code == 0 || code == 6 || code == 7) {
    if (!pcie.set_max_read_request(512)) [[unlikely]] return false;
  }
  return true;
}

bool gpu_init(AmdEvergreenHardware& hw, IAmdEvergreenPcieCapability* pcie, GpuTopology* out) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const AmdEvergreenChip& chip = hw.chip;
  const ChipConfig& config = chip.config();
  const bool cayman = chip.cayman_path();
  GpuTopology topology;

  // Step 1.
  if (!cayman) clear_hdp_surfaces(mmio);
  mmio.write32(eg::kGrbmCntl, 0xFF << eg::kGrbmCntl_GrbmReadTimeoutShift);
  mmio.write32(eg::kSrbmIntCntl, 1);
  mmio.write32(eg::kSrbmIntAck, 1);
  // Step 2. A capability that cannot be reached is not a reason to stop: the device keeps its setting, as on a bus without one.
  if (pcie != nullptr && !fix_max_read_request(*pcie)) [[unlikely]] {
    // (nothing to undo: the fix only writes when the read succeeded)
  }

  // Step 3.
  mmio.read32(eg::kMcSharedChmap);
  const uint32_t ramcfg = mmio.read32(chip.fusion() ? eg::kFusMcArbRamcfg : eg::kMcArbRamcfg);

  // Step 4 and the Cayman-path topology.
  const uint32_t gb = config.gb_addr_config;
  topology.gb_addr_config = gb;
  topology.mem_row_size_kb = 1u << ((gb >> 28) & 3);
  if (cayman) {
    topology.num_tile_pipes = 1u << (gb & 7);
    topology.mem_max_burst_bytes = (((gb >> 4) & 7) + 1) * 256;
    topology.shader_engines = ((gb >> 12) & 3) + 1;
    topology.num_gpus = ((gb >> 20) & 7) + 1;
    topology.multi_gpu_tile_size = 1u << ((gb >> 24) & 3);
    topology.tile_config = cayman_tile_config(chip, ramcfg, gb);
  } else {
    topology.num_tile_pipes = config.max_tile_pipes;
    topology.shader_engines = config.shader_engines;
    topology.tile_config = evergreen_tile_config(chip, ramcfg, gb);
  }

  // Step 5: render backends.
  const uint32_t backends = cayman ? uint32_t{config.backends} * config.shader_engines : config.backends;
  uint32_t disabled = 0;
  if (chip.evergreen_discrete()) {
    const uint32_t strap4 = hw.windows.indexed_read(amd_radeon::IndexSpace::Rcu, kRcuStrap4);
    const uint32_t strap3 = hw.windows.indexed_read(amd_radeon::IndexSpace::Rcu, kRcuStrap3);
    disabled = fuse_disabled_backends(strap4, strap3);
  } else {
    for (uint32_t se = config.shader_engines; se-- > 0;) {
      select_se(mmio, se);
      disabled = (disabled << 4) | ((mmio.read32(eg::kCcRbBackendDisable) & kCcRbDisableMask) >> 16);
    }
  }
  const uint32_t all = low_bits(backends);
  if ((disabled & all) == all) disabled &= ~all;
  topology.disabled_rb_mask = disabled;

  // Step 6: SIMDs.
  uint32_t active = 0;
  for (uint32_t se = 0; se < config.shader_engines; ++se) {
    select_se(mmio, se);
    const uint32_t fused = (mmio.read32(eg::kCcGcShaderPipeConfig) >> 16) | (0xFFFFFFFFu << config.simds_per_se);
    active += static_cast<uint32_t>(__builtin_popcount(~fused));
  }
  broadcast(mmio);
  topology.active_simds = active;

  // Step 8 is computed before step 7 writes anything, so a failed remap leaves the address configuration untouched.
  uint32_t map = 0;
  const bool single_backend_igp = chip.igp() && config.backends == 1;   // backends per SE on the Cayman path: Aruba has one SE
  if (single_backend_igp) {
    if (cayman) map = (disabled & 3) == 2 ? 0 : 0x11111111u;
    else map = (disabled & 3) == 1 ? 0x11111111u : 0;
  } else if (!remap_backends(gb & eg::kGbAddrConfig_NumPipesMask, backends, disabled, &map)) [[unlikely]] {
    return false;
  }

  // Step 7.
  for (const uint32_t r : {eg::kGbAddrConfig, eg::kDmifAddrConfig, eg::kHdpAddrConfig, eg::kDmaTilingConfig, eg::kUvdUdecAddrConfig,
                           eg::kUvdUdecDbAddrConfig, eg::kUvdUdecDbwAddrConfig}) {
    mmio.write32(r, gb);
  }
  mmio.write32(eg::kGbBackendMap, map);
  topology.backend_map = map;

  // Step 9.
  if (cayman) {
    uint32_t tcc = 0xFFFF0000u;
    for (uint32_t i = 0; i < config.tcc_count; ++i) tcc &= ~(1u << (16 + i));
    for (const uint32_t r : {ni::kCgtsSysTccDisable, ni::kCgtsTccDisable, ni::kCgtsUserSysTccDisable, ni::kCgtsUserTccDisable}) {
      mmio.write32(r, tcc);
    }
    const uint32_t sm = mmio.read32(ni::kCgtsSmCtrlReg);
    for (uint32_t i = 0; i < 16; ++i) mmio.write32(ni::kCgtsSmCtrlReg, sm | ni::kCgtsSmCtrlReg_Override.mask());
    mmio.write32(ni::kCgtsSmCtrlReg, sm);
  } else {
    for (const uint32_t r : {eg::kCgtsSysTccDisable, eg::kCgtsTccDisable, eg::kCgtsUserSysTccDisable, eg::kCgtsUserTccDisable}) {
      mmio.write32(r, 0);
    }
  }

  // Step 10.
  mmio.write32(eg::kCpQueueThresholds,
               (0x16u << eg::kCpQueueThresholds_RoqIb1StartShift) | (0x2Bu << eg::kCpQueueThresholds_RoqIb2StartShift));
  mmio.write32(eg::kCpMeqThresholds, cayman ? (0x30u << ni::kCpMeqThresholds_Meq1StartShift) |
                                                  (0x60u << ni::kCpMeqThresholds_Meq2StartShift)
                                            : 0x30u << eg::kCpMeqThresholds_StqSplitShift);

  // Step 11.
  uint32_t ta = eg::kTaCntlAux_DisableCubeAniso.mask();
  if (!cayman) ta |= eg::kTaCntlAux_SyncGradient.mask() | eg::kTaCntlAux_SyncWalker.mask() | eg::kTaCntlAux_SyncAligner.mask();
  mmio.write32(eg::kTaCntlAux, ta);

  // Step 12.
  mmio.set_bits32(eg::kSxDebug1, eg::kSxDebug1_EnableNewSmxAddress.mask());
  constexpr uint32_t kSetsMask = 0x1FFu << eg::kSmxDcCtl0_NumberOfSetsShift;   // bits 9:1, below FLUSH_ALL_ON_EVENT (bit 10)
  mmio.update32(eg::kSmxDcCtl0, kSetsMask, uint32_t{config.sx_sets} << eg::kSmxDcCtl0_NumberOfSetsShift);
  if (!chip.at_least(Family::Barts)) mmio.write32(eg::kSmxSarCtl0, 0x00010000);

  // Step 13.
  mmio.write32(eg::kSxExportBufferSizes,
               ((config.export_colour / 4u - 1) << eg::kSxExportBufferSizes_ColorBufferSizeShift) |
                   ((config.export_position / 4u - 1) << eg::kSxExportBufferSizes_PositionBufferSizeShift) |
                   ((config.export_smx / 4u - 1) << eg::kSxExportBufferSizes_SmxBufferSizeShift));

  // Step 14.
  mmio.write32(eg::kPaScFifoSize, (uint32_t{config.sc_prim_fifo} << eg::kPaScFifoSize_ScPrimFifoSizeShift) |
                                      (uint32_t{config.sc_hiz_fifo} << eg::kPaScFifoSize_ScHizTileFifoSizeShift) |
                                      (uint32_t{config.sc_earlyz_fifo} << eg::kPaScFifoSize_ScEarlyzTileFifoSizeShift));
  mmio.write32(eg::kVgtNumInstances, 1);
  mmio.write32(eg::kSpiConfigCntl, 0);
  mmio.write32(eg::kSpiConfigCntl1, (4u << eg::kSpiConfigCntl1_VtxDoneDelayShift) |
                                        (cayman ? ni::kSpiConfigCntl1_CrcSimdIdWaddrDisable.mask() : 0));
  mmio.write32(eg::kCpPerfmonCntl, 0);

  // Step 15.
  mmio.write32(eg::kSqMsFifoSizes, ((16u * config.cf_insts) << eg::kSqMsFifoSizes_CacheFifoSizeShift) |
                                       (4u << eg::kSqMsFifoSizes_FetchFifoHiwaterShift) |
                                       (0xE0u << eg::kSqMsFifoSizes_DoneFifoHiwaterShift) |
                                       (8u << eg::kSqMsFifoSizes_AluUpdateFifoHiwaterShift));

  if (cayman) {
    // The Cayman-path steps 16-19: no static GPR, thread or stack split (dynamic GPR).
    mmio.write32(ni::kVgtOffchipLdsBase, 0);
    for (const uint32_t r : {eg::kSqLstmpRingBase, eg::kSqHstmpRingBase, eg::kSqEstmpRingBase, eg::kSqGstmpRingBase,
                             eg::kSqVstmpRingBase, eg::kSqPstmpRingBase}) {
      mmio.write32(r, 0);
    }
    mmio.write32(ni::kSqGprResourceMgmt1, 4u << ni::kSqGprResourceMgmt1_NumClauseTempGprsShift);
    mmio.write32(ni::kSqConfig, ni::kSqConfig_VcEnable.mask() | ni::kSqConfig_ExportSrcC.mask() | (0u << ni::kSqConfig_GfxPrioShift) |
                                    (0u << ni::kSqConfig_Cs1PrioShift) | (1u << ni::kSqConfig_Cs2PrioShift));
    mmio.write32(ni::kSqDynGprCntlPsFlushReq, ni::kSqDynGprCntlPsFlushReq_DynGprEnable.mask());
  } else {
    // Step 16.
    constexpr uint32_t kPrioMask = (3u << eg::kSqConfig_PsPrioShift) | (3u << eg::kSqConfig_VsPrioShift) |
                                   (3u << eg::kSqConfig_GsPrioShift) | (3u << eg::kSqConfig_EsPrioShift);
    uint32_t sq = mmio.read32(eg::kSqConfig) & ~kPrioMask;
    sq |= eg::kSqConfig_VcEnable.mask() | eg::kSqConfig_ExportSrcC.mask() | (0u << eg::kSqConfig_PsPrioShift) |
          (1u << eg::kSqConfig_VsPrioShift) | (2u << eg::kSqConfig_GsPrioShift) | (3u << eg::kSqConfig_EsPrioShift);
    if (!chip.has_vertex_cache()) sq &= ~eg::kSqConfig_VcEnable.mask();
    mmio.write32(eg::kSqConfig, sq);
    // Step 17.
    const uint32_t clause_temps = 4;
    const uint32_t gprs = config.gprs - 2 * clause_temps;
    mmio.write32(eg::kSqGprResourceMgmt1, ((gprs * 12 / 32) << eg::kSqGprResourceMgmt1_NumPsGprsShift) |
                                              ((gprs * 6 / 32) << eg::kSqGprResourceMgmt1_NumVsGprsShift) |
                                              (clause_temps << eg::kSqGprResourceMgmt1_NumClauseTempGprsShift));
    mmio.write32(eg::kSqGprResourceMgmt2, ((gprs * 4 / 32) << eg::kSqGprResourceMgmt2_NumGsGprsShift) |
                                              ((gprs * 4 / 32) << eg::kSqGprResourceMgmt2_NumEsGprsShift));
    mmio.write32(eg::kSqGprResourceMgmt3, ((gprs * 3 / 32) << eg::kSqGprResourceMgmt3_NumHsGprsShift) |
                                              ((gprs * 3 / 32) << eg::kSqGprResourceMgmt3_NumLsGprsShift));
    // Step 18.
    const bool small = chip.is(Family::Cedar) || chip.fusion();
    const uint32_t ps = small ? 96 : 128;
    const uint32_t other = ((config.threads - ps) / 6 / 8) * 8;
    mmio.write32(eg::kSqThreadResourceMgmt, (ps << eg::kSqThreadResourceMgmt_NumPsThreadsShift) |
                                                (other << eg::kSqThreadResourceMgmt_NumVsThreadsShift) |
                                                (other << eg::kSqThreadResourceMgmt_NumGsThreadsShift) |
                                                (other << eg::kSqThreadResourceMgmt_NumEsThreadsShift));
    mmio.write32(eg::kSqThreadResourceMgmt2, (other << eg::kSqThreadResourceMgmt2_NumHsThreadsShift) |
                                                 (other << eg::kSqThreadResourceMgmt2_NumLsThreadsShift));
    const uint32_t stack = config.stack_entries / 6u;
    mmio.write32(eg::kSqStackResourceMgmt1, (stack << eg::kSqStackResourceMgmt1_NumPsStackEntriesShift) |
                                                (stack << eg::kSqStackResourceMgmt1_NumVsStackEntriesShift));
    mmio.write32(eg::kSqStackResourceMgmt2, (stack << eg::kSqStackResourceMgmt2_NumGsStackEntriesShift) |
                                                (stack << eg::kSqStackResourceMgmt2_NumEsStackEntriesShift));
    mmio.write32(eg::kSqStackResourceMgmt3, (stack << eg::kSqStackResourceMgmt3_NumHsStackEntriesShift) |
                                                (stack << eg::kSqStackResourceMgmt3_NumLsStackEntriesShift));
    // Step 19.
    mmio.write32(eg::kSqDynGprCntlPsFlushReq, 0);
    mmio.write32(eg::kSqLdsResourceMgmt, mmio.read32(eg::kSqLdsResourceMgmt));
  }

  // Step 20.
  mmio.write32(eg::kPaScForceEovMaxCnts, (4095u << eg::kPaScForceEovMaxCnts_ForceEovMaxClkCntShift) |
                                             (255u << eg::kPaScForceEovMaxCnts_ForceEovMaxRezCntShift));
  // Step 21.
  const uint32_t invalidation = (cayman || chip.has_vertex_cache()) ? eg::kVgtCacheInvalidation_VcAndTc : eg::kVgtCacheInvalidation_TcOnly;
  mmio.write32(eg::kVgtCacheInvalidation, (invalidation << eg::kVgtCacheInvalidation_CacheInvalidationShift) |
                                              (eg::kVgtCacheInvalidation_EsAndGsAuto << eg::kVgtCacheInvalidation_AutoInvldEnShift));
  mmio.write32(eg::kVgtGsVertexReuse, 16);
  mmio.write32(eg::kPaSuLineStippleValue, 0);
  mmio.write32(eg::kPaScLineStippleState, 0);
  // Step 22.
  mmio.write32(eg::kVgtVertexReuseBlockCntl, 14);
  mmio.write32(eg::kVgtOutDeallocCntl, 16);
  for (uint32_t r = eg::kCbPerfCtr0Sel0; r <= eg::kCbPerfCtr3Sel1; r += 4) mmio.write32(r, 0);
  for (const uint32_t r : {eg::kCbColor0Base, eg::kCbColor1Base, eg::kCbColor2Base, eg::kCbColor3Base, eg::kCbColor4Base,
                           eg::kCbColor5Base, eg::kCbColor6Base, eg::kCbColor7Base, eg::kCbColor8Base, eg::kCbColor9Base,
                           eg::kCbColor10Base, eg::kCbColor11Base}) {
    mmio.write32(r, 0);
  }
  for (uint32_t r = eg::kSqAluConstBufferSizePs0; r <= 0x281FC; r += 4) mmio.write32(r, 0);
  for (uint32_t r = eg::kSqAluConstBufferSizeHs0; r <= 0x28FFC; r += 4) mmio.write32(r, 0);
  // Step 23.
  mmio.set_bits32(eg::kHdpMiscCntl, eg::kHdpMiscCntl_HdpFlushInvalidateCache.mask());
  mmio.write32(eg::kHdpHostPathCntl, mmio.read32(eg::kHdpHostPathCntl));
  // Step 24.
  mmio.write32(eg::kPaClEnhance, eg::kPaClEnhance_ClipVtxReorderEna.mask() | (3u << eg::kPaClEnhance_NumClipSeqShift));
  hw.time.delay_us(50);

  // Aruba: clock-gating bits through the CG window.
  if (chip.is(Family::Aruba)) {
    hw.windows.indexed_update(amd_radeon::IndexSpace::Cg, ni::kCgCgttLocal0, 0x00380000, 0);
    hw.windows.indexed_update(amd_radeon::IndexSpace::Cg, ni::kCgCgttLocal1, 0x0E000000, 0);
  }
  *out = topology;
  return true;
}

}  // namespace hardware::amd_evergreen
