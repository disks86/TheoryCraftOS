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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisKfd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"

namespace hardware::amd_polaris {
namespace {

namespace mqdw = reg::vi_mqd;
namespace sdmaw = reg::vi_sdma_mqd;

constexpr uint32_t kOpMapProcess = 0xA1, kOpRunList = 0xA5;   // Kfd companion section 2

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
uint32_t log2_of(uint64_t value) { return static_cast<uint32_t>(63 - __builtin_clzll(value)); }

// The MQD word of register `index` in the block CP_MQD_BASE_ADDR (word 128) .. CP_HQD_EOP_DONES (word 181).
static_assert(mqdw::kCpMqdBaseAddrLo == 128 && mqdw::kCpHqdEopDones == 181);
static_assert(reg::kCpHqdEopDones - reg::kCpMqdBaseAddr == mqdw::kCpHqdEopDones - mqdw::kCpMqdBaseAddrLo);
uint32_t word_of(uint32_t index) { return mqdw::kCpMqdBaseAddrLo + (index - reg::kCpMqdBaseAddr); }
static_assert(4 + (reg::kCpHqdEopDones - reg::kCpMqdBaseAddr + 1) == kHqdDumpRegisters);

void set_field(ArrayView<uint32_t> words, uint32_t word, driver::RegisterField field, uint32_t value) {
  words[word] = (words[word] & ~field.mask()) | field.place(value);
}

// CP_MQD_CONTROL.PRIV_STATE: bit 8 (Kfd companion section 3; the generated field list of the register does not name it).
constexpr uint32_t kCpMqdControlPrivState = 1u << 8;
// SDMA RLC queue fields (section 5).
constexpr uint32_t kSdmaRptrWritebackTimer = 6;
constexpr uint64_t kSdmaRingMinBytes = 1024, kSdmaRingMaxBytes = uint64_t{1} << 33;
constexpr uint64_t kComputeRingMinBytes = 1024, kComputeRingMaxBytes = uint64_t{1} << 31;
constexpr uint32_t kDoorbellOffsetLimit = (1u << 21) - 1;   // MAP_QUEUES / CP_HQD_PQ_DOORBELL_CONTROL offsets are 21 bits

bool valid_slot(const CpQueueId& id) { return (id.me == 1 || id.me == 2) && id.pipe < kPipesPerMec && id.queue < kQueuesPerPipe; }

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- 1

KfdSupport kfd_support(const ChipInfo& info, bool virtual_function) {
  KfdSupport s;
  const Chip chip = info.chip;
  const bool listed = chip != Chip::Topaz && chip != Chip::Stoney;
  const bool vf_allowed = chip == Chip::Fiji || chip == Chip::Polaris10;
  s.supported = listed && (!virtual_function || vf_allowed);
  if (!s.supported) return s;
  s.target_version = chip == Chip::Carrizo ? 80001 : chip == Chip::Tonga ? 80002 : 80003;
  s.cwsr = chip != Chip::Tonga;
  s.needs_pcie_atomics = !info.apu && !virtual_function;
  s.eop_bytes = chip == Chip::Tonga ? 0x8000 : 4096;
  return s;
}

// ------------------------------------------------------------------------------------------------------------------- 2

bool pm4_kfd_set_resources(AmdPolarisCommandWriter& writer, const KfdSetResources& r) {
  const uint32_t type = static_cast<uint32_t>(r.queue_type);
  if (r.vmid_mask > 0xFFFF || r.unmap_latency > 0xFF || r.oac_mask > 0xFFFF || r.gds_heap_base > 0x3F || r.gds_heap_size > 0x3F)
      [[unlikely]] {
    return false;
  }
  const uint32_t body[] = {r.vmid_mask | r.unmap_latency << 16 | type << 29,
                           lo32(r.queue_mask),
                           hi32(r.queue_mask),
                           lo32(r.gws_mask),
                           hi32(r.gws_mask),
                           r.oac_mask,
                           r.gds_heap_base | r.gds_heap_size << 11};
  return pm4_packet(writer, pm4::kOpSetResources, ArrayView<const uint32_t>(body, 7));
}

bool pm4_run_list(AmdPolarisCommandWriter& writer, const KfdRunList& l) {
  if ((l.ib_address & 3) != 0 || (l.ib_address >> 48) != 0 || l.ib_dwords == 0 || l.ib_dwords > 0xFFFFF ||
      l.process_count > kRunListMaxProcesses) [[unlikely]] {
    return false;
  }
  const uint32_t word3 = l.ib_dwords | (l.chain ? 1u << 20 : 0) | (l.offload_polling ? 1u << 21 : 0) | 1u << 23 | l.process_count << 24;
  const uint32_t body[] = {lo32(l.ib_address), hi32(l.ib_address) & 0xFFFF, word3};
  return pm4_packet(writer, kOpRunList, ArrayView<const uint32_t>(body, 3));
}

bool pm4_map_process(AmdPolarisCommandWriter& writer, const KfdMapProcess& p) {
  if (p.pasid > 0xFFFF || p.quantum > 0x7F || (p.page_directory & 0xFFF) != 0 || (p.page_directory >> 40) != 0 || p.gws_entries > 0x3F ||
      p.oac_entries > 0xF || p.gds_size > 0x3F || p.queue_count > 0x3FF) [[unlikely]] {
    return false;
  }
  const uint32_t body[] = {p.pasid | (p.debug_queue ? 1u << 24 : 0) | p.quantum << 25,
                           static_cast<uint32_t>(p.page_directory >> 12),
                           0,
                           p.sh_mem_bases,
                           p.sh_mem_config,
                           p.ape1_base,
                           p.ape1_limit,
                           p.hidden_private_base,
                           0,
                           0,
                           lo32(p.gds_address),
                           hi32(p.gds_address),
                           p.gws_entries | p.oac_entries << 8 | p.gds_size << 16 | p.queue_count << 22,
                           lo32(p.completion_signal),
                           hi32(p.completion_signal)};
  static_assert(sizeof(body) / 4 + 1 == kMapProcessDwords);
  return pm4_packet(writer, kOpMapProcess, ArrayView<const uint32_t>(body, 15));
}

bool pm4_kfd_map_queues(AmdPolarisCommandWriter& writer, const KfdMapQueue& q) {
  const uint32_t engine = static_cast<uint32_t>(q.engine), type = static_cast<uint32_t>(q.type);
  const bool slot_ok = q.firmware_chooses || (q.engine == KfdEngine::Compute && valid_slot(q.slot));
  if (!slot_ok || q.doorbell > kDoorbellOffsetLimit || (q.mqd_address & 3) != 0 || (q.wptr_address & 3) != 0) [[unlikely]] return false;
  const uint32_t word1 = (q.firmware_chooses ? 1u : 0u) << 4 | type << 21 | engine << 26 | 1u << 29;
  const uint32_t slot =
      q.firmware_chooses ? 0 : (q.slot.queue << 26 | q.slot.pipe << 29 | (q.slot.me == 2 ? 1u : 0u) << 31);
  const uint32_t word2 = (q.check_disable ? 1u << 1 : 0) | q.doorbell << 2 | slot;
  const uint32_t body[] = {word1, word2, lo32(q.mqd_address), hi32(q.mqd_address), lo32(q.wptr_address), hi32(q.wptr_address)};
  static_assert(sizeof(body) / 4 + 1 == kMapQueuesDwords);
  return pm4_packet(writer, pm4::kOpMapQueues, ArrayView<const uint32_t>(body, 6));
}

bool pm4_kfd_unmap_queues(AmdPolarisCommandWriter& writer, const KfdUnmap& u) {
  const bool by_doorbell = u.select == KfdUnmapSelect::Doorbells;
  if (by_doorbell && (u.doorbell_count == 0 || u.doorbell_count > 4)) [[unlikely]] return false;
  if (u.select == KfdUnmapSelect::Pasid && (u.pasid == 0 || u.pasid > 0xFFFF)) [[unlikely]] return false;
  uint32_t doorbell_words[4] = {};
  const uint32_t count = by_doorbell ? u.doorbell_count : 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (u.doorbells[i] > kDoorbellOffsetLimit) [[unlikely]] return false;
    doorbell_words[i] = u.doorbells[i] << 2;
  }
  const uint32_t word1 = static_cast<uint32_t>(u.action) | static_cast<uint32_t>(u.select) << 4 | static_cast<uint32_t>(u.engine) << 26 |
                         (by_doorbell ? count : 0) << 29;
  const uint32_t word2 = u.select == KfdUnmapSelect::Pasid ? u.pasid : doorbell_words[0];
  const uint32_t body[] = {word1, word2, doorbell_words[1], doorbell_words[2], doorbell_words[3]};
  static_assert(sizeof(body) / 4 + 1 == kUnmapQueuesDwords);
  return pm4_packet(writer, pm4::kOpUnmapQueues, ArrayView<const uint32_t>(body, 5));
}

// ------------------------------------------------------------------------------------------------------------------- 3

uint32_t kfd_pipe_priority(uint32_t priority) { return priority <= 6 ? 0 : priority <= 10 ? 1 : 2; }

uint32_t kfd_eop_size(uint64_t eop_bytes) {
  const uint64_t entries = eop_bytes / 8;
  if (entries == 0) return 0;
  const uint32_t size = log2_of(entries);
  return size < 0xA ? size : 0xA;
}

bool kfd_spread_cu_mask(const GfxConfig& config, ArrayView<const uint32_t> mask, uint32_t out[4]) {
  if (mask.size() == 0) {
    for (uint32_t se = 0; se < 4; ++se) out[se] = 0xFFFFFFFFu;
    return true;
  }
  // COMPUTE_STATIC_THREAD_MGMT_SEn: SH 0's CUs in bits 15:0, SH 1's in 31:16. User bit i is CU i of the chip, the CUs of SE 0 first
  // (SH 0, then SH 1), then SE 1, and so on.
  const uint32_t cus_per_sh = config.cu_per_sh < 16 ? config.cu_per_sh : 16;
  const uint32_t shs = config.sh_per_se < 2 ? config.sh_per_se : 2;
  const uint32_t engines = config.shader_engines < 4 ? config.shader_engines : 4;
  uint32_t any = 0;
  uint32_t bit = 0;
  for (uint32_t se = 0; se < 4; ++se) out[se] = 0;
  for (uint32_t se = 0; se < engines; ++se) {
    for (uint32_t sh = 0; sh < shs; ++sh) {
      for (uint32_t cu = 0; cu < cus_per_sh; ++cu, ++bit) {
        const uint32_t word = bit / 32;
        const uint32_t on = word < mask.size() ? (mask[word] >> (bit % 32)) & 1u : 0u;
        out[se] |= on << (sh * 16 + cu);
        any |= on;
      }
    }
  }
  return any != 0;
}

bool kfd_mqd_init(const ChipInfo& info, const GfxConfig& config, const KfdQueueParams& p, ArrayView<uint32_t> mqd) {
  const KfdSupport support = kfd_support(info, false);
  const bool ring_ok = power_of_two(p.ring_bytes) && p.ring_bytes >= kComputeRingMinBytes && p.ring_bytes <= kComputeRingMaxBytes;
  const bool aligned = ((p.ring_address | p.eop_address | p.mqd_address | p.tba | p.tma) & 0xFF) == 0 &&
                       ((p.rptr_address | p.wptr_address | p.ctx_save_address) & 3) == 0;
  const bool cwsr = p.ctx_save_address != 0;
  const bool cwsr_ok = !cwsr || (support.cwsr && p.ctx_save_bytes != 0 && p.ctx_save_bytes <= 0xFFFFFFFFu &&
                                 p.control_stack_bytes != 0 && p.control_stack_bytes < p.ctx_save_bytes);
  const bool trap_ok = (p.tba == 0) == (p.tma == 0);
  if (!ring_ok || !aligned || !cwsr_ok || !trap_ok || p.eop_bytes < 32 || p.vmid > 15 || p.priority > 15 ||
      p.doorbell > kDoorbellOffsetLimit || mqd.size() != kMqdAllocationDwords || p.ring_address == 0 || p.eop_address == 0) [[unlikely]] {
    return false;
  }
  uint32_t masks[4] = {};
  if (!kfd_spread_cu_mask(config, p.cu_mask, masks)) [[unlikely]] return false;
  mqd.fill(0);
  mqd[mqdw::kHeader] = kMqdHeader;
  mqd[mqdw::kComputePipelinestatEnable] = 1;
  mqd[mqdw::kComputePerfcountEnable] = p.perfcount ? 1 : 0;
  mqd[mqdw::kComputeStaticThreadMgmtSe0] = masks[0];
  mqd[mqdw::kComputeStaticThreadMgmtSe1] = masks[1];
  mqd[mqdw::kComputeStaticThreadMgmtSe2] = masks[2];
  mqd[mqdw::kComputeStaticThreadMgmtSe3] = masks[3];

  set_field(mqd, word_of(reg::kCpHqdPersistentState), reg::kCpHqdPersistentState_PreloadReq, 1);
  set_field(mqd, word_of(reg::kCpHqdPersistentState), reg::kCpHqdPersistentState_PreloadSize, kMqdPreloadSize);
  if (cwsr) set_field(mqd, word_of(reg::kCpHqdPersistentState), reg::kCpHqdPersistentState_QswitchMode, 1);
  mqd[mqdw::kCpMqdControl] = kCpMqdControlPrivState | reg::kCpMqdControl_Mtype.place(kMtypeUc);
  set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumEn, 1);
  set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumScale, 1);
  set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumDuration, 1);
  mqd[mqdw::kCpHqdPipePriority] = kfd_pipe_priority(p.priority);
  set_field(mqd, mqdw::kCpHqdEopRptr, reg::kCpHqdEopRptr_InitFetcher, 1);

  const uint32_t pq = mqdw::kCpHqdPqControl;
  set_field(mqd, pq, reg::kCpHqdPqControl_QueueSize, log2_of(p.ring_bytes / 4) - 1);
  set_field(mqd, pq, reg::kCpHqdPqControl_RptrBlockSize, 5);
  set_field(mqd, pq, reg::kCpHqdPqControl_Mtype, kMtypeUc);
  if (p.hiq) {
    set_field(mqd, pq, reg::kCpHqdPqControl_PrivState, 1);
    set_field(mqd, pq, reg::kCpHqdPqControl_KmdQueue, 1);
  }
  if (p.aql) {
    set_field(mqd, pq, reg::kCpHqdPqControl_NoUpdateRptr, 1);
    set_field(mqd, pq, reg::kCpHqdPqControl_SlotBasedWptr, 2);
    mqd[mqdw::kCpHqdIqRptr] = 1;
  }
  mqd[mqdw::kCpHqdPqBaseLo] = lo32(p.ring_address >> 8);
  mqd[mqdw::kCpHqdPqBaseHi] = hi32(p.ring_address >> 8);
  mqd[mqdw::kCpHqdPqRptrReportAddrLo] = lo32(p.rptr_address);
  mqd[mqdw::kCpHqdPqRptrReportAddrHi] = hi32(p.rptr_address) & 0xFFFF;
  mqd[mqdw::kCpHqdPqWptrPollAddrLo] = lo32(p.wptr_address);
  mqd[mqdw::kCpHqdPqWptrPollAddrHi] = hi32(p.wptr_address) & 0xFFFF;
  // The companion names DOORBELL_OFFSET only; DOORBELL_EN is set too, since the firmware maps scheduler queues from this word (load
  // step 4 sets it on a direct load all the same).
  mqd[mqdw::kCpHqdPqDoorbellControl] =
      reg::kCpHqdPqDoorbellControl_DoorbellOffset.place(p.doorbell) | reg::kCpHqdPqDoorbellControl_DoorbellEn.mask();

  set_field(mqd, mqdw::kCpHqdEopControl, reg::kCpHqdEopControl_EopSize, kfd_eop_size(p.eop_bytes));
  set_field(mqd, mqdw::kCpHqdEopControl, reg::kCpHqdEopControl_Mtype, kMtypeUc);
  mqd[mqdw::kCpHqdEopBaseAddrLo] = lo32(p.eop_address >> 8);
  mqd[mqdw::kCpHqdEopBaseAddrHi] = hi32(p.eop_address >> 8);
  set_field(mqd, mqdw::kCpHqdIbControl, reg::kCpHqdIbControl_MinIbAvailSize, 3);
  set_field(mqd, mqdw::kCpHqdIbControl, reg::kCpHqdIbControl_Mtype, kMtypeUc);
  set_field(mqd, mqdw::kCpHqdIqTimer, reg::kCpHqdIqTimer_Mtype, kMtypeUc);
  mqd[mqdw::kCpHqdVmid] = p.vmid;

  if (p.tba != 0) {
    mqd[mqdw::kComputeTbaLo] = lo32(p.tba >> 8);
    mqd[mqdw::kComputeTbaHi] = hi32(p.tba >> 8);
    mqd[mqdw::kComputeTmaLo] = lo32(p.tma >> 8);
    mqd[mqdw::kComputeTmaHi] = hi32(p.tma >> 8);
    mqd[mqdw::kComputePgmRsrc2] = reg::kComputePgmRsrc2_TrapPresent.mask();
  }
  if (cwsr) {
    set_field(mqd, mqdw::kCpHqdCtxSaveControl, reg::kCpHqdCtxSaveControl_Mtype, kMtypeUc);
    mqd[mqdw::kCpHqdCtxSaveBaseAddrLo] = lo32(p.ctx_save_address);
    mqd[mqdw::kCpHqdCtxSaveBaseAddrHi] = hi32(p.ctx_save_address);
    mqd[mqdw::kCpHqdCtxSaveSize] = lo32(p.ctx_save_bytes);
    mqd[mqdw::kCpHqdCntlStackSize] = lo32(p.control_stack_bytes);
    mqd[mqdw::kCpHqdCntlStackOffset] = lo32(p.control_stack_bytes);
    mqd[mqdw::kCpHqdWgStateOffset] = lo32(p.control_stack_bytes);
  }
  return true;
}

