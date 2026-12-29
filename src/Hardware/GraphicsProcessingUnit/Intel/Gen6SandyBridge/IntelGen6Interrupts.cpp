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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kImr = 4, kIir = 8, kIer = 0xC;   // offsets from a bank's ISR
constexpr Engine kEngines[kEngineCount] = {Engine::Render, Engine::Video, Engine::Blitter};
constexpr uint32_t kUserBits[kEngineCount] = {gt_irq::kRenderUser, gt_irq::kVideoUser, gt_irq::kBlitterUser};
constexpr uint32_t kErrorBits[kEngineCount] = {gt_irq::kRenderError, gt_irq::kVideoError, gt_irq::kBlitterError};

constexpr uint32_t index_of(Engine engine) { return static_cast<uint32_t>(engine); }

}  // namespace

EngineInterrupts split_gt_events(uint32_t gt) {
  EngineInterrupts out;
  out.events[index_of(Engine::Render)] = static_cast<uint16_t>(gt & 0xFFFu);
  out.events[index_of(Engine::Video)] = static_cast<uint16_t>((gt >> 12) & 0x3FFu);
  out.events[index_of(Engine::Blitter)] = static_cast<uint16_t>(gt >> 22);
  return out;
}

uint32_t gt_user_bit(Engine engine) { return kUserBits[index_of(engine) % kEngineCount]; }
uint32_t gt_error_bit(Engine engine) { return kErrorBits[index_of(engine) % kEngineCount]; }

IntelGen6Interrupts::IntelGen6Interrupts(intel_mem::IntelMemUncore& uncore, const InterruptOptions& options)
    : uncore_(uncore), options_(options) {}

bool IntelGen6Interrupts::in_use(Engine engine) const {
  switch (engine) {
    case Engine::Render: return options_.render;
    case Engine::Video: return options_.video;
    case Engine::Blitter: return options_.blitter;
  }
  return false;
}

uint32_t IntelGen6Interrupts::gt_enable_bits() const {
  uint32_t bits = 0;
  for (Engine engine : kEngines) {
    if (!in_use(engine)) continue;
    bits |= gt_user_bit(engine);
    if (options_.error_interrupts) bits |= gt_error_bit(engine);
  }
  return bits;
}

uint32_t IntelGen6Interrupts::ring_always_unmasked(Engine engine) const {
  return options_.error_interrupts && in_use(engine) ? gt_error_bit(engine) : 0u;
}

