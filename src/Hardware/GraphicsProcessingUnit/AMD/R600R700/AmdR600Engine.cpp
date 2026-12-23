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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

constexpr uint32_t kMaxBackends = 8;
constexpr uint32_t kMaxQuadPipes = 8;
constexpr uint32_t kCbColorBases = 8;

// 7.5 step 17.
constexpr uint8_t kLocs2[4][2] = {{0xC, 0x4}, {0x4, 0xC}, {0, 0}, {0, 0}};
constexpr uint8_t kLocs4[4][2] = {{0xE, 0xE}, {0x2, 0x2}, {0xA, 0x6}, {0x6, 0xA}};
constexpr uint8_t kLocs8Wd0[4][2] = {{0xE, 0xB}, {0x4, 0xC}, {0x1, 0x6}, {0xA, 0xE}};
constexpr uint8_t kLocs8Wd1[4][2] = {{0x6, 0x1}, {0x0, 0x0}, {0xB, 0x4}, {0x7, 0x8}};

// The four SQ_CONFIG priority fields (PS 25:24, VS 27:26, GS 29:28, ES 31:30; R6xx register list, 7.5 step 14).
constexpr uint32_t kSqPrioMask = 0xFF000000u;
constexpr uint32_t sq_priorities() { return (0u << 24) | (1u << 26) | (2u << 28) | (3u << 30); }
// DB_DEBUG3.DB_CLK_OFF_DELAY: the reference clears a 5-bit field at bit 11 before setting it (7.6 step 11).
constexpr uint32_t kDbClkOffDelayMask = 0x1Fu << 11;
// SMX_DC_CTL0.CACHE_DEPTH: bits 9:1 (Registers section 2: CACHE_DEPTH from 1, FLUSH_ALL_ON_EVENT at 10).
constexpr uint32_t kSmxCacheDepthMask = 0x1FFu << 1;

// The registers 7.5 step 19, 7.6 step 5 and 7.6 step 21 write 0 to, in the document's order (the CB_COLORn_BASE follow separately).
constexpr uint32_t kR6Zeroed[] = {r6::kPaScLineStippleState, r6::kSxMisc,     r6::kPaScModeCntl, r6::kPaScAaConfig,
                                  r6::kPaScLineStipple,      r6::kSpiInputZ, r6::kCbColor7Frag};
constexpr uint32_t kR7CgtsDisables[] = {r7::kCgtsSysTccDisable, r7::kCgtsTccDisable, r7::kCgtsUserSysTccDisable, r7::kCgtsUserTccDisable};
constexpr uint32_t kR7Zeroed[] = {r7::kPaScLineStippleState, r7::kVgtStrmoutEn,    r7::kSxMisc,   r7::kPaScModeCntl,
                                  r7::kPaScAaConfig,         r7::kPaScLineStipple, r7::kSpiInputZ};

uint32_t popcount8(uint32_t value) { return static_cast<uint32_t>(__builtin_popcount(value & 0xFF)); }

// 7.5 step 15: the R6xx pools.
struct R6Pools {
  uint16_t ps_gprs, vs_gprs, temp_gprs, gs_gprs, es_gprs;
  uint16_t ps_threads, vs_threads, gs_threads, es_threads;
  uint16_t ps_stack, vs_stack, gs_stack, es_stack;
};
R6Pools r6_pools(Family family) {
  switch (family) {
    case Family::R600: return {124, 124, 4, 0, 0, 136, 48, 4, 4, 128, 128, 0, 0};
    case Family::RV630:
    case Family::RV635: return {44, 44, 2, 18, 18, 79, 78, 4, 31, 40, 40, 32, 16};
    case Family::RV670: return {44, 44, 2, 17, 17, 79, 78, 4, 31, 64, 64, 64, 64};
    default: return {44, 44, 2, 17, 17, 79, 78, 4, 31, 40, 40, 32, 16};   // RV610, RV620, RS780, RS880
  }
}