CwsrSizes cwsr_sizes(uint32_t cus, uint32_t arrays, uint32_t arrays_per_engine, bool debug) {
  CwsrSizes s;
  const uint64_t by_cu = uint64_t{cus} * 40;
  const uint64_t by_array = arrays_per_engine == 0 ? 0 : uint64_t{arrays / arrays_per_engine} * 512;
  s.waves = static_cast<uint32_t>(by_cu < by_array ? by_cu : by_array);
  s.control_stack = (uint64_t{s.waves} * 8 + 8 + 40 + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  s.workgroup_data = uint64_t{cus} * (kCwsrVgprBytes + kCwsrSgprBytes + kCwsrLdsBytes + kCwsrHwregBytes);
  s.save_area = s.control_stack + s.workgroup_data;
  s.debugger = debug ? (uint64_t{s.waves} * 32 + 63) & ~uint64_t{63} : 0;
  return s;
}

// ------------------------------------------------------------------------------------------------------------------- 4

uint32_t kfd_aperture_nybble() { return static_cast<uint32_t>(kKfdLdsApertureBase >> 60) & 0xE; }

uint32_t kfd_sh_mem_bases() {
  const uint32_t top = kfd_aperture_nybble() << 12;   // address bits 63:48 of the LDS / scratch apertures
  return reg::kShMemBases_SharedBase.place(top) | reg::kShMemBases_PrivateBase.place(top);
}

uint32_t kfd_sh_mem_config(bool coherent) {
  const uint32_t mtype = coherent ? kMtypeUc : kMtypeNc;
  return reg::kShMemConfig_AlignmentMode.place(kShMemAlignmentUnaligned) | reg::kShMemConfig_DefaultMtype.place(mtype) |
         reg::kShMemConfig_Ape1Mtype.place(mtype);
}

bool kfd_ape1(uint64_t address, uint64_t bytes, uint32_t* base, uint32_t* limit) {
  if (bytes == 0 || address > ~uint64_t{0} - (bytes - 1)) [[unlikely]] return false;
  const uint64_t last = address + bytes - 1;
  // The fixed bits: the base's must be 0, the limit's must be 1 (its low 16 bits 0xFFFF, as the top bits of a canonical address
  // below the hole: 0).
  if ((address & kApe1FixedMask) != 0 || (last & kApe1FixedMask) != 0xFFFF) [[unlikely]] return false;
  *base = static_cast<uint32_t>(address >> 16);
  *limit = static_cast<uint32_t>(last >> 16);
  return true;
}

uint32_t kfd_sdma_virtual_addr() { return reg::kSdma0Rlc0VirtualAddr_SharedBase.place(kfd_aperture_nybble()); }

bool kfd_program_vmid(AmdPolarisAccess& access, uint32_t vmid, const KfdVmidState& state) {
  if (vmid < kKfdFirstVmid || vmid >= kKfdFirstVmid + kKfdVmidCount) [[unlikely]] return false;
  AmdPolarisAccess::SrbmSelection selection(access, 0, 0, 0, vmid);
  access.write(reg::kShMemConfig, state.sh_mem_config);
  access.write(reg::kShMemApe1Base, state.ape1_base);
  access.write(reg::kShMemApe1Limit, state.ape1_limit);
  access.write(reg::kShMemBases, state.sh_mem_bases);
  return true;
}

bool kfd_set_page_directory(AmdPolarisAccess& access, uint32_t vmid, uint64_t directory) {
  if (vmid < kKfdFirstVmid || vmid >= kKfdFirstVmid + kKfdVmidCount || (directory & 0xFFF) != 0 || (directory >> 40) != 0) [[unlikely]] {
    return false;
  }
  access.write(reg::kVmContext8PageTableBaseAddr + (vmid - kKfdFirstVmid), static_cast<uint32_t>(directory >> 12));
  return true;
}

bool kfd_bind_pasid(AmdPolarisAccess& access, uint32_t vmid, uint32_t pasid) {
  if (vmid < kKfdFirstVmid || vmid >= kKfdFirstVmid + kKfdVmidCount || pasid > 0xFFFF) [[unlikely]] return false;
  const uint32_t value = pasid == 0 ? 0 : pasid | reg::kAtcVmid0PasidMapping_Valid.mask();
  // Step 1.
  access.write(reg::kAtcVmid0PasidMapping + vmid, value);
  // Step 2.
  const uint32_t bit = 1u << vmid;
  if (!access.wait(kAtcVmidPasidMappingUpdateStatus, bit, bit)) [[unlikely]] return false;
  access.write(kAtcVmidPasidMappingUpdateStatus, bit);
  // Step 3.
  access.write(reg::kIhVmid0Lut + vmid, value);
  return true;
}

void kfd_pipe_interrupts(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, bool enable) {
  const uint32_t bits = reg::kCpcIntCntl_TimeStampIntEnable.mask() | reg::kCpcIntCntl_OpcodeErrorIntEnable.mask();
  AmdPolarisAccess::SrbmSelection selection(access, me, pipe, 0, 0);
  access.update(reg::kCpcIntCntl, bits, enable ? bits : 0);
}

// ------------------------------------------------------------------------------------------------------------------- 5

const char* kfd_status_name(KfdStatus status) {
  switch (status) {
    case KfdStatus::Done: return "done";
    case KfdStatus::BadArgument: return "bad argument";
    case KfdStatus::Timeout: return "timeout";
    case KfdStatus::NotRunning: return "not running";
    case KfdStatus::OutOfMemory: return "out of memory";
    case KfdStatus::NoQueue: return "no queue";
    case KfdStatus::Busy: return "busy";
    case KfdStatus::SubmitFailed: return "submission failed";
    case KfdStatus::Unsupported: return "unsupported";
  }
  return "unknown";
}

bool kfd_sdma_mqd_init(const KfdSdmaQueueParams& p, ArrayView<uint32_t> mqd) {
  const bool ring_ok = power_of_two(p.ring_bytes) && p.ring_bytes >= kSdmaRingMinBytes && p.ring_bytes <= kSdmaRingMaxBytes;
  if (mqd.size() != sdmaw::kDwords || !ring_ok || (p.ring_address & 0xFF) != 0 || (p.rptr_address & 3) != 0 ||
      p.engine >= 2 || p.queue >= kKfdSdmaQueuesPerEngine || p.vmid > 15 || p.doorbell > (reg::kSdma0Rlc0Doorbell_Offset.mask() >> reg::kSdma0Rlc0Doorbell_Offset.shift)) [[unlikely]] {
    return false;
  }
  mqd.fill(0);
  mqd[sdmaw::kSdmaxRlcxRbCntl] = reg::kSdma0Rlc0RbCntl_RbSize.place(log2_of(p.ring_bytes / 4)) | reg::kSdma0Rlc0RbCntl_RbVmid.place(p.vmid) |
                                 reg::kSdma0Rlc0RbCntl_RptrWritebackEnable.mask() |
                                 reg::kSdma0Rlc0RbCntl_RptrWritebackTimer.place(kSdmaRptrWritebackTimer);
  mqd[sdmaw::kSdmaxRlcxRbBase] = lo32(p.ring_address >> 8);
  mqd[sdmaw::kSdmaxRlcxRbBaseHi] = lo32(p.ring_address >> 40);
  mqd[sdmaw::kSdmaxRlcxRbRptrAddrLo] = lo32(p.rptr_address);
  mqd[sdmaw::kSdmaxRlcxRbRptrAddrHi] = hi32(p.rptr_address);
  mqd[sdmaw::kSdmaxRlcxDoorbell] = reg::kSdma0Rlc0Doorbell_Offset.place(p.doorbell);
  mqd[sdmaw::kSdmaxRlcxVirtualAddr] = kfd_sdma_virtual_addr();
  mqd[sdmaw::kSdmaEngineId] = p.engine;
  mqd[sdmaw::kSdmaQueueId] = p.queue;
  return true;
}

namespace {

// Clears RB_ENABLE and waits for CONTEXT_STATUS.IDLE: up to 2 s, a read every 0.5 ms.
bool sdma_disable_and_idle(AmdPolarisAccess& access, uint32_t engine, uint32_t queue) {
  access.update(kfd_sdma_register(engine, queue, reg::kSdma0Rlc0RbCntl), reg::kSdma0Rlc0RbCntl_RbEnable.mask(), 0);
  const uint32_t status = kfd_sdma_register(engine, queue, reg::kSdma0Rlc0ContextStatus);
  for (uint64_t waited = 0;; waited += kSdmaRlcIdlePollUs) {
    if ((access.read(status) & reg::kSdma0Rlc0ContextStatus_Idle.mask()) != 0) return true;
    if (waited >= kSdmaRlcIdleTimeoutUs) [[unlikely]] return false;
    access.time().delay_us(kSdmaRlcIdlePollUs);
  }
}

}  // namespace

KfdStatus kfd_sdma_load(AmdPolarisAccess& access, ArrayView<const uint32_t> mqd, const uint32_t* user_wptr) {
  if (mqd.size() != sdmaw::kDwords) [[unlikely]] return KfdStatus::BadArgument;
  const uint32_t engine = mqd[sdmaw::kSdmaEngineId], queue = mqd[sdmaw::kSdmaQueueId];
  if (engine >= access.info().sdma_engines || queue >= kKfdSdmaQueuesPerEngine) [[unlikely]] return KfdStatus::BadArgument;
  auto r = [&](uint32_t rlc0) { return kfd_sdma_register(engine, queue, rlc0); };
  // Step 1.
  if (!sdma_disable_and_idle(access, engine, queue)) [[unlikely]] return KfdStatus::Timeout;
  // Step 2.
  access.write(r(reg::kSdma0Rlc0Doorbell), mqd[sdmaw::kSdmaxRlcxDoorbell] | reg::kSdma0Rlc0Doorbell_Enable.mask());
  // Step 3.
  const uint32_t rptr = mqd[sdmaw::kSdmaxRlcxRbRptr];
  access.write(r(reg::kSdma0Rlc0RbRptr), rptr);
  access.write(r(reg::kSdma0Rlc0RbWptr), user_wptr != nullptr ? *user_wptr : rptr);
  // Step 4.
  access.write(r(reg::kSdma0Rlc0VirtualAddr), mqd[sdmaw::kSdmaxRlcxVirtualAddr]);
  access.write(r(reg::kSdma0Rlc0RbBase), mqd[sdmaw::kSdmaxRlcxRbBase]);
  access.write(r(reg::kSdma0Rlc0RbBaseHi), mqd[sdmaw::kSdmaxRlcxRbBaseHi]);
  access.write(r(reg::kSdma0Rlc0RbRptrAddrLo), mqd[sdmaw::kSdmaxRlcxRbRptrAddrLo]);
  access.write(r(reg::kSdma0Rlc0RbRptrAddrHi), mqd[sdmaw::kSdmaxRlcxRbRptrAddrHi]);
  // Step 5.
  access.write(r(reg::kSdma0Rlc0RbCntl), mqd[sdmaw::kSdmaxRlcxRbCntl] | reg::kSdma0Rlc0RbCntl_RbEnable.mask());
  return KfdStatus::Done;
}

KfdStatus kfd_sdma_destroy(AmdPolarisAccess& access, ArrayView<uint32_t> mqd) {
  if (mqd.size() != sdmaw::kDwords) [[unlikely]] return KfdStatus::BadArgument;
  const uint32_t engine = mqd[sdmaw::kSdmaEngineId], queue = mqd[sdmaw::kSdmaQueueId];
  if (engine >= access.info().sdma_engines || queue >= kKfdSdmaQueuesPerEngine) [[unlikely]] return KfdStatus::BadArgument;
  const bool idle = sdma_disable_and_idle(access, engine, queue);
  // The doorbell goes off and the read pointer is kept whatever the wait gave, so the queue can be loaded again later. The reference
  // driver then sets RB_ENABLE again (section 5); this driver leaves the destroyed queue disabled (status file, decisions).
  access.update(kfd_sdma_register(engine, queue, reg::kSdma0Rlc0Doorbell), reg::kSdma0Rlc0Doorbell_Enable.mask(), 0);
  mqd[sdmaw::kSdmaxRlcxRbRptr] = access.read(kfd_sdma_register(engine, queue, reg::kSdma0Rlc0RbRptr));
  return idle ? KfdStatus::Done : KfdStatus::Timeout;
}

bool kfd_sdma_occupied(AmdPolarisAccess& access, uint32_t engine, uint32_t queue) {
  if (engine >= 2 || queue >= kKfdSdmaQueuesPerEngine) [[unlikely]] return false;
  return (access.read(kfd_sdma_register(engine, queue, reg::kSdma0Rlc0RbCntl)) & reg::kSdma0Rlc0RbCntl_RbEnable.mask()) != 0;
}

// ------------------------------------------------------------------------------------------------------------------- 6

uint32_t hiq_scheduler_value(uint32_t current, const CpQueueId& hiq) {
  const uint32_t field = (hiq.me << 5 | hiq.pipe << 3 | hiq.queue | 0x80) & 0xFF;
  return (current & ~reg::kRlcCpSchedulers_Scheduler1.mask()) | reg::kRlcCpSchedulers_Scheduler1.place(field);
}

KfdStatus kfd_hqd_load(AmdPolarisAccess& access, const CpQueueId& id, ArrayView<const uint32_t> mqd, const uint32_t* user_wptr, bool aql,
                       bool hiq) {
  if (!valid_slot(id) || mqd.size() != kMqdAllocationDwords) [[unlikely]] return KfdStatus::BadArgument;
  {
    AmdPolarisAccess::SrbmSelection selection(access, id.me, id.pipe, id.queue, 0);
    // Step 1.
    for (uint32_t index = reg::kCpMqdBaseAddr; index <= reg::kCpHqdEopControl; ++index) access.write(index, mqd[word_of(index)]);
    // Step 2: on Tonga the EOP pointers are left alone.
    if (access.info().chip != Chip::Tonga) {
      access.write(reg::kCpHqdEopRptr, mqd[word_of(reg::kCpHqdEopRptr)]);
      access.write(reg::kCpHqdEopWptr, mqd[word_of(reg::kCpHqdEopWptr)]);
      access.write(reg::kCpHqdEopWptrMem, mqd[word_of(reg::kCpHqdEopWptrMem)]);
    }
    // Step 3.
    for (uint32_t index = reg::kCpHqdEopEvents; index <= reg::kCpHqdError; ++index) access.write(index, mqd[word_of(index)]);
    // Step 4.
    access.write(reg::kCpHqdPqDoorbellControl,
                 mqd[word_of(reg::kCpHqdPqDoorbellControl)] | reg::kCpHqdPqDoorbellControl_DoorbellEn.mask());
    // Step 5: the queue size mask is that of QUEUE_SIZE (2^(QUEUE_SIZE + 1) dwords).
    if (user_wptr != nullptr) {
      const uint32_t queue_size = reg::kCpHqdPqControl_QueueSize.take(mqd[word_of(reg::kCpHqdPqControl)]);
      const uint32_t mask = static_cast<uint32_t>((uint64_t{2} << queue_size) - 1);
      access.write(reg::kCpHqdPqWptr, (aql ? *user_wptr << 4 : *user_wptr) & mask);
    }
    // Step 6.
    access.write(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask());
  }
  // Step 7.
  if (hiq) access.write(reg::kRlcCpSchedulers, hiq_scheduler_value(access.read(reg::kRlcCpSchedulers), id));
  return KfdStatus::Done;
}

KfdStatus kfd_hqd_destroy(AmdPolarisAccess& access, const CpQueueId& id, uint32_t request, uint32_t timeout_ms, bool hiq) {
  if (!valid_slot(id) || request > 2) [[unlikely]] return KfdStatus::BadArgument;
  // Step 4 comes first for the HIQ.
  if (hiq) access.update(reg::kRlcCpSchedulers, reg::kRlcCpSchedulers_Scheduler1.mask(), 0);
  AmdPolarisAccess::SrbmSelection selection(access, id.me, id.pipe, id.queue, 0);
  driver::ITimeSource& time = access.time();
  // Step 1: the MEC race workaround. The time source counts microseconds, so the polls are 1 us apart instead of 100 ns.
  for (uint32_t poll = 0; poll < kIqTimerPolls; ++poll) {
    const uint32_t timer = access.read(reg::kCpHqdIqTimer);
    const bool processing = reg::kCpHqdIqTimer_ProcessingIq.take(timer) != 0;
    const bool active = reg::kCpHqdIqTimer_Active.take(timer) != 0;
    const bool safe_when_active =
        reg::kCpHqdIqTimer_RetryType.take(timer) == 3 || reg::kCpHqdIqTimer_WaitTime.take(timer) >= 10;
    if (!processing && (!active || safe_when_active)) break;
    time.delay_us(1);
  }
  for (uint32_t poll = 0; poll < kIqReqPendPolls; ++poll) {
    if (reg::kCpHqdDequeueRequest_IqReqPend.take(access.read(reg::kCpHqdDequeueRequest)) == 0) break;
    time.delay_us(1);
  }
  // Step 2.
  access.write(reg::kCpHqdDequeueRequest, request);
  // Step 3.
  const uint64_t limit_us = uint64_t{timeout_ms} * 1000;
  for (uint64_t waited = 0;; waited += 10) {
    if ((access.read(reg::kCpHqdActive) & reg::kCpHqdActive_Active.mask()) == 0) return KfdStatus::Done;
    if (waited >= limit_us) [[unlikely]] return KfdStatus::Timeout;
    time.delay_us(10);
  }
}

bool kfd_hqd_occupied(AmdPolarisAccess& access, const CpQueueId& id, uint64_t ring_address) {
  if (!valid_slot(id)) [[unlikely]] return false;
  AmdPolarisAccess::SrbmSelection selection(access, id.me, id.pipe, id.queue, 0);
  if ((access.read(reg::kCpHqdActive) & reg::kCpHqdActive_Active.mask()) == 0) return false;
  return access.read(reg::kCpHqdPqBase) == lo32(ring_address >> 8) && access.read(reg::kCpHqdPqBaseHi) == hi32(ring_address >> 8);
}

bool kfd_hqd_dump(AmdPolarisAccess& access, const CpQueueId& id, ArrayView<HqdRegister> out) {
  if (!valid_slot(id) || out.size() < kHqdDumpRegisters) [[unlikely]] return false;
  AmdPolarisAccess::SrbmSelection selection(access, id.me, id.pipe, id.queue, 0);
  const uint32_t statics[] = {reg::kComputeStaticThreadMgmtSe0, reg::kComputeStaticThreadMgmtSe1, reg::kComputeStaticThreadMgmtSe2,
                              reg::kComputeStaticThreadMgmtSe3};
  uint32_t n = 0;
  for (const uint32_t index : statics) out[n++] = HqdRegister{index, access.read(index)};
  for (uint32_t index = reg::kCpMqdBaseAddr; index <= reg::kCpHqdEopDones; ++index) out[n++] = HqdRegister{index, access.read(index)};
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- HWS

int32_t AmdPolarisKfdScheduler::find_process_locked(uint32_t pasid) const {
  for (uint32_t i = 0; i < process_count_; ++i) {
    if (processes_[i].pasid == pasid) return static_cast<int32_t>(i);
  }
  return -1;
}

KfdStatus AmdPolarisKfdScheduler::start(bool virtual_function) {
  kernel::ScopedMutex guard(mutex_);
  if (running_) [[unlikely]] return KfdStatus::Busy;
  support_ = kfd_support(access_.info(), virtual_function);
  if (!support_.supported) [[unlikely]] return KfdStatus::Unsupported;
  if (!cp_.kiq().running() || doorbells_ == nullptr) [[unlikely]] return KfdStatus::NotRunning;
  // The queues the graphics driver did not take (section 1): every queue of the MECs the chip has, less the kernel rings and the KIQ.
  uint64_t all = 0;
  for (uint32_t me = 1; me <= access_.info().mec_count && me <= 2; ++me) {
    for (uint32_t pipe = 0; pipe < kPipesPerMec; ++pipe) {
      for (uint32_t queue = 0; queue < kQueuesPerPipe; ++queue) all |= kiq_queue_bit(me, pipe, queue);
    }
  }
  const CpQueueAssignment& kernel = cp_.queues();
  for (uint32_t i = 0; i < kernel.compute_count; ++i) {
    all &= ~kiq_queue_bit(kernel.compute[i].me, kernel.compute[i].pipe, kernel.compute[i].queue);
  }
  all &= ~kiq_queue_bit(kernel.kiq.me, kernel.kiq.pipe, kernel.kiq.queue);
  if (all == 0) [[unlikely]] return KfdStatus::NoQueue;
  // The HIQ takes the lowest free queue; the firmware gets the others.
  const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(all));
  hiq_id_ = CpQueueId{1 + bit / 32, (bit % 32) / 8, bit % 8};
  queue_mask_ = all & ~(uint64_t{1} << bit);

  if (hiq_memory_.allocate(allocator_, gart_, true) != VmResult::Done ||
      control_.allocate(allocator_, gart_, kKfdControlRunList + kKfdRunListDwords * 4) != VmResult::Done) [[unlikely]] {
    release_locked();
    return KfdStatus::OutOfMemory;
  }
  const CpRingConfig& ring = hiq_memory_.config();
  KfdQueueParams params;
  params.doorbell = reg::kDoorbellHiq;
  params.ring_address = ring.ring_address;
  params.ring_bytes = ring.ring.size();
  params.rptr_address = ring.writeback_address + kCpWbRptr;
  params.wptr_address = ring.writeback_address + kCpWbWptr;
  params.eop_address = ring.eop_address;
  params.eop_bytes = kEopBytes;
  params.mqd_address = ring.mqd_address;
  params.hiq = true;
  hiq_.attach(ring, Pm4Ring::Kiq, hiq_id_, reg::kDoorbellHiq, false);
  if (!kfd_mqd_init(access_.info(), config_, params, hiq_.mqd())) [[unlikely]] {
    release_locked();
    return KfdStatus::BadArgument;
  }
  hiq_.store_mqd();
  if (kfd_hqd_load(access_, hiq_id_, hiq_.mqd(), nullptr, false, true) != KfdStatus::Done) [[unlikely]] {
    release_locked();
    return KfdStatus::BadArgument;
  }
  hiq_.set_running(true);
  const KfdStatus sent = send_locked(true, false, false, 0, 0);
  if (sent != KfdStatus::Done) [[unlikely]] {
    hiq_.set_running(false);
    (void)kfd_hqd_destroy(access_, hiq_id_, kDequeueDrain, 1000, true);   // the first failure is the one reported
    release_locked();
    return sent;
  }
  running_ = true;
  return KfdStatus::Done;
}

KfdStatus AmdPolarisKfdScheduler::send_locked(bool set_resources, bool preempt, bool run, uint32_t dwords, uint32_t processes) {
  const uint64_t fence = ++fence_;
  const uint64_t fence_address = control_.gpu_address(0);
  const uint64_t list_address = control_.gpu_address(kKfdControlRunList);
  const CpStatus status = hiq_.submit([&](AmdPolarisCommandWriter& w, uint64_t) {
    if (set_resources) {
      KfdSetResources r;
      r.queue_type = KfdSchedulerQueue::Hiq;
      r.vmid_mask = kKfdVmidMask;
      r.unmap_latency = kKfdUnmapLatency;
      r.queue_mask = queue_mask_;
      if (!pm4_kfd_set_resources(w, r)) [[unlikely]] return false;
    }
    if (preempt) {
      KfdUnmap u;
      u.action = Pm4UnmapAction::Preempt;
      u.select = KfdUnmapSelect::All;
      if (!pm4_kfd_unmap_queues(w, u)) [[unlikely]] return false;
    }
    if (run) {
      KfdRunList l;
      l.ib_address = list_address;
      l.ib_dwords = dwords;
      l.process_count = processes;
      if (!pm4_run_list(w, l)) [[unlikely]] return false;
    }
    Pm4QueryStatus q;
    q.interrupt_select = 0;   // completion status
    q.command = 2;            // the fence after the write is confirmed
    q.fence_address = fence_address;
    q.fence_value = fence;
    return pm4_query_status(w, q);
  });
  if (status != CpStatus::Done) [[unlikely]] return status == CpStatus::NotRunning ? KfdStatus::NotRunning : KfdStatus::SubmitFailed;
  for (uint64_t waited = 0;; ++waited) {
    if (load_shared_dword(control_.view(), 0) == lo32(fence)) return KfdStatus::Done;
    if (waited >= kUsecTimeout) [[unlikely]] return KfdStatus::Timeout;
    access_.time().delay_us(1);
  }
}

KfdStatus AmdPolarisKfdScheduler::update_locked() {
  AmdPolarisCommandWriter w(ArrayView<uint32_t>(run_list_, kKfdRunListDwords));
  for (uint32_t i = 0; i < process_count_; ++i) {
    const KfdProcess& process = processes_[i];
    uint32_t queues = 0;
    for (const Queue& q : queues_) queues += q.used && q.pasid == process.pasid;
    KfdMapProcess m;
    m.pasid = process.pasid;
    m.page_directory = process.page_directory;
    m.sh_mem_bases = kfd_sh_mem_bases();
    m.sh_mem_config = kfd_sh_mem_config(process.coherent);
    m.ape1_base = process.ape1_base;
    m.ape1_limit = process.ape1_limit;
    m.hidden_private_base = process.hidden_private_base;
    m.queue_count = queues;
    m.completion_signal = process.completion_signal;
    if (!pm4_map_process(w, m)) [[unlikely]] return KfdStatus::BadArgument;
    for (const Queue& q : queues_) {
      if (!q.used || q.pasid != process.pasid) continue;
      KfdMapQueue mq;
      mq.doorbell = q.doorbell;
      mq.mqd_address = q.memory.gpu_address(0);
      mq.wptr_address = q.wptr_address;
      if (!pm4_kfd_map_queues(w, mq)) [[unlikely]] return KfdStatus::BadArgument;
    }
  }
  const uint32_t dwords = static_cast<uint32_t>(w.size());
  for (uint32_t i = 0; i < dwords; ++i) store_shared_dword(control_.view(), kKfdControlRunList + uint64_t{i} * 4, run_list_[i]);
  const bool run = dwords != 0;
  const KfdStatus status = send_locked(false, list_active_, run, dwords, process_count_);
  if (status != KfdStatus::Done) [[unlikely]] return status;
  list_active_ = run;
  ++run_lists_;
  return KfdStatus::Done;
}

KfdStatus AmdPolarisKfdScheduler::add_process(const KfdProcess& process) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return KfdStatus::NotRunning;
  if (process.pasid == 0 || process.pasid > 0xFFFF || (process.page_directory & 0xFFF) != 0 || (process.page_directory >> 40) != 0)
      [[unlikely]] {
    return KfdStatus::BadArgument;
  }
  if (find_process_locked(process.pasid) >= 0) [[unlikely]] return KfdStatus::Busy;
  if (process_count_ == kKfdMaxProcesses) [[unlikely]] return KfdStatus::NoQueue;
  processes_[process_count_++] = process;
  const KfdStatus status = update_locked();
  if (status != KfdStatus::Done) [[unlikely]] {
    --process_count_;
    processes_[process_count_] = KfdProcess{};
  }
  return status;
}

