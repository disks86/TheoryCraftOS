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
constexpr uint64_t kGfxRptrSlot = 0, kGfxWptrSlot = 8, kSdmaRptrSlot = 16, kSdmaWptrSlot = 24, kSdmaTestSlot = 32, kGfx1RptrSlot = 40, kGfx1WptrSlot = 48;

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
  // The highest registers used in each segment: CP_RB_ACTIVE in the first, SDMA0_F32_CNTL in the second.
  if (b_.gc0 + kCpRbActive.offset >= bar_dwords_ || b_.gc1 + kSdmaF32Cntl.offset >= bar_dwords_) [[unlikely]] return false;
  // Packets name SCRATCH_REG0 from 0xc000 and PA_SC_TILE_STEERING_OVERRIDE from 0xa000, so both must lie above those starts.
  return address(kScratchReg0) >= kSetUconfigRegStart && address(kPaScTileSteeringOverride) >= kSetContextRegStart;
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

void AmdGfx11Rings::commit_gfx(Ring& ring, Reg wptr_lo, Reg wptr_hi) {
  // amdgpu_ring_pad_to_align with the gfx ring's NOP, then gfx_v11_0_ring_set_wptr_gfx without a doorbell (the write pointer in dwords).
  const uint32_t pad = (kGfxAlignMask + 1 - (ring.wptr & kGfxAlignMask)) & kGfxAlignMask;
  for (uint32_t i = 0; i < pad; ++i) emit(ring, kGfxNop);
  memory_.write32(writeback_, ring.wptr_slot, lo(ring.wptr));
  memory_.write32(writeback_, ring.wptr_slot + 4, hi(ring.wptr));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the ring's dwords before the pointer that publishes them (amdgpu's mb())
  write(wptr_lo, lo(ring.wptr));
  write(wptr_hi, hi(ring.wptr));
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

void AmdGfx11Rings::ring_gfx_doorbell() {
  // gfx_v11_0_cp_gfx_set_doorbell: the doorbell on, at the ring's index, and the CP's range starting there; then the write pointer through it
  // (gfx_v11_0_ring_set_wptr_gfx: the 64-bit dword count).
  write(kCpRbDoorbellControl, set_field(set_field(read(kCpRbDoorbellControl), 0x0FFFFFFC, 2, kGfxDoorbellIndex), 1u << 30, 30, 1));
  write(kCpRbDoorbellRangeLower, set_field(0, 0xFFC, 2, kGfxDoorbellIndex));
  write(kCpRbDoorbellRangeUpper, 0xFFC);
  doorbells_.write64(uint64_t{kGfxDoorbellIndex} * 4, gfx_.wptr);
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

void AmdGfx11Rings::select(uint32_t pipe, uint32_t vmid) {
  // soc21_grbm_select(me 0, pipe, queue 0, vmid): which pipe's and VMID's banked registers the following accesses reach.
  write(kGrbmGfxCntl, (pipe & 0x3) | (vmid & 0xF) << 4);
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
    select(0, vmid);
    write(kShMemConfigReg, kShMemConfig);
    if (vmid != 0) write(kShMemBases, vmid >= kFirstComputeVmid ? (1u << 16 | 2u) : (0x2000u << 16 | 0x1000u));
  }
  select(0, 0);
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
  return true;
}

