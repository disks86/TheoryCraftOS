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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t m(driver::RegisterField f) { return f.mask(); }

// The distance between two queues' register sets (10.7).
constexpr uint32_t kQueueStride = gc::Sdma0Queue1RbCntl::kRegister.index - gc::Sdma0Queue0RbCntl::kRegister.index;
static_assert(kQueueStride == 0x58, "SDMA queue register stride of the GC 11.0.0 header");
// 10.7 step 9: SDMA0_UTCL1_PAGE keeps these bits of its current value.
constexpr uint32_t kUtcl1PageKeep = 0x00FF0FFF;
constexpr uint32_t kUtcl1RespMode = 3, kUtcl1RedoDelay = 9;
// 15.4: the waits of the engine soft reset.
constexpr uint64_t kSoftResetWaitUs = 100;

// log2 of a power of two of at least `min` and at most 2^31; 0 for anything else.
uint32_t log2_exact(uint32_t value, uint32_t min) {
  if (value < min || (value & (value - 1)) != 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(__builtin_ctz(value));
}

bool reachable_all(AmdNavi3xGc& gc, ArrayView<const reg::Reg> regs) {
  const uint64_t length = gc.mmio().length();
  for (const reg::Reg r : regs) {
    if (uint64_t{reg::gc_dword(r)} * 4 + 4 > length) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

const char* sdma_status_name(SdmaStatus status) {
  switch (status) {
    case SdmaStatus::kOk: return "ok";
    case SdmaStatus::kBadConfig: return "bad configuration";
    case SdmaStatus::kNotApplicable: return "not applicable";
    case SdmaStatus::kTimeout: return "timeout";
    case SdmaStatus::kUnreachable: return "unreachable";
    case SdmaStatus::kRingError: return "ring error";
  }
  return "?";
}

reg::Reg sdma_queue_register(reg::Reg queue0, uint32_t instance, uint32_t queue) {
  const reg::Reg moved = sdma_register(queue0, instance);
  return reg::Reg{moved.segment, moved.index + queue * kQueueStride};
}

SdmaStatus sdma_start(AmdNavi3xGc& gc, uint32_t instance, const SdmaRingSetup& s) {
  if (s.sriov) return SdmaStatus::kNotApplicable;
  const uint32_t size_log2 = log2_exact(s.ring_bytes, 32);
  if (instance >= kMaxSdmaInstances || size_log2 == 0 || (s.ring_gpu & 0xFF) != 0 || (s.ring_gpu >> 48) != 0 ||
      (s.rptr_report_gpu & 3) != 0 || (s.wptr_poll_gpu & 3) != 0 || s.doorbell_slot > gc::Sdma0Queue0DoorbellOffset::kOffset.take(~0u) ||
      s.restore_wptr_dwords > (~uint64_t{0} >> 2)) [[unlikely]] {
    return SdmaStatus::kBadConfig;
  }
  const auto q = [&](reg::Reg r) { return sdma_queue_register(r, instance, 0); };
  const auto i = [&](reg::Reg r) { return sdma_register(r, instance); };
  const reg::Reg f32 = i(gc.at<gc::Sdma0F32Cntl>()), cntl = i(gc.at<gc::Sdma0Cntl>()), sem = i(gc.at<gc::Sdma0SemWaitFailTimerCntl>());
  const reg::Reg rb_cntl = q(gc.at<gc::Sdma0Queue0RbCntl>()), rptr = q(gc.at<gc::Sdma0Queue0RbRptr>()),
                 rptr_hi = q(gc.at<gc::Sdma0Queue0RbRptrHi>()), wptr = q(gc.at<gc::Sdma0Queue0RbWptr>()),
                 wptr_hi = q(gc.at<gc::Sdma0Queue0RbWptrHi>()), poll_lo = q(gc.at<gc::Sdma0Queue0RbWptrPollAddrLo>()),
                 poll_hi = q(gc.at<gc::Sdma0Queue0RbWptrPollAddrHi>()), rpa_hi = q(gc.at<gc::Sdma0Queue0RbRptrAddrHi>()),
                 rpa_lo = q(gc.at<gc::Sdma0Queue0RbRptrAddrLo>()), base = q(gc.at<gc::Sdma0Queue0RbBase>()),
                 base_hi = q(gc.at<gc::Sdma0Queue0RbBaseHi>()), minor = q(gc.at<gc::Sdma0Queue0MinorPtrUpdate>()),
                 doorbell = q(gc.at<gc::Sdma0Queue0Doorbell>()), doorbell_offset = q(gc.at<gc::Sdma0Queue0DoorbellOffset>()),
                 ib_cntl = q(gc.at<gc::Sdma0Queue0IbCntl>()), watchdog = i(gc.at<gc::Sdma0WatchdogCntl>()),
                 utcl1 = i(gc.at<gc::Sdma0Utcl1Cntl>()), page = i(gc.at<gc::Sdma0Utcl1Page>());
  const reg::Reg all[] = {f32,     cntl, sem,     rb_cntl, rptr,     rptr_hi,         wptr,    wptr_hi,  poll_lo, poll_hi,
                          rpa_hi,  rpa_lo, base,  base_hi, minor,    doorbell,        doorbell_offset, ib_cntl, watchdog, utcl1, page};
  if (!reachable_all(gc, all)) [[unlikely]] return SdmaStatus::kUnreachable;

  using F = gc::Sdma0F32Cntl;
  using R = gc::Sdma0Queue0RbCntl;
  // 2. Un-halt; the context-empty interrupt.
  (void)gc.update(f32, m(F::kHalt), 0);
  (void)gc.update(cntl, m(gc::Sdma0Cntl::kCtxemptyIntEnable), m(gc::Sdma0Cntl::kCtxemptyIntEnable));
  // 3.
  gc.write(sem, 0);
  // 4. Ring size (log2 of dwords) and the privileged bit.
  uint32_t control = gc.read(rb_cntl);
  control = (control & ~(m(R::kRbSize) | m(R::kRbPriv))) | R::kRbSize.place(size_log2 - 2) | R::kRbPriv.place(1);
  gc.write(rb_cntl, control);
  // 5. Pointers in bytes.
  const uint64_t bytes = s.restore ? s.restore_wptr_dwords << 2 : 0;
  gc.write(rptr, lo32(bytes));
  gc.write(rptr_hi, hi32(bytes));
  gc.write(wptr, lo32(bytes));
  gc.write(wptr_hi, hi32(bytes));
  // 6. The write-pointer shadow and the read-pointer report; the control bits go out with step 10.
  gc.write(poll_lo, lo32(s.wptr_poll_gpu));
  gc.write(poll_hi, hi32(s.wptr_poll_gpu));
  gc.write(rpa_hi, hi32(s.rptr_report_gpu));
  gc.write(rpa_lo, lo32(s.rptr_report_gpu) & 0xFFFFFFFCu);
  control = (control & ~(m(R::kRptrWritebackEnable) | m(R::kWptrPollEnable) | m(R::kF32WptrPollEnable))) |
            R::kRptrWritebackEnable.place(1) | R::kF32WptrPollEnable.place(1);
  // 7. Ring base.
  gc.write(base, lo32(s.ring_gpu >> 8));
  gc.write(base_hi, lo32(s.ring_gpu >> 40));
  // 8. The write pointer under MINOR_PTR_UPDATE, the doorbell.
  gc.write(minor, 1);
  gc.write(wptr, lo32(bytes));
  gc.write(wptr_hi, hi32(bytes));
  (void)gc.update(doorbell, m(gc::Sdma0Queue0Doorbell::kEnable), m(gc::Sdma0Queue0Doorbell::kEnable));
  (void)gc.update(doorbell_offset, m(gc::Sdma0Queue0DoorbellOffset::kOffset), gc::Sdma0Queue0DoorbellOffset::kOffset.place(s.doorbell_slot));
  gc.write(minor, 0);
  // 9. Watchdog, UTCL1.
  uint64_t hang = s.usec_timeout_us / 100'000;
  hang = hang < 1 ? 1 : hang;
  hang = hang > 0xFF ? 0xFF : hang;
  (void)gc.update(watchdog, m(gc::Sdma0WatchdogCntl::kQueueHangCount), gc::Sdma0WatchdogCntl::kQueueHangCount.place(static_cast<uint32_t>(hang)));
  using U = gc::Sdma0Utcl1Cntl;
  (void)gc.update(utcl1, m(U::kRespMode) | m(U::kRedoDelay), U::kRespMode.place(kUtcl1RespMode) | U::kRedoDelay.place(kUtcl1RedoDelay));
  using P = gc::Sdma0Utcl1Page;
  const uint32_t old_page = gc.read(page);
  gc.write(page, ((old_page & kUtcl1PageKeep) & ~(m(P::kRdL2Policy) | m(P::kWrL2Policy))) | P::kLlcNoalloc.place(1));
  // 10. Run: un-halt with thread 1 out of reset, the ring and the IBs on.
  (void)gc.update(f32, m(F::kHalt) | m(F::kTh1Reset), 0);
  gc.write(rb_cntl, control | R::kRbEnable.place(1));
  (void)gc.update(ib_cntl, m(gc::Sdma0Queue0IbCntl::kIbEnable), m(gc::Sdma0Queue0IbCntl::kIbEnable));
  return gc.faulted() ? SdmaStatus::kUnreachable : SdmaStatus::kOk;
}

SdmaStatus sdma_stop(AmdNavi3xGc& gc, uint32_t instances) {
  if (instances == 0 || instances > kMaxSdmaInstances) [[unlikely]] return SdmaStatus::kBadConfig;
  for (uint32_t i = 0; i < instances; ++i) {
    const reg::Reg rb = sdma_queue_register(gc.at<gc::Sdma0Queue0RbCntl>(), i, 0);
    const reg::Reg ib = sdma_queue_register(gc.at<gc::Sdma0Queue0IbCntl>(), i, 0);
    const reg::Reg f32 = sdma_register(gc.at<gc::Sdma0F32Cntl>(), i);
    const reg::Reg regs[] = {rb, ib, f32};
    if (!reachable_all(gc, regs)) [[unlikely]] return SdmaStatus::kUnreachable;
    (void)gc.update(rb, m(gc::Sdma0Queue0RbCntl::kRbEnable), 0);
    (void)gc.update(ib, m(gc::Sdma0Queue0IbCntl::kIbEnable), 0);
    (void)gc.update(f32, m(gc::Sdma0F32Cntl::kHalt), m(gc::Sdma0F32Cntl::kHalt));
  }
  return SdmaStatus::kOk;
}

bool sdma_idle(AmdNavi3xGc& gc, uint32_t instances) {
  if (instances == 0 || instances > kMaxSdmaInstances) [[unlikely]] return false;
  for (uint32_t i = 0; i < instances; ++i) {
    const uint32_t status = gc.read(sdma_register(gc.at<gc::Sdma0StatusReg>(), i));
    if (status == 0xFFFFFFFFu || gc::Sdma0StatusReg::kIdle.take(status) == 0) return false;   // (busy is an ordinary answer)
  }
  return true;
}

SdmaStatus sdma_ring_test(amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us) {
  if (ring.type() != amd_core::RingType::kSdma && ring.type() != amd_core::RingType::kSdmaPage) [[unlikely]] return SdmaStatus::kBadConfig;
  amd_core::AmdCoreWriteback& wb = ring.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return SdmaStatus::kRingError;
  wb.write(*slot, kSdmaTestPreset);
  // A linear WRITE of one dword: 5 words.
  constexpr uint32_t kWords = 5;
  uint32_t start = 0;
  if (ring.begin(kWords, &start) != amd_core::RingError::kNone) [[unlikely]] {
    wb.free(*slot);
    ring.set_ready(false);
    return SdmaStatus::kRingError;
  }
  amd_core::AmdCoreSdmaWriter writer(ring.words(), start, kWords, amd_core::SdmaVersion::k6);
  const uint32_t pattern = kSdmaTestPattern;
  writer.write_linear(wb.gpu_address(*slot), ArrayView<const uint32_t>(&pattern, 1));
  if (!writer.ok()) [[unlikely]] {
    ring.undo();
    wb.free(*slot);
    ring.set_ready(false);
    return SdmaStatus::kRingError;
  }
  ring.commit(writer.written());
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return wb.read(*slot) == kSdmaTestPattern; });
  wb.free(*slot);
  ring.set_ready(done);
  return done ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus sdma_preempt(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, uint32_t instance, uint32_t trail, driver::ITimeSource& time,
                        uint64_t timeout_us) {
  if (instance >= kMaxSdmaInstances || ring.type() != amd_core::RingType::kSdma) [[unlikely]] return SdmaStatus::kBadConfig;
  const reg::Reg preempt = sdma_queue_register(gc.at<gc::Sdma0Queue0Preempt>(), instance, 0);
  if (!reachable_all(gc, ArrayView<const reg::Reg>(&preempt, 1))) [[unlikely]] return SdmaStatus::kUnreachable;
  constexpr uint32_t kFenceWords = 4;
  uint32_t start = 0;
  if (ring.begin(kFenceWords, &start) != amd_core::RingError::kNone) [[unlikely]] return SdmaStatus::kRingError;
  amd_core::AmdCoreSdmaWriter writer(ring.words(), start, kFenceWords, amd_core::SdmaVersion::k6);
  writer.fence32(ring.slot_address(ring.trail_slot()), trail);
  if (!writer.ok()) [[unlikely]] {
    ring.undo();
    return SdmaStatus::kRingError;
  }
  ring.commit(writer.written());
  gc.write(preempt, 1);
  amd_core::AmdCoreWriteback& wb = ring.writeback();
  const uint32_t trail_slot = ring.trail_slot();
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return wb.read(trail_slot) == trail; });
  gc.write(preempt, 0);
  return done ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus sdma_queue_reset(AmdNavi3xGc& gc, uint32_t instance, uint32_t queue, driver::ITimeSource& time, uint64_t timeout_us) {
  if (instance >= kMaxSdmaInstances || queue >= kSdmaQueuesPerInstance) [[unlikely]] return SdmaStatus::kBadConfig;
  const reg::Reg request = sdma_register(gc.at<gc::Sdma0QueueResetReq>(), instance);
  if (!reachable_all(gc, ArrayView<const reg::Reg>(&request, 1))) [[unlikely]] return SdmaStatus::kUnreachable;
  gc.write(request, 1u << queue);
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return gc.read(request) == 0; });
  return done ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus sdma_soft_reset(AmdNavi3xGc& gc, uint32_t instance, driver::ITimeSource& time) {
  if (instance >= kMaxSdmaInstances) [[unlikely]] return SdmaStatus::kBadConfig;
  const reg::Reg rb = sdma_queue_register(gc.at<gc::Sdma0Queue0RbCntl>(), instance, 0);
  const reg::Reg ib = sdma_queue_register(gc.at<gc::Sdma0Queue0IbCntl>(), instance, 0);
  const reg::Reg freeze = sdma_register(gc.at<gc::Sdma0Freeze>(), instance);
  const reg::Reg f32 = sdma_register(gc.at<gc::Sdma0F32Cntl>(), instance);
  const reg::Reg preempt = sdma_queue_register(gc.at<gc::Sdma0Queue0Preempt>(), instance, 0);
  const reg::Reg grbm = gc.at<gc::GrbmSoftReset>();
  const reg::Reg regs[] = {rb, ib, freeze, f32, preempt, grbm};
  if (!reachable_all(gc, regs)) [[unlikely]] return SdmaStatus::kUnreachable;
  // Halt the queue.
  (void)gc.update(rb, m(gc::Sdma0Queue0RbCntl::kRbEnable), 0);
  (void)gc.update(ib, m(gc::Sdma0Queue0IbCntl::kIbEnable), 0);
  (void)gc.update(freeze, m(gc::Sdma0Freeze::kFreeze), m(gc::Sdma0Freeze::kFreeze));
  using F = gc::Sdma0F32Cntl;
  (void)gc.update(f32, m(F::kHalt) | m(F::kTh1Reset), m(F::kHalt) | m(F::kTh1Reset));
  gc.write(preempt, 0);
  time.delay_us(kSoftResetWaitUs);
  const uint32_t bit = gc::GrbmSoftReset::kSoftResetSdma0.place(1) << instance;
  gc.write(grbm, bit);
  (void)gc.read(grbm);
  time.delay_us(kSoftResetWaitUs);
  gc.write(grbm, 0);
  (void)gc.read(grbm);
  time.delay_us(kSoftResetWaitUs);
  return SdmaStatus::kOk;
}

