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

// The interrupt of a VMware SVGA device (Svga.md 4 "Interrupts", 7.1 step 9, 7.2 step 6, 14).
//
// One status word (SVGA II: the I/O port BAR0 + 8; SVGA3: SVGA_REG_IRQ_STATUS) and one mask (SVGA_REG_IRQMASK) share the SVGA_IRQFLAG_* bits. The
// device raises an interrupt only with SVGA_CAP_IRQMASK and only for flags enabled in the mask.
//
//   install()      7.1 step 9: the stale status is acknowledged, one message line is allocated, programmed into the function's MSI capability (through
//                  IVmwSvgaMessageTarget) and attached; the mask stays 0. Without a line, without a target, or when attach() refuses, the unit polls.
//   on_interrupt() the fast routine, in the order of 14: status (0: not ours), acknowledge, mask with the flags enabled in software, then the thread half
//                  is signalled. It only touches the status port and atomics.
//   enable() / disable()   per-flag reference counts (Linux enables FIFO_PROGRESS, the fence flags and COMMAND_BUFFER only while someone waits, ERROR
//                  while command buffers are in use): a flag that becomes enabled is acknowledged in the status first, then set in the mask.
//   wait_until()   every wait of the unit: runs service() (the status is read by hand when no line is attached, the thread half is pumped when there is
//                  no thread), then sleeps until the thread half ran or a slice passed. The predicate is looked at again after each, so a lost or
//                  never-raised interrupt only costs latency (a slice), never a hang. Timeouts are counted through the ITimeSource.
//   self_check()   the SDK's check of the interrupt path after enable (Svga.md 4): ANY_FENCE enabled, status cleared, a fence, SYNC, BUSY polled to 0,
//                  mask 0, and the ANY_FENCE bit must have been seen. A device that fails it is driven by polling.
//   uninstall()    7.2 step 6: IRQMASK = 0, the status read and written back, the line detached, the message cleared, the thread stopped.
//
// Linux allocates up to six vectors and installs the same handler on each; this unit uses one message line: the handler reads the whole status word,
// which is correct whatever flag the device signals on which vector (Svga.md 19, "MSI-X vector per interrupt flag").
//
// Lock order: the mask lock is taken around the IRQMASK write (register file lock inside it); the wait lock only around the generation counter. The thread
// half (the listener) is called with no lock of this class held.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::vmw_svga {

// What the thread half does with the flags that arrived. In polling mode it is called with kIrqPollAll: every completion source is looked at.
class IVmwSvgaIrqListener {
 public:
  virtual void on_irq_flags(uint32_t flags) = 0;

 protected:
  constexpr IVmwSvgaIrqListener() = default;
  ~IVmwSvgaIrqListener() = default;
};

// The PCI function's MSI capability, programmed by the registration (PciMsi over the bus in the kernel, a recorder in tests).
class IVmwSvgaMessageTarget {
 public:
  // Programs the message for `vector` and enables MSI. False: the function has no usable MSI capability.
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  // Disables MSI again.
  virtual void clear_message() = 0;

 protected:
  constexpr IVmwSvgaMessageTarget() = default;
  ~IVmwSvgaMessageTarget() = default;
};

inline constexpr uint32_t kIrqAllFlags = reg::kIrqflagAnyFence | reg::kIrqflagFifoProgress | reg::kIrqflagFenceGoal | reg::kIrqflagCommandBuffer |
                                         reg::kIrqflagError | reg::kIrqflagRegFenceGoal;
inline constexpr uint32_t kIrqPollAll = kIrqAllFlags;

class VmwSvgaIrq {
 public:
  static constexpr uint64_t kWaitSliceUs = 10'000;    // with a line and a thread: the predicate is looked at again at least this often
  static constexpr uint64_t kPollTickUs = 200;        // without: the wait between two looks
  static constexpr uint64_t kSelfCheckTimeoutUs = 1'000'000;
  static constexpr uint32_t kFlagCount = 7;