bool small_r6(Family family) {
  return family == Family::RV610 || family == Family::RV620 || family == Family::RS780 || family == Family::RS880;
}

struct Counts {
  uint32_t inactive_quad;   // bits 15:8 of CC_GC_SHADER_PIPE_CONFIG
  uint32_t inactive_simds;  // bits 23:16
  uint32_t disabled;        // bits 23:16 of CC_RB_BACKEND_DISABLE, after the "not every backend" rule
};

Counts read_counts(AmdR600Mmio& mmio, const AmdR600Capacity& capacity) {
  const uint32_t pipe_config = mmio.read(r6::kCcGcShaderPipeConfig);
  Counts counts;
  counts.inactive_quad = (pipe_config >> 8) & 0xFF;
  counts.inactive_simds = (pipe_config >> 16) & 0xFF;
  const uint32_t chip_backends = (1u << capacity.backends) - 1;
  uint32_t disabled = (mmio.read(r6::kCcRbBackendDisable) >> 16) & 0xFF;
  if ((disabled & chip_backends) == chip_backends) disabled = 0;   // all of the chip's backends: treat none as disabled
  counts.disabled = disabled;
  return counts;
}

void fill_counts(const Counts& counts, const AmdR600Capacity& capacity, AmdR600EngineConfig* config) {
  const uint32_t inactive_simds = popcount8(counts.inactive_simds);
  config->active_simds = capacity.simds > inactive_simds ? capacity.simds - inactive_simds : 0;
  const uint32_t chip_quads = (1u << capacity.quad_pipes) - 1;
  config->active_quad_pipes = static_cast<uint32_t>(__builtin_popcount(~counts.inactive_quad & chip_quads));
  config->dealloc_pipes = kMaxQuadPipes - popcount8(counts.inactive_quad);
}

// Steps 2 and 3 of 7.5, step 3 and 4 of 7.6: the word and its copies.
void program_tiling(AmdR600Mmio& mmio, const AmdR600Capacity& capacity, const Counts& counts, AmdR600EngineConfig* config) {
  const AmdR600Chip& chip = mmio.chip();
  const uint32_t ramcfg = mmio.read(generation_registers(chip.generation()).ramcfg);
  uint32_t bank_tiling = 0, group_size = 0, rows = 0;
  if (chip.r7xx()) {
    const uint32_t banks = r7::kMcArbRamcfg_NoofbankMask.take(ramcfg);
    bank_tiling = chip.is(Family::RV770) ? 1 : (banks != 0 ? 1 : 0);
    group_size = r7::kMcArbRamcfg_BurstlengthMask.take(ramcfg);
    rows = r7::kMcArbRamcfg_NoofrowsMask.take(ramcfg);
  } else {
    bank_tiling = r6::kRamcfg_NoofbankMask.take(ramcfg);
    group_size = r6::kRamcfg_BurstlengthMask.take(ramcfg);
    rows = r6::kRamcfg_NoofrowsMask.take(ramcfg);
  }
  rows = rows < 3 ? rows : 3;
  const uint32_t pipe_tiling = static_cast<uint32_t>(__builtin_ctz(capacity.tile_pipes));   // 1, 2, 4, 8 -> 0..3
  config->tile_pipes = 1u << pipe_tiling;
  config->banks = 4u << bank_tiling;
  config->row_tiling = rows;
  config->backend_map = backend_map(config->tile_pipes, capacity.backends, counts.disabled);
  config->disabled_backends = counts.disabled;
  config->enabled_backends = capacity.backends - static_cast<uint32_t>(__builtin_popcount(counts.disabled & ((1u << capacity.backends) - 1)));
  using namespace r6;
  config->tiling_config = kDcpTilingConfig_PipeTiling.place(pipe_tiling) | kDcpTilingConfig_BankTiling.place(bank_tiling) |
                          kDcpTilingConfig_GroupSize.place(group_size) | kDcpTilingConfig_RowTiling.place(rows) |
                          kDcpTilingConfig_BankSwaps.place(1) | kDcpTilingConfig_SampleSplit.place(rows) |
                          kDcpTilingConfig_BackendMap.place(config->backend_map);
  const uint32_t low = config->tiling_config & 0xFFFF;
  mmio.write(r6::kGbTilingConfig, config->tiling_config);
  mmio.write(r6::kDcpTilingConfig, low);
  mmio.write(r6::kHdpTilingConfig, low);
  mmio.write(generation_registers(chip.generation()).dma_tiling_config, low);
  if (chip.r7xx()) {
    mmio.write(r7::kDmaTilingConfig2, low);
    if (chip.is(Family::RV730)) {
      mmio.write(r7::kUvdUdecDbTilingConfig, low);
      mmio.write(r7::kUvdUdecDbwTilingConfig, low);
      mmio.write(r7::kUvdUdecTilingConfig, low);
    }
  }
}

