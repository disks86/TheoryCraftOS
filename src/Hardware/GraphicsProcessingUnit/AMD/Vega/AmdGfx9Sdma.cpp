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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Sdma.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::sdma;

namespace {

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
constexpr bool same(driver::RegisterField a, driver::RegisterField b) { return a.shift == b.shift && a.bits == b.bits; }

// The page queue's registers are the gfx queue's, 0x60 dwords on, with the same fields (Vega.KernelRegisters.md).
static_assert(kSdma0PageRbCntl.offset == kSdma0GfxRbCntl.offset + kSdmaPageRegisterStride);
static_assert(kSdma0PageMinorPtrUpdate.offset == kSdma0GfxMinorPtrUpdate.offset + kSdmaPageRegisterStride);
static_assert(kSdma0PageDoorbellOffset.offset == kSdma0GfxDoorbellOffset.offset + kSdmaPageRegisterStride);
static_assert(kSdma0PageRbWptrPollAddrLo.offset == kSdma0GfxRbWptrPollAddrLo.offset + kSdmaPageRegisterStride);
static_assert(same(kSdma0PageRbCntl_RbSize, kSdma0GfxRbCntl_RbSize) && same(kSdma0PageRbCntl_RbEnable, kSdma0GfxRbCntl_RbEnable) &&
              same(kSdma0PageRbCntl_RptrWritebackEnable, kSdma0GfxRbCntl_RptrWritebackEnable) &&
              same(kSdma0PageDoorbell_Enable, kSdma0GfxDoorbell_Enable) &&
              same(kSdma0PageDoorbellOffset_Offset, kSdma0GfxDoorbellOffset_Offset) &&
              same(kSdma0PageRbWptrPollCntl_F32PollEnable, kSdma0GfxRbWptrPollCntl_F32PollEnable) &&
              same(kSdma0PageIbCntl_IbEnable, kSdma0GfxIbCntl_IbEnable) &&
              same(kSdma0PageMinorPtrUpdate_Enable, kSdma0GfxMinorPtrUpdate_Enable));

constexpr reg::Reg page(reg::Reg gfx) { return reg::Reg{gfx.segment, gfx.offset + kSdmaPageRegisterStride}; }

constexpr uint32_t kSoftOverrides = 0xFF000000u;   // SDMA0_CLK_CTRL SOFT_OVERRIDE7..0, bits 31:24
static_assert(kSdma0ClkCtrl_SoftOverride7.shift == 24 && kSdma0ClkCtrl_SoftOverride0.shift == 31);

// 13.1 interrupts: the client ID of SDMA engine n.
constexpr uint32_t kClientIds[kSdmaMaxEngines] = {0x08, 0x09, 0x01, 0x04, 0x05, 0x11, 0x13, 0x18};

bool apu_sdma(Chip chip) { return chip_info(chip).apu; }

}  // namespace

// The registers of one queue (gfx, or page = gfx + 0x60).
struct AmdGfx9Sdma::QueueRegs {
  reg::Reg rb_cntl, rb_base, rb_base_hi, rb_rptr, rb_rptr_hi, rb_wptr, rb_wptr_hi, wptr_poll_cntl, rptr_addr_hi, rptr_addr_lo, ib_cntl,
      doorbell, doorbell_offset, wptr_poll_addr_hi, wptr_poll_addr_lo, minor_ptr_update;
  static constexpr QueueRegs of(SdmaQueue queue) {
    const QueueRegs gfx{kSdma0GfxRbCntl,        kSdma0GfxRbBase,         kSdma0GfxRbBaseHi,        kSdma0GfxRbRptr,
                        kSdma0GfxRbRptrHi,      kSdma0GfxRbWptr,         kSdma0GfxRbWptrHi,        kSdma0GfxRbWptrPollCntl,
                        kSdma0GfxRbRptrAddrHi,  kSdma0GfxRbRptrAddrLo,   kSdma0GfxIbCntl,          kSdma0GfxDoorbell,
                        kSdma0GfxDoorbellOffset, kSdma0GfxRbWptrPollAddrHi, kSdma0GfxRbWptrPollAddrLo, kSdma0GfxMinorPtrUpdate};
    if (queue == SdmaQueue::kGfx) return gfx;
    return QueueRegs{page(gfx.rb_cntl),         page(gfx.rb_base),          page(gfx.rb_base_hi),        page(gfx.rb_rptr),
                     page(gfx.rb_rptr_hi),      page(gfx.rb_wptr),          page(gfx.rb_wptr_hi),        page(gfx.wptr_poll_cntl),
                     page(gfx.rptr_addr_hi),    page(gfx.rptr_addr_lo),     page(gfx.ib_cntl),           page(gfx.doorbell),
                     page(gfx.doorbell_offset), page(gfx.wptr_poll_addr_hi), page(gfx.wptr_poll_addr_lo), page(gfx.minor_ptr_update)};
  }
};