AmdGfx11Rings::Error AmdGfx11Rings::start_gfx() {
  if (gfx_on_ || !bases_valid()) [[unlikely]] return Error::BadState;
  if (!allocate_writeback()) [[unlikely]] return Error::NoMemory;
  if (!allocate_ring(gfx_, kGfxRingBytes, kGfxRptrSlot, kGfxWptrSlot) || !allocate_ring(gfx1_, kGfxRingBytes, kGfx1RptrSlot, kGfx1WptrSlot)) [[unlikely]]
    return Error::NoMemory;
  init_constants();
  me_cntl_before_ = read(kCpMeCntl);
  cp_stat_before_ = read(kCpStat);

  // gfx_v11_0_cp_gfx_resume: ring 0 on pipe 0 and ring 1 on pipe 1 (graphics 11.5 has two gfx pipes with the F32 firmware when TMZ is off, its
  // default). The write-pointer poll address, the active bit's bank and the doorbell control are per pipe (GRBM_GFX_CNTL selects it).
  write(kCpRbWptrDelay, 0);
  write(kCpRbVmid, 0);
  const uint32_t bufsz = log2_of(kGfxRingBytes / 8);
  struct PipeRegs {
    Reg cntl, wptr, wptr_hi, rptr_addr, rptr_addr_hi, base, base_hi, active;
    bool kmd_queue;   // (amdgpu sets KMD_QUEUE on ring 0 only)
  };
  const PipeRegs pipes[kGfxPipes] = {
      {kCpRb0Cntl, kCpRb0Wptr, kCpRb0WptrHi, kCpRb0RptrAddr, kCpRb0RptrAddrHi, kCpRb0Base, kCpRb0BaseHi, kCpRbActive, true},
      {kCpRb1Cntl, kCpRb1Wptr, kCpRb1WptrHi, kCpRb1RptrAddr, kCpRb1RptrAddrHi, kCpRb1Base, kCpRb1BaseHi, kCpRb1Active, false},
  };
  Ring* rings[kGfxPipes] = {&gfx_, &gfx1_};
  for (uint32_t pipe = 0; pipe < kGfxPipes; ++pipe) {
    const PipeRegs& p = pipes[pipe];
    Ring& ring = *rings[pipe];
    select(pipe, 0);
    uint32_t cntl = set_field(0, 0x3F, 0, bufsz);   // RB_BUFSZ
    cntl = set_field(cntl, 0x3F00, 8, bufsz - 2);    // RB_BLKSZ
    if (p.kmd_queue) cntl = set_field(cntl, 1u << 29, 29, 1);
    write(p.cntl, cntl);
    write(p.wptr, 0);
    write(p.wptr_hi, 0);
    const uint64_t rptr = writeback_.mc + ring.rptr_slot, wptr = writeback_.mc + ring.wptr_slot;
    write(p.rptr_addr, lo(rptr) & 0xFFFFFFFCu);
    write(p.rptr_addr_hi, hi(rptr) & 0xFFFF);
    write(kCpRbWptrPollAddrLo, lo(wptr));
    write(kCpRbWptrPollAddrHi, hi(wptr));
    (void)poll(1000, [] { return false; });   // mdelay(1)
    write(p.cntl, cntl);
    const uint64_t base = ring.buffer.mc >> 8;
    write(p.base, lo(base));
    write(p.base_hi, hi(base));
    write(p.active, 1);
    write(kCpRbDoorbellControl, set_field(read(kCpRbDoorbellControl), 1u << 30, 30, 0));   // DOORBELL_EN off: the write pointer goes to the register
  }
  select(0, 0);

  // gfx_v11_0_cp_gfx_start: the contexts, the ME and PFP unhalted (gfx_v11_0_cp_gfx_enable waits for CP_STAT to clear, and goes on either way: the
  // ring test is what decides), the clear state through ring 0, and CLEAR_STATE alone through ring 1.
  write(kCpMaxContext, kMaxHwContexts - 1);
  write(kCpDeviceId, 1);
  write(kCpMeCntl, read(kCpMeCntl) & ~(1u << 26 | 1u << 28));   // PFP_HALT, ME_HALT
  (void)poll(kTimeoutUs, [&] { return read(kCpStat) == 0; });
  cp_stat_started_ = read(kCpStat);
  gfx_on_ = true;
  emit_clear_state(address(kPaScTileSteeringOverride), [&](uint32_t dword) { emit(gfx_, dword); });
  commit_gfx(gfx_, kCpRb0Wptr, kCpRb0WptrHi);
  emit(gfx1_, packet3(kClearState, 0));
  emit(gfx1_, 0);
  commit_gfx(gfx1_, kCpRb1Wptr, kCpRb1WptrHi);
  return Error::None;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_gfx(Status* s) {
  if (!gfx_on_) [[unlikely]] return Error::BadState;
  const uint64_t began = now();
  write(kScratchReg0, kTestSeed);
  emit(gfx_, packet3(kSetUconfigReg, 1));
  emit(gfx_, address(kScratchReg0) - kSetUconfigRegStart);
  emit(gfx_, kTestValue);
  commit_gfx(gfx_, kCpRb0Wptr, kCpRb0WptrHi);
  auto passed = [&] { return read(kScratchReg0) == kTestValue; };
  bool done = poll(kTimeoutUs, passed);
  s->kick = done ? Status::Kick::Register : Status::Kick::None;
  if (!done && doorbells_.valid()) {
    ring_gfx_doorbell();
    done = poll(kTimeoutUs, passed);
    s->kick = done ? Status::Kick::Doorbell : Status::Kick::None;
  }
  dump_cp(s);
  s->value = read(kScratchReg0);
  s->microseconds = now() - began;
  s->grbm_status = read(kGrbmStatus);
  s->cp_stat = read(kCpStat);
  s->rptr = read(kCpRb0Rptr);
  s->wptr = read(kCpRb0Wptr);
  s->written_back = memory_.read32(writeback_, kGfxRptrSlot);
  return done ? Error::None : Error::Timeout;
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
  if (gfx_on_) {
    write(kCpMeCntl, read(kCpMeCntl) | 1u << 26 | 1u << 28);
    (void)poll(kTimeoutUs, [&] { return read(kCpStat) == 0; });
    gfx_on_ = false;
  }
}

}  // namespace hardware
