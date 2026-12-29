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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"

namespace hardware::amd_polaris {
namespace {

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

using tables::PerfBlockId;

bool named(const uint32_t (&bits)[tables::kPerfEventWords], uint32_t event) {
  return event < tables::kPerfEventWords * 32 && ((bits[event / 32] >> (event % 32)) & 1u) != 0;
}

// The GRBM_GFX_INDEX value of a counter's selection (SH broadcast: the companion selects SE and instance only).
uint32_t selection_value(const PerfCounterSelect& select) {
  return AmdPolarisAccess::grbm_index_value(select.se, AmdPolarisAccess::kAll, select.instance);
}

bool set_uconfig(AmdPolarisCommandWriter& writer, uint32_t index, uint32_t value) { return pm4_set_register(writer, index, value); }

// COPY_DATA of a performance-counter (or other) register into memory: source select 4, 64-bit or 32-bit, write confirm.
bool copy_counter(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t destination, bool count64, uint64_t address) {
  const uint32_t control = kCopyDataSrcPerf | destination << 8 | (count64 ? kCopyDataCount64 : 0) | kCopyDataWrConfirm;
  const uint32_t body[] = {control, register_index, 0, lo32(address), hi32(address)};
  return pm4_packet(writer, pm4::kOpCopyData, ArrayView<const uint32_t>(body, 5));
}

// The privileged SPI_CONFIG_CNTL write of 2.4 step 3: COPY_DATA from an immediate to destination select 4, the register's dword index
// in the destination word.
bool write_privileged(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t value) {
  const uint32_t body[] = {kCopyDataSrcImmediate | kCopyDataDstPerf << 8, value, 0, register_index, 0};
  return pm4_packet(writer, pm4::kOpCopyData, ArrayView<const uint32_t>(body, 5));
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- 1

const char* debug_status_name(DebugStatus status) {
  switch (status) {
    case DebugStatus::Ok: return "ok";
    case DebugStatus::BadLocation: return "no such wave slot";
    case DebugStatus::BadRange: return "outside the SGPR window";
  }
  return "?";
}

bool wave_location_valid(const ChipInfo& info, const GfxConfig& config, const WaveLocation& where) {
  const uint32_t waves = info.waves_per_simd < 16 ? info.waves_per_simd : 16;   // WAVE_ID is 4 bits
  const uint32_t simds = config.simds_per_cu < 4 ? config.simds_per_cu : 4;    // SIMD_ID is 2 bits
  return where.se < config.shader_engines && where.se < kMaxShaderEngines && where.sh < config.sh_per_se && where.sh < kMaxShPerSe &&
         where.cu < config.cu_per_sh && where.cu < 16 && where.simd < simds && where.wave < waves;
}

DebugStatus read_wave(AmdPolarisAccess& access, const GfxConfig& config, const WaveLocation& where, WaveDump* out) {
  if (out == nullptr || !wave_location_valid(access.info(), config, where)) [[unlikely]] return DebugStatus::BadLocation;
  WaveDump dump;
  access.sq_read_many(where.se, where.sh, where.cu, where.simd, where.wave, ArrayView<const uint32_t>(kWaveDumpIndex, kWaveDumpWords),
                      ArrayView<uint32_t>(dump.words, kWaveDumpWords));
  *out = dump;
  return DebugStatus::Ok;
}

DebugStatus read_wave_sgprs(AmdPolarisAccess& access, const GfxConfig& config, const WaveLocation& where, uint32_t first,
                            ArrayView<uint32_t> out) {
  if (!wave_location_valid(access.info(), config, where)) [[unlikely]] return DebugStatus::BadLocation;
  if (out.empty() || first >= sq_ind::kSgprWindow || out.size() > sq_ind::kSgprWindow - first) [[unlikely]] return DebugStatus::BadRange;
  access.sq_read_block(where.se, where.sh, where.cu, where.simd, where.wave, sq_ind::kSgprBase + first, out);
  return DebugStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- 2.1, 2.2

const tables::PerfBlock& perf_block(PerfBlockId id) {
  const uint32_t index = static_cast<uint32_t>(id);
  return tables::kPerfBlocks[index < static_cast<uint32_t>(PerfBlockId::Count) ? index : 0];
}

bool perf_event_valid(const ChipInfo& info, PerfBlockId id, uint32_t event) {
  if (static_cast<uint32_t>(id) >= static_cast<uint32_t>(PerfBlockId::Count)) [[unlikely]] return false;
  const tables::PerfBlock& block = perf_block(id);
  if (!block.has_named) return event < block.events;
  return named(info.chip == Chip::Stoney ? block.named81 : block.named80, event);
}

const char* perf_status_name(PerfStatus status) {
  switch (status) {
    case PerfStatus::Ok: return "ok";
    case PerfStatus::BadBlock: return "no such block";
    case PerfStatus::BadCounter: return "no such counter";
    case PerfStatus::BadEvent: return "event not offered by the block";
    case PerfStatus::BadShaderEngine: return "no such shader engine";
    case PerfStatus::BadInstance: return "no such instance";
    case PerfStatus::DuplicateCounter: return "counter selected twice";
    case PerfStatus::TooMany: return "too many counters";
    case PerfStatus::Empty: return "no counters";
    case PerfStatus::BadAddress: return "misaligned address";
    case PerfStatus::BadStageMask: return "bad SQ stage mask";
    case PerfStatus::NoRoom: return "commands do not fit";
    case PerfStatus::NotRunning: return "ring not running";
    case PerfStatus::SubmitFailed: return "submission failed";
    case PerfStatus::Timeout: return "timed out";
    case PerfStatus::OutOfMemory: return "out of memory";
    case PerfStatus::Busy: return "a session is active";
  }
  return "?";
}

uint32_t perf_instances(const GfxConfig& config, PerfBlockId id) {
  switch (id) {
    case PerfBlockId::Cb:
    case PerfBlockId::Db: return config.backends_per_se;
    case PerfBlockId::Ta:
    case PerfBlockId::Td:
    case PerfBlockId::Tcp: return config.cu_per_sh;
    case PerfBlockId::Tcc: return config.texture_channel_caches;
    case PerfBlockId::Tca: return kTcaInstances;
    default: return 0;
  }
}

PerfStatus perf_check(const ChipInfo& info, const GfxConfig& config, const PerfCounterSelect& select) {
  if (static_cast<uint32_t>(select.block) >= static_cast<uint32_t>(PerfBlockId::Count)) [[unlikely]] return PerfStatus::BadBlock;
  const tables::PerfBlock& block = perf_block(select.block);
  if (select.counter >= block.counters) [[unlikely]] return PerfStatus::BadCounter;
  // GRBM_SE: counter n counts shader engine n.
  if (select.block == PerfBlockId::GrbmSe && select.counter >= config.shader_engines) [[unlikely]] return PerfStatus::BadCounter;
  if (!perf_event_valid(info, select.block, select.event)) [[unlikely]] return PerfStatus::BadEvent;
  if (select.se != AmdPolarisAccess::kAll && (!block.per_se || select.se >= config.shader_engines)) [[unlikely]] {
    return PerfStatus::BadShaderEngine;
  }
  if (select.instance != AmdPolarisAccess::kAll && (!block.instances || select.instance >= perf_instances(config, select.block))) [[unlikely]] {
    return PerfStatus::BadInstance;
  }
  return PerfStatus::Ok;
}

PerfStatus perf_check_session(const ChipInfo& info, const GfxConfig& config, const PerfSession& session) {
  if (session.counters.empty()) [[unlikely]] return PerfStatus::Empty;
  if (session.counters.size() > kMaxPerfCounters) [[unlikely]] return PerfStatus::TooMany;
  if ((session.marker_address & 3) != 0 || (session.results_address & 7) != 0) [[unlikely]] return PerfStatus::BadAddress;
  if ((session.sq_stages & ~kSqPerfcounterCtrlStages) != 0) [[unlikely]] return PerfStatus::BadStageMask;
  for (uint64_t i = 0; i < session.counters.size(); ++i) {
    const PerfCounterSelect& a = session.counters[i];
    const PerfStatus status = perf_check(info, config, a);
    if (status != PerfStatus::Ok) [[unlikely]] return status;
    for (uint64_t j = 0; j < i; ++j) {
      const PerfCounterSelect& b = session.counters[j];
      if (a.block == b.block && a.counter == b.counter && a.se == b.se && a.instance == b.instance) [[unlikely]] {
        return PerfStatus::DuplicateCounter;
      }
    }
  }
  return PerfStatus::Ok;
}

bool pm4_perf_begin(AmdPolarisCommandWriter& writer, const PerfSession& session) {
  const uint64_t start = writer.size();
  bool sq = false;
  for (const PerfCounterSelect& select : session.counters) sq |= select.block == PerfBlockId::Sq;
  // Step 1.
  bool ok = set_uconfig(writer, kCpPerfmonCntl, kPerfmonStateDisableReset);
  // Step 2: CTRL and MASK as one two-register write.
  if (sq) {
    const uint32_t values[] = {session.sq_stages, 0xFFFFFFFF};
    ok = ok && pm4_set_registers(writer, reg::kSqPerfcounterCtrl, ArrayView<const uint32_t>(values, 2));
  }
  // Step 3.
  ok = ok && set_uconfig(writer, reg::kRlcPerfmonClkCntl, reg::kRlcPerfmonClkCntl_PerfmonClockState.place(1));
  // Step 4: per counter, its selection when it changes, then the select register and the counter's SELECT1.
  uint32_t current = 0;
  bool selected = false;
  for (const PerfCounterSelect& select : session.counters) {
    const uint32_t grbm = selection_value(select);
    if (!selected || grbm != current) {
      ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, grbm);
      current = grbm;
      selected = true;
    }
    const tables::PerfBlock& block = perf_block(select.block);
    const uint32_t value = select.block == PerfBlockId::Sq ? (uint32_t{select.event} & 0x1FF) | kSqPerfSelMasks : select.event;
    ok = ok && set_uconfig(writer, block.select[select.counter] / 4, value);
    if (select.counter < block.select1_count) ok = ok && set_uconfig(writer, block.select1[select.counter] / 4, 0);
  }
  // Step 5.
  ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, kGrbmBroadcast);
  // Step 6.
  const uint32_t not_ready = 1;
  ok = ok && pm4_write_memory(writer, Pm4Engine::Me, session.marker_address, ArrayView<const uint32_t>(&not_ready, 1));
  ok = ok && pm4_event_write(writer, kEventPerfcounterStart, 0);
  ok = ok && set_uconfig(writer, kCpPerfmonCntl, kPerfmonStateStart);
  if (!ok) [[unlikely]] writer.abandon(start);
  return ok;
}

bool pm4_perf_end(AmdPolarisCommandWriter& writer, const PerfSession& session) {
  const uint64_t start = writer.size();
  // Step 7: the end-of-pipe event writes 0 to the marker (after the GFX8 dummy event, which writes "not ready" again), the wait,
  // sample, stop.
  bool ok = pm4_end_of_pipe(writer, kEventBottomOfPipeTs, 0, session.marker_address, 1, 1);
  ok = ok && pm4_end_of_pipe(writer, kEventBottomOfPipeTs, 0, session.marker_address, 1, 0);
  Pm4WaitRegMem wait;
  wait.compare = Pm4Compare::Equal;
  wait.memory = true;
  wait.engine = Pm4Engine::Me;
  wait.address = session.marker_address;
  wait.reference = 0;
  wait.mask = 0xFFFFFFFF;
  wait.interval = 4;
  ok = ok && pm4_wait_reg_mem(writer, wait);
  ok = ok && pm4_event_write(writer, kEventPerfcounterSample, 0);
  ok = ok && pm4_event_write(writer, kEventPerfcounterStop, 0);
  ok = ok && set_uconfig(writer, kCpPerfmonCntl, kPerfmonStateStop | kPerfmonSampleEnable);
  // Step 8.
  uint32_t current = 0;
  bool selected = false;
  for (uint64_t i = 0; i < session.counters.size(); ++i) {
    const PerfCounterSelect& select = session.counters[i];
    const uint32_t grbm = selection_value(select);
    if (!selected || grbm != current) {
      ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, grbm);
      current = grbm;
      selected = true;
    }
    const tables::PerfBlock& block = perf_block(select.block);
    ok = ok && copy_counter(writer, block.counter_lo[select.counter] / 4, kCopyDataDstMemory, true, session.results_address + i * 8);
  }
  ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, kGrbmBroadcast);
  ok = ok && set_uconfig(writer, reg::kRlcPerfmonClkCntl, 0);
  if (!ok) [[unlikely]] writer.abandon(start);
  return ok;
}

