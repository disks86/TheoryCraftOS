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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xThreadTrace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDraw.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace tok = pipe::en::ThreadTraceTokenExclude;
namespace reginc = pipe::en::ThreadTraceRegInclude;
constexpr uint32_t kPollInterval = 4;
constexpr uint32_t kCopySrcPerfRegister = 4, kCopyDstTcL2 = 2;

uint32_t grbm_select_se(uint32_t se) {
  return pipe::kGrbmGfxIndex_SeIndex.place(se) | pipe::kGrbmGfxIndex_SaIndex.place(0) | pipe::kGrbmGfxIndex_InstanceBroadcastWrites.place(1);
}

static_assert((pipe::kGrbmGfxIndex_SeBroadcastWrites.place(1) | pipe::kGrbmGfxIndex_SaBroadcastWrites.place(1) |
               pipe::kGrbmGfxIndex_InstanceBroadcastWrites.place(1)) == kGrbmBroadcast);

// COPY_DATA from a performance register to memory through L2 with write confirm.
void copy_perf_register(AmdCorePm4Writer& w, const pipe::PipeReg& reg, uint64_t address) {
  const uint32_t control = kCopySrcPerfRegister | kCopyDstTcL2 << 8 | 1u << 20;
  const uint32_t body[] = {control, reg.word(), 0, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)};
  emit_type3(w, cp_packet::kCopyData, body);
}

}  // namespace

bool sqtt_se_active(const GfxTopology& t, uint32_t se) {
  if (se >= t.shader_engines || se >= kMaxShaderEngines || t.arrays_per_se == 0) return false;
  for (uint32_t sa = 0; sa < t.arrays_per_se && sa < kMaxArraysPerSe; ++sa) {
    const uint32_t index = se * t.arrays_per_se + sa;
    if (index < kMaxArrays && (t.active_sa_mask >> index & 1u) != 0 && t.active_wgp[index] != 0) return true;
  }
  return false;
}

bool rbs_harvested(const GfxTopology& t) { return t.active_rbs < t.shader_engines * t.rb_per_se; }

uint32_t sqtt_ctrl(bool run) {
  return pipe::kSqThreadTraceCtrl_Mode.place(run ? 1u : 0u) | pipe::kSqThreadTraceCtrl_Hiwater.place(5) |
         pipe::kSqThreadTraceCtrl_UtilTimer.place(1) | pipe::kSqThreadTraceCtrl_RtFreq.place(2) |
         pipe::kSqThreadTraceCtrl_DrawEventEn.place(1) | pipe::kSqThreadTraceCtrl_RegStallEn.place(1) |
         pipe::kSqThreadTraceCtrl_SpiStallEn.place(1) | pipe::kSqThreadTraceCtrl_SqStallEn.place(1) |
         pipe::kSqThreadTraceCtrl_RegDropOnStall.place(0) | pipe::kSqThreadTraceCtrl_LowaterOffset.place(4) |
         pipe::kSqThreadTraceCtrl_AutoFlushMode.place(1);
}

Optional<SqttSeRegisters> sqtt_se_registers(const GfxTopology& t, uint32_t se, const SqttSeBuffer& b, bool instruction_timing) {
  if (!sqtt_se_active(t, se)) return {};
  if (b.address >= (1ull << 48) || (b.address & (kSqttBufferAlign - 1)) != 0 || b.size == 0 || (b.size & (kSqttBufferAlign - 1)) != 0 ||
      (b.size >> 12) > pipe::kSqThreadTraceBuf0Size_Size.mask() >> pipe::kSqThreadTraceBuf0Size_Size.shift ||
      (b.info_address & 3) != 0 || b.info_address >= (1ull << 48)) [[unlikely]] {
    return {};
  }
  // The first active CU of the SE: WGP_SEL = CU / 2 is the first active WGP; SA 0 unless that array has none.
  uint32_t sa_sel = 0, wgp = 0;
  for (uint32_t sa = 0; sa < t.arrays_per_se && sa < kMaxArraysPerSe; ++sa) {
    const uint32_t index = se * t.arrays_per_se + sa;
    if (index < kMaxArrays && (t.active_sa_mask >> index & 1u) != 0 && t.active_wgp[index] != 0) {
      sa_sel = sa;
      wgp = static_cast<uint32_t>(__builtin_ctz(t.active_wgp[index]));
      break;
    }
  }
  SqttSeRegisters r;
  r.buf0_size = pipe::kSqThreadTraceBuf0Size_BaseHi.place(static_cast<uint32_t>(b.address >> 44)) |
                pipe::kSqThreadTraceBuf0Size_Size.place(static_cast<uint32_t>(b.size >> 12));
  r.buf0_base = static_cast<uint32_t>(b.address >> 12);
  r.mask = pipe::kSqThreadTraceMask_WtypeInclude.place(0x7F) | pipe::kSqThreadTraceMask_SaSel.place(sa_sel) |
           pipe::kSqThreadTraceMask_WgpSel.place(wgp) | pipe::kSqThreadTraceMask_SimdSel.place(0);
  uint32_t exclude = tok::kTokenExcludeVmemexec | tok::kTokenExcludeAluexec;
  if (!instruction_timing) exclude |= tok::kTokenExcludeValuinst | tok::kTokenExcludeImmediate | tok::kTokenExcludeInst;
  r.token_mask = pipe::kSqThreadTraceTokenMask_TokenExclude.place(exclude) |
                 pipe::kSqThreadTraceTokenMask_RegInclude.place(reginc::kRegIncludeSqdec | reginc::kRegIncludeShdec |
                                                                reginc::kRegIncludeGfxudec | reginc::kRegIncludeComp |
                                                                reginc::kRegIncludeContext | reginc::kRegIncludeConfig) |
                 pipe::kSqThreadTraceTokenMask_BopEventsTokenInclude.place(1);
  r.ctrl = sqtt_ctrl(true);
  return r;
}

