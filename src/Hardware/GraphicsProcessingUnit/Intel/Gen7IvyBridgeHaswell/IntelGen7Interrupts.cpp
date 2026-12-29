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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
static_assert(reg::kGtiir == 0x44018 && reg::kGen6Pmiir == 0x44028 && reg::kVlvMasterIer == irq::kDeier && reg::kVlvIir == 0x1820a4);

// One register set of four (section 14): ISR, IMR, IIR, IER.
struct RegisterSet {
  uint32_t imr, iir, ier;
};
constexpr RegisterSet kDeSet{irq::kDeimr, irq::kDeiir, irq::kDeier};
constexpr RegisterSet kSdeSet{irq::kSdeimr, irq::kSdeiir, irq::kSdeier};
constexpr RegisterSet kGtSet{reg::kGtimr, reg::kGtiir, reg::kGtier};
constexpr RegisterSet kPmSet{reg::kGen6Pmimr, reg::kGen6Pmiir, reg::kGen6Pmier};
constexpr RegisterSet kVlvSet{irq::kVlvImr, reg::kVlvIir, reg::kVlvIer};

constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};

inline void spin_pause() { __builtin_ia32_pause(); }

}  // namespace

bool Gen7InterruptEvents::any() const {
  uint32_t engines = 0;
  for (uint16_t e : engine) engines |= e;
  return engines != 0 || parity != 0 || rps != 0 || display != 0 || dead;
}

// One handler pass's register accesses, numbered. An access below `resume` was done by an earlier, stopped run of the same pass: it
// is skipped and its value comes from the pass state. In the routine (not blocking) a failed try stops the pass at that access.
class IntelGen7Interrupts::Cursor {
 public:
  enum class Result : uint8_t { Done, Skipped, Stopped };
  Cursor(IIntelGen7IrqBar& bar, bool blocking, uint32_t resume) : bar_(bar), blocking_(blocking), resume_(resume) {}

  Result read(uint32_t offset, uint32_t* slot) {
    const uint32_t i = index_++;
    if (i < resume_) return Result::Skipped;
    if (blocking_) {
      *slot = bar_.read32(offset);
      return Result::Done;
    }
    if (!bar_.try_read32(offset, slot)) return stop(i);
    return Result::Done;
  }
  Result write(uint32_t offset, uint32_t value) {
    const uint32_t i = index_++;
    if (i < resume_) return Result::Skipped;
    if (blocking_) {
      bar_.write32(offset, value);
      return Result::Done;
    }
    if (!bar_.try_write32(offset, value)) return stop(i);
    return Result::Done;
  }
  bool blocking() const { return blocking_; }
  uint32_t stopped_at() const { return stopped_at_; }

 private:
  Result stop(uint32_t i) {
    stopped_at_ = i;
    return Result::Stopped;
  }
  IIntelGen7IrqBar& bar_;
  bool blocking_;
  uint32_t resume_;
  uint32_t index_ = 0;
  uint32_t stopped_at_ = 0;
};

IntelGen7Interrupts::IntelGen7Interrupts(IIntelGen7IrqBar& bar, IIntelGen7Mmio& engines, const Gen7Variant& variant,
                                         const Gen7InterruptConfig& config)
    : bar_(bar), engines_(engines), variant_(variant), config_(config), parity_(l3_parity_gt_bits(variant)),
      vebox_(has_engine(variant, Engine::VideoEnhance)) {
  config_.pch = config_.pch && variant.ivb();
  own_tree_ = config_.own_tree;
}

// ---------------------------------------------------------------- the document's values

uint32_t IntelGen7Interrupts::user_bit(Engine engine) {
  switch (engine) {
    case Engine::Render: return irq::kGtRenderUser;
    case Engine::Video: return irq::kGtVideoUser;
    case Engine::Blitter: return irq::kGtBlitterUser;
    case Engine::VideoEnhance: return irq::kPmVeboxUser;
  }
  return 0;
}

