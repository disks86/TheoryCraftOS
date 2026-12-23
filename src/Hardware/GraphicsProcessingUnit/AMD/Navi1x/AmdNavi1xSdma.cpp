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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSdma.hpp"

namespace hardware::amd_navi1x {

namespace {
namespace g = reg::gc;
using amd_core::AmdCoreSdmaWriter;
using amd_core::RingError;
using amd_core::SdmaPollFunction;
using amd_core::SdmaVersion;

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t kRegisterWaitInterval = 10, kRegisterWaitRetry = 0xFFF;   // 10.8 "Register wait"

uint32_t log2_of(uint64_t value) { return 63u - static_cast<uint32_t>(__builtin_clzll(value)); }

// Reads the 32-bit little-endian word `index` of an image whose size was checked.
uint32_t image_word(ConstByteView bytes, size_t index) {
  const size_t at = index * 4;
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
bool image_ok(ConstByteView code) { return !code.empty() && (code.size() & 3) == 0; }
constexpr bool fits(driver::RegisterField field, uint32_t value) { return field.take(field.place(value)) == value; }
}  // namespace

uint32_t sdma_quantum(uint32_t thousand_clocks) {
  constexpr uint32_t kLimit = g::kSdma0Phase0Quantum_Value.mask() >> g::kSdma0Phase0Quantum_Value.shift;
  uint32_t value = thousand_clocks;
  uint32_t unit = 0;
  while (value > kLimit && unit < 15) {
    value >>= 1;
    ++unit;
  }
  value = value > kLimit ? kLimit : value;   // only past UNIT 15
  return g::kSdma0Phase0Quantum_Value.place(value) | g::kSdma0Phase0Quantum_Unit.place(unit);
}

void emit_sdma_vm_flush(AmdCoreSdmaWriter& w, uint32_t engine, uint32_t vmid, uint64_t pde, uint32_t flush_type) {
  if (engine >= kRingEngines || vmid >= kVmids || flush_type > 7) [[unlikely]] {
    w.refuse();
    return;
  }
  const HubRegisters& h = hub_registers(Hub::kGfx);
  const uint32_t ack_bit = 1u << vmid;
  w.register_write((h.context0_base_lo + 8 * vmid) / 4, lo(pde));
  w.register_write((h.context0_base_hi + 8 * vmid) / 4, hi(pde));
  w.register_write(h.eng0_req / 4 + engine, invalidate_request(vmid, flush_type));
  w.poll_register(h.eng0_ack / 4 + engine, ack_bit, ack_bit, SdmaPollFunction::kEqual, kRegisterWaitInterval, kRegisterWaitRetry);
}

void emit_sdma_hdp_flush(AmdCoreSdmaWriter& w, uint32_t instance) {
  if (instance >= kSdmaMaxInstances) [[unlikely]] {
    w.refuse();
    return;
  }
  w.hdp_flush(reg::nbio::kBifBxPfGpuHdpFlushDone / 4, reg::nbio::kBifBxPfGpuHdpFlushReq / 4, sdma_hdp_bit(instance));
}

// --- AmdNavi1xSdma ------------------------------------------------------------------------------------------------------------------

AmdNavi1xSdma::AmdNavi1xSdma(AmdNavi1xGc& gc, uint32_t instances)
    : gc_(gc), count_(instances > kSdmaMaxInstances ? kSdmaMaxInstances : instances), virtual_function_(gc.virtual_function()) {}

SdmaStatus AmdNavi1xSdma::attach(uint32_t instance, amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences) {
  const amd_core::RingConfig& c = ring.config();
  const uint32_t rb_size = log2_of(uint64_t{ring.size_words()});   // RB_SIZE = log2(ring bytes / 4)
  const bool doorbell_ok = !c.use_doorbell || (c.doorbell_64 && fits(g::kSdma0GfxDoorbellOffset_Offset, c.doorbell_slot) &&
                                               fits(reg::nbio::kBifSdma0DoorbellRange_Offset, c.doorbell_slot));
  if (instance >= count_ || ring.type() != amd_core::RingType::kSdma || !ring.ready() || !c.wptr_64 || !doorbell_ok ||
      !fits(g::kSdma0GfxRbCntl_RbSize, rb_size) || !fences.valid()) [[unlikely]] {
    return SdmaStatus::kBadArgument;
  }
  kernel::ScopedMutex guard(locks_[instance]);
  slots_[instance].ring = &ring;
  slots_[instance].fences = &fences;
  slots_[instance].running = false;
  return SdmaStatus::kOk;
}

void AmdNavi1xSdma::halt(uint32_t instance, bool on) {
  (void)gc_.update(r(instance, g::kSdma0F32Cntl), g::kSdma0F32Cntl_Halt.mask(), g::kSdma0F32Cntl_Halt.place(on ? 1 : 0));
}

void AmdNavi1xSdma::context_switch(uint32_t instance, bool enable) {
  (void)gc_.update(r(instance, g::kSdma0Cntl), g::kSdma0Cntl_AutoCtxswEnable.mask(), g::kSdma0Cntl_AutoCtxswEnable.place(enable ? 1 : 0));
}

bool AmdNavi1xSdma::load_locked(uint32_t instance, const SdmaMicrocode& m) {
  if (!image_ok(m.code)) [[unlikely]] return false;
  halt(instance, true);
  gc_.write(r(instance, g::kSdma0UcodeAddr), 0);
  const size_t words = m.code.size() / 4;
  const uint32_t data = r(instance, g::kSdma0UcodeData);
  for (size_t i = 0; i < words; ++i) gc_.write(data, image_word(m.code, i));
  gc_.write(r(instance, g::kSdma0UcodeAddr), m.version);
  return true;
}

SdmaStatus AmdNavi1xSdma::load_microcode(uint32_t instance, const SdmaMicrocode& microcode) {
  if (instance >= count_) [[unlikely]] return SdmaStatus::kBadArgument;
  kernel::ScopedMutex guard(locks_[instance]);
  if (!load_locked(instance, microcode)) [[unlikely]] return SdmaStatus::kBadImage;
  slots_[instance].running = false;   // a halted engine
  return SdmaStatus::kOk;
}

// 10.8 "Start", the part before the per-instance steps. Bare metal: un-halt, automatic context switching, the three phase quanta. A
// virtual function disables context switching and halts; it un-halts and enables context switching at the end of its own steps.
void AmdNavi1xSdma::pre_start(uint32_t instance, uint32_t quantum) {
  if (virtual_function_) {
    context_switch(instance, false);
    halt(instance, true);
    return;
  }
  halt(instance, false);
  context_switch(instance, true);
  const uint32_t q = sdma_quantum(quantum);
  gc_.write(r(instance, g::kSdma0Phase0Quantum), q);
  gc_.write(r(instance, g::kSdma0Phase1Quantum), q);
  gc_.write(r(instance, g::kSdma0Phase2Quantum), q);
}

// Steps 1 to 13 of one instance; `rptr_bytes` is the read pointer the engine starts from (0 at a first start, the saved value after a reset).
SdmaStatus AmdNavi1xSdma::start_ring(uint32_t instance, uint64_t rptr_bytes) {
  Slot& s = slots_[instance];
  amd_core::AmdCoreRing& ring = *s.ring;
  const amd_core::RingConfig& c = ring.config();
  const uint64_t base = ring.gpu_address();
  const uint64_t rptr_slot = ring.slot_address(ring.rptr_slot());
  const uint64_t wptr_slot = ring.slot_address(ring.wptr_slot());
  const uint64_t wptr_bytes = ring.write_pointer() * 4;
  const uint32_t rb_size = log2_of(uint64_t{ring.size_words()});
  // Step 1 (bare metal: the host owns the semaphore timer of a virtual function).
  if (!virtual_function_) gc_.write(r(instance, g::kSdma0SemWaitFailTimerCntl), 0);
  // Step 2.
  gc_.write(r(instance, g::kSdma0GfxRbCntl), g::kSdma0GfxRbCntl_RbSize.place(rb_size));
  // Step 3: the pointers (the saved read pointer after a reset).
  gc_.write(r(instance, g::kSdma0GfxRbRptr), lo(rptr_bytes));
  gc_.write(r(instance, g::kSdma0GfxRbRptrHi), hi(rptr_bytes));
  gc_.write(r(instance, g::kSdma0GfxRbWptr), lo(rptr_bytes));
  gc_.write(r(instance, g::kSdma0GfxRbWptrHi), hi(rptr_bytes));
  // Step 4.
  gc_.write(r(instance, g::kSdma0GfxRbWptrPollAddrLo), lo(wptr_slot) & 0xFFFFFFFCu);
  gc_.write(r(instance, g::kSdma0GfxRbWptrPollAddrHi), hi(wptr_slot));
  (void)gc_.update(r(instance, g::kSdma0GfxRbWptrPollCntl), g::kSdma0GfxRbWptrPollCntl_F32PollEnable.mask(),
                   g::kSdma0GfxRbWptrPollCntl_F32PollEnable.place(1));
  // Step 5.
  gc_.write(r(instance, g::kSdma0GfxRbRptrAddrHi), hi(rptr_slot));
  gc_.write(r(instance, g::kSdma0GfxRbRptrAddrLo), lo(rptr_slot) & 0xFFFFFFFCu);
  (void)gc_.update(r(instance, g::kSdma0GfxRbCntl), g::kSdma0GfxRbCntl_RptrWritebackEnable.mask(),
                   g::kSdma0GfxRbCntl_RptrWritebackEnable.place(1));
  // Step 6.
  gc_.write(r(instance, g::kSdma0GfxRbBase), lo(base >> 8));
  gc_.write(r(instance, g::kSdma0GfxRbBaseHi), lo(base >> 40));
  // Step 7.
  gc_.write(r(instance, g::kSdma0GfxMinorPtrUpdate), 1);
  gc_.write(r(instance, g::kSdma0GfxRbWptr), lo(wptr_bytes));
  gc_.write(r(instance, g::kSdma0GfxRbWptrHi), hi(wptr_bytes));
  (void)gc_.update(r(instance, g::kSdma0GfxDoorbell), g::kSdma0GfxDoorbell_Enable.mask(),
                   g::kSdma0GfxDoorbell_Enable.place(c.use_doorbell ? 1 : 0));
  if (c.use_doorbell) {
    (void)gc_.update(r(instance, g::kSdma0GfxDoorbellOffset), g::kSdma0GfxDoorbellOffset_Offset.mask(),
                     g::kSdma0GfxDoorbellOffset_Offset.place(c.doorbell_slot));
    const uint32_t range = instance == 0 ? reg::nbio::kBifSdma0DoorbellRange : reg::nbio::kBifSdma1DoorbellRange;
    (void)gc_.update(range, reg::nbio::kBifSdma0DoorbellRange_Offset.mask() | reg::nbio::kBifSdma0DoorbellRange_Size.mask(),
                     reg::nbio::kBifSdma0DoorbellRange_Offset.place(c.doorbell_slot) |
                         reg::nbio::kBifSdma0DoorbellRange_Size.place(kSdmaDoorbellRangeSize));
  }
  gc_.write(r(instance, g::kSdma0GfxMinorPtrUpdate), 0);
  if (!virtual_function_) {
    // Steps 8 to 11: the engine set-up the host owns on a virtual function.
    (void)gc_.update(r(instance, g::kSdma0Cntl), g::kSdma0Cntl_UtcL1Enable.mask() | g::kSdma0Cntl_MidcmdPreemptEnable.mask(),
                     g::kSdma0Cntl_UtcL1Enable.place(1) | g::kSdma0Cntl_MidcmdPreemptEnable.place(1));
    (void)gc_.update(r(instance, g::kSdma0Utcl1Cntl), g::kSdma0Utcl1Cntl_RespMode.mask() | g::kSdma0Utcl1Cntl_RedoDelay.mask(),
                     g::kSdma0Utcl1Cntl_RespMode.place(kSdmaUtcl1RespMode) | g::kSdma0Utcl1Cntl_RedoDelay.place(kSdmaUtcl1RedoDelay));
    const uint32_t page = r(instance, g::kSdma0Utcl1Page);
    gc_.write(page, (gc_.read(page) & kSdmaUtcl1PageKeep) | kSdmaUtcl1PagePolicy);
    halt(instance, false);
  }
  // Step 12.
  (void)gc_.update(r(instance, g::kSdma0GfxRbCntl), g::kSdma0GfxRbCntl_RbEnable.mask(), g::kSdma0GfxRbCntl_RbEnable.place(1));
  (void)gc_.update(r(instance, g::kSdma0GfxIbCntl), g::kSdma0GfxIbCntl_IbEnable.mask(), g::kSdma0GfxIbCntl_IbEnable.place(1));
  // The virtual function's un-halt and context-switch enable close its start.
  if (virtual_function_) {
    halt(instance, false);
    context_switch(instance, true);
  }
  // Step 14.
  ring.set_ready(true);
  if (amd_core::ring_test_sdma(ring, gc_.mmio(), SdmaVersion::k5) != amd_core::RingTestResult::kPassed) [[unlikely]] {
    disable_ring(instance);
    s.running = false;
    return SdmaStatus::kRingTestFailed;
  }
  s.running = true;
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi1xSdma::start(const SdmaMicrocode* microcode, uint32_t quantum) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (slots_[i].ring == nullptr) [[unlikely]] return SdmaStatus::kBadArgument;
    if (microcode != nullptr && !microcode[i].code.empty() && !image_ok(microcode[i].code)) [[unlikely]] return SdmaStatus::kBadImage;
  }
  for (uint32_t i = 0; i < count_; ++i) {
    kernel::ScopedMutex guard(locks_[i]);
    if (microcode != nullptr && !microcode[i].code.empty()) (void)load_locked(i, microcode[i]);   // checked above
    pre_start(i, quantum);
  }
  for (uint32_t i = 0; i < count_; ++i) {
    SdmaStatus status;
    {
      kernel::ScopedMutex guard(locks_[i]);
      status = start_ring(i, 0);
    }
    if (status != SdmaStatus::kOk) [[unlikely]] {
      // Leave nothing running: the instances already started lose their rings, and every instance (the pre-steps un-halted all of them
      // and enabled context switching) is halted again with context switching off.
      for (uint32_t j = 0; j < count_; ++j) {
        kernel::ScopedMutex guard(locks_[j]);
        if (j <= i) disable_ring(j);
        halt(j, true);
        context_switch(j, false);
        slots_[j].running = false;
      }
      return status;
    }
  }
  return SdmaStatus::kOk;
}

void AmdNavi1xSdma::disable_ring(uint32_t instance) {
  (void)gc_.update(r(instance, g::kSdma0GfxRbCntl), g::kSdma0GfxRbCntl_RbEnable.mask(), 0);
  (void)gc_.update(r(instance, g::kSdma0GfxIbCntl), g::kSdma0GfxIbCntl_IbEnable.mask(), 0);
  if (slots_[instance].ring != nullptr) slots_[instance].ring->set_ready(false);
}

void AmdNavi1xSdma::stop() {
  for (uint32_t i = 0; i < count_; ++i) {
    kernel::ScopedMutex guard(locks_[i]);
    disable_ring(i);
    halt(i, true);
    context_switch(i, false);
    slots_[i].running = false;
  }
}

SdmaStatus AmdNavi1xSdma::reset_instance(uint32_t instance, uint32_t quantum) {
  if (instance >= count_ || slots_[instance].ring == nullptr) [[unlikely]] return SdmaStatus::kBadArgument;
  kernel::ScopedMutex guard(locks_[instance]);
  Slot& s = slots_[instance];
  s.running = false;
  const uint64_t rptr = uint64_t{gc_.read(r(instance, g::kSdma0GfxRbRptr))} | uint64_t{gc_.read(r(instance, g::kSdma0GfxRbRptrHi))} << 32;
  disable_ring(instance);
  const uint32_t freeze = r(instance, g::kSdma0Freeze);
  (void)gc_.update(freeze, g::kSdma0Freeze_Freeze.mask(), g::kSdma0Freeze_Freeze.place(1));
  const uint32_t status1 = r(instance, g::kSdma0Status1Reg);
  bool frozen = false;
  driver::ITimeSource& time = gc_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    frozen = (gc_.read(freeze) & g::kSdma0Freeze_Frozen.mask()) != 0 || (gc_.read(status1) & kSdmaStatus1Idle) == kSdmaStatus1Idle;
    if (frozen || time.now_us() - start >= kSdmaWaitUs) break;
    time.delay_us(1);
  }
  if (!frozen) [[unlikely]] {
    (void)gc_.update(freeze, g::kSdma0Freeze_Freeze.mask(), 0);
    return SdmaStatus::kFreezeTimeout;
  }
  halt(instance, true);
  (void)gc_.update(r(instance, g::kSdma0Cntl), g::kSdma0Cntl_UtcL1Enable.mask(), 0);
  const uint32_t reset_bit = g::kGrbmSoftReset_SoftResetSdma0.mask() << instance;
  (void)gc_.update(g::kGrbmSoftReset, reset_bit, reset_bit);
  time.delay_us(kSdmaSoftResetUs);
  (void)gc_.update(g::kGrbmSoftReset, reset_bit, 0);
  time.delay_us(kSdmaSoftResetUs);
  (void)gc_.update(freeze, g::kSdma0Freeze_Freeze.mask(), 0);
  pre_start(instance, quantum);
  return start_ring(instance, rptr);
}