uint32_t sdma_phase_quantum(uint32_t slice) {
  uint64_t value = slice;   // 64 bits: (value + 1) must not wrap for the largest slice
  uint32_t unit = 0;
  while (value > 0xFFFF) {
    value = (value + 1) >> 1;
    ++unit;
  }
  if (unit > 15) [[unlikely]] {
    value = 0xFFFF;
    unit = 15;
  }
  return kSdma0Phase0Quantum_Unit.place(unit) | kSdma0Phase0Quantum_Value.place(static_cast<uint32_t>(value));
}

Optional<uint32_t> sdma_engine_of_client(Chip chip, uint32_t client_id) {
  const uint32_t count = chip_info(chip).ip.sdma_count;
  for (uint32_t engine = 0; engine < count && engine < kSdmaMaxEngines; ++engine) {
    if (kClientIds[engine] == client_id) return engine;
  }
  return {};
}

uint32_t sdma_client_id(uint32_t engine) { return engine < kSdmaMaxEngines ? kClientIds[engine] : 0; }

Optional<SdmaQueue> sdma_queue_of_ring_id(Chip chip, uint32_t ring_id) {
  if (ring_id == 0) return SdmaQueue::kGfx;
  const uint32_t page_id = chip_info(chip).ip.sdma == ip_version(4, 2, 0) ? 1u : 3u;
  if (ring_id == page_id) return SdmaQueue::kPage;
  return {};
}

bool sdma_page_queue_used(Chip chip, uint32_t firmware_version, bool virtual_function) {
  return sdma_page_queue_supported(chip, firmware_version, virtual_function);
}

bool sdma_power_gating_supported(Chip chip) { return (chip_info(chip).ip.sdma >> 16) == 0x0401; }

uint32_t AmdGfx9Sdma::engines() const {
  const uint32_t count = chip_info(chip_).ip.sdma_count;
  return count < kSdmaMaxEngines ? count : kSdmaMaxEngines;
}

bool AmdGfx9Sdma::word(uint32_t engine, reg::Reg r, uint32_t* out) const {
  if (engine >= engines() || r.segment != 0 || bases_.sdma[engine] == 0) [[unlikely]] return false;
  *out = bases_.sdma[engine] + r.offset;
  return true;
}

uint32_t AmdGfx9Sdma::read(uint32_t engine, reg::Reg r) {
  uint32_t w = 0;
  if (!word(engine, r, &w)) [[unlikely]] return 0xFFFFFFFFu;
  return mmio_.read(w);
}

void AmdGfx9Sdma::write(uint32_t engine, reg::Reg r, uint32_t value) {
  uint32_t w = 0;
  if (!word(engine, r, &w)) [[unlikely]] return;
  mmio_.write(w, value);
}

void AmdGfx9Sdma::update(uint32_t engine, reg::Reg r, uint32_t mask, uint32_t value) {
  uint32_t w = 0;
  if (!word(engine, r, &w)) [[unlikely]] return;
  mmio_.write(w, (mmio_.read(w) & ~mask) | (value & mask));
}

void AmdGfx9Sdma::update_if_changed(uint32_t engine, reg::Reg r, uint32_t mask, uint32_t value) {
  uint32_t w = 0;
  if (!word(engine, r, &w)) [[unlikely]] return;
  const uint32_t old = mmio_.read(w);
  const uint32_t updated = (old & ~mask) | (value & mask);
  if (updated != old) mmio_.write(w, updated);
}

