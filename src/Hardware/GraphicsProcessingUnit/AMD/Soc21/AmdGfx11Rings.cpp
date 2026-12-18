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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11ClearState.hpp"

namespace hardware {

namespace {
// PM4 type-3 packets (nvd.h).
constexpr uint32_t packet3(uint32_t op, uint32_t count) { return 3u << 30 | (op & 0xFF) << 8 | (count & 0x3FFF) << 16; }
constexpr uint32_t kNop = 0x10, kClearState = 0x12, kContextControl = 0x28, kPreambleCntl = 0x4A, kSetContextReg = 0x69, kSetUconfigReg = 0x79;
constexpr uint32_t kPreambleBeginClearState = 2u << 28, kPreambleEndClearState = 3u << 28;
constexpr uint32_t kSetContextRegStart = 0xa000, kSetUconfigRegStart = 0xc000;
constexpr uint32_t kGfxNop = packet3(kNop, 0x3FFF);   // the one-dword NOP the gfx ring pads with
constexpr uint32_t kGfxAlignMask = 0xff, kSdmaAlignMask = 0xf;
constexpr uint32_t kMaxHwContexts = 8;
// SDMA 6 packets (sdma_v6_0_0_pkt_open.h).
constexpr uint32_t kSdmaOpNop = 0, kSdmaOpWrite = 2, kSdmaSubopWriteLinear = 0;
// SDMA_UTCL1_PAGE policies (sdma_common.h): reads CACHE_READ_POLICY_L2__NOA, writes CACHE_WRITE_POLICY_L2__BYPASS, and LLC_NOALLOC.
constexpr uint32_t kSdmaReadPolicy = 2, kSdmaWritePolicy = 3, kSdmaLlcNoalloc = 1u << 24;
// amdgpu's usec_timeout (AMDGPU_MAX_USEC_TIMEOUT): the ring tests and the CP_STAT wait.
constexpr uint64_t kTimeoutUs = 100000;
// The write-back block's slots (bytes): 64-bit pointers, then the SDMA test's target.
constexpr uint64_t kGfxRptrSlot = 0, kGfxWptrSlot = 8, kSdmaRptrSlot = 16, kSdmaWptrSlot = 24, kSdmaTestSlot = 32, kGfx1RptrSlot = 40, kGfx1WptrSlot = 48,
                   kKiqRptrSlot = 56, kKiqWptrSlot = 64, kComputeRptrSlot = 72, kComputeWptrSlot = 80, kIbTestSlot = 88, kFenceSlot = 96;
// WRITE_DATA's control word for the KIQ (gfx_v11_0_ring_emit_wreg): a register, no address increment.
constexpr uint32_t kKiqWriteDataControl = 1u << 16;
// MAP_QUEUES' engine selection for gfx (gfx11_kiq_map_queues: ME 0, engine 4).
constexpr uint32_t kGfxEngineSel = 4;
constexpr uint32_t kMecMe1Halt = 1u << 30, kMecMe2Halt = 1u << 28;   // CP_MEC_CNTL

constexpr uint32_t set_field(uint32_t value, uint32_t mask, uint32_t shift, uint32_t field) { return (value & ~mask) | ((field << shift) & mask); }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t log2_of(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }

// The clear state as amdgpu writes it into the RLC's buffer and the gfx ring (amdgpu_gfx_csb_preamble_start, amdgpu_gfx_csb_data_parser,
// PA_SC_TILE_STEERING_OVERRIDE, amdgpu_gfx_csb_preamble_end). `out(dword)` is called once per dword.
template <typename Out>
void emit_clear_state(uint32_t steering_override_register, Out out) {
  out(packet3(kPreambleCntl, 0));
  out(kPreambleBeginClearState);
  out(packet3(kContextControl, 1));
  out(0x80000000u);
  out(0x80000000u);
  for (const gfx11_clear_state::Extent& extent : gfx11_clear_state::kExtents) {
    out(packet3(kSetContextReg, extent.count));
    out(extent.first_register - kSetContextRegStart);
    for (uint32_t i = 0; i < extent.count; ++i) out(extent.values[i]);
  }
  out(packet3(kSetContextReg, 1));
  out(steering_override_register - kSetContextRegStart);
  out(0);   // pa_sc_tile_steering_override: 0 on graphics 11
  out(packet3(kPreambleCntl, 0));
  out(kPreambleEndClearState);
  out(packet3(kClearState, 0));
  out(0);
}
}  // namespace

uint32_t AmdGfx11Rings::clear_state_dwords() {
  uint32_t n = 0;
  emit_clear_state(kSetContextRegStart, [&](uint32_t) { ++n; });
  return n;
}

bool AmdGfx11Rings::bases_valid() const {
  // The highest registers used in each segment: GDS_OA_VMID15 in the first, SDMA0_F32_CNTL in the second.
  if (b_.gc0 + kGdsOaVmid0.offset + 15 >= bar_dwords_ || b_.gc1 + kSdmaF32Cntl.offset >= bar_dwords_) [[unlikely]] return false;
  // Packets name SCRATCH_REG0 from 0xc000 and PA_SC_TILE_STEERING_OVERRIDE from 0xa000, so both must lie above those starts.
  return address(kScratchReg0) >= kSetUconfigRegStart && address(kPaScTileSteeringOverride) >= kSetContextRegStart &&
         address(kComputeNumThreadX) >= kSetShRegStart;
}

template <typename F>
bool AmdGfx11Rings::poll(uint64_t us, F done) {
  const uint64_t start = now();
  for (uint64_t polls = 0;; ++polls) {
    if (done()) return true;
    const uint64_t spent = clock_ ? now() - start : polls;
    if (spent >= us) return false;
  }
}

bool AmdGfx11Rings::allocate_writeback() {
  if (writeback_.valid()) return true;
  writeback_ = memory_.allocate(4096, 4096);
  if (!writeback_.valid()) [[unlikely]] return false;
  memory_.fill(writeback_, 0, writeback_.bytes, 0);
  return true;
}

void AmdGfx11Rings::emit(Ring& ring, uint32_t dword) {
  memory_.write32(ring.buffer, (ring.wptr & ring.mask) * 4, dword);
  ++ring.wptr;
}

void AmdGfx11Rings::commit(Ring& ring) {
  const uint32_t pad = (kGfxAlignMask + 1 - (ring.wptr & kGfxAlignMask)) & kGfxAlignMask;
  for (uint32_t i = 0; i < pad; ++i) emit(ring, kGfxNop);
  memory_.write32(writeback_, ring.wptr_slot, lo(ring.wptr));
  memory_.write32(writeback_, ring.wptr_slot + 4, hi(ring.wptr));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the ring's dwords before the pointer that publishes them (amdgpu's mb())
  const Status::Kick first = doorbells_.valid() ? Status::Kick::Doorbell : ring.me ? Status::Kick::Poll : Status::Kick::Register;
  kick(ring, ring.way != Status::Kick::None ? ring.way : first);
}