uint32_t IntelGen7Interrupts::error_bit(Engine engine) {
  switch (engine) {
    case Engine::Render: return irq::kGtRenderError;
    case Engine::Video: return irq::kGtVideoError;
    case Engine::Blitter: return irq::kGtBlitterError;
    case Engine::VideoEnhance: return irq::kPmVeboxError;
  }
  return 0;
}

uint32_t IntelGen7Interrupts::ring_imr_value(Engine engine, bool waiting) const {
  uint32_t unmasked = waiting ? user_bit(engine) : 0u;
  if (engine == Engine::Render) unmasked |= parity_;
  return ~unmasked;
}

uint32_t IntelGen7Interrupts::engine_mask_bits() const {
  return irq::kGtRenderUser | irq::kGtVideoUser | irq::kGtBlitterUser;   // every Gen7 chip has these three engines (section 1)
}

uint32_t IntelGen7Interrupts::gt_enable_bits() const { return parity_ | engine_mask_bits(); }

uint32_t IntelGen7Interrupts::gtimr() const {
  kernel::ScopedMutex lock(mutex_);
  return gtimr_;
}

uint32_t IntelGen7Interrupts::waiters(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return waiters_[static_cast<uint32_t>(engine)];
}

// ---------------------------------------------------------------- PMIMR shadow