uint32_t read_sdma_ib_cntl(AmdNavi3xGc& gc) { return gc.read<gc::Sdma0Queue0IbCntl>(); }

MqdError build_sdma_mqd(ArrayView<uint32_t> mqd, const SdmaQueueSpec& s) {
  namespace f = mqd::sdma;
  if (mqd.size() < f::kDwords) [[unlikely]] return MqdError::TooSmall;
  const uint32_t size_log2 = log2_exact(s.ring_bytes, 32);
  if (size_log2 == 0) [[unlikely]] return MqdError::BadRing;
  constexpr uint64_t kTop = uint64_t{1} << 48;
  if ((s.ring_gpu & 0xFF) != 0 || s.ring_gpu >= kTop || (s.rptr_report_gpu & 3) != 0 || s.rptr_report_gpu >= kTop ||
      (s.wptr_poll_gpu & 3) != 0 || s.wptr_poll_gpu >= kTop || (s.csa_gpu & (kSdmaCsaAlign - 1)) != 0 || s.csa_gpu >= kTop ||
      (s.fence_gpu & 3) != 0 || s.fence_gpu >= kTop) [[unlikely]] {
    return MqdError::BadAddress;
  }
  if (s.doorbell_slot > gc::Sdma0Queue0DoorbellOffset::kOffset.take(~0u)) [[unlikely]] return MqdError::BadDoorbell;
  mqd.first(f::kDwords).fill(0);
  using R = gc::Sdma0Queue0RbCntl;
  mqd[f::kSdmaxRlcxRbCntl] = R::kRbSize.place(size_log2 - 2) | R::kRptrWritebackEnable.place(1) | R::kRptrWritebackTimer.place(4) |
                             R::kF32WptrPollEnable.place(1);
  const uint64_t base = s.ring_gpu >> 8;
  mqd[f::kSdmaxRlcxRbBase] = lo32(base);
  mqd[f::kSdmaxRlcxRbBaseHi] = hi32(base);
  mqd[f::kSdmaxRlcxRbWptrPollAddrLo] = lo32(s.wptr_poll_gpu);
  mqd[f::kSdmaxRlcxRbWptrPollAddrHi] = hi32(s.wptr_poll_gpu);
  mqd[f::kSdmaxRlcxRbRptrAddrLo] = lo32(s.rptr_report_gpu);
  mqd[f::kSdmaxRlcxRbRptrAddrHi] = hi32(s.rptr_report_gpu);
  mqd[f::kSdmaxRlcxIbCntl] = s.ib_cntl;
  mqd[f::kSdmaxRlcxDoorbellOffset] = gc::Sdma0Queue0DoorbellOffset::kOffset.place(s.doorbell_slot);
  mqd[f::kSdmaxRlcxDoorbell] = gc::Sdma0Queue0Doorbell::kEnable.place(1);
  mqd[f::kSdmaxRlcxSkipCntl] = 0;
  mqd[f::kSdmaxRlcxContextStatus] = 0;
  mqd[f::kSdmaxRlcxDoorbellLog] = 0;
  mqd[f::kSdmaxRlcxRbAqlCntl] = kSdmaRbAqlCntlDefault;
  mqd[f::kSdmaxRlcxDummyReg] = kSdmaDummyRegDefault;
  mqd[f::kSdmaxRlcxCsaAddrLo] = lo32(s.csa_gpu);
  mqd[f::kSdmaxRlcxCsaAddrHi] = hi32(s.csa_gpu);
  mqd[f::kSdmaxRlcxF32Dbg0] = lo32(s.fence_gpu);
  mqd[f::kSdmaxRlcxF32Dbg1] = hi32(s.fence_gpu);
  return MqdError::None;
}

}  // namespace hardware::amd_navi3x