void AmdGfx11Rings::kick(Ring& ring, Status::Kick how) {
  switch (how) {
    case Status::Kick::Doorbell:   // WDOORBELL64: the write pointer in dwords
      doorbells_.write64(uint64_t{ring.doorbell} * 4, ring.wptr);
      break;
    case Status::Kick::Poll:   // the MEC reads each queue's write pointer from its poll address (CP_HQD_PQ_WPTR_POLL_ADDR)
      write(kCpPqWptrPollCntl, read(kCpPqWptrPollCntl) | 0x80000000u);
      break;
    case Status::Kick::Register:   // the queue's own HQD register
      select(ring.me, ring.pipe, 0, 0);
      write(ring.me ? kCpHqdPqWptrLo : kCpGfxHqdWptr, lo(ring.wptr));
      write(ring.me ? kCpHqdPqWptrHi : kCpGfxHqdWptrHi, hi(ring.wptr));
      select(0, 0, 0, 0);
      break;
    case Status::Kick::None:
      break;
  }
}

template <typename F>
AmdGfx11Rings::Status::Kick AmdGfx11Rings::settle(Ring& ring, F done) {
  // The way that worked before was used by commit; when it does not work this time (on the Framework Desktop the KIQ once missed a doorbell
  // after taking two), the others are tried too, and the one that works becomes the ring's way.
  const Status::Kick used = ring.way != Status::Kick::None ? ring.way
                            : doorbells_.valid()           ? Status::Kick::Doorbell
                            : ring.me                      ? Status::Kick::Poll
                                                           : Status::Kick::Register;
  if (poll(kTimeoutUs, done)) {
    ring.way = used;
    return used;
  }
  // The ways in amdgpu's order of preference: the doorbell, then (the MEC only) write-pointer polling, then the register.
  constexpr Status::Kick kWays[] = {Status::Kick::Doorbell, Status::Kick::Poll, Status::Kick::Register};
  for (Status::Kick way : kWays) {
    if (way == used || (way == Status::Kick::Doorbell && !doorbells_.valid()) || (way == Status::Kick::Poll && ring.me == 0)) continue;
    kick(ring, way);
    if (poll(kTimeoutUs, done)) {
      ring.way = way;
      return way;
    }
  }
  return Status::Kick::None;
}

void AmdGfx11Rings::commit_sdma() {
  // The same with SDMA's NOP; sdma_v6_0_ring_set_wptr wants bytes. The polled copy is updated too, since F32_WPTR_POLL_ENABLE is on.
  const uint32_t pad = (kSdmaAlignMask + 1 - (sdma_.wptr & kSdmaAlignMask)) & kSdmaAlignMask;
  for (uint32_t i = 0; i < pad; ++i) emit(sdma_, kSdmaOpNop);
  const uint64_t bytes = sdma_.wptr << 2;
  memory_.write32(writeback_, kSdmaWptrSlot, lo(bytes));
  memory_.write32(writeback_, kSdmaWptrSlot + 4, hi(bytes));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  write(kSdmaRbWptr, lo(bytes));
  write(kSdmaRbWptrHi, hi(bytes));
}

void AmdGfx11Rings::ring_sdma_doorbell() {
  // sdma_v6_0_gfx_resume_instance with use_doorbell, then sdma_v6_0_ring_set_wptr: the write pointer in bytes through the doorbell. (NBIO's
  // CSDMA doorbell range, which amdgpu also sets, is behind the PCIe port's indirect registers and is left as the firmware set it.)
  write(kSdmaDoorbellOffset, set_field(read(kSdmaDoorbellOffset), 0x0FFFFFFC, 2, kSdmaDoorbellIndex));
  write(kSdmaDoorbell, set_field(read(kSdmaDoorbell), 1u << 28, 28, 1));
  doorbells_.write64(uint64_t{kSdmaDoorbellIndex} * 4, sdma_.wptr << 2);
}

void AmdGfx11Rings::dump_cp(Status* s) {
  s->cp_stat_started = cp_stat_started_;
  s->cp_stat_before = cp_stat_before_;
  s->me_cntl_before = me_cntl_before_;
  s->ring1_rptr = memory_.read32(writeback_, kGfx1RptrSlot);
  s->pfp_ip = read(kCpPfpInstrPntr);
  s->me_ip = read(kCpMeInstrPntr);
  s->stalled1 = read(kCpStalledStat1);
  s->stalled2 = read(kCpStalledStat2);
  s->stalled3 = read(kCpStalledStat3);
  s->busy = read(kCpBusyStat);
  s->cpf_status = read(kCpCpfStatus);
  s->cpf_busy = read(kCpCpfBusyStat);
  s->gfx_error = read(kCpGfxError);
  s->cpf_utcl1 = read(kCpfUtcl1Status);
  s->poll_cntl = read(kCpRbWptrPollCntl);
  s->pfp_header = read(kCpPfpHeaderDump);
  s->me_header = read(kCpMeHeaderDump);
  s->doorbell_control = read(kCpRbDoorbellControl);
  s->pfp_ip_later = read(kCpPfpInstrPntr);   // (moving: the PFP runs; still: it waits)
  for (uint32_t pipe = 0; pipe < kGfxPipes; ++pipe) {
    select(0, pipe, 0, 0);
    s->hqd_active |= (read(kCpGfxHqdActive) & 1) << pipe;
  }
  select(0, 0, 0, 0);
}

void AmdGfx11Rings::dump_mec(Status* s) {
  s->cp_stat_started = cp_stat_started_;
  s->cp_stat_before = cp_stat_before_;
  s->me_cntl_before = me_cntl_before_;
  s->mec_ip = read(kCpMec1InstrPntr);
  s->mec_header = read(kCpMecMe1HeaderDump);
  s->cpc_status = read(kCpCpcStatus);
  s->cpc_busy = read(kCpCpcBusyStat);
  s->cpc_stalled1 = read(kCpCpcStalledStat1);
  s->mec_cntl = read(kCpMecCntl);
  s->poll_cntl = read(kCpPqWptrPollCntl);
  select(kKiqMe, kKiqPipe, kKiqQueue, 0);
  s->hqd_active = read(kCpHqdActive);
  s->rptr = read(kCpHqdPqRptr);
  s->wptr = read(kCpHqdPqWptrLo);
  s->doorbell_control = read(kCpHqdPqDoorbellControl);
  select(0, 0, 0, 0);
}