bool AmdGfx9Sdma::valid_queue(const SdmaQueueParams& p) {
  const uint32_t bytes = p.ring_bytes;
  const bool power_of_two = bytes != 0 && (bytes & (bytes - 1)) == 0;
  return power_of_two && bytes >= kSdmaMinRingBytes && (p.ring_address & 0xFF) == 0 && p.ring_address < kSdmaAddressLimit &&
         (p.rptr_address & 3) == 0 && p.rptr_address < kSdmaAddressLimit && (p.wptr_poll_address & 3) == 0 &&
         p.wptr_poll_address < kSdmaAddressLimit && p.doorbell_dword <= (kSdma0GfxDoorbellOffset_Offset.mask() >> 2) &&
         p.write_pointer < (1ull << 61);   // the byte write pointer (dwords << 2) must fit 64 bits
}

SdmaStatus AmdGfx9Sdma::load_microcode(uint32_t engine, ArrayView<const uint32_t> microcode, uint32_t version) {
  uint32_t data = 0;
  if (!word(engine, kSdma0UcodeData, &data) || microcode.empty()) [[unlikely]] return SdmaStatus::kBadArgument;
  update(engine, kSdma0F32Cntl, kSdma0F32Cntl_Halt.mask(), kSdma0F32Cntl_Halt.place(1));
  write(engine, kSdma0UcodeAddr, 0);
  for (const uint32_t value : microcode) mmio_.write(data, value);
  write(engine, kSdma0UcodeAddr, version);
  return SdmaStatus::kOk;
}

SdmaStatus AmdGfx9Sdma::resume_queue(uint32_t engine, SdmaQueue queue, const SdmaQueueParams& p, bool virtual_function) {
  uint32_t probe = 0;
  if (!word(engine, kSdma0GfxRbCntl, &probe) || !valid_queue(p)) [[unlikely]] return SdmaStatus::kBadArgument;
  const QueueRegs r = QueueRegs::of(queue);
  const uint32_t rb_size = static_cast<uint32_t>(__builtin_ctz(p.ring_bytes / 4));
  // Step 1: the size, the queue off.
  uint32_t cntl = read(engine, r.rb_cntl);
  cntl = (cntl & ~(kSdma0GfxRbCntl_RbSize.mask() | kSdma0GfxRbCntl_RbEnable.mask())) | kSdma0GfxRbCntl_RbSize.place(rb_size);
  write(engine, r.rb_cntl, cntl);
  // Step 2.
  write(engine, r.rb_rptr, 0);
  write(engine, r.rb_rptr_hi, 0);
  write(engine, r.rb_wptr, 0);
  write(engine, r.rb_wptr_hi, 0);
  // Step 3.
  write(engine, r.rptr_addr_hi, hi32(p.rptr_address));
  write(engine, r.rptr_addr_lo, lo32(p.rptr_address) & ~3u);
  cntl |= kSdma0GfxRbCntl_RptrWritebackEnable.place(1);
  write(engine, r.rb_cntl, cntl);
  // Step 4.
  write(engine, r.rb_base, lo32(p.ring_address >> 8));
  write(engine, r.rb_base_hi, static_cast<uint32_t>(p.ring_address >> 40) & kSdma0GfxRbBaseHi_Addr.mask());
  // Step 5.
  write(engine, r.minor_ptr_update, 1);
  // Step 6.
  const uint32_t doorbell = read(engine, r.doorbell);
  write(engine, r.doorbell, (doorbell & ~kSdma0GfxDoorbell_Enable.mask()) | kSdma0GfxDoorbell_Enable.place(p.use_doorbell ? 1 : 0));
  write(engine, r.doorbell_offset, kSdma0GfxDoorbellOffset_Offset.place(p.use_doorbell ? p.doorbell_dword : 0));
  // Step 7: the write pointer in bytes.
  const uint64_t wptr_bytes = p.write_pointer << 2;
  write(engine, r.rb_wptr, lo32(wptr_bytes));
  write(engine, r.rb_wptr_hi, hi32(wptr_bytes));
  write(engine, r.minor_ptr_update, 0);
  // Step 8: firmware polling of the write pointer only on a VF (the hypervisor may drop doorbells while the VF is not scheduled).
  write(engine, r.wptr_poll_addr_lo, lo32(p.wptr_poll_address) & ~3u);
  write(engine, r.wptr_poll_addr_hi, hi32(p.wptr_poll_address));
  const uint32_t poll = read(engine, r.wptr_poll_cntl);
  write(engine, r.wptr_poll_cntl,
        (poll & ~kSdma0GfxRbWptrPollCntl_F32PollEnable.mask()) | kSdma0GfxRbWptrPollCntl_F32PollEnable.place(virtual_function ? 1 : 0));
  // Step 9.
  write(engine, r.rb_cntl, cntl | kSdma0GfxRbCntl_RbEnable.place(1));
  const uint32_t ib = read(engine, r.ib_cntl);
  write(engine, r.ib_cntl, ib | kSdma0GfxIbCntl_IbEnable.place(1));
  return SdmaStatus::kOk;
}

