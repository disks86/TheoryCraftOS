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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t kSelfCheckIdleUs = 1'000'000;
}  // namespace

bool VmwSvgaIrq::install(bool has_irqmask, driver::IInterruptLines* lines, IVmwSvgaMessageTarget* target, IVmwSvgaIrqListener* listener) {
  uninstall();
  listener_ = listener;
  supported_ = has_irqmask;
  installed_ = true;
  self_checked_ = false;
  __atomic_store_n(&pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&seen_, 0u, __ATOMIC_RELEASE);
  (void)work_.start("vmw-svga irq", &VmwSvgaIrq::thread_half, this);   // (false: pumped from wait_until)
  if (!supported_) return false;
  // Stale bits from the firmware or an earlier driver: read and write back (7.1 step 9). SVGA_REG_IRQMASK stays 0.
  registers_.acknowledge_irq(registers_.irq_status());
  if (!lines || !target) return false;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value()) return false;
  if (!target->program_message(message.value().vector)) [[unlikely]] return false;
  message_programmed_ = true;
  target_ = target;
  line_ = message.value().number;
  // Message interrupts are edges: one per message the device sends.
  if (!lines->attach(line_, false, true, &VmwSvgaIrq::fast_routine, this, "vmw-svga")) {
    target->clear_message();
    message_programmed_ = false;
    target_ = nullptr;
    return false;
  }
  lines_ = lines;
  __atomic_store_n(&delivered_, true, __ATOMIC_RELEASE);
  return true;
}

void VmwSvgaIrq::stop_delivery() {
  if (!__atomic_load_n(&delivered_, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&delivered_, false, __ATOMIC_RELEASE);
  if (lines_) lines_->detach(line_, &VmwSvgaIrq::fast_routine, this);
  lines_ = nullptr;
  if (target_ && message_programmed_) target_->clear_message();
  message_programmed_ = false;
  target_ = nullptr;
}

void VmwSvgaIrq::uninstall() {
  if (!installed_) return;
  if (supported_) {
    kernel::ScopedMutex guard(mask_mutex_);
    for (uint32_t& count : counts_) count = 0;
    write_mask_locked(0);
    registers_.acknowledge_irq(registers_.irq_status());
  }
  stop_delivery();
  work_.stop();
  installed_ = false;
  supported_ = false;
  listener_ = nullptr;
}

void VmwSvgaIrq::write_mask_locked(uint32_t mask) {
  __atomic_store_n(&enabled_, mask, __ATOMIC_RELEASE);   // (before the register: an interrupt the write lets through is not masked away)
  if (supported_) registers_.write(reg::kRegIrqmask, mask);
}

void VmwSvgaIrq::enable(uint32_t flags) {
  kernel::ScopedMutex guard(mask_mutex_);
  uint32_t fresh = 0;
  for (uint32_t bit = 0; bit < kFlagCount; ++bit) {
    if ((flags & (1u << bit)) == 0) continue;
    if (counts_[bit]++ == 0) fresh |= 1u << bit;
  }
  if (fresh == 0) return;
  // Acknowledge first, then unmask (Svga.md 14): an old event of the flag does not count for the new waiter.
  if (supported_) registers_.acknowledge_irq(fresh);
  write_mask_locked(enabled() | fresh);
}

void VmwSvgaIrq::disable(uint32_t flags) {
  kernel::ScopedMutex guard(mask_mutex_);
  uint32_t gone = 0;
  for (uint32_t bit = 0; bit < kFlagCount; ++bit) {
    if ((flags & (1u << bit)) == 0 || counts_[bit] == 0) continue;
    if (--counts_[bit] == 0) gone |= 1u << bit;
  }
  if (gone == 0) return;
  write_mask_locked(enabled() & ~gone);
}

bool VmwSvgaIrq::on_interrupt() {
  if (!supported_) return false;
  const uint32_t status = registers_.irq_status();
  // All-ones: a device that is gone, not an interrupt of this one.
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  registers_.acknowledge_irq(status);
  __atomic_or_fetch(&seen_, status, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&interrupts_, 1u, __ATOMIC_ACQ_REL);
  if ((status & reg::kIrqflagFifoProgress) != 0) __atomic_add_fetch(&progress_events_, 1u, __ATOMIC_ACQ_REL);
  const uint32_t flags = status & __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE);
  if (flags != 0) {
    __atomic_or_fetch(&pending_, flags, __ATOMIC_ACQ_REL);
    work_.signal();
  }
  return true;
}

void VmwSvgaIrq::service() {
  if (!delivered()) {
    if (supported_) (void)on_interrupt();
    // Without delivery nothing tells the unit what finished: every source is looked at.
    __atomic_or_fetch(&pending_, kIrqPollAll, __ATOMIC_ACQ_REL);
    work_.signal();
  }
  if (!work_.threaded()) (void)work_.pump();
}

void VmwSvgaIrq::thread_half(void* context) { static_cast<VmwSvgaIrq*>(context)->run_thread_half(); }

void VmwSvgaIrq::run_thread_half() {
  const uint32_t flags = __atomic_exchange_n(&pending_, 0u, __ATOMIC_ACQ_REL);
  if (flags != 0 && listener_) listener_->on_irq_flags(flags);
  {
    kernel::ScopedMutex guard(wait_mutex_);
    __atomic_add_fetch(&generation_, 1u, __ATOMIC_ACQ_REL);
  }
  ran_.notify_all();
}

bool VmwSvgaIrq::sleep_for_thread_half(uint64_t generation, uint64_t slice_us) {
  kernel::ScopedMutex guard(wait_mutex_);
  if (__atomic_load_n(&generation_, __ATOMIC_ACQUIRE) != generation) return true;
  const bool woken = ran_.wait(wait_mutex_, slice_us);
  return woken || __atomic_load_n(&generation_, __ATOMIC_ACQUIRE) != generation;
}

bool VmwSvgaIrq::wait_device_idle_bounded() { return wait_device_idle(registers_, time_, kSelfCheckIdleUs); }

}  // namespace hardware::vmw_svga