PerfStatus AmdPolarisPerfMonitor::begin(ArrayView<const PerfCounterSelect> counters, uint32_t sq_stages) {
  if (active_) [[unlikely]] return PerfStatus::Busy;
  if (!ring_.running() || ring_.kind() != Pm4Ring::Graphics) [[unlikely]] return PerfStatus::NotRunning;
  PerfSession session;
  session.counters = counters;
  session.sq_stages = sq_stages;
  PerfStatus status = perf_check_session(info_, config_, session);   // addresses are 0: aligned
  if (status != PerfStatus::Ok) [[unlikely]] return status;
  if (!memory_.valid()) {
    // The marker at 0, the results from 8.
    if (memory_.allocate(allocator_, gart_, 8 + kMaxPerfCounters * 8) != VmResult::Done) [[unlikely]] return PerfStatus::OutOfMemory;
  }
  for (uint64_t i = 0; i < counters.size(); ++i) counters_[i] = counters[i];
  count_ = static_cast<uint32_t>(counters.size());
  stages_ = sq_stages;
  for (uint64_t offset = 0; offset < 8 + kMaxPerfCounters * 8; offset += 4) store_shared_dword(memory_.view(), offset, 0);
  session.marker_address = memory_.gpu_address(0);
  session.results_address = memory_.gpu_address(8);
  const CpStatus sent = ring_.submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return pm4_perf_begin(writer, session); });
  if (sent != CpStatus::Done) [[unlikely]] return sent == CpStatus::NotRunning ? PerfStatus::NotRunning : PerfStatus::SubmitFailed;
  active_ = true;
  return PerfStatus::Ok;
}