void AmdGfx9Sdma::stop_queue(uint32_t engine, SdmaQueue queue) {
  const QueueRegs r = QueueRegs::of(queue);
  update(engine, r.rb_cntl, kSdma0GfxRbCntl_RbEnable.mask(), 0);
  update(engine, r.ib_cntl, kSdma0GfxIbCntl_IbEnable.mask(), 0);
}

void AmdGfx9Sdma::context_switch(bool enable, const SdmaStartOptions& options) {
  const bool quantum = enable && options.time_slice != 0;
  const uint32_t phase = sdma_phase_quantum(options.time_slice);
  const bool utilisation = enable && sdma_context_switch_flag(chip_, options.firmware_version);
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    if (quantum) {
      write(engine, kSdma0Phase0Quantum, phase);
      write(engine, kSdma0Phase1Quantum, phase);
      write(engine, kSdma0Phase2Quantum, phase);
    }
    update(engine, kSdma0Cntl, kSdma0Cntl_AutoCtxswEnable.mask(), kSdma0Cntl_AutoCtxswEnable.place(enable ? 1 : 0));
    if (utilisation) write(engine, kSdma0PubDummyReg2, 1);
    if (enable) write(engine, kSdma0Utcl1Timeout, kSdmaUtcl1Timeout);
  }
}

void AmdGfx9Sdma::halt(bool halted) {
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    update(engine, kSdma0F32Cntl, kSdma0F32Cntl_Halt.mask(), kSdma0F32Cntl_Halt.place(halted ? 1 : 0));
  }
}

SdmaStatus AmdGfx9Sdma::start(ArrayView<const SdmaEngineSetup> setups, const SdmaStartOptions& options) {
  const uint32_t count = engines();
  const bool page = sdma_page_queue_used(chip_, options.firmware_version, options.virtual_function);
  if (setups.size() != count || count == 0) [[unlikely]] return SdmaStatus::kBadArgument;
  for (const SdmaEngineSetup& setup : setups) {
    if (!valid_queue(setup.gfx) || (page && (!setup.has_page || !valid_queue(setup.page))) ||
        (options.direct_load && !options.virtual_function && setup.microcode.empty())) [[unlikely]] {
      return SdmaStatus::kBadArgument;
    }
  }
  // 13.1.2: an APU's SDMA is powered up by the SMU before init.
  if (apu_sdma(chip_)) {
    if (power_ == nullptr) [[unlikely]] return SdmaStatus::kNoPowerControl;
    if (!power_->power_up_sdma()) [[unlikely]] return SdmaStatus::kPowerFailed;
  }

  if (options.virtual_function) {
    // 13.1, VF order: context switching off, queues stopped and engines halted; the queues; then context switching and un-halt.
    context_switch(false, options);
    for (uint32_t engine = 0; engine < count; ++engine) {
      stop_queue(engine, SdmaQueue::kGfx);
      stop_queue(engine, SdmaQueue::kPage);
    }
    halt(true);
  } else {
    // Steps 1-3.
    if (options.direct_load) {
      for (uint32_t engine = 0; engine < count; ++engine) {
        const SdmaStatus status = load_microcode(engine, setups[engine].microcode, options.firmware_version);
        if (status != SdmaStatus::kOk) [[unlikely]] return status;
      }
    }
    halt(false);
    context_switch(true, options);
  }
  // Step 4.
  for (uint32_t engine = 0; engine < count; ++engine) {
    write(engine, kSdma0SemWaitFailTimerCntl, 0);
    SdmaStatus status = resume_queue(engine, SdmaQueue::kGfx, setups[engine].gfx, options.virtual_function);
    if (status != SdmaStatus::kOk) [[unlikely]] return status;
    if (page) {
      status = resume_queue(engine, SdmaQueue::kPage, setups[engine].page, options.virtual_function);
      if (status != SdmaStatus::kOk) [[unlikely]] return status;
    }
    update(engine, kSdma0Cntl, kSdma0Cntl_UtcL1Enable.mask(), kSdma0Cntl_UtcL1Enable.place(1));
    if (!options.virtual_function) update(engine, kSdma0F32Cntl, kSdma0F32Cntl_Halt.mask(), 0);
  }
  if (options.virtual_function) {
    context_switch(true, options);
    halt(false);
    return SdmaStatus::kOk;
  }
  // Step 5.
  if (options.power_gating && (power_gating_flags(chip_, false) & kPgSdma) != 0 && sdma_power_gating_supported(chip_)) {
    const SdmaStatus status = init_power_gating();
    if (status != SdmaStatus::kOk) [[unlikely]] return status;
  }
  return SdmaStatus::kOk;
}

