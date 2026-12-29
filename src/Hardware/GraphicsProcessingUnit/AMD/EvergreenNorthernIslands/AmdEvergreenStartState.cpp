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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen {

namespace st = reg::st;

namespace {

// EVENT_TYPE_PIPELINESTAT_START: the Evergreen companion does not list it; the value is the R600 one of
// R600R700.StateRegisters.md (section 11 of the main document: the event model is R600's). See the status file.
constexpr uint32_t kEventPipelinestatStart = 0x19;
constexpr uint32_t kPsPartialFlushIndex = 4;
constexpr uint32_t kContextControlLoad = 0x80000000u, kContextControlShadow = 0x80000000u;

constexpr uint32_t kFloat64 = 0x42800000u;   // 64.0f
constexpr uint32_t kFloat1 = 0x3F800000u;    // 1.0f
constexpr uint32_t kLoopConstDefault = 0x01000FFFu;   // start 0, step 1, count 4095
constexpr uint32_t kScissorMax = 16384;
constexpr uint32_t kPgmResources2[6] = {st::kSqPgmResources2Ps, st::kSqPgmResources2Vs, st::kSqPgmResources2Gs,
                                        st::kSqPgmResources2Es, st::kSqPgmResources2Hs, st::kSqPgmResources2Ls};
// The ALU constant buffer sizes of PS, VS, GS, LS and HS, 16 registers each, in the order of 11.1.
constexpr uint32_t kAluConstBufferSizes[5] = {st::kAluConstBufferSizePs0, st::kAluConstBufferSizeVs0, st::kAluConstBufferSizeGs0,
                                              st::kAluConstBufferSizeLs0, st::kAluConstBufferSizeHs0};
constexpr uint32_t kLoopConstIndices[5] = {0, 32, 64, 96, 128};

struct SpaceRange {
  uint32_t first, end, opcode;
};
// Indexed by StateSpace.
constexpr SpaceRange kSpaces[4] = {
    {0x8000, 0xAC00, st::kPkt3SetConfigReg},
    {0x28000, 0x29000, st::kPkt3SetContextReg},
    {st::kSqLoopConst0, st::kSqLoopConst0 + 0x300, st::kPkt3SetLoopConst},   // up to the boolean constants (0x3A500)
    {st::kSqVtxBaseVtxLoc, st::kSqVtxBaseVtxLoc + 0x10, st::kPkt3SetCtlConst},
};

// Number of writes from `index` that continue one run (same space, consecutive offsets).
uint32_t run_length(ArrayView<const StateWrite> writes, uint64_t index, StateSpace space) {
  uint32_t length = 1;
  while (index + length < writes.size() && length < 0x3FFF) {
    const StateWrite& next = writes[index + length];
    if (next.reg != writes[index].reg + 4 * length || state_space(next.reg) != space) break;
    ++length;
  }
  return length;
}

uint32_t scissor_br() { return st::kPaScGenericScissorBr_BrX.place(kScissorMax) | st::kPaScGenericScissorBr_BrY.place(kScissorMax); }
uint32_t screen_br() { return st::kPaScScreenScissorBr_BrX.place(kScissorMax) | st::kPaScScreenScissorBr_BrY.place(kScissorMax); }

// The part of 11.1 that both forms share, in the order of the table, with the Evergreen differences of 11.1a.
void common_state(const AmdEvergreenChip& chip, bool streamout, StateWrites* w) {
  const bool cayman = chip.cayman_path();
  w->add(st::kSpiConfigCntl, 0);
  w->add(st::kSpiConfigCntl1, st::kSpiConfigCntl1_VtxDoneDelay.place(4));
  // Ring item sizes: the ES/GS .. PS temporaries, then LS and HS temporaries, then the four GS vertex item sizes.
  w->add_run(st::kSqEsgsRingItemsize, 6, 0);
  w->add_run(st::kSqLstmpRingItemsize, 2, 0);
  w->add_run(st::kSqGsVertItemsize, 4, 0);
  // VGT_OUTPUT_PATH_CNTL .. VGT_GS_MODE: 13 registers, zero except the tessellation levels and the reuse depth.
  for (uint32_t i = 0; i < 13; ++i) {
    const uint32_t reg = st::kVgtOutputPathCntl + 4 * i;
    uint32_t value = 0;
    value = reg == st::kVgtHosMaxTessLevel ? kFloat64 : value;
    value = reg == st::kVgtHosMinTessLevel ? (cayman ? 0u : kFloat1) : value;
    value = reg == st::kVgtHosReuseDepth ? 16u : value;
    w->add(reg, value);
  }
  w->add(st::kVgtStrmoutBufferConfig, 0);
  w->add(st::kPaClEnhance, (3u << 1) | 1u);   // NUM_CLIP_SEQ(3) | CLIP_VTX_REORDER_ENA
  if (cayman) {
    w->add(st::kCmPaScCentroidPriority0, 0x76543210u);
    w->add(st::kCmPaScCentroidPriority1, 0xFEDCBA98u);
    w->add(st::kGdsAddrSize, 0x3FFF);
  }
  w->add(st::kSqLdsAlloc, 0);
  w->add(st::kSqLdsAllocPs, 0);
  w->add(st::kSqVtxSemanticClear, 0xFFFFFFFFu);
  w->add(st::kVgtMaxVtxIndx, 0xFFFFFFFFu);
  w->add(st::kVgtMinVtxIndx, 0);
  w->add(st::kSqVtxBaseVtxLoc, 0);
  w->add(st::kPaScWindowOffset, 0);
  w->add(st::kPaScCliprectRule, 0xFFFF);
  w->add(st::kPaScEdgerule, 0xAAAAAAAAu);
  w->add(st::kPaClNaninfCntl, 0);
  w->add(st::kPaScGenericScissorTl, 0);
  w->add(st::kPaScGenericScissorBr, scissor_br());
  w->add(st::kPaScScreenScissorTl, 0);
  w->add(st::kPaScScreenScissorBr, screen_br());
  // SINGLE_ROUND(nearest even) is 0: every other field of the six registers is 0 too.
  for (uint32_t reg : kPgmResources2) {
    w->add(reg, st::kSqPgmResources2Vs_SingleRound.place(st::kSqPgmResources2Vs_VSqRoundNearestEven));
  }
  for (uint32_t base : kAluConstBufferSizes) {
    w->add_run(base, 16, 0);
  }
  w->add(st::kDbRenderOverride2, 0);
  w->add(st::kPaSuHardwareScreenOffset, 0);
  w->add(st::kSpiThreadGrouping, 0);
  w->add(st::kSpiPsInControl2, 0);
  w->add(st::kSpiComputeInputCntl, 0);
  // VGT_SHADER_STAGES_EN and the tessellation configuration (11.1a: 7 registers on Evergreen except Caicos).
  if (!cayman && !chip.is(Family::Caicos)) {
    w->add_run(st::kVgtShaderStagesEn, 7, 0);   // .. VGT_LS_HS_CONFIG, LS/HS_SIZE, LS_HS_ALLOC, HS_PATCH_CONST, VGT_TF_PARAM
  } else {
    w->add(st::kVgtShaderStagesEn, 0);
    w->add(st::kVgtLsHsConfig, 0);
    w->add(st::kVgtTfParam, 0);
  }
  for (uint32_t index : kLoopConstIndices) w->add(st::kSqLoopConst0 + 4 * index, kLoopConstDefault);
  w->add(st::kDbStencilClear, 0);
  w->add(st::kSpiFogCntl, 0);
  w->add(st::kDbSresultsCompareState0, 0);
  w->add(st::kDbSresultsCompareState1, 0);
  w->add(st::kDbPreloadControl, 0);
  w->add(st::kSqPgmResourcesFs, 0);
  if (streamout) w->add(st::kVgtStrmoutDrawOpaqueOffset, 0);
}

}  // namespace

bool StateWrites::find(uint32_t reg, uint32_t* value) const {
  bool found = false;
  for (uint32_t i = 0; i < count_; ++i) {
    if (writes_[i].reg == reg) {
      *value = writes_[i].value;
      found = true;
    }
  }
  return found;
}

StateSpace state_space(uint32_t reg) {
  for (uint32_t i = 0; i < 4; ++i) {
    if (reg >= kSpaces[i].first && reg < kSpaces[i].end) return static_cast<StateSpace>(i);
  }
  return StateSpace::None;
}

uint32_t state_writes_words(ArrayView<const StateWrite> writes) {
  uint64_t words = 0;
  for (uint64_t i = 0; i < writes.size();) {
    const StateSpace space = state_space(writes[i].reg);
    if (space == StateSpace::None || (writes[i].reg & 3) != 0) [[unlikely]] return 0;
    const uint32_t length = run_length(writes, i, space);
    words += 2 + length;
    i += length;
  }
  return static_cast<uint32_t>(words);
}

bool emit_state_writes(AmdEvergreenWordWriter& out, ArrayView<const StateWrite> writes) {
  const uint32_t words = state_writes_words(writes);
  if ((words == 0 && writes.size() != 0) || out.room() < words) [[unlikely]] return false;
  for (uint64_t i = 0; i < writes.size();) {
    const StateSpace space = state_space(writes[i].reg);
    const SpaceRange& range = kSpaces[static_cast<uint32_t>(space)];
    const uint32_t length = run_length(writes, i, space);
    out.write(pm4::type3(range.opcode, 1 + length));
    out.write((writes[i].reg - range.first) >> 2);
    for (uint32_t k = 0; k < length; ++k) out.write(writes[i + k].value);
    i += length;
  }
  return !out.overflowed();
}

ThreadLimits thread_limits(Family family) {
  switch (family) {
    case Family::Redwood: return {128, 20, 20, 42};
    case Family::Juniper:
    case Family::Cypress:
    case Family::Hemlock:
    case Family::Barts: return {128, 20, 20, 85};
    case Family::Sumo: return {96, 25, 16, 42};
    case Family::Sumo2: return {96, 25, 16, 85};
    case Family::Turks: return {128, 20, 20, 42};
    case Family::Caicos: return {96, 10, 10, 42};
    default: return {96, 16, 16, 42};   // Cedar, Palm and any family the table does not name
  }
}

bool build_start_state(const AmdEvergreenChip& chip, bool streamout, StateWrites* w) {
  if (chip.cayman_path()) {
    w->add(st::kSqConfig, st::kSqConfig_ExportSrcC.place(1));
    w->add(st::kSqGprResourceMgmt1, st::kSqGprResourceMgmt1_NumClauseTempGprs.place(kClauseTempGprs));
    w->add(st::kSqGlobalGprResourceMgmt1, 0);
    w->add(st::kSqGlobalGprResourceMgmt2, 0);
    w->add(st::kSqDynGprCntlPsFlushReq, 1u << 8);
    w->add(st::kSxMisc, 0);
    w->add(st::kSxSurfaceSync, st::kSxSurfaceSync_SurfaceSyncMask.place(0xF));
    w->add(st::kDbDepthControl, 0);
    w->add(st::kSqStaticThreadMgmt1, 0xFFFFFFFFu);
    w->add(st::kSqStaticThreadMgmt2, 0xFFFFFFFFu);
    w->add(st::kSqStaticThreadMgmt3, 0xFFFFFFFEu);
  } else {
    const uint32_t config = st::kSqConfig_VcEnable.place(chip.has_vertex_cache() ? 1 : 0) | st::kSqConfig_ExportSrcC.place(1) |
                            st::kSqConfig_CsPrio.place(0) | st::kSqConfig_LsPrio.place(3) | st::kSqConfig_HsPrio.place(3) |
                            st::kSqConfig_PsPrio.place(0) | st::kSqConfig_VsPrio.place(1) | st::kSqConfig_GsPrio.place(2) |
                            st::kSqConfig_EsPrio.place(3);
    w->add(st::kSqConfig, config);
    w->add(st::kSqGlobalGprResourceMgmt1, 0);
    w->add(st::kSqGlobalGprResourceMgmt2, 0);
    w->add(st::kDbDepthControl, 0);
    w->add(st::kSxMisc, 0);
    w->add(st::kSxSurfaceSync, st::kSxSurfaceSync_SurfaceSyncMask.place(0xF));
    const ThreadLimits t = thread_limits(chip.family());
    // One five-register run from SQ_THREAD_RESOURCE_MGMT_1.
    w->add(st::kSqThreadResourceMgmt1, st::kSqThreadResourceMgmt1_NumPsThreads.place(t.ps_threads) |
                                           st::kSqThreadResourceMgmt1_NumVsThreads.place(t.vs_gs_es_threads) |
                                           st::kSqThreadResourceMgmt1_NumGsThreads.place(t.vs_gs_es_threads) |
                                           st::kSqThreadResourceMgmt1_NumEsThreads.place(t.vs_gs_es_threads));
    w->add(st::kSqThreadResourceMgmt2, st::kSqThreadResourceMgmt2_NumHsThreads.place(t.hs_ls_threads) |
                                           st::kSqThreadResourceMgmt2_NumLsThreads.place(t.hs_ls_threads));
    w->add(st::kSqStackResourceMgmt1, st::kSqStackResourceMgmt1_NumPsStackEntries.place(t.stack_entries) |
                                          st::kSqStackResourceMgmt1_NumVsStackEntries.place(t.stack_entries));
    w->add(st::kSqStackResourceMgmt2, st::kSqStackResourceMgmt2_NumGsStackEntries.place(t.stack_entries) |
                                          st::kSqStackResourceMgmt2_NumEsStackEntries.place(t.stack_entries));
    w->add(st::kSqStackResourceMgmt3, st::kSqStackResourceMgmt3_NumHsStackEntries.place(t.stack_entries) |
                                          st::kSqStackResourceMgmt3_NumLsStackEntries.place(t.stack_entries));
    w->add(st::kSqLdsResourceMgmt, st::kSqLdsResourceMgmt_NumPsLds.place(0x1000) | st::kSqLdsResourceMgmt_NumLsLds.place(0x1000));
    // LS/HS taken off one SIMD (hardware workaround).
    w->add(st::kSqStaticThreadMgmt1, 0xFFFFFFFFu);
    w->add(st::kSqStaticThreadMgmt2, 0xFFFFFFFFu);
    w->add(st::kSqStaticThreadMgmt3, 0xFFFFFFFEu);
  }
  common_state(chip, streamout, w);
  return !w->overflowed();
}

uint32_t start_state_words(const AmdEvergreenChip& chip, bool streamout) {
  StateWrites writes;
  if (!build_start_state(chip, streamout, &writes)) [[unlikely]] return 0;
  const uint32_t words = state_writes_words(writes.view());
  if (words == 0) [[unlikely]] return 0;
  return kStartPreambleWords + words;
}

bool emit_start_state(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool streamout) {
  StateWrites writes;
  if (!build_start_state(chip, streamout, &writes)) [[unlikely]] return false;
  const uint32_t words = state_writes_words(writes.view());
  if (words == 0 || out.room() < uint64_t{kStartPreambleWords} + words) [[unlikely]] return false;
  out.write(pm4::type3(st::kPkt3ContextControl, 2));
  out.write(kContextControlLoad);
  out.write(kContextControlShadow);
  out.write(pm4::type3(st::kPkt3EventWrite, 1));
  out.write(pm4::event_type(st::kEventTypePsPartialFlush, kPsPartialFlushIndex));
  out.write(pm4::type3(st::kPkt3EventWrite, 1));
  out.write(pm4::event_type(kEventPipelinestatStart, 0));
  return emit_state_writes(out, writes.view());
}

// --- GPR allocation

GprUpdate AmdEvergreenGprAllocator::prepare_draw(bool hull_shader, const GprSplit& needs) {
  if (cayman_) return GprUpdate::Unchanged;   // Cayman keeps the dynamic mode of its start state
  if (!hull_shader) {
    if (mode_ == GprMode::Dynamic) return GprUpdate::Unchanged;
    mode_ = GprMode::Dynamic;
    split_ = GprSplit{};
    return GprUpdate::Changed;
  }
  const auto fits = [&needs](const GprSplit& share) {
    return needs.ps <= share.ps && needs.vs <= share.vs && needs.gs <= share.gs && needs.es <= share.es && needs.hs <= share.hs &&
           needs.ls <= share.ls;
  };
  if (mode_ == GprMode::Static && fits(split_)) return GprUpdate::Unchanged;
  if (needs.total() > kStaticGprBudget) [[unlikely]] return GprUpdate::Refused;
  GprSplit next = kDefaultStaticSplit;
  if (!fits(kDefaultStaticSplit)) {
    // Each non-PS stage gets exactly what it uses; PS takes the remainder (at least its need, as the total fits the budget).
    next = needs;
    next.ps = static_cast<uint8_t>(kStaticGprBudget - (uint32_t{needs.vs} + needs.gs + needs.es + needs.hs + needs.ls));
  }
  mode_ = GprMode::Static;
  split_ = next;
  return GprUpdate::Changed;
}

uint32_t AmdEvergreenGprAllocator::config_words() const {
  // WAIT_UNTIL (3) + SQ_GPR_RESOURCE_MGMT_1..3 (5) + SQ_DYN_GPR_CNTL_PS_FLUSH_REQ (3) [+ SQ_DYN_GPR_RESOURCE_LIMIT_1 (3)]
  return mode_ == GprMode::Dynamic ? 14 : 11;
}

bool AmdEvergreenGprAllocator::emit_config(AmdEvergreenWordWriter& out) const {
  if (cayman_ || out.room() < config_words()) [[unlikely]] return false;
  const bool dynamic = mode_ == GprMode::Dynamic;
  StateWrites w;
  w.add(st::kWaitUntil, st::kWaitUntil_Wait3dIdle.place(1));
  const uint32_t clause = st::kSqGprResourceMgmt1_NumClauseTempGprs.place(kClauseTempGprs);
  w.add(st::kSqGprResourceMgmt1, dynamic ? clause
                                         : clause | st::kSqGprResourceMgmt1_NumPsGprs.place(split_.ps) |
                                               st::kSqGprResourceMgmt1_NumVsGprs.place(split_.vs));
  w.add(st::kSqGprResourceMgmt2, dynamic ? 0
                                         : st::kSqGprResourceMgmt2_NumGsGprs.place(split_.gs) |
                                               st::kSqGprResourceMgmt2_NumEsGprs.place(split_.es));
  w.add(st::kSqGprResourceMgmt3, dynamic ? 0
                                         : st::kSqGprResourceMgmt3_NumHsGprs.place(split_.hs) |
                                               st::kSqGprResourceMgmt3_NumLsGprs.place(split_.ls));
  w.add(st::kSqDynGprCntlPsFlushReq, dynamic ? 1u << 8 : 0u);
  if (dynamic) {
    w.add(st::kSqDynGprResourceLimit1,
          st::kSqDynGprResourceLimit1_PsGprs.place(kDynamicGprLimit) | st::kSqDynGprResourceLimit1_VsGprs.place(kDynamicGprLimit) |
              st::kSqDynGprResourceLimit1_GsGprs.place(kDynamicGprLimit) |
              st::kSqDynGprResourceLimit1_EsGprs.place(kDynamicGprLimit) |
              st::kSqDynGprResourceLimit1_HsGprs.place(kDynamicGprLimit) |
              st::kSqDynGprResourceLimit1_LsGprs.place(kDynamicGprLimit));
  }
  return emit_state_writes(out, w.view());
}

}  // namespace hardware::amd_evergreen