KfdStatus AmdPolarisKfdScheduler::remove_process(uint32_t pasid) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return KfdStatus::NotRunning;
  const int32_t found = find_process_locked(pasid);
  if (found < 0) [[unlikely]] return KfdStatus::BadArgument;
  const KfdProcess removed = processes_[found];
  for (uint32_t i = static_cast<uint32_t>(found); i + 1 < process_count_; ++i) processes_[i] = processes_[i + 1];
  --process_count_;
  const KfdStatus status = update_locked();
  if (status != KfdStatus::Done) [[unlikely]] {
    // The old list may still run: the process and its queues stay.
    for (uint32_t i = process_count_; i > static_cast<uint32_t>(found); --i) processes_[i] = processes_[i - 1];
    processes_[found] = removed;
    ++process_count_;
    return status;
  }
  // The firmware no longer refers to the queues' memory.
  for (Queue& q : queues_) {
    if (!q.used || q.pasid != pasid) continue;
    q.memory.release();
    q.used = false;
    --queue_count_;
  }
  return KfdStatus::Done;
}

KfdStatus AmdPolarisKfdScheduler::add_queue(uint32_t pasid, const KfdQueueParams& params, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return KfdStatus::NotRunning;
  if (find_process_locked(pasid) < 0 || params.hiq || id == nullptr) [[unlikely]] return KfdStatus::BadArgument;
  uint32_t slot = kKfdMaxQueues;
  for (uint32_t i = 0; i < kKfdMaxQueues; ++i) {
    if (!queues_[i].used) {
      slot = i;
      break;
    }
  }
  if (slot == kKfdMaxQueues) [[unlikely]] return KfdStatus::NoQueue;
  Queue& q = queues_[slot];
  if (q.memory.allocate(allocator_, gart_, kGpuPageBytes + support_.eop_bytes) != VmResult::Done) [[unlikely]] {
    return KfdStatus::OutOfMemory;
  }
  KfdQueueParams p = params;
  p.mqd_address = q.memory.gpu_address(0);
  p.eop_address = q.memory.gpu_address(kGpuPageBytes);
  p.eop_bytes = support_.eop_bytes;
  p.vmid = 0;   // the firmware gives the process its VMID
  ArrayView<uint32_t> mqd(mqd_scratch_, kMqdAllocationDwords);
  if (!kfd_mqd_init(access_.info(), config_, p, mqd)) [[unlikely]] {
    q.memory.release();
    return KfdStatus::BadArgument;
  }
  for (uint32_t i = 0; i < kMqdAllocationDwords; ++i) store_shared_dword(q.memory.view(), uint64_t{i} * 4, mqd[i]);
  q.used = true;
  q.pasid = pasid;
  q.doorbell = p.doorbell;
  q.wptr_address = p.wptr_address;
  ++queue_count_;
  const KfdStatus status = update_locked();
  if (status != KfdStatus::Done) [[unlikely]] {
    // A list that failed to be sent: the queue is not mapped (the preemption, if it ran, took the old list down; the next change
    // sends the full list again).
    q.used = false;
    q.memory.release();
    --queue_count_;
    return status;
  }
  *id = slot;
  return KfdStatus::Done;
}