void AmdGfx9Sdma::fini() {
  const SdmaStartOptions none;
  context_switch(false, none);
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    stop_queue(engine, SdmaQueue::kGfx);
    stop_queue(engine, SdmaQueue::kPage);
  }
  halt(true);
  if (apu_sdma(chip_) && power_ != nullptr) power_->power_down_sdma();
}

SdmaStatus AmdGfx9Sdma::set_medium_grain_clock_gating(bool enable) {
  if ((clock_gating_flags(chip_) & kCgSdmaMgcg) == 0) [[unlikely]] return SdmaStatus::kAbsent;
  for (uint32_t engine = 0; engine < engines(); ++engine) update_if_changed(engine, kSdma0ClkCtrl, kSoftOverrides, enable ? 0 : kSoftOverrides);
  return SdmaStatus::kOk;
}

SdmaStatus AmdGfx9Sdma::set_light_sleep(bool enable) {
  if ((clock_gating_flags(chip_) & kCgSdmaLs) == 0) [[unlikely]] return SdmaStatus::kAbsent;
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    update_if_changed(engine, kSdma0PowerCntl, kSdma0PowerCntl_MemPowerOverride.mask(), kSdma0PowerCntl_MemPowerOverride.place(enable ? 1 : 0));
  }
  return SdmaStatus::kOk;
}

SdmaStatus AmdGfx9Sdma::init_power_gating() {
  if (!sdma_power_gating_supported(chip_)) [[unlikely]] return SdmaStatus::kAbsent;
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    update(engine, kSdma0PowerCntl, kSdma0PowerCntl_PgCntlEnable.mask(), kSdma0PowerCntl_PgCntlEnable.place(1));
    update(engine, kSdma0Cntl, kSdma0Cntl_CtxemptyIntEnable.mask(), kSdma0Cntl_CtxemptyIntEnable.place(1));
    // ON_OFF_CONDITION_HOLD_TIME and ON_OFF_STATUS_DURATION_TIME stay at their register defaults: the driver never changes them, so the
    // values the register holds are those defaults (gap G-SDMAPGDEF: the document does not give the default values).
  }
  return SdmaStatus::kOk;
}

SdmaStatus AmdGfx9Sdma::set_trap_interrupt(uint32_t engine, bool enable) {
  uint32_t probe = 0;
  if (!word(engine, kSdma0Cntl, &probe)) [[unlikely]] return SdmaStatus::kBadArgument;
  update(engine, kSdma0Cntl, kSdma0Cntl_TrapEnable.mask(), kSdma0Cntl_TrapEnable.place(enable ? 1 : 0));
  return SdmaStatus::kOk;
}

bool AmdGfx9Sdma::idle() {
  bool all = true;
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    const uint32_t status = read(engine, kSdma0StatusReg);
    all &= (status != 0xFFFFFFFFu) & (kSdma0StatusReg_Idle.take(status) != 0);   // all-ones: a device that is gone is not idle
  }
  return all;
}

}  // namespace hardware::amd_gfx9
