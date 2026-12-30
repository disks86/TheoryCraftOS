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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::nv_turing {

NvTuringDelivery NvTuringIrq::start(driver::IInterruptLines* lines, INvTuringMessageTarget* target, const char* name,
                                    Optional<driver::IInterruptLines::MessageLine>* kept) {
  if (delivery() != NvTuringDelivery::Stopped) return delivery();
  (void)work_.start(name, &NvTuringIrq::work_entry, this);   // false: the work runs from poll()
  NvTuringDelivery delivery = NvTuringDelivery::Polled;
  if (lines != nullptr && target != nullptr) {
    Optional<driver::IInterruptLines::MessageLine> line;
    if (kept != nullptr && kept->has_value()) {
      line = kept->value();
    } else {
      line = lines->allocate_message_line();
      if (kept != nullptr && line.has_value()) *kept = line.value();
    }
    if (line.has_value() && lines->attach(line.value().number, false, true, &NvTuringIrq::interrupt_entry, this, name)) {
      if (target->program_message(line.value().vector)) {
        lines_ = lines;
        target_ = target;
        line_ = line.value().number;
        delivery = NvTuringDelivery::Message;
      } else {
        lines->detach(line.value().number, &NvTuringIrq::interrupt_entry, this);
      }
    }
  }
  __atomic_store_n(&delivery_, static_cast<uint8_t>(delivery), __ATOMIC_RELEASE);   // (before the tree is armed: a walk that runs then is not refused)
  nv_turing_vector_tree_arm(bar0_, true);
  return delivery;
}

void NvTuringIrq::stop() {
  if (delivery() == NvTuringDelivery::Stopped) return;
  for (uint32_t vector = 0; vector < kNvTuringIntrVectors; ++vector) {
    if (__atomic_load_n(&slots_[vector].fast, __ATOMIC_ACQUIRE) != nullptr) remove(vector);
  }
  for (uint32_t bit = 0; bit < 32; ++bit) {
    if (__atomic_load_n(&pmc_slots_[bit].fast, __ATOMIC_ACQUIRE) != nullptr) remove_pmc(bit);
  }
  __atomic_store_n(&pmc_, uint8_t{0}, __ATOMIC_RELEASE);
  __atomic_store_n(&pmc_pending_, 0u, __ATOMIC_RELAXED);
  nv_turing_vector_tree_arm(bar0_, false);
  if (target_ != nullptr) target_->clear_message();
  if (lines_ != nullptr) lines_->detach(line_, &NvTuringIrq::interrupt_entry, this);
  work_.stop();
  lines_ = nullptr;
  target_ = nullptr;
  __atomic_store_n(&delivery_, static_cast<uint8_t>(NvTuringDelivery::Stopped), __ATOMIC_RELEASE);
  for (uint32_t& word : pending_) __atomic_store_n(&word, 0u, __ATOMIC_RELAXED);
}

bool NvTuringIrq::registered(uint32_t vector) const {
  return vector < kNvTuringIntrVectors && __atomic_load_n(&slots_[vector].fast, __ATOMIC_ACQUIRE) != nullptr;
}

bool NvTuringIrq::add(uint32_t vector, NvTuringVectorRoutine fast, NvTuringVectorWork work, void* context) {
  if (vector >= kNvTuringIntrVectors || fast == nullptr || delivery() == NvTuringDelivery::Stopped) [[unlikely]] return false;
  Slot& slot = slots_[vector];
  if (__atomic_load_n(&slot.fast, __ATOMIC_ACQUIRE) != nullptr) [[unlikely]] return false;
  __atomic_store_n(&slot.context, context, __ATOMIC_RELAXED);
  __atomic_store_n(&slot.work, work, __ATOMIC_RELAXED);
  __atomic_store_n(&slot.fast, fast, __ATOMIC_RELEASE);   // published last: a walk that sees the routine sees its context
  return nv_turing_vector_enable(bar0_, vector, true);
}

void NvTuringIrq::wait_quiet() const {
  while (__atomic_load_n(&fast_running_, __ATOMIC_SEQ_CST) != 0 || __atomic_load_n(&work_running_, __ATOMIC_SEQ_CST) != 0) kernel::yield();
}

void NvTuringIrq::remove(uint32_t vector) {
  if (vector >= kNvTuringIntrVectors) [[unlikely]] return;
  Slot& slot = slots_[vector];
  if (__atomic_load_n(&slot.fast, __ATOMIC_ACQUIRE) == nullptr) return;
  (void)nv_turing_vector_enable(bar0_, vector, false);
  // Sequentially consistent with the counters (as SharedInterruptLine does): a routine that raised its counter before this store is
  // waited for, one that raises it after sees the empty slot.
  __atomic_store_n(&slot.fast, static_cast<NvTuringVectorRoutine>(nullptr), __ATOMIC_SEQ_CST);
  __atomic_store_n(&slot.work, static_cast<NvTuringVectorWork>(nullptr), __ATOMIC_SEQ_CST);
  wait_quiet();
  __atomic_fetch_and(&pending_[vector >> 5], ~(1u << (vector & 31)), __ATOMIC_ACQ_REL);
  __atomic_store_n(&slot.context, static_cast<void*>(nullptr), __ATOMIC_RELAXED);
}

bool NvTuringIrq::use_pmc(const NvTuringChip& chip) {
  if (!chip.turing() || delivery() == NvTuringDelivery::Stopped) [[unlikely]] return false;
  if (pmc_used()) return true;
  pmc_chip_ = chip;
  __atomic_store_n(&pmc_, uint8_t{1}, __ATOMIC_RELEASE);   // published after the chip: a walk that sees the flag sees the chip
  return true;
}

bool NvTuringIrq::pmc_registered(uint32_t bit) const {
  return bit < 32 && __atomic_load_n(&pmc_slots_[bit].fast, __ATOMIC_ACQUIRE) != nullptr;
}

bool NvTuringIrq::add_pmc(uint32_t bit, NvTuringVectorRoutine fast, NvTuringVectorWork work, void* context) {
  if (bit >= 32 || fast == nullptr || !pmc_used() || delivery() == NvTuringDelivery::Stopped) [[unlikely]] return false;
  Slot& slot = pmc_slots_[bit];
  if (__atomic_load_n(&slot.fast, __ATOMIC_ACQUIRE) != nullptr) [[unlikely]] return false;
  __atomic_store_n(&slot.context, context, __ATOMIC_RELAXED);
  __atomic_store_n(&slot.work, work, __ATOMIC_RELAXED);
  __atomic_store_n(&slot.fast, fast, __ATOMIC_RELEASE);
  return nv_turing_pmc_intr_enable(pmc_chip_, bar0_, NvTuringPmcTree::Stall, 1u << bit, true);
}

void NvTuringIrq::remove_pmc(uint32_t bit) {
  if (bit >= 32) [[unlikely]] return;
  Slot& slot = pmc_slots_[bit];
  if (__atomic_load_n(&slot.fast, __ATOMIC_ACQUIRE) == nullptr) return;
  (void)nv_turing_pmc_intr_enable(pmc_chip_, bar0_, NvTuringPmcTree::Stall, 1u << bit, false);
  __atomic_store_n(&slot.fast, static_cast<NvTuringVectorRoutine>(nullptr), __ATOMIC_SEQ_CST);
  __atomic_store_n(&slot.work, static_cast<NvTuringVectorWork>(nullptr), __ATOMIC_SEQ_CST);
  wait_quiet();
  __atomic_fetch_and(&pmc_pending_, ~(1u << bit), __ATOMIC_ACQ_REL);
  __atomic_store_n(&slot.context, static_cast<void*>(nullptr), __ATOMIC_RELAXED);
}

// Runs one slot's fast routine with the counter that remove() waits on; marks its work due in `*pending` bit `index & 31`.
bool NvTuringIrq::run_slot(Slot& slot, uint32_t* pending, uint32_t index) {
  __atomic_fetch_add(&fast_running_, 1u, __ATOMIC_SEQ_CST);
  const NvTuringVectorRoutine fast = __atomic_load_n(&slot.fast, __ATOMIC_SEQ_CST);
  bool known = false;
  if (fast != nullptr) {
    known = fast(__atomic_load_n(&slot.context, __ATOMIC_RELAXED), index);
    if (known && __atomic_load_n(&slot.work, __ATOMIC_SEQ_CST) != nullptr) {
      __atomic_fetch_or(pending, 1u << (index & 31), __ATOMIC_ACQ_REL);
    }
  }
  __atomic_fetch_sub(&fast_running_, 1u, __ATOMIC_ACQ_REL);
  return known;
}

bool NvTuringIrq::handle(uint32_t vector) {
  if (vector >= kNvTuringIntrVectors) [[unlikely]] return false;
  return run_slot(slots_[vector], &pending_[vector >> 5], vector);
}

bool NvTuringIrq::handle(NvTuringPmcTree tree, uint32_t bit) {
  if (tree != NvTuringPmcTree::Stall || bit == 0) [[unlikely]] return false;
  const uint32_t index = static_cast<uint32_t>(__builtin_ctz(bit));
  return run_slot(pmc_slots_[index], &pmc_pending_, index);
}

bool NvTuringIrq::service() {
  if (delivery() == NvTuringDelivery::Stopped) return false;
  // One walk at a time: a second core (an interrupt during a poll) leaves the tree to the walk in progress, which re-arms it at the end.
  if (__atomic_exchange_n(&walking_, 1u, __ATOMIC_ACQUIRE) != 0) return true;
  NvTuringVectorReport report;
  bool any = nv_turing_service_vectors(bar0_, *this, &report);
  bool gone = report.device_gone;
  NvTuringPmcReport pmc;
  if (!gone && pmc_used()) {
    // 14.1: on Turing without GSP-RM the unit-level sources (FIFO, ...) come through the PMC stall tree.
    any |= nv_turing_service_pmc(pmc_chip_, bar0_, NvTuringPmcTree::Stall, *this, &pmc);
    gone |= pmc.device_gone;
  }
  __atomic_store_n(&walking_, 0u, __ATOMIC_RELEASE);
  if (gone) [[unlikely]] {
    __atomic_store_n(&device_gone_, true, __ATOMIC_RELAXED);
    return false;
  }
  if (!any) return false;
  __atomic_fetch_add(&interrupts_, 1u, __ATOMIC_RELAXED);
  if (report.unknown != 0) __atomic_fetch_add(&unknown_, uint64_t{report.unknown}, __ATOMIC_RELAXED);
  if (pmc.disabled != 0) __atomic_fetch_add(&unknown_pmc_, uint64_t(__builtin_popcount(pmc.disabled)), __ATOMIC_RELAXED);
  bool due = __atomic_load_n(&pmc_pending_, __ATOMIC_ACQUIRE) != 0;
  for (const uint32_t& word : pending_) due |= __atomic_load_n(&word, __ATOMIC_ACQUIRE) != 0;
  if (due) work_.signal();
  return true;
}

void NvTuringIrq::run_work() {
  __atomic_fetch_add(&work_running_, 1u, __ATOMIC_SEQ_CST);
  for (uint32_t leaf = 0; leaf < kNvTuringIntrLeaves; ++leaf) {
    uint32_t bits = __atomic_exchange_n(&pending_[leaf], 0u, __ATOMIC_ACQ_REL);
    while (bits != 0) {
      const uint32_t vector = leaf * 32 + static_cast<uint32_t>(__builtin_ctz(bits));
      bits &= bits - 1;
      const NvTuringVectorWork work = __atomic_load_n(&slots_[vector].work, __ATOMIC_SEQ_CST);
      if (work != nullptr) work(__atomic_load_n(&slots_[vector].context, __ATOMIC_RELAXED), vector);
    }
  }
  for (uint32_t bits = __atomic_exchange_n(&pmc_pending_, 0u, __ATOMIC_ACQ_REL); bits != 0; bits &= bits - 1) {
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(bits));
    const NvTuringVectorWork work = __atomic_load_n(&pmc_slots_[bit].work, __ATOMIC_SEQ_CST);
    if (work != nullptr) work(__atomic_load_n(&pmc_slots_[bit].context, __ATOMIC_RELAXED), bit);
  }
  __atomic_fetch_sub(&work_running_, 1u, __ATOMIC_ACQ_REL);
}

void NvTuringIrq::poll() {
  if (delivery() == NvTuringDelivery::Polled) (void)service();
  (void)work_.pump();
}

}  // namespace hardware::nv_turing
