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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen::compute {

namespace st = reg::st;
using shader_state::AmdEvergreenCacheFlusher;
using shader_state::FlushRequest;
using shader_state::kPacketComputeBit;

namespace {

struct SpaceRow {
  uint32_t first, opcode;
};
// In StateSpace order (Config, Context, LoopConst, CtlConst).
constexpr SpaceRow kSpaceRows[4] = {
    {st::kEvergreenConfigRegOffset, st::kPkt3SetConfigReg},
    {st::kEvergreenContextRegOffset, st::kPkt3SetContextReg},
    {st::kEvergreenLoopConstOffset, st::kPkt3SetLoopConst},
    {st::kEvergreenCtlConstOffset, st::kPkt3SetCtlConst},
};

// Registers from `start` that continue the run: same space, each the next register.
uint32_t run_length(ArrayView<const StateWrite> writes, uint64_t start, StateSpace space) {
  uint64_t end = start + 1;
  while (end < writes.size() && state_space(writes[end].reg) == space && writes[end].reg == writes[end - 1].reg + 4) ++end;
  return static_cast<uint32_t>(end - start);
}

constexpr uint32_t kEventWords = 2;
constexpr uint32_t kClearStateWords = 2;
constexpr uint32_t kDispatchDirectWords = 5;

FlushRequest begin_flush(const DispatchBegin& begin) {
  FlushRequest r;
  r.wait_3d_idle = true;
  r.color_targets = begin.rat_targets;
  r.constants = true, r.vertex_buffers = true, r.textures = true;
  return r;
}
FlushRequest end_flush() {
  FlushRequest r;
  r.constants = true, r.vertex_buffers = true, r.textures = true;
  return r;
}

void begin_writes(const AmdEvergreenChip& chip, StateWrites* w) {
  if (!chip.cayman_path()) {
    w->add(st::kSqGprResourceMgmt1, st::kSqGprResourceMgmt1_NumClauseTempGprs.place(kClauseTempGprs));
    w->add(st::kSqGprResourceMgmt2, 0);
    w->add(st::kSqGprResourceMgmt3, 0);
    w->add(st::kSqDynGprCntlPsFlushReq, 1u << 8);
  }
}

}  // namespace

const char* dispatch_error_name(DispatchError error) {
  switch (error) {
    case DispatchError::Ok: return "ok";
    case DispatchError::BadGrid: return "bad grid";
    case DispatchError::LdsTooLarge: return "LDS too large";
    case DispatchError::BadProgram: return "bad program";
    case DispatchError::BadMask: return "bad RAT mask";
    case DispatchError::NoRoom: return "no room";
  }
  return "unknown";
}

uint32_t compute_writes_words(ArrayView<const StateWrite> writes) {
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

bool emit_compute_writes(AmdEvergreenWordWriter& out, ArrayView<const StateWrite> writes) {
  const uint32_t words = compute_writes_words(writes);
  if ((words == 0 && writes.size() != 0) || out.room() < words) [[unlikely]] return false;
  for (uint64_t i = 0; i < writes.size();) {
    const StateSpace space = state_space(writes[i].reg);
    const SpaceRow& row = kSpaceRows[static_cast<uint32_t>(space)];
    const uint32_t length = run_length(writes, i, space);
    out.write(pm4::type3(row.opcode, 1 + length) | kPacketComputeBit);
    out.write((writes[i].reg - row.first) >> 2);
    for (uint32_t k = 0; k < length; ++k) out.write(writes[i + k].value);
    i += length;
  }
  return true;
}

uint32_t compute_ls_stack_entries(Family family) {
  const bool big = family == Family::Juniper || family == Family::Cypress || family == Family::Hemlock ||
                   family == Family::Sumo2 || family == Family::Barts;
  return big ? 512 : 256;
}

uint32_t lds_limit(const AmdEvergreenChip& chip) { return chip.cayman_path() ? kLdsLimitCayman : kLdsLimitEvergreen; }

bool build_compute_start_state(const AmdEvergreenChip& chip, StateWrites* w) {
  const bool cayman = chip.cayman_path();
  w->add(st::kVgtPrimitiveType, st::kVgtPrimitiveType_DiPtPointlist);
  if (!cayman) {
    w->add(st::kSqThreadResourceMgmt1, 0);
    w->add(st::kSqThreadResourceMgmt2, st::kSqThreadResourceMgmt2_NumLsThreads.place(kComputeLsThreads));
    w->add(st::kSqStackResourceMgmt1, 0);
    w->add(st::kSqStackResourceMgmt2, 0);
    w->add(st::kSqStackResourceMgmt3,
           st::kSqStackResourceMgmt3_NumLsStackEntries.place(compute_ls_stack_entries(chip.family())));
    w->add(st::kSqLdsResourceMgmt,
           st::kSqLdsResourceMgmt_NumPsLds.place(0) | st::kSqLdsResourceMgmt_NumLsLds.place(kLdsLimitEvergreen));
  } else {
    // NUM_PS_LDS(0) | NUM_LS_LDS(255): 255 x 32 = 8160 dwords.
    w->add(st::kCmSpiLdsMgmt, st::kCmSpiLdsMgmt_S0286fcNumLsLds.place(kLdsLimitCayman / 32));
  }
  if (!cayman) {
    w->add(st::kSqDynGprResourceLimit1,
           st::kSqDynGprResourceLimit1_PsGprs.place(kDynamicGprLimit) | st::kSqDynGprResourceLimit1_VsGprs.place(kDynamicGprLimit) |
               st::kSqDynGprResourceLimit1_GsGprs.place(kDynamicGprLimit) |
               st::kSqDynGprResourceLimit1_EsGprs.place(kDynamicGprLimit) |
               st::kSqDynGprResourceLimit1_HsGprs.place(kDynamicGprLimit) |
               st::kSqDynGprResourceLimit1_LsGprs.place(kDynamicGprLimit));
  }
  // COMPUTE_MODE(1) (bit 14) | PARTIAL_THD_AT_EOI(1) (bit 17), the companion's S_028A40 setters.
  w->add(st::kVgtGsMode, (1u << 14) | (1u << 17));
  uint32_t stages = 0;
  shader_state::PipelineShape shape;
  shape.compute = true;
  if (!shader_stages_en(shape, &stages)) [[unlikely]] return false;
  w->add(st::kVgtShaderStagesEn, stages);
  w->add(st::kSpiComputeInputCntl, st::kSpiComputeInputCntl_TidInGroupEna.place(1) | st::kSpiComputeInputCntl_TgidEna.place(1) |
                                       st::kSpiComputeInputCntl_DisableIndexPack.place(1));
  w->add(st::kSqLoopConst0 + 4 * kComputeLoopConst, kComputeLoopConstValue);
  return !w->overflowed();
}

uint32_t compute_start_words(const AmdEvergreenChip& chip, bool vm) {
  StateWrites w;
  if (!build_compute_start_state(chip, &w)) [[unlikely]] return 0;
  return (vm ? kClearStateWords : 0) + kEventWords + compute_writes_words(w.view());
}

bool emit_compute_start(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool vm) {
  StateWrites w;
  if (!build_compute_start_state(chip, &w)) [[unlikely]] return false;
  const uint32_t words = (vm ? kClearStateWords : 0) + kEventWords + compute_writes_words(w.view());
  if (out.room() < words) [[unlikely]] return false;
  if (vm) {
    // 11.9 step 1: with VM a CLEAR_STATE comes first (it avoids a hang).
    out.write(pm4::type3(st::kPkt3ClearState, 1) | kPacketComputeBit);
    out.write(0);
  }
  out.write(pm4::type3(st::kPkt3EventWrite, 1) | kPacketComputeBit);
  out.write(pm4::event_type(st::kEventTypeCsPartialFlush, 4));
  return emit_compute_writes(out, w.view());
}

uint32_t dispatch_begin_words(const AmdEvergreenChip& chip, const AmdEvergreenCacheFlusher& flusher, const DispatchBegin& begin) {
  if (begin.rat_targets >= (1u << 12)) [[unlikely]] return 0;
  StateWrites w;
  begin_writes(chip, &w);
  StateWrites mask;
  mask.add(st::kCbTargetMask, begin.rat_target_mask);
  return compute_writes_words(w.view()) + flusher.flush_words(begin_flush(begin)) + compute_writes_words(mask.view());
}

DispatchError emit_dispatch_begin(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, AmdEvergreenCacheFlusher& flusher,
                                  const DispatchBegin& begin) {
  if (begin.rat_targets >= (1u << 12)) [[unlikely]] return DispatchError::BadMask;
  if (out.room() < dispatch_begin_words(chip, flusher, begin)) [[unlikely]] return DispatchError::NoRoom;
  StateWrites w;
  begin_writes(chip, &w);
  StateWrites mask;
  mask.add(st::kCbTargetMask, begin.rat_target_mask);
  if (!emit_compute_writes(out, w.view()) || !flusher.emit_flush(out, begin_flush(begin), true) ||
      !emit_compute_writes(out, mask.view())) [[unlikely]] {
    return DispatchError::NoRoom;   // not reached: the room was checked for all three
  }
  return DispatchError::Ok;
}

uint32_t wavefronts_per_group(const AmdEvergreenChip& chip, uint32_t threads) {
  const uint32_t divisor = 16u * (chip.config().max_pipes == 0 ? 1u : chip.config().max_pipes);
  return static_cast<uint32_t>((uint64_t{threads} + divisor - 1) / divisor);
}

DispatchError build_dispatch_state(const AmdEvergreenChip& chip, const Dispatch& d, StateWrites* out) {
  bool zero = false;
  for (uint32_t i = 0; i < 3; ++i) zero |= (d.block[i] == 0) | (d.grid[i] == 0);
  if (zero) [[unlikely]] return DispatchError::BadGrid;
  uint32_t xy = 0, threads = 0;
  if (__builtin_mul_overflow(d.block[0], d.block[1], &xy) || __builtin_mul_overflow(xy, d.block[2], &threads)) [[unlikely]] {
    return DispatchError::BadGrid;
  }
  if (d.lds_dwords > lds_limit(chip)) [[unlikely]] return DispatchError::LdsTooLarge;
  const uint32_t waves = wavefronts_per_group(chip, threads);
  if (waves > (0xFFFFFFFFu >> 14)) [[unlikely]] return DispatchError::BadGrid;

  StateWrites w;
  if (shader_state::build_shader_program(shader_state::HwStage::LS, d.program, &w) != shader_state::StateError::Ok) [[unlikely]] {
    return DispatchError::BadProgram;
  }
  w.add(st::kVgtNumIndices, threads);
  w.add(st::kVgtComputeStartX, 0);
  w.add(st::kVgtComputeStartY, 0);
  w.add(st::kVgtComputeStartZ, 0);
  w.add(st::kVgtComputeThreadGroupSize, threads);
  w.add(st::kSpiComputeNumThreadX, d.block[0]);
  w.add(st::kSpiComputeNumThreadY, d.block[1]);
  w.add(st::kSpiComputeNumThreadZ, d.block[2]);
  w.add(st::kSqLdsAlloc, d.lds_dwords | (waves << 14));
  if (out->count() + w.count() > StateWrites::kCapacity) [[unlikely]] return DispatchError::NoRoom;
  for (const StateWrite& write : w.view()) out->add(write.reg, write.value);
  return DispatchError::Ok;
}

uint32_t dispatch_words(const AmdEvergreenChip& chip, const AmdEvergreenCacheFlusher& flusher, const Dispatch& dispatch) {
  StateWrites w;
  if (build_dispatch_state(chip, dispatch, &w) != DispatchError::Ok) [[unlikely]] return 0;
  AmdEvergreenCacheFlusher after = flusher;
  after.note_dispatch();
  return compute_writes_words(w.view()) + kDispatchDirectWords + after.flush_words(end_flush());
}

DispatchError emit_dispatch(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, AmdEvergreenCacheFlusher& flusher,
                            const Dispatch& d) {
  StateWrites w;
  const DispatchError error = build_dispatch_state(chip, d, &w);
  if (error != DispatchError::Ok) [[unlikely]] return error;
  if (out.room() < dispatch_words(chip, flusher, d)) [[unlikely]] return DispatchError::NoRoom;
  if (!emit_compute_writes(out, w.view())) [[unlikely]] return DispatchError::NoRoom;
  out.write(pm4::type3(st::kPkt3DispatchDirect, 4) | kPacketComputeBit);
  out.write(d.grid[0]);
  out.write(d.grid[1]);
  out.write(d.grid[2]);
  out.write(1);   // VGT_DISPATCH_INITIATOR: COMPUTE_SHADER_EN
  flusher.note_dispatch();
  if (!flusher.emit_flush(out, end_flush(), true)) [[unlikely]] return DispatchError::NoRoom;   // not reached: room checked
  return DispatchError::Ok;
}

}  // namespace hardware::amd_evergreen::compute