bool emit_sqtt_start(AmdCorePm4Writer& w, const GfxTopology& t, const SqttConfig& c) {
  for (uint32_t se = 0; se < t.shader_engines && se < kMaxShaderEngines; ++se) {
    if (!sqtt_se_active(t, se)) continue;
    const Optional<SqttSeRegisters> r = sqtt_se_registers(t, se, c.se[se], c.instruction_timing);
    if (!r) [[unlikely]] {
      w.refuse();
      return false;
    }
    set_pipe_reg(w, pipe::kGrbmGfxIndex, grbm_select_se(se));
    set_pipe_reg(w, pipe::kSqThreadTraceBuf0Size, r->buf0_size);
    set_pipe_reg(w, pipe::kSqThreadTraceBuf0Base, r->buf0_base);
    set_pipe_reg(w, pipe::kSqThreadTraceMask, r->mask);
    set_pipe_reg(w, pipe::kSqThreadTraceTokenMask, r->token_mask);
    set_pipe_reg(w, pipe::kSqThreadTraceCtrl, r->ctrl);   // last: this starts the trace
  }
  set_pipe_reg(w, pipe::kGrbmGfxIndex, kGrbmBroadcast);
  return w.ok();
}

bool emit_sqtt_stop(AmdCorePm4Writer& w, Chip chip, const GfxTopology& t, const SqttConfig& c) {
  const bool idle_wait = sqtt_idle_wait_instead_of_finish(chip, rbs_harvested(t));
  for (uint32_t se = 0; se < t.shader_engines && se < kMaxShaderEngines; ++se) {
    if (!sqtt_se_active(t, se)) continue;
    const SqttSeBuffer& b = c.se[se];
    if ((b.info_address & 3) != 0 || b.info_address >= (1ull << 48)) [[unlikely]] {
      w.refuse();
      return false;
    }
  }
  if (idle_wait) {
    // FINISH_DONE is broken by harvesting on these chips: wait for the whole pipeline instead (compute, then the bottom of the pipe).
    BarrierRequest idle;
    idle.bottom_of_pipe = true;
    emit_event_write(w, pipe::en::VgtEventType::kCsPartialFlush);
    if (!emit_barrier(w, idle, &c.idle_counter)) [[unlikely]] return false;
  }
  for (uint32_t se = 0; se < t.shader_engines && se < kMaxShaderEngines; ++se) {
    if (!sqtt_se_active(t, se)) continue;
    const uint64_t info = c.se[se].info_address;
    set_pipe_reg(w, pipe::kGrbmGfxIndex, grbm_select_se(se));
    if (!idle_wait) {
      w.wait_register(pipe::kSqThreadTraceStatus.word(), 0, pipe::kSqThreadTraceStatus_FinishDone.mask(), amd_core::WaitFunction::kNotEqual,
                      kPollInterval);
    }
    set_pipe_reg(w, pipe::kSqThreadTraceCtrl, sqtt_ctrl(false));
    w.wait_register(pipe::kSqThreadTraceStatus.word(), 0, pipe::kSqThreadTraceStatus_Busy.mask(), amd_core::WaitFunction::kEqual,
                    kPollInterval);
    copy_perf_register(w, pipe::kSqThreadTraceWptr, info);
    copy_perf_register(w, pipe::kSqThreadTraceStatus, info + 4);
    copy_perf_register(w, pipe::kSqThreadTraceDroppedCntr, info + 8);
  }
  set_pipe_reg(w, pipe::kGrbmGfxIndex, kGrbmBroadcast);
  return w.ok();
}

uint32_t cp_perfmon_cntl_start() {
  return pipe::kCpPerfmonCntl_PerfmonState.place(pipe::en::CpPerfmonState::kCpPerfmonStateStartCounting) |
         pipe::kCpPerfmonCntl_SpmPerfmonState.place(pipe::en::SpmPerfmonState::kStrmPerfmonStateStartCounting);
}

uint32_t cp_perfmon_cntl_stop(bool sq_counters_in_use) {
  if (sq_counters_in_use) return cp_perfmon_cntl_start();
  return pipe::kCpPerfmonCntl_PerfmonState.place(pipe::en::CpPerfmonState::kCpPerfmonStateStopCounting) |
         pipe::kCpPerfmonCntl_SpmPerfmonState.place(pipe::en::SpmPerfmonState::kStrmPerfmonStateStopCounting);
}

uint32_t cp_perfmon_cntl_teardown() {
  return pipe::kCpPerfmonCntl_PerfmonState.place(pipe::en::CpPerfmonState::kCpPerfmonStateDisableAndReset) |
         pipe::kCpPerfmonCntl_SpmPerfmonState.place(pipe::en::SpmPerfmonState::kStrmPerfmonStateDisableAndReset);
}

}  // namespace hardware::amd_navi2x