AmdGfx11Rings::Error AmdGfx11Rings::init_clear_state() {
  if (!bases_valid()) [[unlikely]] return Error::BadState;
  const uint32_t dwords = clear_state_dwords();
  clear_state_ = memory_.allocate(uint64_t{dwords} * 4, 4096);
  if (!clear_state_.valid()) [[unlikely]] return Error::NoMemory;
  uint64_t offset = 0;
  emit_clear_state(address(kPaScTileSteeringOverride), [&](uint32_t dword) {
    memory_.write32(clear_state_, offset, dword);
    offset += 4;
  });
  // gfx_v11_0_init_csb, then gfx_v11_0_rlc_enable_srm (AUTO_INCR_ADDR and SRM_ENABLE).
  write(kRlcCsibAddrHi, hi(clear_state_.mc));
  write(kRlcCsibAddrLo, lo(clear_state_.mc) & 0xFFFFFFFCu);
  write(kRlcCsibLength, dwords);
  write(kRlcSrmCntl, read(kRlcSrmCntl) | 0x3);
  return Error::None;
}

void AmdGfx11Rings::select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  // soc21_grbm_select: which ME's, pipe's, queue's and VMID's banked registers the following accesses reach.
  write(kGrbmGfxCntl, (pipe & 0x3) | (me & 0x3) << 2 | (vmid & 0xF) << 4 | (queue & 0x7) << 8);
}

void AmdGfx11Rings::init_constants() {
  // gfx_v11_0_init_golden_registers (golden_settings_gc_11_0: TCP_CNTL bit 29), then gfx_v11_0_constants_init without its reads (the render backend
  // and CU masks, which only fill amdgpu's tables).
  write(kTcpCntl, read(kTcpCntl) | 0x20000000u);
  write(kGrbmCntl, set_field(read(kGrbmCntl), 0xFF, 0, 0xFF));                       // READ_TIMEOUT
  write(kDbRingControl, set_field(read(kDbRingControl), 0x3, 0, kGfxPipes > 1 ? 0 : 1));   // COUNTER_CONTROL: occlusion counters split between pipes
  // SH_MEM for VMID 0 and the graphics VMIDs (the private and shared apertures at 0x1000 and 0x2000 << 48, gmc_v11_0), then the compute VMIDs 8-15
  // (gfx_v11_0_init_compute_vmid: LDS at 1, scratch at 2) with no GDS, GWS or OA, and graphics VMIDs 1-15 without them too (gfx_v11_0_init_gds_vmid).
  constexpr uint32_t kShMemConfig = 3u << 2 | 3u << 14;   // DEFAULT_SH_MEM_CONFIG: 64-bit addresses, unaligned, INITIAL_INST_PREFETCH 3
  constexpr uint32_t kFirstComputeVmid = 8;
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    select(0, 0, 0, vmid);
    write(kShMemConfigReg, kShMemConfig);
    if (vmid != 0) write(kShMemBases, vmid >= kFirstComputeVmid ? (1u << 16 | 2u) : (0x2000u << 16 | 0x1000u));
  }
  select(0, 0, 0, 0);
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    write(Reg{kGdsVmid0Base.segment, kGdsVmid0Base.offset + 2 * vmid}, 0);
    write(Reg{kGdsVmid0Size.segment, kGdsVmid0Size.offset + 2 * vmid}, 0);
    write(Reg{kGdsGwsVmid0.segment, kGdsGwsVmid0.offset + vmid}, 0);
    write(Reg{kGdsOaVmid0.segment, kGdsOaVmid0.offset + vmid}, 0);
  }
}

bool AmdGfx11Rings::allocate_ring(Ring& ring, uint32_t bytes, uint64_t rptr_slot, uint64_t wptr_slot) {
  ring.buffer = memory_.allocate(bytes, 4096);
  if (!ring.buffer.valid()) [[unlikely]] return false;
  memory_.fill(ring.buffer, 0, ring.buffer.bytes, 0);
  ring.mask = bytes / 4 - 1;
  ring.wptr = 0;
  ring.rptr_slot = rptr_slot;
  ring.wptr_slot = wptr_slot;
  ring.way = Status::Kick::None;
  return true;
}

bool AmdGfx11Rings::allocate_page(AmdCarveOut::Block& block, uint32_t bytes) {
  block = memory_.allocate(bytes, 4096);
  if (!block.valid()) [[unlikely]] return false;
  memory_.fill(block, 0, block.bytes, 0);
  return true;
}

void AmdGfx11Rings::init_compute_mqd(Ring& r, const AmdCarveOut::Block& eop_block, bool active) {
  // gfx_v11_0_compute_mqd_init for a kernel queue with its doorbell on; only the KIQ is active from the start (MAP_QUEUES activates the others).
  using M = ComputeMqd;
  auto put = [&](uint32_t field, uint32_t value) { memory_.write32(r.mqd, uint64_t{field} * 4, value); };
  const uint64_t eop = eop_block.mc >> 8, ring = r.buffer.mc >> 8, mqd = r.mqd.mc;
  const uint64_t rptr = writeback_.mc + r.rptr_slot, wptr = writeback_.mc + r.wptr_slot;
  put(M::kHeader, 0xC0310800u);
  put(M::kPipelinestatEnable, 1);
  put(M::kStaticThreadMgmtSe0, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe1, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe2, 0xFFFFFFFFu);
  put(M::kStaticThreadMgmtSe3, 0xFFFFFFFFu);
  put(M::kMiscReserved, 7);
  put(M::kEopBaseLo, lo(eop));
  put(M::kEopBaseHi, hi(eop));
  put(M::kEopControl, set_field(0x6, 0x3F, 0, log2_of(kEopBytes / 4) - 1));   // EOP_SIZE: 2^(n+1) dwords
  const uint32_t doorbell = set_field(0, 0x0FFFFFFC, 2, r.doorbell) | 1u << 30;   // DOORBELL_OFFSET, DOORBELL_EN (SOURCE and HIT 0)
  put(M::kDoorbellControl, doorbell);
  put(M::kDequeueRequest, 0);
  put(M::kPqRptr, 0);
  put(M::kPqWptrLo, 0);
  put(M::kPqWptrHi, 0);
  put(M::kMqdBaseLo, lo(mqd) & 0xFFFFFFFCu);
  put(M::kMqdBaseHi, hi(mqd));
  put(M::kMqdControl, 0x100);   // CP_MQD_CONTROL's default, VMID 0
  put(M::kPqBaseLo, lo(ring));
  put(M::kPqBaseHi, hi(ring));
  uint32_t control = set_field(0x00308509u, 0x3F, 0, log2_of(static_cast<uint32_t>(r.buffer.bytes) / 4) - 1);   // QUEUE_SIZE
  control = set_field(control, 0x3F00, 8, log2_of(4096 / 4) - 1);                          // RPTR_BLOCK_SIZE: a GPU page
  control |= 1u << 28 | 1u << 30 | 1u << 31;                                               // UNORD_DISPATCH, PRIV_STATE, KMD_QUEUE
  control &= ~(1u << 29);                                                                  // TUNNEL_DISPATCH off
  put(M::kPqControl, control);
  put(M::kRptrReportLo, lo(rptr) & 0xFFFFFFFCu);
  put(M::kRptrReportHi, hi(rptr) & 0xFFFF);
  put(M::kWptrPollLo, lo(wptr) & 0xFFFFFFFCu);
  put(M::kWptrPollHi, hi(wptr) & 0xFFFF);
  put(M::kVmid, 0);
  put(M::kPersistentState, set_field(0x0BE05501u, 0x3FF00, 8, 0x55));   // PRELOAD_SIZE
  put(M::kIbControl, set_field(0x00300000u, 0x300000, 20, 3));          // MIN_IB_AVAIL_SIZE
  put(M::kPipePriority, 0);
  put(M::kQueuePriority, 0);
  put(M::kQuantum, 1u | 1u << 4 | 1u << 8);   // QUANTUM_EN, QUANTUM_SCALE, QUANTUM_DURATION 1
  put(M::kActive, active ? 1 : 0);
}