PerfStatus AmdPolarisPerfMonitor::end(ArrayView<uint64_t> out, uint64_t timeout_us) {
  if (!active_) [[unlikely]] return PerfStatus::Empty;
  if (out.size() < count_) [[unlikely]] return PerfStatus::TooMany;
  PerfSession session;
  session.counters = ArrayView<const PerfCounterSelect>(counters_, count_);
  session.sq_stages = stages_;
  session.marker_address = memory_.gpu_address(0);
  session.results_address = memory_.gpu_address(8);
  uint32_t sequence = 0;
  const CpStatus sent = ring_.submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return pm4_perf_end(writer, session); }, true, &sequence);
  active_ = false;
  if (sent != CpStatus::Done) [[unlikely]] return sent == CpStatus::NotRunning ? PerfStatus::NotRunning : PerfStatus::SubmitFailed;
  if (!ring_.wait_fence(sequence, timeout_us)) [[unlikely]] return PerfStatus::Timeout;
  if (load_shared_dword(memory_.view(), 0) != 0) [[unlikely]] return PerfStatus::Timeout;   // the end-of-pipe marker never came
  for (uint32_t i = 0; i < count_; ++i) {
    const uint64_t offset = 8 + uint64_t{i} * 8;
    out[i] = uint64_t{load_shared_dword(memory_.view(), offset + 4)} << 32 | load_shared_dword(memory_.view(), offset);
  }
  return PerfStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- 2.4