SdmaStatus AmdNavi1xSdma::preempt(uint32_t instance, uint32_t value) {
  if (instance >= count_ || slots_[instance].ring == nullptr) [[unlikely]] return SdmaStatus::kBadArgument;
  kernel::ScopedMutex guard(locks_[instance]);
  Slot& s = slots_[instance];
  if (!s.running) [[unlikely]] return SdmaStatus::kNotRunning;
  amd_core::AmdCoreRing& ring = *s.ring;
  uint32_t start = 0;
  if (ring.begin(4, &start) != RingError::kNone) [[unlikely]] return SdmaStatus::kNoRoom;
  AmdCoreSdmaWriter w(ring.words(), start, 4, SdmaVersion::k5);
  w.fence32(ring.slot_address(ring.trail_slot()), value);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return SdmaStatus::kBadArgument;
  }
  ring.commit(w.written());
  const uint32_t preempt = r(instance, g::kSdma0GfxPreempt);
  gc_.write(preempt, g::kSdma0GfxPreempt_IbPreempt.place(1));
  driver::ITimeSource& time = gc_.time();
  const uint64_t begin = time.now_us();
  bool landed = false;
  for (;;) {
    landed = ring.writeback().read(ring.trail_slot()) == value;
    if (landed || time.now_us() - begin >= kSdmaWaitUs) break;
    time.delay_us(1);
  }
  gc_.write(preempt, 0);
  return landed ? SdmaStatus::kOk : SdmaStatus::kPreemptTimeout;
}