void AmdGfx11Rings::init_hqd_registers(const Ring& ring, bool first) {
  // gfx_v11_0_kiq_init_register, with the queue selected: the MQD's values into the HQD registers.
  using M = ComputeMqd;
  auto get = [&](uint32_t field) { return memory_.read32(ring.mqd, uint64_t{field} * 4); };
  if (first) write(kCpPqWptrPollCntl, read(kCpPqWptrPollCntl) & ~0x80000000u);   // polling off
  write(kCpHqdEopBaseAddr, get(M::kEopBaseLo));
  write(kCpHqdEopBaseAddrHi, get(M::kEopBaseHi));
  write(kCpHqdEopControl, get(M::kEopControl));
  write(kCpHqdPqDoorbellControl, get(M::kDoorbellControl));
  if (read(kCpHqdActive) & 1) {   // (left active by an earlier run: dequeue it first)
    write(kCpHqdDequeueRequest, 1);
    (void)poll(kTimeoutUs, [&] { return (read(kCpHqdActive) & 1) == 0; });
    write(kCpHqdDequeueRequest, get(M::kDequeueRequest));
    write(kCpHqdPqRptr, get(M::kPqRptr));
    write(kCpHqdPqWptrLo, get(M::kPqWptrLo));
    write(kCpHqdPqWptrHi, get(M::kPqWptrHi));
  }
  write(kCpMqdBaseAddr, get(M::kMqdBaseLo));
  write(kCpMqdBaseAddrHi, get(M::kMqdBaseHi));
  write(kCpMqdControl, get(M::kMqdControl));
  write(kCpHqdPqBase, get(M::kPqBaseLo));
  write(kCpHqdPqBaseHi, get(M::kPqBaseHi));
  write(kCpHqdPqControl, get(M::kPqControl));
  write(kCpHqdPqRptrReportAddr, get(M::kRptrReportLo));
  write(kCpHqdPqRptrReportAddrHi, get(M::kRptrReportHi));
  write(kCpHqdPqWptrPollAddr, get(M::kWptrPollLo));
  write(kCpHqdPqWptrPollAddrHi, get(M::kWptrPollHi));
  write(kCpMecDoorbellRangeLower, kMecDoorbellRangeLower);
  write(kCpMecDoorbellRangeUpper, kMecDoorbellRangeUpper);
  write(kCpHqdPqDoorbellControl, get(M::kDoorbellControl));
  write(kCpHqdPqWptrLo, get(M::kPqWptrLo));
  write(kCpHqdPqWptrHi, get(M::kPqWptrHi));
  write(kCpHqdVmid, get(M::kVmid));
  write(kCpHqdPersistentState, get(M::kPersistentState));
  write(kCpHqdActive, get(M::kActive));
  write(kCpPqStatus, read(kCpPqStatus) | 0x2);   // DOORBELL_ENABLE
}