void IntelGen7Interrupts::update_pmimr(uint32_t set, uint32_t clear) {
  uint32_t old = __atomic_load_n(&pmimr_, __ATOMIC_RELAXED);
  while (!__atomic_compare_exchange_n(&pmimr_, &old, (old | set) & ~clear, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
  }
}

void IntelGen7Interrupts::publish_pmimr(bool blocking) {
  // A writer writes the shadow, then checks it did not change meanwhile; the last write therefore carries the newest value.
  for (uint32_t tries = 0;; ++tries) {
    const uint32_t value = __atomic_load_n(&pmimr_, __ATOMIC_ACQUIRE);
    if (blocking) {
      bar_.write32(reg::kGen6Pmimr, value);
    } else if (tries == 4 || !bar_.try_write32(reg::kGen6Pmimr, value)) {
      __atomic_store_n(&pmimr_dirty_, true, __ATOMIC_RELEASE);   // the thread half writes it
      return;
    }
    if (__atomic_load_n(&pmimr_, __ATOMIC_ACQUIRE) == value) return;
  }
}

// ---------------------------------------------------------------- reset and enable

// Step 1 for one set: IMR all-ones, IER 0, IIR all-ones twice with a read between (the read value is returned).
static uint32_t clear_set(IIntelGen7IrqBar& bar, const RegisterSet& set) {
  bar.write32(set.imr, kAllOnes);
  bar.write32(set.ier, 0);
  bar.write32(set.iir, kAllOnes);
  const uint32_t iir = bar.read32(set.iir);   // (a second event can be queued behind the first)
  bar.write32(set.iir, kAllOnes);
  return iir;
}

// The master off, then the display sets (DE and the PCH set, or Bay Trail's VLV set). With mutex_ held.
void IntelGen7Interrupts::clear_display_sets() {
  bar_.write32(irq::kDeier, 0);   // (VLV_MASTER_IER on Bay Trail: the same offset)
  if (variant_.byt()) {
    (void)clear_set(bar_, kVlvSet);
  } else {
    // DEIER is both the master and the display enable: the set's IER write is the same register again.
    (void)clear_set(bar_, kDeSet);
    if (config_.pch) (void)clear_set(bar_, kSdeSet);
  }
}

MemStatus IntelGen7Interrupts::reset() {
  acquire_owner();
  pass_ = PassState{};
  __atomic_store_n(&again_, false, __ATOMIC_RELAXED);
  __atomic_store_n(&pending_gt_, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&pending_pm_, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&pending_display_, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&rps_in_flight_, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&pmimr_dirty_, false, __ATOMIC_RELAXED);
  __atomic_store_n(&pmimr_, kAllOnes, __ATOMIC_RELEASE);
  release_owner();

  kernel::ScopedMutex lock(mutex_);
  gtimr_ = kAllOnes;
  if (own_tree()) clear_display_sets();
  const uint32_t gt = clear_set(bar_, kGtSet);
  (void)clear_set(bar_, kPmSet);
  __atomic_store_n(&dead_, gt == kAllOnes, __ATOMIC_RELEASE);
  if (gt == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen7Interrupts::write_ring_imr(Engine engine, bool waiting) {
  const uint32_t ring_imr = engine_base(engine) + reg::kRingImr;
  const uint32_t value = ring_imr_value(engine, waiting);
  if (!engines_.write32(ring_imr, value)) [[unlikely]] return MemStatus::NoWake;
  uint32_t back = 0;
  // Read back so that the engine's mask is in effect before GTIMR (PMIMR) changes.
  if (!engines_.read32(ring_imr, &back)) [[unlikely]] return MemStatus::NoWake;
  if (back == kAllOnes && value != kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

void IntelGen7Interrupts::set_user_mask(Engine engine, bool masked) {
  const uint32_t bit = user_bit(engine);
  if (engine == Engine::VideoEnhance) {
    update_pmimr(masked ? bit : 0u, masked ? 0u : bit);
    publish_pmimr(true);
    return;
  }
  gtimr_ = masked ? (gtimr_ | bit) : (gtimr_ & ~bit);
  bar_.write32(reg::kGtimr, gtimr_);
}

MemStatus IntelGen7Interrupts::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (bar_.read32(reg::kGtiir) == kAllOnes) [[unlikely]] {
    __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    return MemStatus::Dead;
  }
  // Step 2.
  gtimr_ = ~parity_;
  bar_.write32(reg::kGtimr, gtimr_);
  bar_.write32(reg::kGtier, gt_enable_bits());
  // Step 3: RPS events unmasked unless the RPS work for them is still due.
  const uint32_t in_flight = __atomic_load_n(&rps_in_flight_, __ATOMIC_ACQUIRE);
  __atomic_store_n(&pmimr_, ~(uint32_t{rps_enabled_} & ~in_flight), __ATOMIC_RELEASE);
  publish_pmimr(true);
  bar_.write32(reg::kGen6Pmier, (vebox_ ? irq::kPmVeboxUser : 0u) | rps_enabled_);
  // Step 4: every engine's RING_IMR, then the user bit of the engines someone waits on.
  for (Engine engine : kEngines) {
    if (!has_engine(variant_, engine)) continue;
    const bool waiting = waiters_[static_cast<uint32_t>(engine)] != 0;
    const MemStatus s = write_ring_imr(engine, waiting);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if (waiting) set_user_mask(engine, false);
  }
  // Step 5.
  if (own_tree()) bar_.write32(irq::kDeier, irq::kMasterEnable);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- waiters and RPS

MemStatus IntelGen7Interrupts::add_waiter(Engine engine) {
  if (static_cast<uint32_t>(engine) >= kEngineCount || !has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[static_cast<uint32_t>(engine)];
  if (count != 0) {
    ++count;
    return MemStatus::Ok;
  }
  const MemStatus s = write_ring_imr(engine, true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  set_user_mask(engine, false);
  count = 1;
  return MemStatus::Ok;
}

MemStatus IntelGen7Interrupts::remove_waiter(Engine engine) {
  if (static_cast<uint32_t>(engine) >= kEngineCount || !has_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[static_cast<uint32_t>(engine)];
  if (count == 0) [[unlikely]] return MemStatus::BadArgument;
  if (count > 1) {
    --count;
    return MemStatus::Ok;
  }
  const MemStatus s = write_ring_imr(engine, false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  set_user_mask(engine, true);
  count = 0;
  return MemStatus::Ok;
}

void IntelGen7Interrupts::set_rps_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  rps_enabled_ = static_cast<uint16_t>(events & intel_mem::kPmRpsEvents);
  bar_.write32(reg::kGen6Pmier, (vebox_ ? irq::kPmVeboxUser : 0u) | rps_enabled_);
  const uint32_t in_flight = __atomic_load_n(&rps_in_flight_, __ATOMIC_ACQUIRE);
  update_pmimr(intel_mem::kPmRpsEvents & ~uint32_t{rps_enabled_}, uint32_t{rps_enabled_} & ~in_flight);
  publish_pmimr(true);
}

void IntelGen7Interrupts::rps_work_done() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t done = __atomic_exchange_n(&rps_in_flight_, 0u, __ATOMIC_ACQ_REL);
  update_pmimr(0, done & rps_enabled_);
  publish_pmimr(true);
}

MemStatus IntelGen7Interrupts::run_parity(driver::IRegisterSpace& gt, uint32_t parity_bits, L3ParityReport* report) {
  kernel::ScopedMutex lock(mutex_);
  return handle_l3_parity(gt, variant_, parity_bits, report);
}

// ---------------------------------------------------------------- the handler

void IntelGen7Interrupts::record_gt(uint32_t gt) { __atomic_fetch_or(&pending_gt_, gt, __ATOMIC_ACQ_REL); }

void IntelGen7Interrupts::record_pm(uint32_t pm, bool blocking) {
  __atomic_fetch_or(&pending_pm_, pm, __ATOMIC_ACQ_REL);
  // Step 4: fired RPS events stay masked in PMIMR until the deferred work has run. (rps_enabled_ is read without the mutex: an event
  // that was being disabled meanwhile is masked either way.)
  const uint32_t rps = pm & intel_mem::kPmRpsEvents;
  if (rps == 0) return;
  __atomic_fetch_or(&rps_in_flight_, rps, __ATOMIC_ACQ_REL);
  update_pmimr(rps, 0);
  publish_pmimr(blocking);
}

// Stops the pass where an access of the routine could not be made (the thread half resumes it there).
#define GEN7_STEP(expr)                                                        \
  do {                                                                         \
    if ((expr) == Cursor::Result::Stopped) [[unlikely]] return Pass::Stopped;  \
  } while (0)

// Ivy Bridge and Haswell, steps 1 to 5 of the handler.
IntelGen7Interrupts::Pass IntelGen7Interrupts::pass_full_ivb(Cursor& c, bool* ours) {
  PassState& s = pass_;
  GEN7_STEP(c.read(irq::kDeier, &s.de_ier));
  if (s.de_ier == kAllOnes) [[unlikely]] return Pass::Dead;
  GEN7_STEP(c.write(irq::kDeier, s.de_ier & ~irq::kMasterEnable));
  if (config_.pch) {
    GEN7_STEP(c.read(irq::kSdeier, &s.sde_ier));
    GEN7_STEP(c.write(irq::kSdeier, 0));
  }
  GEN7_STEP(c.read(reg::kGtiir, &s.gt));
  if (s.gt == kAllOnes) [[unlikely]] return Pass::Dead;
  if (s.gt != 0) {
    const Cursor::Result r = c.write(reg::kGtiir, s.gt);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) record_gt(s.gt);
  }
  GEN7_STEP(c.read(irq::kDeiir, &s.display));
  if (s.display != 0) {
    const Cursor::Result r = c.write(irq::kDeiir, s.display);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) __atomic_fetch_or(&pending_display_, s.display, __ATOMIC_ACQ_REL);
  }
  GEN7_STEP(c.read(reg::kGen6Pmiir, &s.pm));
  if (s.pm != 0) {
    const Cursor::Result r = c.write(reg::kGen6Pmiir, s.pm);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) record_pm(s.pm, c.blocking());
  }
  if (config_.pch) GEN7_STEP(c.write(irq::kSdeier, s.sde_ier));
  GEN7_STEP(c.write(irq::kDeier, s.de_ier));
  *ours = (s.gt | s.display | s.pm) != 0;
  return Pass::Finished;
}

// Bay Trail: the three IIRs first; nothing pending is not this device's interrupt.
IntelGen7Interrupts::Pass IntelGen7Interrupts::pass_full_byt(Cursor& c, bool* ours) {
  PassState& s = pass_;
  GEN7_STEP(c.read(reg::kGtiir, &s.gt));
  GEN7_STEP(c.read(reg::kGen6Pmiir, &s.pm));
  GEN7_STEP(c.read(reg::kVlvIir, &s.display));
  if ((s.gt & s.pm & s.display) == kAllOnes) [[unlikely]] return Pass::Dead;
  if ((s.gt | s.pm | s.display) == 0) return Pass::NotOurs;
  GEN7_STEP(c.write(reg::kVlvMasterIer, 0));
  GEN7_STEP(c.read(reg::kVlvIer, &s.vlv_ier));
  GEN7_STEP(c.write(reg::kVlvIer, 0));
  bool gt_now = false, pm_now = false;
  if (s.gt != 0) {
    const Cursor::Result r = c.write(reg::kGtiir, s.gt);
    GEN7_STEP(r);
    gt_now = r == Cursor::Result::Done;
  }
  if (s.pm != 0) {
    const Cursor::Result r = c.write(reg::kGen6Pmiir, s.pm);
    GEN7_STEP(r);
    pm_now = r == Cursor::Result::Done;
  }
  // The events are recorded once their acknowledge is done (a resumed pass skips what an earlier run recorded).
  if (gt_now) record_gt(s.gt);
  if (pm_now) record_pm(s.pm, c.blocking());
  if (s.display != 0) {
    const Cursor::Result r = c.write(reg::kVlvIir, s.display);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) __atomic_fetch_or(&pending_display_, s.display, __ATOMIC_ACQ_REL);
  }
  GEN7_STEP(c.write(reg::kVlvIer, s.vlv_ier));
  GEN7_STEP(c.write(reg::kVlvMasterIer, irq::kMasterEnable));
  *ours = true;
  return Pass::Finished;
}

// DisplayLegacy's GT step: GTIIR, then GEN6_PMIIR.
IntelGen7Interrupts::Pass IntelGen7Interrupts::pass_gt(Cursor& c, bool* ours) {
  PassState& s = pass_;
  GEN7_STEP(c.read(reg::kGtiir, &s.gt));
  if (s.gt == kAllOnes) [[unlikely]] return Pass::Dead;
  if (s.gt != 0) {
    const Cursor::Result r = c.write(reg::kGtiir, s.gt);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) record_gt(s.gt);
  }
  GEN7_STEP(c.read(reg::kGen6Pmiir, &s.pm));
  if (s.pm == kAllOnes) [[unlikely]] return Pass::Dead;
  if (s.pm != 0) {
    const Cursor::Result r = c.write(reg::kGen6Pmiir, s.pm);
    GEN7_STEP(r);
    if (r == Cursor::Result::Done) record_pm(s.pm, c.blocking());
  }
  *ours = (s.gt | s.pm) != 0;
  return Pass::Finished;
}

#undef GEN7_STEP

// Runs (or resumes) a pass; the caller owns the handler.
IntelGen7Interrupts::Pass IntelGen7Interrupts::run_pass(PassKind kind, bool blocking, bool* ours) {
  *ours = false;
  if (pass_.kind != kind) pass_ = PassState{kind};
  Cursor c(bar_, blocking, pass_.resume);
  Pass result = Pass::Finished;
  switch (kind) {
    case PassKind::Full: result = variant_.byt() ? pass_full_byt(c, ours) : pass_full_ivb(c, ours); break;
    case PassKind::Gt: result = pass_gt(c, ours); break;
    case PassKind::None: break;
  }
  if (result == Pass::Stopped) {
    pass_.resume = c.stopped_at();
    return result;
  }
  if (result == Pass::Dead) [[unlikely]] __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
  pass_ = PassState{};
  return result;
}

bool IntelGen7Interrupts::routine(PassKind kind) {
  if (__atomic_exchange_n(&owner_, true, __ATOMIC_ACQUIRE)) {
    // The thread half is finishing a pass: it runs one more for this interrupt.
    __atomic_store_n(&again_, true, __ATOMIC_RELEASE);
    return true;
  }
  bool ours = false;
  bool claimed = false;
  if (pass_.kind != PassKind::None) {
    // A stopped pass is waiting for the thread half; this interrupt joins it.
    __atomic_store_n(&again_, true, __ATOMIC_RELEASE);
    claimed = true;
  } else {
    const Pass result = run_pass(kind, false, &ours);
    claimed = result == Pass::Stopped || (result == Pass::Finished && ours);
  }
  release_owner();
  return claimed;
}

bool IntelGen7Interrupts::handle() {
  if (!own_tree()) [[unlikely]] return false;
  return routine(PassKind::Full);
}

bool IntelGen7Interrupts::gt_interrupt(uint32_t) {
  if (own_tree()) [[unlikely]] return false;
  return routine(PassKind::Gt);
}

void IntelGen7Interrupts::acquire_owner() {
  // The routine holds the handler for a few register accesses and never waits, so a thread may spin for it.
  for (;;) {
    while (__atomic_load_n(&owner_, __ATOMIC_RELAXED)) spin_pause();
    if (!__atomic_exchange_n(&owner_, true, __ATOMIC_ACQUIRE)) return;
  }
}

Gen7InterruptEvents IntelGen7Interrupts::take_events() {
  Gen7InterruptEvents ev;
  acquire_owner();
  const PassKind kind = own_tree() ? PassKind::Full : PassKind::Gt;
  if (pass_.kind != PassKind::None) {
    bool ours = false;
    (void)run_pass(pass_.kind, true, &ours);   // (blocking: always finishes)
    ++deferred_;
  }
  while (__atomic_exchange_n(&again_, false, __ATOMIC_ACQ_REL)) {
    bool ours = false;
    (void)run_pass(kind, true, &ours);
    ++deferred_;
  }
  ev.deferred = deferred_;
  deferred_ = 0;
  release_owner();
  if (__atomic_exchange_n(&pmimr_dirty_, false, __ATOMIC_ACQ_REL)) publish_pmimr(true);

  const uint32_t gt = __atomic_exchange_n(&pending_gt_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t pm = __atomic_exchange_n(&pending_pm_, 0u, __ATOMIC_ACQ_REL);
  ev.display = __atomic_exchange_n(&pending_display_, 0u, __ATOMIC_ACQ_REL);
  for (Engine engine : kEngines) {
    const uint32_t source = engine == Engine::VideoEnhance ? (vebox_ ? pm : 0u) : gt;
    uint16_t e = 0;
    e |= (source & user_bit(engine)) != 0 ? intel_mem::kEventUser : 0;
    e |= (source & error_bit(engine)) != 0 ? intel_mem::kEventError : 0;
    ev.engine[static_cast<uint32_t>(engine)] = e;
  }
  ev.parity = gt & parity_;
  ev.rps = static_cast<uint16_t>(pm & intel_mem::kPmRpsEvents);
  ev.dead = __atomic_load_n(&dead_, __ATOMIC_ACQUIRE);
  return ev;
}

// ---------------------------------------------------------------- the tree's owner (status file H1)

void IntelGen7Interrupts::finish_pass_locked() {
  if (pass_.kind == PassKind::None) return;
  bool ours = false;
  (void)run_pass(pass_.kind, true, &ours);   // (blocking: always finishes, so a master switched off is switched on again)
  ++deferred_;
}

MemStatus IntelGen7Interrupts::give_tree_to_display() {
  acquire_owner();
  finish_pass_locked();
  __atomic_store_n(&own_tree_, false, __ATOMIC_RELEASE);
  release_owner();
  // An interrupt the routine found owned asked for one more pass: the thread half now runs it as a GT pass (again_ stays set).
  return __atomic_load_n(&dead_, __ATOMIC_ACQUIRE) ? MemStatus::Dead : MemStatus::Ok;
}

MemStatus IntelGen7Interrupts::take_tree_back() {
  acquire_owner();
  finish_pass_locked();
  __atomic_store_n(&own_tree_, true, __ATOMIC_RELEASE);
  release_owner();
  kernel::ScopedMutex lock(mutex_);
  // Whatever the display left in its sets is cleared (nothing enables them here), then step 5's master enable.
  clear_display_sets();
  if (bar_.read32(reg::kGtiir) == kAllOnes) [[unlikely]] {
    __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    return MemStatus::Dead;
  }
  bar_.write32(irq::kDeier, irq::kMasterEnable);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
