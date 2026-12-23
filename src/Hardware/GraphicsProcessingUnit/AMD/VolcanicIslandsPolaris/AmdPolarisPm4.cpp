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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace hardware::amd_polaris {
namespace {

struct RangeInfo {
  uint32_t first, end, opcode;   // dword indices [first, end)
};
constexpr RangeInfo kRanges[] = {
    {0x2000, 0x2C00, pm4::kOpSetConfigReg},      // bytes 0x8000 .. 0xAFFF
    {0xA000, 0xA800, pm4::kOpSetContextReg},     // bytes 0x28000 .. 0x29FFF
    {0x2C00, 0x3000, pm4::kOpSetShReg},          // bytes 0xB000 .. 0xBFFF
    {0xC000, 0x10000, pm4::kOpSetUconfigReg},    // bytes 0x30000 .. 0x3FFFF
};

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

// The event word of the fences: CACHE_FLUSH_AND_INV_TS_EVENT, index 5, TCL1 | TC | TC_WB actions.
uint32_t fence_event(bool trailing) {
  return kEventCacheFlushAndInvTs | (5u << 8) | pm4::kBitEopTcl1ActionEn | pm4::kBitEopTcActionEn | pm4::kBitEopTcWbActionEn |
         (trailing ? pm4::kBitEopExec : 0);
}

uint32_t write_data_control(Pm4Ring ring) {
  switch (ring) {
    case Pm4Ring::Graphics: return (uint32_t{static_cast<uint8_t>(Pm4Engine::Pfp)} << pm4::kShiftWriteDataEngineSel) | pm4::kBitWrConfirm;
    case Pm4Ring::Kiq: return pm4::kBitWrOneAddr;
    case Pm4Ring::Compute: return pm4::kBitWrConfirm;
  }
  return pm4::kBitWrConfirm;
}

// Emits a header and a body that the caller has already sized: room for all of it is checked first.
template <uint32_t N>
bool emit(AmdPolarisCommandWriter& writer, uint32_t opcode, const uint32_t (&body)[N], bool compute = false) {
  return pm4_packet(writer, opcode, ArrayView<const uint32_t>(body, N), compute);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- 10.2

bool pm4_packet(AmdPolarisCommandWriter& writer, uint32_t opcode, ArrayView<const uint32_t> body, bool compute) {
  if (body.empty() || body.size() > kPm4MaxBody) [[unlikely]] return false;
  if (!writer.room(body.size() + 1)) [[unlikely]] return false;
  writer.put(pm4_type3(opcode, static_cast<uint32_t>(body.size()), compute));
  for (const uint32_t word : body) writer.put(word);
  return true;
}

bool pm4_pad(AmdPolarisCommandWriter& writer, uint64_t position, uint32_t alignment) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  const uint64_t count = (alignment - ((position + writer.size()) & (alignment - 1))) & (alignment - 1);
  if (!writer.room(count)) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i) writer.put(kPm4NopPad);
  return true;
}

bool pm4_register_range(uint32_t register_index, Pm4RegisterRange* out) {
  for (uint32_t i = 0; i < 4; ++i) {
    if (register_index - kRanges[i].first < kRanges[i].end - kRanges[i].first) {
      *out = static_cast<Pm4RegisterRange>(i);
      return true;
    }
  }
  return false;
}

bool pm4_set_registers(AmdPolarisCommandWriter& writer, uint32_t register_index, ArrayView<const uint32_t> values, bool compute) {
  Pm4RegisterRange range;
  if (values.empty() || values.size() >= kPm4MaxBody || !pm4_register_range(register_index, &range)) [[unlikely]] return false;
  const RangeInfo& info = kRanges[static_cast<uint32_t>(range)];
  if (values.size() > info.end - register_index) [[unlikely]] return false;
  if (!writer.room(values.size() + 2)) [[unlikely]] return false;
  writer.put(pm4_type3(info.opcode, static_cast<uint32_t>(values.size() + 1), compute));
  writer.put(register_index - info.first);
  for (const uint32_t value : values) writer.put(value);
  return true;
}

bool pm4_set_register(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t value, bool compute) {
  return pm4_set_registers(writer, register_index, ArrayView<const uint32_t>(&value, 1), compute);
}

// ------------------------------------------------------------------------------------------------------------------- 10.4

bool pm4_write_register(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t register_index, uint32_t value) {
  const uint32_t body[] = {write_data_control(ring) | (kWriteDataDstRegister << pm4::kShiftWriteDataDstSel), register_index, 0, value};
  return emit(writer, pm4::kOpWriteData, body);
}

bool pm4_write_memory(AmdPolarisCommandWriter& writer, Pm4Engine engine, uint64_t address, ArrayView<const uint32_t> values) {
  if ((address & 3) != 0 || values.empty() || values.size() > kPm4MaxBody - 3) [[unlikely]] return false;
  if (!writer.room(values.size() + 4)) [[unlikely]] return false;
  writer.put(pm4_type3(pm4::kOpWriteData, static_cast<uint32_t>(values.size() + 3)));
  writer.put((kWriteDataDstMemory << pm4::kShiftWriteDataDstSel) | pm4::kBitWrConfirm |
             (uint32_t{static_cast<uint8_t>(engine)} << pm4::kShiftWriteDataEngineSel));
  writer.put(lo32(address));
  writer.put(hi32(address));
  for (const uint32_t value : values) writer.put(value);
  return true;
}

bool pm4_copy_register_to_memory(AmdPolarisCommandWriter& writer, uint32_t register_index, uint64_t address) {
  if ((address & 3) != 0) [[unlikely]] return false;
  const uint32_t body[] = {0u | (5u << 8) | (1u << 20), register_index, 0, lo32(address), hi32(address)};
  return emit(writer, pm4::kOpCopyData, body);
}

bool pm4_wait_reg_mem(AmdPolarisCommandWriter& writer, const Pm4WaitRegMem& wait) {
  if (wait.memory && (wait.address & 3) != 0) [[unlikely]] return false;
  if (wait.engine == Pm4Engine::Ce) [[unlikely]] return false;
  const uint32_t control = (static_cast<uint32_t>(wait.compare) << pm4::kShiftWaitRegMemFunction) |
                           (uint32_t{wait.memory} << pm4::kShiftWaitRegMemMemSpace) |
                           (uint32_t{wait.write_wait_write} << pm4::kShiftWaitRegMemOperation) |
                           (uint32_t{static_cast<uint8_t>(wait.engine)} << pm4::kShiftWaitRegMemEngine);
  const uint32_t word2 = wait.memory ? lo32(wait.address) : static_cast<uint32_t>(wait.address);
  const uint32_t word3 = wait.memory ? hi32(wait.address) : wait.register2;
  const uint32_t body[] = {control, word2, word3, wait.reference, wait.mask, wait.interval};
  return emit(writer, pm4::kOpWaitRegMem, body);
}

bool pm4_fence_graphics(AmdPolarisCommandWriter& writer, uint64_t address, uint64_t sequence, bool bits64, bool interrupt, bool trailing) {
  if ((address & 3) != 0 || (bits64 && (address & 7) != 0)) [[unlikely]] return false;
  if (!writer.room(12)) [[unlikely]] return false;
  const uint32_t data_sel = bits64 ? 2u : 1u;
  const uint32_t high = (hi32(address) & 0xFFFF) | (data_sel << pm4::kShiftDataSel);
  const uint64_t dummy = sequence - 1;
  const uint32_t first[] = {fence_event(trailing), lo32(address), high | (0u << pm4::kShiftIntSel), lo32(dummy), hi32(dummy)};
  const uint32_t second[] = {fence_event(trailing), lo32(address), high | ((interrupt ? 2u : 0u) << pm4::kShiftIntSel), lo32(sequence),
                             hi32(sequence)};
  return emit(writer, pm4::kOpEventWriteEop, first) && emit(writer, pm4::kOpEventWriteEop, second);
}

bool pm4_fence_compute(AmdPolarisCommandWriter& writer, uint64_t address, uint64_t sequence, bool bits64, bool interrupt) {
  if ((address & 3) != 0 || (bits64 && (address & 7) != 0)) [[unlikely]] return false;
  const uint32_t select = ((bits64 ? 2u : 1u) << pm4::kShiftDataSel) | ((interrupt ? 2u : 0u) << pm4::kShiftIntSel);
  const uint32_t body[] = {fence_event(false), select, lo32(address), hi32(address), lo32(sequence), hi32(sequence)};
  return emit(writer, pm4::kOpReleaseMem, body);
}

bool pm4_fence_kiq(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t sequence, bool interrupt) {
  if ((address & 3) != 0) [[unlikely]] return false;
  if (!writer.room(interrupt ? 10 : 5)) [[unlikely]] return false;
  const uint32_t memory[] = {(kWriteDataDstMemory << pm4::kShiftWriteDataDstSel) | pm4::kBitWrConfirm, lo32(address), hi32(address), sequence};
  if (!emit(writer, pm4::kOpWriteData, memory)) [[unlikely]] return false;
  if (!interrupt) return true;
  const uint32_t raise[] = {(kWriteDataDstRegister << pm4::kShiftWriteDataDstSel) | pm4::kBitWrConfirm, reg::kCpcIntStatus, 0, 1u << 29};
  return emit(writer, pm4::kOpWriteData, raise);
}

bool pm4_pipeline_sync(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint64_t fence_address, uint32_t sequence) {
  Pm4WaitRegMem wait;
  wait.compare = Pm4Compare::Equal;
  wait.memory = true;
  wait.engine = ring == Pm4Ring::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  wait.address = fence_address;
  wait.reference = sequence;
  wait.mask = 0xFFFFFFFF;
  wait.interval = 4;
  return pm4_wait_reg_mem(writer, wait);
}

uint32_t pm4_hdp_flush_bit(Pm4Ring ring, uint32_t me, uint32_t pipe) {
  if (ring == Pm4Ring::Graphics) return reg::kGpuHdpFlushReq_Cp0.mask();
  return me == 2 ? (reg::kGpuHdpFlushReq_Cp6.mask() << (pipe & 3)) : (reg::kGpuHdpFlushReq_Cp2.mask() << (pipe & 3));
}

bool pm4_hdp_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t me, uint32_t pipe) {
  const uint32_t bit = pm4_hdp_flush_bit(ring, me, pipe);
  Pm4WaitRegMem wait;
  wait.compare = Pm4Compare::Equal;
  wait.memory = false;
  wait.write_wait_write = true;
  wait.engine = ring == Pm4Ring::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  wait.address = reg::kGpuHdpFlushReq;
  wait.register2 = reg::kGpuHdpFlushDone;
  wait.reference = bit;
  wait.mask = bit;
  wait.interval = 0x20;
  return pm4_wait_reg_mem(writer, wait);
}