void program_sample_locations(AmdR600Mmio& mmio) {
  mmio.write(r6::kPaScAaSampleLocs_2s, sample_locations(kLocs2, 2));
  mmio.write(r6::kPaScAaSampleLocs_4s, sample_locations(kLocs4, 4));
  mmio.write(r6::kPaScAaSampleLocs_8sWd0, sample_locations(kLocs8Wd0, 4));
  mmio.write(r6::kPaScAaSampleLocs_8sWd1, sample_locations(kLocs8Wd1, 4));
}

void r6_defaults(AmdR600Mmio& mmio, AmdR600EngineConfig* config) {
  using namespace r6;
  const AmdR600Chip& chip = mmio.chip();
  const Family family = chip.family();
  const AmdR600Capacity capacity = chip.capacity();
  clear_hdp_surfaces(mmio);                                                                          // step 1
  mmio.write(kGrbmCntl, kGrbmCntl_GrbmReadTimeout.place(0xFF));
  const Counts counts = read_counts(mmio, capacity);
  program_tiling(mmio, capacity, counts, config);                                                    // steps 2, 3
  fill_counts(counts, capacity, config);                                                             // step 4
  const uint32_t q = config->dealloc_pipes;
  mmio.write(kVgtOutDeallocCntl, (q * 4) & kVgtOutDeallocCntl_DeallocDistMask.mask());               // step 5
  mmio.write(kVgtVertexReuseBlockCntl, (q * 4 - 2) & kVgtVertexReuseBlockCntl_VtxReuseDepthMask.mask());
  mmio.write(kCpQueueThresholds, kCpQueueThresholds_RoqIb1Start.place(0x16) | kCpQueueThresholds_RoqIb2Start.place(0x2B));   // 6
  mmio.write(kCpMeqThresholds, kCpMeqThresholds_MeqEnd.place(0x40) | kCpMeqThresholds_RoqEnd.place(0x40));
  mmio.write(kTaCntlAux, kTaCntlAux_DisableCubeAniso.mask() | kTaCntlAux_SyncGradient.mask() | kTaCntlAux_SyncWalker.mask() |
                             kTaCntlAux_SyncAligner.mask());                                         // step 7
  if (family == Family::RV670) mmio.write(kArbGdecRdCntl, 0x21);                                     // step 8
  mmio.set_bits(kSxDebug_1, kSxDebug_1_SmxEventRelease.mask() |
                                (family != Family::R600 ? kSxDebug_1_EnableNewSmxAddress.mask() : 0));   // step 9
  const bool prez = family == Family::R600 || family == Family::RV630 || small_r6(family);
  mmio.write(kDbDebug, prez ? kDbDebug_PrezMustWaitForPostzDone.mask() : 0);                         // step 10
  mmio.write(kDbWatermarks, kDbWatermarks_DepthFree.place(4) | kDbWatermarks_DepthCachelineFree.place(16) |
                                kDbWatermarks_DepthFlush.place(16) | kDbWatermarks_DepthPendingFree.place(4));   // step 11
  mmio.write(kPaScMultiChipCntl, 0);                                                                 // step 12
  mmio.write(kVgtNumInstances, 0);
  mmio.write(kSpiConfigCntl, kSpiConfigCntl_GprWritePriority.place(0));
  mmio.write(kSpiConfigCntl_1, kSpiConfigCntl_1_VtxDoneDelay.place(0));
  if (small_r6(family)) {                                                                            // step 13
    mmio.write(kSqMsFifoSizes, kSqMsFifoSizes_CacheFifoSize.place(0xA) | kSqMsFifoSizes_FetchFifoHiwater.place(0xA) |
                                   kSqMsFifoSizes_DoneFifoHiwater.place(0xE0) | kSqMsFifoSizes_AluUpdateFifoHiwater.place(0x8));
  } else if (family == Family::R600 || family == Family::RV630) {
    (void)mmio.update(kSqMsFifoSizes, kSqMsFifoSizes_DoneFifoHiwater.mask(), kSqMsFifoSizes_DoneFifoHiwater.place(4));
  }
  const uint32_t vc = small_r6(family) ? 0 : kSqConfig_VcEnable.mask();                             // step 14
  (void)mmio.update(kSqConfig, kSqPrioMask | kSqConfig_VcEnable.mask() | kSqConfig_Dx9Consts.mask(),
                    kSqConfig_Dx9Consts.mask() | vc | sq_priorities());
  const R6Pools p = r6_pools(family);                                                                // step 15
  mmio.write(kSqGprResourceMgmt_1, kSqGprResourceMgmt_1_NumPsGprs.place(p.ps_gprs) | kSqGprResourceMgmt_1_NumVsGprs.place(p.vs_gprs) |
                                       kSqGprResourceMgmt_1_NumClauseTempGprs.place(p.temp_gprs));
  mmio.write(kSqGprResourceMgmt_2, kSqGprResourceMgmt_2_NumGsGprs.place(p.gs_gprs) | kSqGprResourceMgmt_2_NumEsGprs.place(p.es_gprs));
  mmio.write(kSqThreadResourceMgmt, kSqThreadResourceMgmt_NumPsThreads.place(p.ps_threads) |
                                        kSqThreadResourceMgmt_NumVsThreads.place(p.vs_threads) |
                                        kSqThreadResourceMgmt_NumGsThreads.place(p.gs_threads) |
                                        kSqThreadResourceMgmt_NumEsThreads.place(p.es_threads));
  mmio.write(kSqStackResourceMgmt_1, kSqStackResourceMgmt_1_NumPsStackEntries.place(p.ps_stack) |
                                         kSqStackResourceMgmt_1_NumVsStackEntries.place(p.vs_stack));
  mmio.write(kSqStackResourceMgmt_2, kSqStackResourceMgmt_2_NumGsStackEntries.place(p.gs_stack) |
                                         kSqStackResourceMgmt_2_NumEsStackEntries.place(p.es_stack));
  mmio.write(kVgtCacheInvalidation, small_r6(family) ? kVgtCacheInvalidation_TcOnly : kVgtCacheInvalidation_VcAndTc);   // 16
  program_sample_locations(mmio);                                                                    // step 17
  mmio.write(kVgtStrmoutEn, 0);                                                                      // step 18
  uint32_t gs_per_es = capacity.quad_pipes * 16u + (small_r6(family) ? 32u : family == Family::RV670 ? 128u : 0u);
  gs_per_es = gs_per_es < 256 ? gs_per_es : 256;
  mmio.write(kVgtEsPerGs, 128);
  mmio.write(kVgtGsPerEs, gs_per_es);
  mmio.write(kVgtGsPerVs, 2);
  mmio.write(kVgtGsVertexReuse, 16);
  for (uint32_t reg : kR6Zeroed) mmio.write(reg, 0);                                                // step 19
  for (uint32_t i = 0; i < kCbColorBases; ++i) mmio.write(kCbColor0Base + 4 * i, 0);
  mmio.write(kSpiPsInControl_0, kSpiPsInControl_0_NumInterp.place(2));
  uint32_t tc = 0;                                                                                   // step 20
  if (small_r6(family)) tc = kTcCntl_TcL2Size.place(8);
  else if (family == Family::RV630 || family == Family::RV635) tc = kTcCntl_TcL2Size.place(4);
  else if (family == Family::R600) tc = kTcCntl_TcL2Size.place(0) | kTcCntl_L2DisableLateHit.mask();
  mmio.write(kTcCntl, tc);
  mmio.write(kHdpHostPathCntl, mmio.read(kHdpHostPathCntl));                                         // step 21
  mmio.set_bits(kArbPop, kArbPop_EnableTc128.mask());
  mmio.write(kPaClEnhance, kPaClEnhance_ClipVtxReorderEna.mask() | kPaClEnhance_NumClipSeq.place(3));   // step 22
  mmio.write(kPaScEnhance, kPaScEnhance_ForceEovMaxClkCnt.place(4095));
  mmio.write(kVcEnhance, 0);
}

