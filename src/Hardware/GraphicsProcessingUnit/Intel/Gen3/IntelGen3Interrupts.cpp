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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

void IntelGen3Interrupts::clear_twice(uint32_t offset) {
  // 6: a write-1-to-clear register with a second latch is cleared by two writes, each followed by a read.
  mmio_.write32(offset, 0xFFFFFFFFu);
  (void)mmio_.read32(offset);
  mmio_.write32(offset, 0xFFFFFFFFu);
  (void)mmio_.read32(offset);
}

void IntelGen3Interrupts::write_imr(uint32_t value) {
  mmio_.write32(reg::kImr, value);
  (void)mmio_.read32(reg::kImr);
}

void IntelGen3Interrupts::disable_and_clear() {
  if (display_) display_->mask_and_clear();
  mmio_.write32(reg::kEmr, 0xFFFFFFFFu);
  (void)mmio_.read32(reg::kEmr);
  clear_twice(reg::kEir);
  {
    kernel::ScopedMutex guard(mutex_);
    imr_ = 0xFFFFFFFFu;
    write_imr(imr_);
  }
  mmio_.write32(reg::kIer, 0);
  clear_twice(reg::kIir);
}

uint32_t IntelGen3Interrupts::error_mask() const {
  uint32_t report = reg::kErrRefreshTimer;
  if (!chip_.fbc_spurious_page_table_errors()) report |= reg::kErrPageTable;
  return ~report;
}

void IntelGen3Interrupts::enable() {
  clear_twice(reg::kEir);
  mmio_.write32(reg::kEmr, error_mask());
  (void)mmio_.read32(reg::kEmr);
  const uint32_t always = (display_ ? display_->always_unmasked() : 0u) | reg::kIrqMasterError;
  if (mmio_.read32(reg::kIir) != 0) clear_twice(reg::kIir);
  mmio_.write32(reg::kIer, always | reg::kIrqUser);
  kernel::ScopedMutex guard(mutex_);
  // The user interrupt stays unmasked if waiters already exist (a re-enable after a reset with requests outstanding).
  imr_ = ~always;
  if (waiters_) imr_ &= ~reg::kIrqUser;
  write_imr(imr_);
}

void IntelGen3Interrupts::add_waiter() {
  kernel::ScopedMutex guard(mutex_);
  if (waiters_++ == 0) {
    imr_ &= ~reg::kIrqUser;
    write_imr(imr_);
  }
}

void IntelGen3Interrupts::remove_waiter() {
  kernel::ScopedMutex guard(mutex_);
  if (waiters_ == 0) [[unlikely]] return;
  if (--waiters_ == 0) {
    imr_ |= reg::kIrqUser;
    write_imr(imr_);
  }
}

void IntelGen3Interrupts::update_display_mask(uint32_t mask, uint32_t value) {
  mask &= ~reg::kIrqUser;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t next = (imr_ & ~mask) | (value & mask);
  if (next == imr_) return;
  imr_ = next;
  write_imr(imr_);
}

uint32_t IntelGen3Interrupts::imr() const {
  kernel::ScopedMutex guard(mutex_);
  return imr_;
}

InterruptReport IntelGen3Interrupts::handle(IIntelGen3Completion* completion) {
  InterruptReport report;
  const uint32_t iir = mmio_.read32(reg::kIir);
  if (iir == 0 || iir == 0xFFFFFFFFu) return report;   // not ours (shared line), or a device that went away
  report.ours = true;
  report.iir = iir;
  if (display_) display_->acknowledge(iir);
  if (iir & reg::kIrqMasterError) {
    const uint32_t eir = mmio_.read32(reg::kEir);
    mmio_.write32(reg::kEir, eir);
    const uint32_t stuck = mmio_.read32(reg::kEir);
    report.eir = eir;
    if (stuck != 0) {
      // A new edge later needs the stuck bits masked: EMR all-ones, then the old value with the stuck bits.
      const uint32_t emr = mmio_.read32(reg::kEmr);
      mmio_.write32(reg::kEmr, 0xFFFFFFFFu);
      mmio_.write32(reg::kEmr, emr | stuck);
      report.stuck = stuck;
    }
    report.pgtbl_er = mmio_.read32(reg::kPgtblEr);
  }
  mmio_.write32(reg::kIir, iir);
  report.user = (iir & reg::kIrqUser) != 0;
  if (report.user && completion) completion->complete();
  if (display_) display_->handle();
  return report;
}

}  // namespace hardware::intel_gen3