bool thread_trace_layout(uint32_t shader_engines, uint64_t se_bytes, ThreadTraceLayout* out) {
  if (out == nullptr || shader_engines == 0 || shader_engines > kMaxShaderEngines) [[unlikely]] return false;
  if (se_bytes == 0 || (se_bytes & (kThreadTraceAlign - 1)) != 0 || se_bytes > kThreadTraceMaxBytes) [[unlikely]] return false;
  ThreadTraceLayout layout;
  layout.shader_engines = shader_engines;
  layout.se_bytes = se_bytes;
  layout.info_bytes = kThreadTraceAlign;   // 4 x 12 bytes fit one page
  layout.total = layout.info_bytes + uint64_t{shader_engines} * se_bytes;
  *out = layout;
  return true;
}

uint32_t thread_trace_cu_select(uint32_t cu_mask) { return cu_mask == 0 ? 0 : static_cast<uint32_t>(__builtin_ctz(cu_mask)) + 1; }

uint32_t thread_trace_mask_value(uint32_t cu_mask) {
  return (thread_trace_cu_select(cu_mask) & 0x1F) | (1u << 7) | (0xFu << 8) | (1u << 14) | (1u << 15) | (0xFFFFu << 16);
}

uint32_t thread_trace_mode_value() {
  uint32_t mode = 0;
  for (uint32_t stage = 0; stage < 7; ++stage) mode |= 1u << (stage * 3);   // MASK_PS .. MASK_CS = 1
  return mode | (1u << 21) | (1u << 25);   // MODE = 1 (on), AUTOFLUSH_EN
}