void r7_defaults(AmdR600Mmio& mmio, AmdR600EngineConfig* config) {
  using namespace r7;
  const AmdR600Chip& chip = mmio.chip();
  const Family family = chip.family();
  const AmdR600Capacity capacity = chip.capacity();
  const AmdR600ExportSizes sizes = chip.export_sizes();
  clear_hdp_surfaces(mmio);                                                                          // step 1
  mmio.write(kGrbmCntl, kGrbmCntl_GrbmReadTimeout.place(0xFF));
  const Counts counts = read_counts(mmio, capacity);
  fill_counts(counts, capacity, config);
  mmio.write(kSpiConfigCntl, config->active_quad_pipes == 1 ? kSpiConfigCntl_DisableInterp_1.mask() : 0);   // step 2
  program_tiling(mmio, capacity, counts, config);                                                    // steps 3, 4
  for (uint32_t reg : kR7CgtsDisables) mmio.write(reg, 0);                                           // step 5
  const uint32_t q = config->dealloc_pipes;                                                          // step 6
  mmio.write(kVgtOutDeallocCntl, (q * 4) & kVgtOutDeallocCntl_DeallocDistMask.mask());
  mmio.write(kVgtVertexReuseBlockCntl, (q * 4 - 2) & kVgtVertexReuseBlockCntl_VtxReuseDepthMask.mask());
  mmio.write(kCpQueueThresholds, kCpQueueThresholds_RoqIb1Start.place(0x16) | kCpQueueThresholds_RoqIb2Start.place(0x2B));
  mmio.write(kCpMeqThresholds, kCpMeqThresholds_StqSplit.place(0x30));
  mmio.set_bits(kTaCntlAux, kTaCntlAux_DisableCubeAniso.mask());                                     // step 7
  mmio.set_bits(kSxDebug_1, kSxDebug_1_EnableNewSmxAddress.mask());
  (void)mmio.update(kSmxDcCtl0, kSmxCacheDepthMask, (uint32_t{sizes.sets} * 64 - 1) << 1);           // step 8
  if (family != Family::RV740) {                                                                     // step 9
    mmio.write(kSmxEventCtl, kSmxEventCtl_EsFlushCtl.place(4) | kSmxEventCtl_GsFlushCtl.place(4) | kSmxEventCtl_AckFlushCtl.place(3) |
                                 kSmxEventCtl_SyncFlushCtl.mask());
  }
  if (family != Family::RV770) mmio.write(kSmxSarCtl0, 0x00003F3F);                                  // step 10
  const uint32_t clk_off = (family == Family::RV770 || family == Family::RV740) ? 0x1F : 2;          // step 11
  (void)mmio.update(kDbDebug3, kDbClkOffDelayMask, clk_off << 11);
  if (family != Family::RV770) mmio.set_bits(kDbDebug4, kDbDebug4_DisableTileCoveredForPsIter.mask());
  mmio.write(kSxExportBufferSizes, kSxExportBufferSizes_ColorBufferSize.place(sizes.colour / 4u - 1) |        // step 12
                                       kSxExportBufferSizes_PositionBufferSize.place(sizes.position / 4u - 1) |
                                       kSxExportBufferSizes_SmxBufferSize.place(sizes.smx / 4u - 1));
  mmio.write(kPaScFifoSize, kPaScFifoSize_ScPrimFifoSize.place(sizes.sc_prim_fifo) |                         // step 13
                                kPaScFifoSize_ScHizTileFifoSize.place(sizes.sc_hiz_tile_fifo) |
                                kPaScMultiChipCntl_ScEarlyzTileFifoSize.place(sizes.sc_earlyz_tile_fifo));
  mmio.write(kPaScMultiChipCntl, 0);                                                                 // step 14
  mmio.write(kVgtNumInstances, 1);
  mmio.write(kSpiConfigCntl_1, kSpiConfigCntl_1_VtxDoneDelay.place(4));
  mmio.write(kCpPerfmonCntl, 0);
  mmio.write(kSqMsFifoSizes, kSqMsFifoSizes_CacheFifoSize.place(16u * capacity.cf_fetch_units) |             // step 15
                                 kSqMsFifoSizes_DoneFifoHiwater.place(0xE0) | kSqMsFifoSizes_AluUpdateFifoHiwater.place(0x8) |
                                 kSqMsFifoSizes_FetchFifoHiwater.place(family == Family::RV740 ? 4 : 1));
  const uint32_t vc = family == Family::RV710 ? 0 : kSqConfig_VcEnable.mask();                      // step 16
  (void)mmio.update(kSqConfig, kSqPrioMask | kSqConfig_VcEnable.mask() | kSqConfig_Dx9Consts.mask() | kSqConfig_ExportSrcC.mask(),
                    kSqConfig_Dx9Consts.mask() | kSqConfig_ExportSrcC.mask() | vc | sq_priorities());
  const uint32_t g = capacity.gprs, t = capacity.threads, s = capacity.stack_entries;                // step 17
  const uint32_t psvs_gprs = g * 24 / 64;
  mmio.write(kSqGprResourceMgmt_1, kSqGprResourceMgmt_1_NumPsGprs.place(psvs_gprs) | kSqGprResourceMgmt_1_NumVsGprs.place(psvs_gprs) |
                                       kSqGprResourceMgmt_1_NumClauseTempGprs.place(psvs_gprs / 2));
  mmio.write(kSqGprResourceMgmt_2, kSqGprResourceMgmt_2_NumGsGprs.place(g * 7 / 64) | kSqGprResourceMgmt_2_NumEsGprs.place(g * 7 / 64));
  const uint32_t gs_threads = t / 8 > capacity.gs_threads ? capacity.gs_threads : capacity.gs_threads / 8u;
  mmio.write(kSqThreadResourceMgmt, kSqThreadResourceMgmt_NumPsThreads.place(t * 4 / 8) |
                                        kSqThreadResourceMgmt_NumVsThreads.place(t * 2 / 8) |
                                        kSqThreadResourceMgmt_NumEsThreads.place(t / 8) | kSqThreadResourceMgmt_NumGsThreads.place(gs_threads));
  mmio.write(kSqStackResourceMgmt_1, kSqStackResourceMgmt_1_NumPsStackEntries.place(s / 4) |
                                         kSqStackResourceMgmt_1_NumVsStackEntries.place(s / 4));
  mmio.write(kSqStackResourceMgmt_2, kSqStackResourceMgmt_2_NumGsStackEntries.place(s / 4) |
                                         kSqStackResourceMgmt_2_NumEsStackEntries.place(s / 4));
  const uint32_t dyn = g * 38 / 64;
  const uint32_t dyn_value = kSqDynGprSizeSimdAb_0_SimdaRing0.place(dyn) | kSqDynGprSizeSimdAb_0_SimdaRing1.place(dyn) |
                             kSqDynGprSizeSimdAb_0_SimdbRing0.place(dyn) | kSqDynGprSizeSimdAb_0_SimdbRing1.place(dyn);
  for (uint32_t i = 0; i < 8; ++i) mmio.write(kSqDynGprSizeSimdAb_0 + 4 * i, dyn_value);
  mmio.write(kPaScForceEovMaxCnts, kPaScForceEovMaxCnts_ForceEovMaxClkCnt.place(4095) |                      // step 18
                                       kPaScForceEovMaxCnts_ForceEovMaxRezCnt.place(255));
  mmio.write(kVgtCacheInvalidation, (family == Family::RV710 ? kVgtCacheInvalidation_TcOnly : kVgtCacheInvalidation_VcAndTc) |
                                        kVgtCacheInvalidation_AutoInvldEn.place(kVgtCacheInvalidation_EsAndGsAuto));   // step 19
  uint32_t gs_per_es = (family == Family::RV710 ? 128u : 384u) + capacity.quad_pipes * 16u;                    // step 20
  gs_per_es = gs_per_es < 256 ? gs_per_es : 256;
  mmio.write(kVgtGsPerEs, gs_per_es);
  mmio.write(kVgtEsPerGs, 128);
  mmio.write(kVgtGsPerVs, 2);
  mmio.write(kVgtGsVertexReuse, 16);
  for (uint32_t reg : kR7Zeroed) mmio.write(reg, 0);                                                // step 21
  for (uint32_t i = 0; i < kCbColorBases; ++i) mmio.write(kCbColor0Base + 4 * i, 0);
  mmio.write(kTcpCntl, 0);
  mmio.write(kVcEnhance, 0);
  mmio.write(kPaScEdgerule, 0xAAAAAAAAu);                                                            // step 22
  mmio.write(kPaScCliprectRule, 0xFFFF);
  mmio.write(kSpiPsInControl_0, kSpiPsInControl_0_NumInterp.place(2));
  mmio.write(kPaClEnhance, kPaClEnhance_ClipVtxReorderEna.mask() | kPaClEnhance_NumClipSeq.place(3));
  mmio.write(kHdpHostPathCntl, mmio.read(kHdpHostPathCntl));
}

}  // namespace

