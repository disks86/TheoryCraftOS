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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterrupts.hpp"

namespace hardware::mali_csf {

// --- One block.

void MaliCsfIrqLine::configure(driver::IRegisterSpace& gpu, uint32_t base, bool clear_first, uint32_t fixed_mask, MaskSource source, Handler handler,
                               void* context) {
  gpu_ = &gpu;
  base_ = base;
  clear_first_ = clear_first;
  fixed_ = fixed_mask;
  source_ = source;
  handler_ = handler;
  context_ = context;
}

bool MaliCsfIrqLine::fast() {
  if (!gpu_ || suspended()) return false;
  const uint32_t status = gpu_->read32(base_ + kIrqStatus);
  // (all-ones: the block has no power; a line shared with another device must not be claimed for it)
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  gpu_->write32(base_ + kIrqMask, 0);
  __atomic_store_n(&pending_, true, __ATOMIC_RELEASE);
  return true;
}

void MaliCsfIrqLine::run() {
  if (!gpu_) [[unlikely]] return;
  kernel::ScopedMutex guard(mutex_);
  if (suspended()) return;   // (resume() drops what is pending)
  __atomic_add_fetch(&runs_, 1u, __ATOMIC_ACQ_REL);
  uint32_t round = 0;
  for (;; ++round) {
    const uint32_t enabled = this->enabled();
    const uint32_t raw = gpu_->read32(base_ + kIrqRawstat);
    if (raw == 0xFFFFFFFFu) [[unlikely]] break;   // no power: nothing can be read
    const uint32_t bits = raw & enabled;
    if (bits == 0) break;
    if (round == kIrqRunRounds) [[unlikely]] {
      __atomic_add_fetch(&cut_short_, 1u, __ATOMIC_ACQ_REL);
      break;
    }
    if (clear_first_) gpu_->write32(base_ + kIrqClear, bits);
    __atomic_add_fetch(&rounds_, 1u, __ATOMIC_ACQ_REL);
    if (handler_) handler_(context_, bits);
  }
  if (!suspended()) gpu_->write32(base_ + kIrqMask, enabled());
}

void MaliCsfIrqLine::suspend() {
  if (!gpu_) return;
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
  kernel::ScopedMutex guard(mutex_);   // (waits for a run() in progress; it sees `suspended_` and leaves MASK alone)
  gpu_->write32(base_ + kIrqMask, 0);
  __atomic_store_n(&pending_, false, __ATOMIC_RELEASE);
}

void MaliCsfIrqLine::resume() {
  if (!gpu_) return;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t enabled = this->enabled();
  gpu_->write32(base_ + kIrqClear, enabled);
  gpu_->write32(base_ + kIrqMask, enabled);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

// --- Every block.

MaliCsfInterrupts::MaliCsfInterrupts(driver::IRegisterSpace& gpu, const MaliCsfIrqHandlers& h) {
  lines_[kGpu].configure(gpu, kGpuIrqBlock, true, h.gpu_mask, nullptr, h.gpu, h.context);
  if (h.pwr) lines_[kPwr].configure(gpu, kPwrIrqBlock, true, h.pwr_mask, nullptr, h.pwr, h.context);
  lines_[kMmu].configure(gpu, kMmuIrqBlock, false, 0xFFFFu, h.mmu_mask, h.mmu, h.context);
  lines_[kJob].configure(gpu, kJobIrqBlock, true, 0xFFFFFFFFu, nullptr, h.job, h.context);
}

bool MaliCsfInterrupts::fire(Block block) {
  if (!lines_[block].fast()) return false;
  work_.signal();
  return true;
}

bool MaliCsfInterrupts::on_gpu(void* context) { return static_cast<MaliCsfInterrupts*>(context)->fire(kGpu); }
bool MaliCsfInterrupts::on_pwr(void* context) { return static_cast<MaliCsfInterrupts*>(context)->fire(kPwr); }
bool MaliCsfInterrupts::on_mmu(void* context) { return static_cast<MaliCsfInterrupts*>(context)->fire(kMmu); }
bool MaliCsfInterrupts::on_job(void* context) { return static_cast<MaliCsfInterrupts*>(context)->fire(kJob); }
void MaliCsfInterrupts::work(void* context) { static_cast<MaliCsfInterrupts*>(context)->run_work(); }

void MaliCsfInterrupts::start(driver::IInterruptLines* interrupts, const MaliCsfIrqNumbers& numbers) {
  if (started_) return;
  started_ = true;
  interrupts_ = interrupts;
  numbers_[kGpu] = numbers_[kPwr] = numbers.gpu;
  numbers_[kMmu] = numbers.mmu;
  numbers_[kJob] = numbers.job;
  (void)work_.start("mali-csf", &work, this);   // (false: no thread; poll() pumps the work)
  if (!interrupts) return;
  static constexpr const char* kNames[kBlocks] = {"mali-gpu", "mali-pwr", "mali-mmu", "mali-job"};
  static constexpr driver::InterruptRoutine kRoutines[kBlocks] = {&on_gpu, &on_pwr, &on_mmu, &on_job};
  for (uint32_t b = 0; b < kBlocks; ++b) {
    if (!lines_[b].configured()) continue;
    attached_[b] = interrupts->attach(numbers_[b], true, true, kRoutines[b], this, kNames[b]);   // (level, active high: as the firmware set it)
  }
}

void MaliCsfInterrupts::stop() {
  if (!started_) return;
  static constexpr driver::InterruptRoutine kRoutines[kBlocks] = {&on_gpu, &on_pwr, &on_mmu, &on_job};
  for (uint32_t b = 0; b < kBlocks; ++b) {
    if (attached_[b] && interrupts_) interrupts_->detach(numbers_[b], kRoutines[b], this);
    attached_[b] = false;
  }
  work_.stop();
  started_ = false;
}

bool MaliCsfInterrupts::polling() const {
  for (uint32_t b = 0; b < kBlocks; ++b)
    if (lines_[b].configured() && !attached_[b]) return true;
  return false;
}

void MaliCsfInterrupts::poll_fast() {
  for (uint32_t b = 0; b < kBlocks; ++b)
    if (lines_[b].configured() && !attached_[b]) (void)fire(static_cast<Block>(b));
}

void MaliCsfInterrupts::poll() {
  poll_fast();
  (void)work_.pump();
}

void MaliCsfInterrupts::run_work() {
  for (uint32_t b = 0; b < kBlocks; ++b)
    if (lines_[b].configured() && lines_[b].take_pending()) lines_[b].run();
}

}  // namespace hardware::mali_csf