bool pm4_cache_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring) {
  if (ring == Pm4Ring::Graphics) {
    const uint32_t body[] = {kPm4CacheFlushActions, 0xFFFFFFFF, 0, 0xA};
    return emit(writer, pm4::kOpSurfaceSync, body);
  }
  const uint32_t body[] = {kPm4CacheFlushActions, 0xFFFFFFFF, 0xFF, 0, 0, 0xA};
  return emit(writer, pm4::kOpAcquireMem, body);
}

bool pm4_event_write(AmdPolarisCommandWriter& writer, uint32_t event_type, uint32_t event_index) {
  const uint32_t body[] = {(event_type & 0x3F) << pm4::kShiftEventType | (event_index & 0xF) << pm4::kShiftEventIndex};
  return emit(writer, pm4::kOpEventWrite, body);
}

bool pm4_pfp_sync_me(AmdPolarisCommandWriter& writer) {
  const uint32_t body[] = {0};
  return emit(writer, pm4::kOpPfpSyncMe, body);
}

bool pm4_vm_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, uint64_t directory_address) {
  if (vmid > 15 || (directory_address & (kGpuPageBytes - 1)) != 0) [[unlikely]] return false;
  const uint64_t needed = 5 + 5 + 7 + (ring == Pm4Ring::Graphics ? 2 : 0);
  if (!writer.room(needed)) [[unlikely]] return false;
  if (!pm4_write_register(writer, ring, page_table_base_register(vmid), static_cast<uint32_t>(directory_address >> kGpuPageShift)) ||
      !pm4_write_register(writer, ring, reg::kVmInvalidateRequest, 1u << vmid)) [[unlikely]] {
    return false;
  }
  Pm4WaitRegMem wait;
  wait.compare = Pm4Compare::Always;
  wait.engine = ring == Pm4Ring::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  wait.address = reg::kVmInvalidateRequest;
  wait.interval = 0x20;
  if (!pm4_wait_reg_mem(writer, wait)) [[unlikely]] return false;
  return ring != Pm4Ring::Graphics || pm4_pfp_sync_me(writer);
}