namespace {

bool trace_setup_valid(const ThreadTraceSetup& setup) {
  const ThreadTraceLayout& layout = setup.layout;
  if (setup.ring != Pm4Ring::Graphics && setup.ring != Pm4Ring::Compute) [[unlikely]] return false;
  if (layout.shader_engines == 0 || layout.shader_engines > kMaxShaderEngines || layout.se_bytes == 0) [[unlikely]] return false;
  if ((setup.address & (kThreadTraceAlign - 1)) != 0 || setup.address >= (uint64_t{1} << 48) ||
      layout.total > (uint64_t{1} << 48) - setup.address) [[unlikely]] {
    return false;
  }
  return true;
}

uint32_t idle_barrier(Pm4Ring ring) {
  const uint32_t caches = barrier::kInvIcache | barrier::kInvKcache | barrier::kInvL1 | barrier::kInvL2;
  return ring == Pm4Ring::Graphics ? caches | barrier::kWaitPs | barrier::kWaitCs | barrier::kPfpSyncMe : caches | barrier::kWaitCs;
}

}  // namespace

bool pm4_thread_trace_start(AmdPolarisCommandWriter& writer, const ThreadTraceSetup& setup, BarrierState& state) {
  if (!trace_setup_valid(setup)) [[unlikely]] return false;
  const uint64_t start = writer.size();
  const bool graphics = setup.ring == Pm4Ring::Graphics;
  // Steps 1 to 3.
  bool ok = pm4_barrier(writer, setup.ring, idle_barrier(setup.ring), state);
  ok = ok && set_uconfig(writer, reg::kRlcPerfmonClkCntl, reg::kRlcPerfmonClkCntl_PerfmonClockState.place(1));
  ok = ok && write_privileged(writer, kSpiConfigCntl, kSpiConfigSqgEvents);
  // Step 4.
  for (uint32_t se = 0; se < setup.layout.shader_engines; ++se) {
    const uint32_t cu_mask = setup.se_cu_mask[se];
    if (cu_mask == 0) continue;
    const uint64_t address = setup.address + setup.layout.buffer_offset(se);
    ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, AmdPolarisAccess::grbm_index_value(se, 0, AmdPolarisAccess::kAll));
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceBase2, static_cast<uint32_t>(address >> 44) & 0xF);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceBase, static_cast<uint32_t>(address >> 12));
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceSize, static_cast<uint32_t>(setup.layout.se_bytes >> 12) & 0x3FFFFF);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceCtrl, 1u << 31);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceMask, thread_trace_mask_value(cu_mask));
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceTokenMask, kThreadTraceTokenMask);
    ok = ok && set_uconfig(writer, reg::kSqThreadTracePerfMask, kThreadTracePerfMask);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceTokenMask2, kThreadTraceTokenMask2);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceHiwater, kThreadTraceHiwater);
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceMode, thread_trace_mode_value());
  }
  // Steps 5 and 6.
  ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, kGrbmBroadcast);
  if (graphics) {
    ok = ok && pm4_event_write(writer, kEventThreadTraceStart, 0);
  } else {
    ok = ok && pm4_set_register(writer, reg::kComputeThreadTraceEnable, 1);
  }
  if (!ok) [[unlikely]] writer.abandon(start);
  return ok;
}