KfdStatus AmdPolarisKfdScheduler::remove_queue(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return KfdStatus::NotRunning;
  if (id >= kKfdMaxQueues || !queues_[id].used) [[unlikely]] return KfdStatus::BadArgument;
  queues_[id].used = false;
  const KfdStatus status = update_locked();
  if (status != KfdStatus::Done) [[unlikely]] {
    queues_[id].used = true;   // the firmware may still use its memory
    return status;
  }
  queues_[id].memory.release();
  --queue_count_;
  return KfdStatus::Done;
}

void AmdPolarisKfdScheduler::release_locked() {
  for (Queue& q : queues_) {
    q.memory.release();
    q.used = false;
  }
  for (KfdProcess& p : processes_) p = KfdProcess{};
  process_count_ = 0;
  queue_count_ = 0;
  hiq_.set_running(false);
  hiq_memory_.release();
  control_.release();
  list_active_ = false;
}

void AmdPolarisKfdScheduler::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) return;
  // Every queue preempted, then the HIQ drained. A failure here leaves nothing to retry: the memory goes either way, and the
  // CP is halted by the graphics driver's stop.
  if (list_active_) (void)send_locked(false, true, false, 0, 0);
  hiq_.set_running(false);
  (void)kfd_hqd_destroy(access_, hiq_id_, kDequeueDrain, 1000, true);
  release_locked();
  running_ = false;
}

}  // namespace hardware::amd_polaris