// 14.3: IMR all-ones (read back), IER 0, IIR all-ones twice, each read back.
MemStatus IntelGen6Interrupts::reset_bank(uint32_t isr) {
  uncore_.raw_write32(isr + kImr, kAllOnes);
  (void)uncore_.raw_read32(isr + kImr);
  uncore_.raw_write32(isr + kIer, 0);
  uncore_.raw_write32(isr + kIir, kAllOnes);
  (void)uncore_.raw_read32(isr + kIir);
  uncore_.raw_write32(isr + kIir, kAllOnes);
  const uint32_t iir = uncore_.raw_read32(isr + kIir);
  if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

// "GTIIR must read 0 (clear as above if not)": the two clears with their read-backs, then what is left.
MemStatus IntelGen6Interrupts::clear_iir(uint32_t iir, uint32_t* left) {
  uint32_t value = uncore_.raw_read32(iir);
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (value != 0) {
    uncore_.raw_write32(iir, kAllOnes);
    (void)uncore_.raw_read32(iir);
    uncore_.raw_write32(iir, kAllOnes);
    (void)uncore_.raw_read32(iir);
    value = uncore_.raw_read32(iir);
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  }
  *left = value;
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::write_ring_imr(Engine engine, uint32_t value) {
  const uint32_t offset = engine_base(engine) + reg::kRingImr;
  uint32_t back = 0;
  if (!uncore_.write32(offset, value) || !uncore_.read32(offset, &back)) [[unlikely]] return MemStatus::NoWake;
  if (back == kAllOnes && value != kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::write_gtimr(uint32_t value) {
  uncore_.raw_write32(reg::kGtimr, value);
  const uint32_t back = uncore_.raw_read32(reg::kGtimr);
  if (back == kAllOnes && value != kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::reset() {
  kernel::ScopedMutex lock(mutex_);
  if (uncore_.raw_read32(reg::kDeier) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  static constexpr uint32_t kBanks[] = {reg::kDeisr, reg::kGtisr, reg::kPmisr};
  for (uint32_t isr : kBanks) {
    const MemStatus status = reset_bank(isr);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  gtimr_ = kAllOnes;
  pmier_ = 0;
  __atomic_store_n(&pmimr_, kAllOnes, __ATOMIC_RELEASE);
  stuck_ = 0;
  for (uint32_t& count : waiters_) count = 0;
  for (Engine engine : kEngines) {
    const MemStatus status = write_ring_imr(engine, ~ring_always_unmasked(engine));
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::enable() {
  kernel::ScopedMutex lock(mutex_);
  stuck_ = 0;
  // Step 1: GTIIR must read 0.
  uint32_t left = 0;
  MemStatus status = clear_iir(reg::kGtiir, &left);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (left != 0) [[unlikely]] {
    stuck_ = left;
    return MemStatus::Invalid;
  }
  // Step 4's precondition first, so that a stuck PM bit leaves nothing enabled either.
  status = clear_iir(reg::kPmiir, &left);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (left != 0) [[unlikely]] {
    stuck_ = left;
    return MemStatus::Invalid;
  }
  // Step 2: everything masked but what waiters (and the error capture) have open; engines unmask on demand.
  uint32_t open = 0;
  for (Engine engine : kEngines) {
    if (!in_use(engine)) continue;
    open |= ring_always_unmasked(engine);
    if (waiters_[index_of(engine)] != 0) open |= gt_user_bit(engine);
  }
  gtimr_ = ~open;
  status = write_gtimr(gtimr_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // Step 3.
  uncore_.raw_write32(reg::kGtier, gt_enable_bits());
  // Step 4: the PM bank closed; RPS enables its events later (15.2).
  uncore_.raw_write32(reg::kPmimr, kAllOnes);
  uncore_.raw_write32(reg::kPmier, 0);
  pmier_ = 0;
  __atomic_store_n(&pmimr_, kAllOnes, __ATOMIC_RELEASE);
  for (Engine engine : kEngines) {
    if (!in_use(engine)) continue;
    const uint32_t user = waiters_[index_of(engine)] != 0 ? gt_user_bit(engine) : 0u;
    status = write_ring_imr(engine, ~(user | ring_always_unmasked(engine)));
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  // Step 5: the master bit, the display's enables kept.
  const uint32_t deier = uncore_.raw_read32(reg::kDeier);
  if (deier == kAllOnes) [[unlikely]] return MemStatus::Dead;
  uncore_.raw_write32(reg::kDeier, deier | kDeMasterEnable);
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::set_master(bool on) {
  const uint32_t deier = uncore_.raw_read32(reg::kDeier);
  if (deier == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint32_t value = on ? (deier | kDeMasterEnable) : (deier & ~kDeMasterEnable);
  if (value != deier) uncore_.raw_write32(reg::kDeier, value);
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::add_waiter(Engine engine) {
  if (!in_use(engine)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[index_of(engine)];
  if (count++ != 0) return MemStatus::Ok;
  // 14.2: RING_IMR first, then GTIMR.
  const uint32_t user = gt_user_bit(engine);
  MemStatus status = write_ring_imr(engine, ~(user | ring_always_unmasked(engine)));
  if (status == MemStatus::Ok) {
    gtimr_ &= ~user;
    status = write_gtimr(gtimr_);
  }
  if (status != MemStatus::Ok) [[unlikely]] {
    count = 0;
    gtimr_ |= user;
  }
  return status;
}

MemStatus IntelGen6Interrupts::remove_waiter(Engine engine) {
  if (!in_use(engine)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[index_of(engine)];
  if (count == 0) [[unlikely]] return MemStatus::BadArgument;
  if (--count != 0) return MemStatus::Ok;
  // 14.2: GTIMR first, then RING_IMR.
  gtimr_ |= gt_user_bit(engine);
  const MemStatus status = write_gtimr(gtimr_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return write_ring_imr(engine, ~ring_always_unmasked(engine));
}

uint32_t IntelGen6Interrupts::waiters(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return waiters_[index_of(engine) % kEngineCount];
}

MemStatus IntelGen6Interrupts::enable_pm_events(uint32_t events) {
  if ((events & ~pm_irq::kFrequencyEvents) != 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (uncore_.raw_read32(reg::kPmier) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  uncore_.raw_write32(reg::kPmiir, events);
  uncore_.raw_write32(reg::kPmiir, events);
  const uint32_t imr = __atomic_and_fetch(&pmimr_, ~events, __ATOMIC_ACQ_REL);
  uncore_.raw_write32(reg::kPmimr, imr);
  pmier_ |= events;
  uncore_.raw_write32(reg::kPmier, pmier_);
  return MemStatus::Ok;
}

MemStatus IntelGen6Interrupts::disable_pm_events(uint32_t events) {
  if ((events & ~pm_irq::kFrequencyEvents) != 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (uncore_.raw_read32(reg::kPmier) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint32_t imr = __atomic_or_fetch(&pmimr_, events, __ATOMIC_ACQ_REL);
  uncore_.raw_write32(reg::kPmimr, imr);
  pmier_ &= ~events;
  uncore_.raw_write32(reg::kPmier, pmier_);
  uncore_.raw_write32(reg::kPmiir, events);
  uncore_.raw_write32(reg::kPmiir, events);
  return MemStatus::Ok;
}

void IntelGen6Interrupts::pm_events_done() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t current = __atomic_load_n(&pmimr_, __ATOMIC_ACQUIRE);
  const uint32_t value = (current & ~pm_irq::kFrequencyEvents) | (pm_irq::kFrequencyEvents & ~pmier_);
  __atomic_store_n(&pmimr_, value, __ATOMIC_RELEASE);
  if (value != current) uncore_.raw_write32(reg::kPmimr, value);
}

uint32_t IntelGen6Interrupts::pm_enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return pmier_;
}

bool IntelGen6Interrupts::fast_routine(InterruptSnapshot* snapshot) {
  *snapshot = InterruptSnapshot{};
  // 1. Master off.
  const uint32_t deier = uncore_.raw_read32(reg::kDeier);
  if (deier == kAllOnes) [[unlikely]] {
    snapshot->dead = true;
    return false;
  }
  uncore_.raw_write32(reg::kDeier, deier & ~kDeMasterEnable);
  // 2. GT bank: acknowledge before handling, so that an event arriving meanwhile latches again.
  const uint32_t gt = uncore_.raw_read32(reg::kGtiir);
  if (gt == kAllOnes) [[unlikely]] {
    snapshot->dead = true;   // gone between the two reads: write nothing more
    return false;
  }
  if (gt != 0) uncore_.raw_write32(reg::kGtiir, gt);
  snapshot->gt = gt;
  // 3. Display bank.
  IIntelGen6DisplayInterrupt* display = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
  if (display) {
    snapshot->display = display->display_interrupt();
  } else {
    const uint32_t de = uncore_.raw_read32(reg::kDeiir);
    if (de != 0 && de != kAllOnes) {
      uncore_.raw_write32(reg::kDeiir, de);
      snapshot->de = de;
    }
  }
  // 4. PM bank: acknowledged, the frequency events masked until the RPS thread is done (15.2).
  const uint32_t pm = uncore_.raw_read32(reg::kPmiir);
  if (pm != 0 && pm != kAllOnes) {
    uncore_.raw_write32(reg::kPmiir, pm);
    const uint32_t frequency = pm & pm_irq::kFrequencyEvents;
    if (frequency != 0) {
      const uint32_t imr = __atomic_or_fetch(&pmimr_, frequency, __ATOMIC_ACQ_REL);
      uncore_.raw_write32(reg::kPmimr, imr);
    }
    snapshot->pm = pm;
  }
  // 5. Master back as it was.
  uncore_.raw_write32(reg::kDeier, deier);
  return snapshot->pending();
}

}  // namespace hardware::intel_gen6