bool pm4_thread_trace_stop(AmdPolarisCommandWriter& writer, const ThreadTraceSetup& setup, BarrierState& state) {
  if (!trace_setup_valid(setup)) [[unlikely]] return false;
  const uint64_t start = writer.size();
  const bool graphics = setup.ring == Pm4Ring::Graphics;
  // Step 1: CONTEXT_CONTROL with only the update-load and update-shadow enables, or a NOP; the CP DMA wait (a CP_SYNC DMA_DATA of no
  // bytes, the synchronisation point of 11.5); the idle barrier.
  bool ok = true;
  if (graphics) {
    const uint32_t body[] = {1u << 31, 1u << 31};
    ok = pm4_packet(writer, pm4::kOpContextControl, ArrayView<const uint32_t>(body, 2));
  } else {
    const uint32_t body[] = {0};
    ok = pm4_packet(writer, pm4::kOpNop, ArrayView<const uint32_t>(body, 1));
  }
  {
    const uint64_t target = setup.address;   // the information records: a valid address; nothing is written (0 bytes)
    const uint32_t body[] = {pm4::kBitDmaDataCpSync | (2u << pm4::kShiftDmaDataSrcSel), 0, 0, lo32(target), hi32(target), 0};
    ok = ok && pm4_packet(writer, pm4::kOpDmaData, ArrayView<const uint32_t>(body, 6));
  }
  ok = ok && pm4_barrier(writer, setup.ring, idle_barrier(setup.ring), state);
  // Step 2.
  if (graphics) {
    ok = ok && pm4_event_write(writer, kEventThreadTraceStop, 0);
  } else {
    ok = ok && pm4_set_register(writer, reg::kComputeThreadTraceEnable, 0);
  }
  ok = ok && pm4_event_write(writer, kEventThreadTraceFinish, 0);
  // Step 3.
  for (uint32_t se = 0; se < setup.layout.shader_engines; ++se) {
    if (setup.se_cu_mask[se] == 0) continue;
    const uint64_t info = setup.address + setup.layout.info_offset(se);
    ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, AmdPolarisAccess::grbm_index_value(se, 0, AmdPolarisAccess::kAll));
    ok = ok && set_uconfig(writer, reg::kSqThreadTraceMode, 0);
    Pm4WaitRegMem wait;
    wait.compare = Pm4Compare::Equal;
    wait.memory = false;
    wait.engine = Pm4Engine::Me;
    wait.address = reg::kSqThreadTraceStatus;
    wait.reference = 0;
    wait.mask = 1u << 30;   // BUSY
    wait.interval = 4;
    ok = ok && pm4_wait_reg_mem(writer, wait);
    ok = ok && copy_counter(writer, reg::kSqThreadTraceWptr, kCopyDataDstTcL2, false, info);
    ok = ok && copy_counter(writer, reg::kSqThreadTraceStatus, kCopyDataDstTcL2, false, info + 4);
    ok = ok && copy_counter(writer, reg::kSqThreadTraceCntr, kCopyDataDstTcL2, false, info + 8);
  }
  // Step 4.
  ok = ok && set_uconfig(writer, reg::kGrbmGfxIndex, kGrbmBroadcast);
  ok = ok && write_privileged(writer, kSpiConfigCntl, 0);
  ok = ok && set_uconfig(writer, reg::kRlcPerfmonClkCntl, 0);
  if (!ok) [[unlikely]] writer.abandon(start);
  return ok;
}