AmdGfx11Rings::Error AmdGfx11Rings::start_kiq() {
  if (kiq_on_ || cp_on_ || !bases_valid()) [[unlikely]] return Error::BadState;
  if (!allocate_writeback()) [[unlikely]] return Error::NoMemory;
  if (!allocate_ring(kiq_, kKiqRingBytes, kKiqRptrSlot, kKiqWptrSlot) || !allocate_page(kiq_.mqd, kMqdBytes) || !allocate_page(kiq_eop_, kEopBytes))
      [[unlikely]]
    return Error::NoMemory;
  kiq_.me = kKiqMe;
  kiq_.pipe = kKiqPipe;
  kiq_.doorbell = kKiqDoorbellIndex;
  init_constants();
  me_cntl_before_ = read(kCpMeCntl);
  cp_stat_before_ = read(kCpStat);

  // gfx_v11_0_cp_resume (async_gfx_ring): the doorbell ranges, then the MEC and the gfx CP unhalted before any queue exists; the CP takes its
  // queues from the KIQ. (gfx_v11_0_cp_gfx_enable waits for CP_STAT to clear and goes on either way.)
  write(kCpRbDoorbellRangeLower, kGfxDoorbellRangeLower);
  write(kCpRbDoorbellRangeUpper, kGfxDoorbellRangeUpper);
  write(kCpMecDoorbellRangeLower, kMecDoorbellRangeLower);
  write(kCpMecDoorbellRangeUpper, kMecDoorbellRangeUpper);
  write(kCpMecCntl, read(kCpMecCntl) & ~(kMecMe1Halt | kMecMe2Halt));
  (void)poll(50, [] { return false; });   // udelay(50)
  write(kCpMeCntl, read(kCpMeCntl) & ~(1u << 26 | 1u << 28));   // PFP_HALT, ME_HALT
  cp_on_ = true;
  (void)poll(kTimeoutUs, [&] { return read(kCpStat) == 0; });
  cp_stat_started_ = read(kCpStat);

  // gfx_v11_0_kiq_setting: tell the RLC which queue is the KIQ; then gfx_v11_0_kiq_init_queue.
  write(kRlcCpSchedulers, ((read(kRlcCpSchedulers) & 0xFFFFFF00u) | kKiqMe << 5 | kKiqPipe << 3 | kKiqQueue) | 0x80);
  init_compute_mqd(kiq_, kiq_eop_, true);
  select(kKiqMe, kKiqPipe, kKiqQueue, 0);
  init_hqd_registers(kiq_, true);
  select(0, 0, 0, 0);
  kiq_on_ = true;

  // amdgpu_gfx_enable_kcq's SET_RESOURCES with no compute queue for the KIQ to manage (VMID mask 0, unmap latency 0xA, queue type KIQ, no
  // cleaner shader): the compute queue is loaded through its registers (see start_compute).
  emit(kiq_, packet3(kOpSetResources, 6));
  emit(kiq_, 0u | 0xAu << 16 | 0u << 29);
  for (int i = 0; i < 6; ++i) emit(kiq_, 0);
  commit(kiq_);
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::kiq_round(Status* s) {
  const uint64_t began = now();
  write(kScratchReg0, kTestSeed);
  // gfx_v11_0_ring_emit_wreg on the KIQ: WRITE_DATA to a register, its absolute dword offset.
  emit(kiq_, packet3(kOpWriteData, 3));
  emit(kiq_, kKiqWriteDataControl);
  emit(kiq_, address(kScratchReg0));
  emit(kiq_, 0);
  emit(kiq_, kTestValue);
  commit(kiq_);
  s->kick = settle(kiq_, [&] { return read(kScratchReg0) == kTestValue; });
  dump_mec(s);
  s->value = read(kScratchReg0);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  s->written_back = memory_.read32(writeback_, kiq_.rptr_slot);
  return s->kick != Status::Kick::None ? Error::None : Error::Timeout;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_kiq(Status* s) {
  if (!kiq_on_) [[unlikely]] return Error::BadState;
  return kiq_round(s);
}

void AmdGfx11Rings::init_gfx_mqd(Ring& ring) {
  // gfx_v11_0_gfx_mqd_init: a kernel queue at normal priority, its doorbell on; amdgpu marks it active, and MAP_QUEUES loads it.
  using M = GfxMqd;
  auto put = [&](uint32_t field, uint32_t value) { memory_.write32(ring.mqd, uint64_t{field} * 4, value); };
  const uint64_t base = ring.buffer.mc >> 8, mqd = ring.mqd.mc;
  const uint64_t rptr = writeback_.mc + ring.rptr_slot, wptr = writeback_.mc + ring.wptr_slot;
  put(M::kWptr, 0);
  put(M::kWptrHi, 0);
  put(M::kMqdBase, lo(mqd) & 0xFFFFFFFCu);
  put(M::kMqdBaseHi, hi(mqd));
  put(M::kMqdControl, 0x100);   // CP_GFX_MQD_CONTROL: VMID 0, PRIV_STATE, cache policy 0
  put(M::kVmid, 0);
  put(M::kQueuePriority, 0);
  put(M::kQuantum, 0xA01);      // the default, QUANTUM_EN
  put(M::kBase, lo(base));
  put(M::kBaseHi, hi(base));
  put(M::kRptrAddr, lo(rptr) & 0xFFFFFFFCu);
  put(M::kRptrAddrHi, hi(rptr) & 0xFFFF);
  put(M::kWptrPollLo, lo(wptr) & 0xFFFFFFFCu);
  put(M::kWptrPollHi, hi(wptr) & 0xFFFF);
  const uint32_t bufsz = log2_of(kGfxRingBytes / 4) - 1;
  uint32_t cntl = set_field(0x00A00000u, 0x3F, 0, bufsz);   // RB_BUFSZ
  cntl = set_field(cntl, 0x3F00, 8, bufsz - 2);              // RB_BLKSZ
  cntl |= 1u << 29;                                          // KMD_QUEUE
  put(M::kCntl, cntl);
  put(M::kDoorbellControl, set_field(0, 0x0FFFFFFC, 2, ring.doorbell) | 1u << 30);
  put(M::kRptr, 0);
  put(M::kActive, 1);
}

void AmdGfx11Rings::map_queue(const Ring& ring) {
  // gfx11_kiq_map_queues for a gfx ring: queue 0 of its pipe on ME 0, engine 4, one queue.
  const uint64_t mqd = ring.mqd.mc, wptr = writeback_.mc + ring.wptr_slot;
  emit(kiq_, packet3(kOpMapQueues, 5));
  emit(kiq_, 0u << 13 | ring.pipe << 16 | ring.me << 18 | kGfxEngineSel << 26 | 1u << 29);
  emit(kiq_, ring.doorbell << 2);
  emit(kiq_, lo(mqd));
  emit(kiq_, hi(mqd));
  emit(kiq_, lo(wptr));
  emit(kiq_, hi(wptr));
}

void AmdGfx11Rings::unmap_queue(const Ring& ring) {
  // gfx11_kiq_unmap_queues with PREEMPT_QUEUES (action 0).
  emit(kiq_, packet3(kOpUnmapQueues, 4));
  emit(kiq_, 0u | kGfxEngineSel << 26 | 1u << 29);
  emit(kiq_, ring.doorbell << 2);
  emit(kiq_, 0);
  emit(kiq_, 0);
  emit(kiq_, 0);
}

AmdGfx11Rings::Error AmdGfx11Rings::start_gfx() {
  if (gfx_on_ || !kiq_on_ || kiq_.way == Status::Kick::None) [[unlikely]] return Error::BadState;
  if (!allocate_ring(gfx_, kGfxRingBytes, kGfxRptrSlot, kGfxWptrSlot) || !allocate_ring(gfx1_, kGfxRingBytes, kGfx1RptrSlot, kGfx1WptrSlot) ||
      !allocate_page(gfx_.mqd, kMqdBytes) || !allocate_page(gfx1_.mqd, kMqdBytes)) [[unlikely]]
    return Error::NoMemory;
  gfx_.pipe = 0;
  gfx_.doorbell = kGfxDoorbellIndex;
  gfx1_.pipe = 1;
  gfx1_.doorbell = kGfx1DoorbellIndex;

  // gfx_v11_0_cp_async_gfx_ring_resume: the MQDs, then amdgpu_gfx_enable_kgq: MAP_QUEUES for both and a KIQ ring test so they are mapped.
  init_gfx_mqd(gfx_);
  init_gfx_mqd(gfx1_);
  map_queue(gfx_);
  map_queue(gfx1_);
  Status mapped;
  const Error e = kiq_round(&mapped);
  if (e != Error::None) [[unlikely]] return e;
  gfx_on_ = true;

  // gfx_v11_0_cp_gfx_start: the contexts, the clear state through ring 0, and CLEAR_STATE alone through ring 1.
  write(kCpMaxContext, kMaxHwContexts - 1);
  write(kCpDeviceId, 1);
  emit_clear_state(address(kPaScTileSteeringOverride), [&](uint32_t dword) { emit(gfx_, dword); });
  commit(gfx_);
  emit(gfx1_, packet3(kClearState, 0));
  emit(gfx1_, 0);
  commit(gfx1_);
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_gfx(Status* s) {
  if (!gfx_on_) [[unlikely]] return Error::BadState;
  const uint64_t began = now();
  write(kScratchReg0, kTestSeed);
  emit(gfx_, packet3(kSetUconfigReg, 1));
  emit(gfx_, address(kScratchReg0) - kSetUconfigRegStart);
  emit(gfx_, kTestValue);
  commit(gfx_);
  s->kick = settle(gfx_, [&] { return read(kScratchReg0) == kTestValue; });
  dump_cp(s);
  s->value = read(kScratchReg0);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  select(0, 0, 0, 0);
  s->rptr = read(kCpGfxHqdRptr);
  s->wptr = read(kCpGfxHqdWptr);
  s->written_back = memory_.read32(writeback_, kGfxRptrSlot);
  return s->kick != Status::Kick::None ? Error::None : Error::Timeout;
}

void AmdGfx11Rings::dump_compute_hqd(Status* s) {
  select(kComputeMe, kComputePipe, kComputeQueue, 0);
  s->q_active = read(kCpHqdActive);
  s->q_base = read(kCpHqdPqBase);
  s->q_control = read(kCpHqdPqControl);
  s->q_mqd = read(kCpMqdBaseAddr);
  s->q_dequeue = read(kCpHqdDequeueRequest);
  s->q_rptr = read(kCpHqdPqRptr);
  s->q_wptr = read(kCpHqdPqWptrLo);
  select(0, 0, 0, 0);
}

AmdGfx11Rings::Error AmdGfx11Rings::start_compute(Status* loaded) {
  if (compute_on_ || !kiq_on_) [[unlikely]] return Error::BadState;
  if (!allocate_ring(compute_, kComputeRingBytes, kComputeRptrSlot, kComputeWptrSlot) || !allocate_page(compute_.mqd, kMqdBytes) ||
      !allocate_page(compute_eop_, kEopBytes) || !allocate_page(ib_, 4096) || !allocate_page(shader_, 4096) || !allocate_page(output_, 4096))
      [[unlikely]]
    return Error::NoMemory;
  compute_.me = kComputeMe;
  compute_.pipe = kComputePipe;
  compute_.doorbell = kComputeDoorbellIndex;
  // The queue is loaded through its HQD registers, as the KIQ is (gfx_v11_0_compute_mqd_init, active, then gfx_v11_0_kiq_init_register with
  // its queue selected), not with the KIQ's MAP_QUEUES. On graphics 11.5.1 the MEC's KIQ stops for good at a compute MAP_QUEUES, before or
  // after mapping the gfx queues (the Framework Desktop, four runs), though the packet and the MQD are amdgpu's; amdgpu never sends it on
  // graphics 11, where amdgpu_gfx_enable_kcq has the MES map compute queues.
  init_compute_mqd(compute_, compute_eop_, true);
  select(kComputeMe, kComputePipe, kComputeQueue, 0);
  init_hqd_registers(compute_, false);
  select(0, 0, 0, 0);
  dump_compute_hqd(loaded);
  compute_on_ = true;
  if (loaded->q_active & 1) return Error::None;
  return Error::Timeout;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_compute(Status* s) {
  if (!compute_on_) [[unlikely]] return Error::BadState;
  // gfx_v11_0_ring_test_ring on a compute ring: SET_UCONFIG_REG, as on gfx.
  const uint64_t began = now();
  write(kScratchReg0, kTestSeed);
  emit(compute_, packet3(kSetUconfigReg, 1));
  emit(compute_, address(kScratchReg0) - kSetUconfigRegStart);
  emit(compute_, kTestValue);
  commit(compute_);
  s->kick = settle(compute_, [&] { return read(kScratchReg0) == kTestValue; });
  dump_mec(s);
  select(kComputeMe, kComputePipe, kComputeQueue, 0);
  s->hqd_active = read(kCpHqdActive);
  s->rptr = read(kCpHqdPqRptr);
  s->wptr = read(kCpHqdPqWptrLo);
  s->doorbell_control = read(kCpHqdPqDoorbellControl);
  select(0, 0, 0, 0);
  s->value = read(kScratchReg0);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  s->written_back = memory_.read32(writeback_, compute_.rptr_slot);
  return s->kick != Status::Kick::None ? Error::None : Error::Timeout;
}

void AmdGfx11Rings::submit_ib(const AmdCarveOut::Block& ib, uint32_t dwords, uint32_t sequence) {
  // gfx_v11_0_emit_mem_sync: invalidate and write back every cache level before the IB reads memory.
  constexpr uint32_t kGcrCntl = 1u << 14 | 1u << 15 | 1u << 5 | 1u << 4 | 1u << 9 | 1u << 8 | 1u << 7 | 1u << 0;   // GL2 INV/WB, GLM INV/WB, GL1, GLV, GLK, GLI
  emit(compute_, packet3(kOpAcquireMem, 6));
  emit(compute_, 0);             // CP_COHER_CNTL
  emit(compute_, 0xFFFFFFFFu);   // CP_COHER_SIZE
  emit(compute_, 0x00FFFFFFu);   // CP_COHER_SIZE_HI
  emit(compute_, 0);             // CP_COHER_BASE
  emit(compute_, 0);             // CP_COHER_BASE_HI
  emit(compute_, 0x0000000Au);   // POLL_INTERVAL
  emit(compute_, kGcrCntl);
  // gfx_v11_0_ring_emit_ib_compute: VMID 0.
  emit(compute_, packet3(kOpIndirectBuffer, 2));
  emit(compute_, lo(ib.mc) & 0xFFFFFFFCu);
  emit(compute_, hi(ib.mc));
  emit(compute_, 1u << 23 | dwords);   // INDIRECT_BUFFER_VALID, length
  // gfx_v11_0_ring_emit_fence, 32-bit, no interrupt: CACHE_FLUSH_AND_INV_TS_EVENT at the end of the pipe, GL2 and GLM written back.
  constexpr uint32_t kCacheFlushAndInvTsEvent = 0x14;
  emit(compute_, packet3(kOpReleaseMem, 6));
  emit(compute_, 1u << 22 | 1u << 21 | 1u << 13 | 1u << 12 | 3u << 25 | kCacheFlushAndInvTsEvent | 5u << 8);
  emit(compute_, 1u << 29);   // DATA_SEL: the low 32 bits of the sequence
  const uint64_t fence = writeback_.mc + kFenceSlot;
  emit(compute_, lo(fence));
  emit(compute_, hi(fence));
  emit(compute_, sequence);
  emit(compute_, 0);
  emit(compute_, 0);
  commit(compute_);
}

AmdGfx11Rings::Error AmdGfx11Rings::test_ib(Status* s) {
  if (!compute_on_) [[unlikely]] return Error::BadState;
  // gfx_v11_0_ring_test_ib: WRITE_DATA to memory (DST_SEL 5, WR_CONFIRM) inside the IB.
  const uint64_t began = now();
  const uint64_t target = writeback_.mc + kIbTestSlot;
  memory_.write32(writeback_, kIbTestSlot, kTestSeed);
  const uint32_t ib[] = {packet3(kOpWriteData, 3), 5u << 8 | 1u << 20, lo(target), hi(target), kTestValue};
  uint64_t offset = 0;
  for (uint32_t dword : ib) {
    memory_.write32(ib_, offset, dword);
    offset += 4;
  }
  const uint32_t sequence = ++fence_sequence_;
  submit_ib(ib_, sizeof(ib) / 4, sequence);
  // (GRBM_STATUS is read on every round too: the last one read is reported.)
  const bool done = poll(kTimeoutUs, [&] {
    s->grbm_status = read(kGrbmStatus);
    return memory_.read32(writeback_, kFenceSlot) == sequence;
  });
  s->kick = done ? compute_.way : Status::Kick::None;
  s->fence = memory_.read32(writeback_, kFenceSlot);
  s->value = memory_.read32(writeback_, kIbTestSlot);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  s->written_back = memory_.read32(writeback_, compute_.rptr_slot);
  s->wptr = lo(compute_.wptr);
  return done && s->value == kTestValue ? Error::None : Error::Timeout;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_dispatch(Status* s) {
  if (!compute_on_) [[unlikely]] return Error::BadState;
  const uint64_t began = now();
  uint64_t offset = 0;
  for (uint32_t dword : kTestShader) {
    memory_.write32(shader_, offset, dword);
    offset += 4;
  }
  constexpr uint32_t kOutputs = kDispatchGroups * kDispatchThreads;
  static_assert(kOutputs * 4 <= 4096, "the output fits its page");
  memory_.fill(output_, 0, kOutputs * 4, 0xCD);
  // The dispatch's state through SET_SH_REG, as radeonsi sets it for a compute shader on graphics 11 (no scratch, no LDS, no limits), then
  // DISPATCH_DIRECT for 4 x 1 x 1 workgroups.
  uint32_t ib[64];
  uint32_t n = 0;
  auto sh = [&](Reg r, uint32_t value) {
    ib[n++] = packet3(kOpSetShReg, 1);
    ib[n++] = address(r) - kSetShRegStart;
    ib[n++] = value;
  };
  const uint64_t program = shader_.mc >> 8;
  sh(kComputePgmLo, lo(program));
  sh(kComputePgmHi, hi(program));
  sh(kComputePgmRsrc1, kDispatchRsrc1);
  sh(kComputePgmRsrc2, kDispatchRsrc2);
  sh(kComputePgmRsrc3, 0);
  sh(kComputeResourceLimits, 0);
  sh(kComputeTmpringSize, 0);
  sh(kComputeNumThreadX, kDispatchThreads);
  sh(kComputeNumThreadY, 1);
  sh(kComputeNumThreadZ, 1);
  sh(kComputeUserData0, lo(output_.mc));
  sh(Reg{kComputeUserData0.segment, kComputeUserData0.offset + 1}, hi(output_.mc));
  sh(Reg{kComputeUserData0.segment, kComputeUserData0.offset + 2}, kDispatchSeed);
  ib[n++] = packet3(kOpDispatchDirect, 3);
  ib[n++] = kDispatchGroups;
  ib[n++] = 1;
  ib[n++] = 1;
  ib[n++] = kDispatchInitiator;
  offset = 0;
  for (uint32_t i = 0; i < n; ++i) {
    memory_.write32(ib_, offset, ib[i]);
    offset += 4;
  }
  const uint32_t sequence = ++fence_sequence_;
  submit_ib(ib_, n, sequence);
  // (GRBM_STATUS is read on every round too: the last one read is reported.)
  const bool done = poll(kTimeoutUs, [&] {
    s->grbm_status = read(kGrbmStatus);
    return memory_.read32(writeback_, kFenceSlot) == sequence;
  });
  s->kick = done ? compute_.way : Status::Kick::None;
  s->fence = memory_.read32(writeback_, kFenceSlot);
  s->mismatches = 0;
  for (uint32_t g = 0; g < kOutputs; ++g) {
    const bool wrong = memory_.read32(output_, uint64_t{g} * 4) != dispatch_value(g);
    if (wrong && s->mismatches == 0) s->first_mismatch = g;
    s->mismatches += wrong;
  }
  s->value = memory_.read32(output_, 0);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  s->written_back = memory_.read32(writeback_, compute_.rptr_slot);
  s->wptr = lo(compute_.wptr);
  dump_mec(s);
  if (!done) [[unlikely]] return Error::Timeout;
  return s->mismatches == 0 ? Error::None : Error::BadState;
}

AmdGfx11Rings::Error AmdGfx11Rings::start_sdma() {
  if (sdma_on_ || !bases_valid()) [[unlikely]] return Error::BadState;
  if (!allocate_writeback()) [[unlikely]] return Error::NoMemory;
  sdma_.buffer = memory_.allocate(kSdmaRingBytes, 4096);
  if (!sdma_.buffer.valid()) [[unlikely]] return Error::NoMemory;
  memory_.fill(sdma_.buffer, 0, sdma_.buffer.bytes, 0);
  sdma_.mask = kSdmaRingBytes / 4 - 1;
  sdma_.wptr = 0;
  const uint64_t rptr = writeback_.mc + kSdmaRptrSlot, wptr = writeback_.mc + kSdmaWptrSlot;

  // sdma_v6_0_start: the engine unhalted (sdma_v6_0_enable), then sdma_v6_0_gfx_resume_instance for instance 0. (The context-empty interrupt amdgpu
  // turns on here is left off: nothing handles interrupts yet, and the ring does not need it.)
  write(kSdmaF32Cntl, set_field(read(kSdmaF32Cntl), 0x1, 0, 0));
  write(kSdmaSemWaitFailTimerCntl, 0);
  uint32_t cntl = read(kSdmaRbCntl);
  cntl = set_field(cntl, 0x3E, 1, log2_of(kSdmaRingBytes / 4));   // RB_SIZE (dwords, log2)
  cntl = set_field(cntl, 1u << 23, 23, 1);                         // RB_PRIV
  write(kSdmaRbCntl, cntl);
  write(kSdmaRbRptr, 0);
  write(kSdmaRbRptrHi, 0);
  write(kSdmaRbWptr, 0);
  write(kSdmaRbWptrHi, 0);
  write(kSdmaWptrPollAddrLo, lo(wptr));
  write(kSdmaWptrPollAddrHi, hi(wptr));
  write(kSdmaRbRptrAddrHi, hi(rptr));
  write(kSdmaRbRptrAddrLo, lo(rptr) & 0xFFFFFFFCu);
  cntl = set_field(cntl, 1u << 12, 12, 1);   // RPTR_WRITEBACK_ENABLE
  cntl = set_field(cntl, 1u << 8, 8, 0);     // WPTR_POLL_ENABLE
  cntl = set_field(cntl, 1u << 11, 11, 1);   // F32_WPTR_POLL_ENABLE
  write(kSdmaRbBase, static_cast<uint32_t>(sdma_.buffer.mc >> 8));
  write(kSdmaRbBaseHi, static_cast<uint32_t>(sdma_.buffer.mc >> 40));
  write(kSdmaMinorPtrUpdate, 1);
  write(kSdmaRbWptr, 0);
  write(kSdmaRbWptrHi, 0);
  write(kSdmaDoorbell, set_field(read(kSdmaDoorbell), 1u << 28, 28, 0));   // no doorbell
  write(kSdmaMinorPtrUpdate, 0);
  write(kSdmaWatchdogCntl, set_field(read(kSdmaWatchdogCntl), 0xFF, 0, 1));   // QUEUE_HANG_COUNT: usec_timeout / 100 ms, at least 1
  uint32_t t = read(kSdmaUtcl1Cntl);
  t = set_field(t, 0x600, 9, 3);   // RESP_MODE
  t = set_field(t, 0x1F, 0, 9);    // REDO_DELAY
  write(kSdmaUtcl1Cntl, t);
  t = read(kSdmaUtcl1Page) & 0xFF0FFF;
  t |= kSdmaReadPolicy << 12 | kSdmaWritePolicy << 14 | kSdmaLlcNoalloc;
  write(kSdmaUtcl1Page, t);
  t = read(kSdmaF32Cntl);
  t = set_field(t, 0x1, 0, 0);          // HALT
  t = set_field(t, 1u << 13, 13, 0);    // TH1_RESET
  write(kSdmaF32Cntl, t);
  write(kSdmaRbCntl, set_field(cntl, 0x1, 0, 1));            // RB_ENABLE
  write(kSdmaIbCntl, set_field(read(kSdmaIbCntl), 0x1, 0, 1));   // IB_ENABLE
  sdma_on_ = true;
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_sdma(Status* s) {
  if (!sdma_on_) [[unlikely]] return Error::BadState;
  const uint64_t began = now();
  memory_.write32(writeback_, kSdmaTestSlot, kTestSeed);
  const uint64_t target = writeback_.mc + kSdmaTestSlot;
  emit(sdma_, kSdmaOpWrite | kSdmaSubopWriteLinear << 8);
  emit(sdma_, lo(target));
  emit(sdma_, hi(target));
  emit(sdma_, 0);   // COUNT: one dword (count - 1)
  emit(sdma_, kTestValue);
  commit_sdma();
  // (SDMA's status is read on every round too: the last one read is reported.)
  auto passed = [&] {
    s->sdma_status = read(kSdmaStatus);
    return memory_.read32(writeback_, kSdmaTestSlot) == kTestValue;
  };
  bool done = poll(kTimeoutUs, passed);
  s->kick = done ? Status::Kick::Register : Status::Kick::None;
  if (!done && doorbells_.valid()) {
    ring_sdma_doorbell();
    done = poll(kTimeoutUs, passed);
    s->kick = done ? Status::Kick::Doorbell : Status::Kick::None;
  }
  s->value = memory_.read32(writeback_, kSdmaTestSlot);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->rptr = read(kSdmaRbRptr) >> 2;
  s->wptr = read(kSdmaRbWptr) >> 2;
  s->written_back = memory_.read32(writeback_, kSdmaRptrSlot) >> 2;
  return done ? Error::None : Error::Timeout;
}

void AmdGfx11Rings::stop() {
  if (sdma_on_) {
    // sdma_v6_0_gfx_stop, then the engine halted.
    write(kSdmaRbCntl, set_field(read(kSdmaRbCntl), 0x1, 0, 0));
    write(kSdmaIbCntl, set_field(read(kSdmaIbCntl), 0x1, 0, 0));
    write(kSdmaF32Cntl, set_field(read(kSdmaF32Cntl), 0x1, 0, 1));
    sdma_on_ = false;
  }
  if (compute_on_) {
    // The compute queue was loaded through its registers, so it is dequeued through them (gfx_v11_0_kiq_init_register's dequeue).
    select(kComputeMe, kComputePipe, kComputeQueue, 0);
    write(kCpHqdDequeueRequest, 1);
    (void)poll(kTimeoutUs, [&] { return (read(kCpHqdActive) & 1) == 0; });
    write(kCpHqdDequeueRequest, 0);
    select(0, 0, 0, 0);
  }
  if (gfx_on_ && kiq_on_) {
    // amdgpu_gfx_disable_kgq: both queues preempted and unmapped, then a KIQ ring test so that they are gone before the CP halts.
    unmap_queue(gfx_);
    unmap_queue(gfx1_);
    Status ignored;
    (void)kiq_round(&ignored);
  }
  gfx_on_ = false;
  compute_on_ = false;
  kiq_on_ = false;
  if (cp_on_) {
    // gfx_v11_0_cp_enable(false): the ME and PFP halted (waiting for CP_STAT to clear), then the MEC's two micro-engines.
    write(kCpMeCntl, read(kCpMeCntl) | 1u << 26 | 1u << 28);
    (void)poll(kTimeoutUs, [&] { return read(kCpStat) == 0; });
    write(kCpMecCntl, read(kCpMecCntl) | kMecMe1Halt | kMecMe2Halt);
    cp_on_ = false;
  }
}

}  // namespace hardware