uint32_t backend_map(uint32_t tile_pipes, uint32_t backends, uint32_t disabled) {
  backends = backends < kMaxBackends ? backends : kMaxBackends;
  uint32_t forced = (disabled | (0xFFu & ~((1u << backends) - 1))) & 0xFF;   // step 1
  if (forced == 0xFF) forced = disabled & 0xFF;
  const uint32_t enabled = kMaxBackends - popcount8(forced);
  if (enabled == 0 || tile_pipes == 0) [[unlikely]] return 0;
  const uint32_t ratio = tile_pipes / enabled;                               // step 2
  uint32_t remainder = tile_pipes - ratio * enabled;
  uint32_t map = 0;
  for (uint32_t index = kMaxBackends; index-- > 0;) {                        // step 3
    if (index >= backends || (forced & (1u << index)) != 0) continue;
    for (uint32_t i = 0; i < ratio; ++i) map = (map << 2) | index;
    if (remainder > 0) {
      map = (map << 2) | index;
      --remainder;
    }
  }
  return map;
}

AmdR600EngineConfig program_engine_defaults(AmdR600Mmio& mmio) {
  AmdR600EngineConfig config;
  if (mmio.chip().r7xx()) r7_defaults(mmio, &config);
  else r6_defaults(mmio, &config);
  return config;
}

}  // namespace hardware::amd_r600