  VmwSvgaIrq(VmwSvgaRegisterFile& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  ~VmwSvgaIrq() { uninstall(); }
  VmwSvgaIrq(const VmwSvgaIrq&) = delete;
  VmwSvgaIrq& operator=(const VmwSvgaIrq&) = delete;

  // 7.1 step 9. `has_irqmask`: SVGA_CAP_IRQMASK (without it the device has no interrupt and the status is never touched). `lines` and `target` may be
  // null (polling). `listener` is the thread half. Returns whether interrupts are delivered; polling is not a failure.
  bool install(bool has_irqmask, driver::IInterruptLines* lines, IVmwSvgaMessageTarget* target, IVmwSvgaIrqListener* listener);
  // 7.2 step 6. Safe to call twice.
  void uninstall();

  bool supported() const { return supported_; }
  // A line is attached: the device's interrupts arrive by themselves.
  bool delivered() const { return __atomic_load_n(&delivered_, __ATOMIC_ACQUIRE); }
  bool threaded() const { return work_.threaded(); }
  uint32_t line() const { return line_; }
  // The flags currently enabled in SVGA_REG_IRQMASK.
  uint32_t enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  uint32_t references(uint32_t flag_bit) const { return flag_bit < kFlagCount ? counts_[flag_bit] : 0; }

  // Reference-counted. Without SVGA_CAP_IRQMASK they only count (the mask register is not written).
  void enable(uint32_t flags);
  void disable(uint32_t flags);

  // The fast routine (InterruptRoutine): `context` is the VmwSvgaIrq.
  static bool fast_routine(void* context) { return static_cast<VmwSvgaIrq*>(context)->on_interrupt(); }
  bool on_interrupt();

  // One look by hand: the status when no line is attached (and every source, kIrqPollAll, so completions are found even without a flag enabled), then
  // the thread half when no thread runs it.
  void service();
  // Waits until `ready()` or `timeout_us` passed. True if ready.
  template <class Ready>
  [[nodiscard]] bool wait_until(Ready&& ready, uint64_t timeout_us) {
    const uint64_t start = time_.now_us();
    uint64_t waited = 0;
    for (;;) {
      const uint64_t generation = __atomic_load_n(&generation_, __ATOMIC_ACQUIRE);
      service();
      if (ready()) return true;
      const uint64_t clock = time_.now_us() - start;
      const uint64_t elapsed = clock > waited ? clock : waited;
      if (elapsed >= timeout_us) return false;
      const uint64_t left = timeout_us - elapsed;
      if (delivered() && threaded()) {
        const uint64_t slice = left < kWaitSliceUs ? left : kWaitSliceUs;
        if (!sleep_for_thread_half(generation, slice)) waited = elapsed + slice;
      } else {
        const uint64_t slice = left < kPollTickUs ? left : kPollTickUs;
        time_.delay_us(slice);
        waited = elapsed + slice;
      }
    }
  }

  // The SDK's interrupt check. `emit_fence` puts one SVGA_CMD_FENCE in the command path and pings (false: it could not). True when ANY_FENCE was seen;
  // on false (with a line attached) the line is detached and the unit polls from now on. Nothing to check (no IRQMASK) also answers true.
  template <class EmitFence>
  [[nodiscard]] bool self_check(EmitFence&& emit_fence) {
    if (!supported_) return true;
    __atomic_and_fetch(&seen_, ~reg::kIrqflagAnyFence, __ATOMIC_ACQ_REL);
    enable(reg::kIrqflagAnyFence);   // (acknowledges ANY_FENCE first: the status is clear of it)
    bool ok = emit_fence();
    if (ok) ok = wait_device_idle_bounded();
    // The bit is seen by the fast routine when a line is attached, else it is still in the status register.
    const bool seen = ok && wait_until([&] { return (__atomic_load_n(&seen_, __ATOMIC_ACQUIRE) & reg::kIrqflagAnyFence) != 0; }, kSelfCheckTimeoutUs);
    disable(reg::kIrqflagAnyFence);
    self_checked_ = seen;
    if (!seen && delivered()) [[unlikely]] stop_delivery();
    return seen;
  }
  bool self_checked() const { return self_checked_; }
  // The flags the fast routine (or service()) has seen in the status since install (for the self-check and tests).
  uint32_t seen() const { return __atomic_load_n(&seen_, __ATOMIC_ACQUIRE); }
  uint64_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_ACQUIRE); }
  // How often FIFO_PROGRESS was seen in the status.
  uint64_t progress_events() const { return __atomic_load_n(&progress_events_, __ATOMIC_ACQUIRE); }

 private:
  static void thread_half(void* context);
  void run_thread_half();
  // False if the slice ran out without the thread half running.
  bool sleep_for_thread_half(uint64_t generation, uint64_t slice_us);
  [[nodiscard]] bool wait_device_idle_bounded();
  void stop_delivery();
  void write_mask_locked(uint32_t mask);

  VmwSvgaRegisterFile& registers_;
  driver::ITimeSource& time_;
  IVmwSvgaIrqListener* listener_ = nullptr;
  driver::IInterruptLines* lines_ = nullptr;
  IVmwSvgaMessageTarget* target_ = nullptr;
  driver::DeferredWork work_;
  bool supported_ = false;
  bool installed_ = false;
  bool message_programmed_ = false;
  bool self_checked_ = false;
  uint32_t line_ = 0;
  kernel::Mutex mask_mutex_;
  uint32_t counts_[kFlagCount] = {};
  kernel::Mutex wait_mutex_;
  kernel::ConditionVariable ran_;

  // Written by the fast routine on any core: kept off the lines the waiters and the mask writers use.
  alignas(kCacheLineBytes) uint32_t pending_ = 0;
  uint32_t seen_ = 0;
  uint64_t interrupts_ = 0;
  uint64_t progress_events_ = 0;
  alignas(kCacheLineBytes) uint32_t enabled_ = 0;
  bool delivered_ = false;
  uint64_t generation_ = 0;
};

// The FIFO's wait for space with interrupts (Svga.md 10.2 step 4): FIFO_PROGRESS enabled while waiting, and back after at most one slice so that the FIFO
// looks at its space again (a lost interrupt costs a slice, not the 3 s lock-up limit). Installed only on a device with SVGA_CAP_IRQMASK.
class VmwSvgaFifoProgressWaiter final : public IVmwSvgaFifoWaiter {
 public:
  explicit VmwSvgaFifoProgressWaiter(VmwSvgaIrq& irq) : irq_(irq) {}
  bool wait_for_fifo_progress(uint64_t timeout_us) override {
    const uint64_t start = irq_.progress_events();
    irq_.enable(reg::kIrqflagFifoProgress);
    const uint64_t limit = timeout_us < VmwSvgaIrq::kWaitSliceUs ? timeout_us : VmwSvgaIrq::kWaitSliceUs;
    const bool progress = irq_.wait_until([&] { return irq_.progress_events() != start; }, limit);
    irq_.disable(reg::kIrqflagFifoProgress);
    return progress;
  }

 private:
  VmwSvgaIrq& irq_;
};

}  // namespace hardware::vmw_svga