SdmaStatus AmdNavi1xSdma::ib_test(uint32_t instance, ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t timeout_ms) {
  if (instance >= count_ || slots_[instance].ring == nullptr) [[unlikely]] return SdmaStatus::kBadArgument;
  kernel::ScopedMutex guard(locks_[instance]);
  Slot& s = slots_[instance];
  if (!s.running) [[unlikely]] return SdmaStatus::kNotRunning;
  switch (amd_core::ib_test_sdma(*s.ring, *s.fences, SdmaVersion::k5, ib, ib_address, timeout_ms)) {
    case amd_core::RingTestResult::kPassed: return SdmaStatus::kOk;
    case amd_core::RingTestResult::kNoRoom:
    case amd_core::RingTestResult::kNoWriteback: return SdmaStatus::kNoRoom;
    case amd_core::RingTestResult::kBadPacket: return SdmaStatus::kBadArgument;
    case amd_core::RingTestResult::kFenceTimeout:
    case amd_core::RingTestResult::kTimeout:
    case amd_core::RingTestResult::kWrongValue:
    case amd_core::RingTestResult::kNotReady: break;
  }
  s.running = false;   // the core marked the ring not ready
  return SdmaStatus::kFenceTimeout;
}

SdmaStatus AmdNavi1xSdma::fence_and_wait(Slot& s, AmdCoreSdmaWriter& w, uint64_t sequence, uint32_t timeout_ms) {
  amd_core::AmdCoreRing& ring = *s.ring;
  w.fence(ring.slot_address(ring.fence_slot()), sequence, false, true);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return SdmaStatus::kBadArgument;
  }
  ring.commit(w.written());
  const driver::FenceStatus status = s.fences->wait(sequence, uint64_t{timeout_ms} * 1000);
  return status == driver::FenceStatus::Done ? SdmaStatus::kOk : SdmaStatus::kFenceTimeout;
}

SdmaStatus AmdNavi1xSdma::flush_gart(uint32_t instance, uint32_t engine, uint64_t gart_pde, uint32_t timeout_ms) {
  if (instance >= count_ || slots_[instance].ring == nullptr || engine >= kRingEngines) [[unlikely]] return SdmaStatus::kBadArgument;
  kernel::ScopedMutex guard(locks_[instance]);
  Slot& s = slots_[instance];
  if (!s.running || !s.ring->ready()) [[unlikely]] return SdmaStatus::kNotRunning;
  const Optional<uint64_t> sequence = s.fences->next();
  if (!sequence) [[unlikely]] return SdmaStatus::kNoRoom;
  constexpr uint32_t kWords = kSdmaVmFlushWords + kFenceWords;
  uint32_t start = 0;
  if (s.ring->begin(kWords, &start) != RingError::kNone) [[unlikely]] return SdmaStatus::kNoRoom;
  AmdCoreSdmaWriter w(s.ring->words(), start, kWords, SdmaVersion::k5);
  emit_sdma_vm_flush(w, engine, 0, gart_pde);
  return fence_and_wait(s, w, sequence.value(), timeout_ms);
}

}  // namespace hardware::amd_navi1x