PerfStatus AmdPolarisThreadTrace::start(uint32_t shader_engines, ArrayView<const uint32_t> se_cu_masks, uint64_t se_bytes) {
  if (active_) [[unlikely]] return PerfStatus::Busy;
  if (!ring_.running()) [[unlikely]] return PerfStatus::NotRunning;
  ThreadTraceSetup setup;
  if (!thread_trace_layout(shader_engines, se_bytes, &setup.layout) || se_cu_masks.size() < shader_engines) [[unlikely]] {
    return PerfStatus::BadShaderEngine;
  }
  bool any = false;
  for (uint32_t se = 0; se < shader_engines; ++se) {
    setup.se_cu_mask[se] = se_cu_masks[se];
    any |= se_cu_masks[se] != 0;
  }
  if (!any) [[unlikely]] return PerfStatus::Empty;
  setup.ring = ring_.kind();
  if (setup.ring == Pm4Ring::Kiq) [[unlikely]] return PerfStatus::NotRunning;
  memory_.release();
  // The barrier's scratch dwords after the information records (the page has room: 4 x 12 bytes are used).
  if (memory_.allocate(allocator_, gart_, setup.layout.total) != VmResult::Done) [[unlikely]] return PerfStatus::OutOfMemory;
  setup.address = memory_.gpu_address(0);
  barrier_ = BarrierState{};
  barrier_.counter_address = memory_.gpu_address(2048);
  barrier_.eop_bug_address = memory_.gpu_address(2056);
  setup_ = setup;
  const CpStatus sent = ring_.submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return pm4_thread_trace_start(writer, setup_, barrier_); });
  if (sent != CpStatus::Done) [[unlikely]] {
    memory_.release();
    return sent == CpStatus::NotRunning ? PerfStatus::NotRunning : PerfStatus::SubmitFailed;
  }
  active_ = true;
  return PerfStatus::Ok;
}

PerfStatus AmdPolarisThreadTrace::stop(uint64_t timeout_us) {
  if (!active_) [[unlikely]] return PerfStatus::Empty;
  uint32_t sequence = 0;
  const CpStatus sent =
      ring_.submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return pm4_thread_trace_stop(writer, setup_, barrier_); }, true, &sequence);
  active_ = false;
  if (sent != CpStatus::Done) [[unlikely]] return sent == CpStatus::NotRunning ? PerfStatus::NotRunning : PerfStatus::SubmitFailed;
  if (!ring_.wait_fence(sequence, timeout_us)) [[unlikely]] return PerfStatus::Timeout;
  return PerfStatus::Ok;
}

ThreadTraceInfo AmdPolarisThreadTrace::info(uint32_t se) const {
  ThreadTraceInfo info;
  if (!memory_.valid() || se >= setup_.layout.shader_engines) [[unlikely]] return info;
  const uint64_t offset = setup_.layout.info_offset(se);
  info.write_pointer = load_shared_dword(memory_.view(), offset);
  info.status = load_shared_dword(memory_.view(), offset + 4);
  info.counter = load_shared_dword(memory_.view(), offset + 8);
  return info;
}

ByteView AmdPolarisThreadTrace::data(uint32_t se) const {
  if (!memory_.valid() || se >= setup_.layout.shader_engines) [[unlikely]] return ByteView();
  return memory_.view().subview(setup_.layout.buffer_offset(se), setup_.layout.se_bytes);
}

}  // namespace hardware::amd_polaris