bool pm4_set_vmid_pasid(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, uint16_t pasid) {
  if (vmid > 15) [[unlikely]] return false;
  return pm4_write_register(writer, ring, reg::kIhVmid0Lut + vmid, pasid);
}

bool pm4_gds_switch(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, const Pm4GdsPartition& p) {
  if (vmid > 15 || p.oa_base + p.oa_size > 16 || p.gws_base > 0xFFFF || p.gws_size > 0xFFFF) [[unlikely]] return false;
  if (!writer.room(4 * 5)) [[unlikely]] return false;
  const uint32_t oa = (1u << (p.oa_size + p.oa_base)) - (1u << p.oa_base);
  return pm4_write_register(writer, ring, reg::kGdsVmid0Base + 2 * vmid, p.gds_base) &&
         pm4_write_register(writer, ring, reg::kGdsVmid0Size + 2 * vmid, p.gds_size) &&
         pm4_write_register(writer, ring, reg::kGdsGwsVmid0 + vmid, p.gws_base | p.gws_size << 16) &&
         pm4_write_register(writer, ring, reg::kGdsOaVmid0 + vmid, oa);
}

bool pm4_wave_limit(AmdPolarisCommandWriter& writer, Pm4Ring ring, bool limit, uint32_t exempt_pipes) {
  uint32_t pipes = 0;
  for (uint32_t pipe = 0; pipe < 4; ++pipe) pipes += ((exempt_pipes >> pipe) & 1) == 0;
  if (!writer.room(5 * (1 + pipes))) [[unlikely]] return false;
  if (!pm4_write_register(writer, ring, reg::kSpiWclPipePercentGfx, limit ? kWaveLimitGfx : kWaveLimitGfxDefault)) [[unlikely]] return false;
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    if ((exempt_pipes >> pipe) & 1) continue;
    if (!pm4_write_register(writer, ring, reg::kSpiWclPipePercentCs0 + pipe, limit ? kWaveLimitCs : kWaveLimitCsDefault)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

bool pm4_reset_wave_id(AmdPolarisCommandWriter& writer, uint32_t value_at_start) {
  // GDS_COMPUTE_MAX_WAVE_ID (dword 0x3348) lies above the SET_CONFIG_REG range of 10.2, but 10.3 writes it with SET_CONFIG_REG relative
  // to the config base, as the reference driver does; the range check of pm4_set_registers would refuse it, so the packet is built here.
  const uint32_t body[] = {reg::kGdsComputeMaxWaveId - pm4::kSetConfigRegStart, value_at_start};
  return emit(writer, pm4::kOpSetConfigReg, body);
}

// ------------------------------------------------------------------------------------------------------------------- 10.3

uint32_t pm4_context_control_load(bool context_switch, bool preamble, bool first_preamble) {
  uint32_t load = 0x80000000u;
  if (context_switch) {
    load |= 0x8001u | 0x01000000u | 0x10002u;
    load |= preamble ? 0x10000000u : 0;
  } else {
    load |= (preamble && first_preamble) ? 0x10000000u : 0;
  }
  return load;
}

bool pm4_context_control(AmdPolarisCommandWriter& writer, uint32_t load) {
  const uint32_t body[] = {load, 0};
  return emit(writer, pm4::kOpContextControl, body);
}

bool pm4_indirect_buffer(AmdPolarisCommandWriter& writer, Pm4Ring ring, bool constant_engine, uint64_t address, uint32_t dwords,
                         uint32_t vmid, bool preemptible) {
  if ((address & 3) != 0 || address >= (uint64_t{1} << 48) || dwords == 0 || dwords > 0xFFFFF || vmid > 15 ||
      (constant_engine && ring != Pm4Ring::Graphics)) [[unlikely]] {
    return false;
  }
  uint32_t control = dwords | vmid << 24;
  control |= ring != Pm4Ring::Graphics ? pm4::kBitIndirectBufferValid : 0;
  control |= preemptible ? (1u << pm4::kShiftIndirectBufferPreEnb) : 0;
  const uint32_t body[] = {lo32(address), hi32(address) & 0xFFFF, control};
  return emit(writer, constant_engine ? pm4::kOpIndirectBufferConst : pm4::kOpIndirectBuffer, body);
}

bool pm4_switch_buffer(AmdPolarisCommandWriter& writer) {
  const uint32_t body[] = {0};
  return emit(writer, pm4::kOpSwitchBuffer, body);
}

bool pm4_cond_exec(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t dwords) {
  if ((address & 3) != 0) [[unlikely]] return false;
  const uint32_t body[] = {lo32(address), hi32(address), 0, dwords};
  return emit(writer, pm4::kOpCondExec, body);
}

// ------------------------------------------------------------------------------------------------------------------- 10.9

namespace {

// WRITE_DATA to the metadata target (destination select 8) with write-confirm by `engine`.
bool write_metadata(AmdPolarisCommandWriter& writer, Pm4Engine engine, uint64_t address, ArrayView<const uint32_t> values) {
  if ((address & 3) != 0 || address >= (uint64_t{1} << 48) || values.empty() || values.size() > kPm4MaxBody - 3) [[unlikely]] {
    return false;
  }
  if (!writer.room(values.size() + 4)) [[unlikely]] return false;
  writer.put(pm4_type3(pm4::kOpWriteData, static_cast<uint32_t>(values.size() + 3)));
  writer.put((kWriteDataDstMetadata << pm4::kShiftWriteDataDstSel) | pm4::kBitWrConfirm |
             (uint32_t{static_cast<uint8_t>(engine)} << pm4::kShiftWriteDataEngineSel));
  writer.put(lo32(address));
  writer.put(hi32(address));
  for (const uint32_t value : values) writer.put(value);
  return true;
}

}  // namespace

bool pm4_ce_metadata(AmdPolarisCommandWriter& writer, const Pm4SriovMetadata& metadata) {
  uint32_t payload[reg::vi_ce_ib_state_chained_ib::kDwords] = {};
  const uint32_t dwords = metadata.chained ? reg::vi_ce_ib_state_chained_ib::kDwords : reg::vi_ce_ib_state::kDwords;
  const uint32_t offset = metadata.chained ? reg::vi_gfx_meta_data_chained_ib::kCePayload : reg::vi_gfx_meta_data::kCePayload;
  return write_metadata(writer, Pm4Engine::Ce, metadata.csa_address + offset * 4u, ArrayView<const uint32_t>(payload, dwords));
}

bool pm4_de_metadata(AmdPolarisCommandWriter& writer, const Pm4SriovMetadata& metadata) {
  if (metadata.csa_address > (uint64_t{1} << 48) - kPm4CsaGdsBackupOffset) [[unlikely]] return false;
  uint32_t payload[reg::vi_de_ib_state_chained_ib::kDwords] = {};
  const uint64_t gds_backup = metadata.csa_address + kPm4CsaGdsBackupOffset;
  uint32_t dwords = reg::vi_de_ib_state::kDwords;
  uint32_t offset = reg::vi_gfx_meta_data::kDePayload;
  uint32_t backup_lo = reg::vi_de_ib_state::kGdsBackupAddrlo;
  uint32_t backup_hi = reg::vi_de_ib_state::kGdsBackupAddrhi;
  if (metadata.chained) {
    dwords = reg::vi_de_ib_state_chained_ib::kDwords;
    offset = reg::vi_gfx_meta_data_chained_ib::kDePayload;
    backup_lo = reg::vi_de_ib_state_chained_ib::kGdsBackupAddrlo;
    backup_hi = reg::vi_de_ib_state_chained_ib::kGdsBackupAddrhi;
  }
  payload[backup_lo] = lo32(gds_backup);
  payload[backup_hi] = hi32(gds_backup);
  return write_metadata(writer, Pm4Engine::Pfp, metadata.csa_address + offset * 4u, ArrayView<const uint32_t>(payload, dwords));
}

bool pm4_graphics_job(AmdPolarisCommandWriter& writer, const Pm4GraphicsJob& job) {
  if (job.ibs.empty() || (job.preemptible && job.sriov == nullptr)) [[unlikely]] return false;
  const uint64_t start = writer.size();
  bool constant = false;
  bool ok = true;
  // Step 1: the guard; its skip count (body word 4) is patched once the guarded words are written.
  const bool guard = job.cond_exec_address != 0;
  if (guard) ok = pm4_cond_exec(writer, job.cond_exec_address, 0);
  const uint64_t guarded_from = writer.size();
  if (job.vm_flush) {
    ok = ok && pm4_pipeline_sync(writer, Pm4Ring::Graphics, job.previous_fence_address, job.previous_sequence);
    ok = ok && pm4_vm_flush(writer, Pm4Ring::Graphics, job.vmid, job.directory_address);
  }
  if (job.context_switch) {
    ok = ok && pm4_event_write(writer, kEventVsPartialFlush, 4);
    ok = ok && pm4_event_write(writer, kEventVgtFlush, 0);
  }
  if (job.sriov != nullptr) ok = ok && pm4_ce_metadata(writer, *job.sriov);
  ok = ok && pm4_context_control(writer, pm4_context_control_load(job.context_switch, job.preamble, job.first_preamble));
  for (const Pm4Ib& ib : job.ibs) {
    const bool preempt = job.preemptible && !ib.constant_engine;
    if (preempt) ok = ok && pm4_de_metadata(writer, *job.sriov);
    ok = ok && pm4_indirect_buffer(writer, Pm4Ring::Graphics, ib.constant_engine, ib.address, ib.dwords, job.vmid, preempt);
    constant |= ib.constant_engine;
  }
  if (constant) ok = ok && pm4_switch_buffer(writer) && pm4_switch_buffer(writer);
  if (ok && guard) {
    const uint64_t guarded = writer.size() - guarded_from;
    // The header is at `guarded_from - 5`; the dword count is the last of its four body words.
    writer.patch(guarded_from - 1, static_cast<uint32_t>(guarded));
  }
  ok = ok && pm4_fence_graphics(writer, job.fence_address, job.sequence, job.fence64, job.interrupt);
  if (!ok) [[unlikely]] writer.abandon(start);
  return ok;
}

// ------------------------------------------------------------------------------------------------------------------- 10.6

bool pm4_set_resources(AmdPolarisCommandWriter& writer, uint64_t queue_mask) {
  const uint32_t body[] = {0, lo32(queue_mask), hi32(queue_mask), 0, 0, 0, 0};
  return emit(writer, pm4::kOpSetResources, body);
}

bool pm4_map_queues(AmdPolarisCommandWriter& writer, const Pm4MapQueue& q) {
  if ((q.me != 1 && q.me != 2) || q.pipe > 3 || q.queue > 7 || q.doorbell > 0xFFFFFF || (q.mqd_address & 3) != 0 ||
      (q.wptr_address & 3) != 0) [[unlikely]] {
    return false;
  }
  const uint32_t word1 = 1u << pm4::kShiftMapQueuesNumQueues;
  const uint32_t word2 = q.doorbell << pm4::kShiftMapQueuesDoorbellOffset | q.queue << pm4::kShiftMapQueuesQueue |
                         q.pipe << pm4::kShiftMapQueuesPipe | (q.me == 2 ? 1u : 0u) << pm4::kShiftMapQueuesMe;
  const uint32_t body[] = {word1, word2, lo32(q.mqd_address), hi32(q.mqd_address), lo32(q.wptr_address), hi32(q.wptr_address)};
  return emit(writer, pm4::kOpMapQueues, body);
}

bool pm4_unmap_queues(AmdPolarisCommandWriter& writer, Pm4UnmapAction action, uint32_t doorbell) {
  if (doorbell > 0xFFFFFF) [[unlikely]] return false;
  const uint32_t word1 = static_cast<uint32_t>(action) << pm4::kShiftUnmapQueuesAction | 1u << pm4::kShiftUnmapQueuesNumQueues;
  const uint32_t body[] = {word1, doorbell << pm4::kShiftUnmapQueuesDoorbellOffset0, 0, 0, 0};
  return emit(writer, pm4::kOpUnmapQueues, body);
}

bool pm4_query_status(AmdPolarisCommandWriter& writer, const Pm4QueryStatus& q) {
  if (q.context_id > 0x0FFFFFFF || q.interrupt_select > 3 || q.command > 3 || q.engine > 7 || q.doorbell > 0x7FFFFF ||
      (q.fence_address & 7) != 0) [[unlikely]] {
    return false;
  }
  const uint32_t word1 = q.context_id << pm4::kShiftQueryStatusContextId | q.interrupt_select << pm4::kShiftQueryStatusInterruptSel |
                         q.command << pm4::kShiftQueryStatusCommand;
  const uint32_t word2 = q.doorbell << pm4::kShiftQueryStatusDoorbellOffset | q.engine << pm4::kShiftQueryStatusEngSel;
  const uint32_t body[] = {word1, word2, lo32(q.fence_address), hi32(q.fence_address), lo32(q.fence_value), hi32(q.fence_value)};
  return emit(writer, pm4::kOpQueryStatus, body);
}

// ------------------------------------------------------------------------------------------------------------------- registers

void kill_vmid_waves(AmdPolarisAccess& access, uint32_t vmid) {
  access.write(reg::kSqCmd, reg::kSqCmd_Cmd.place(3) | reg::kSqCmd_Mode.place(1) | reg::kSqCmd_CheckVmid.place(1) |
                                reg::kSqCmd_VmId.place(vmid));
}

uint64_t gpu_clock_counter(AmdPolarisAccess& access, kernel::Mutex& lock) {
  kernel::ScopedMutex guard(lock);
  access.write(reg::kRlcCaptureGpuClockCount, 1);
  const uint64_t low = access.read(reg::kRlcGpuClockCountLsb);
  const uint64_t high = access.read(reg::kRlcGpuClockCountMsb);
  return low | high << 32;
}

bool pm4_ring_test(AmdPolarisCommandWriter& writer) { return pm4_set_register(writer, reg::kScratchReg0, kRingTestValue); }

}  // namespace hardware::amd_polaris
