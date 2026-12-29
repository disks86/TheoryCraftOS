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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;

static_assert(hw::kEngineWanted == 0x0909, "14.3 step 3");
static_assert(hw::kGtIsr0 == 0x44300 && hw::kGtBankStride == 0x10, "14.2");

// Engines in a bank: which engine owns the lower and the upper half (kGen8EngineCount: none).
struct BankEngines {
  Gen8Engine low, high;
  uint32_t master_bits;
};
constexpr Gen8Engine kNone = Gen8Engine::Count;
constexpr BankEngines kBankEngines[4] = {
    {Gen8Engine::Rcs, Gen8Engine::Bcs, hw::kMasterRcs | hw::kMasterBcs},
    {Gen8Engine::Vcs0, Gen8Engine::Vcs1, hw::kMasterVcs0 | hw::kMasterVcs1},
    {kNone, kNone, hw::kMasterPm},
    {Gen8Engine::Vecs, kNone, hw::kMasterVecs},
};

uint32_t load(const uint32_t& v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }

}  // namespace

bool Gen8InterruptWork::any() const {
  uint32_t bits = pm_events | pcu | reset | stalled;
  for (uint16_t e : events) bits |= e;
  return bits != 0;
}

IntelGen8Interrupts::IntelGen8Interrupts(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device)
    : uncore_(uncore), cherryview_(device.platform == Gen8Platform::Cherryview), engines_(gen8_engines(device)) {}

uint32_t IntelGen8Interrupts::ring_imr_value(Gen8Engine engine, bool waiting) {
  const uint32_t unmasked = hw::kEngineAlways | (waiting ? hw::kEngineUser : 0u);
  return ~(unmasked << gen8_engine_info(engine).interrupt_shift);
}

uint32_t IntelGen8Interrupts::bank_enable(uint32_t bank) {
  switch (bank) {
    case 0:
    case 1: return uint32_t{hw::kEngineWanted} | (uint32_t{hw::kEngineWanted} << 16);   // both halves, VCS1 or not (14.3 step 3)
    case 3: return hw::kEngineWanted;
    default: return 0;
  }
}

// ---------------------------------------------------------------- register helpers

void IntelGen8Interrupts::reset_bank(uint32_t isr) {
  uncore_.raw_write32(isr + hw::kBankImr, kAllOnes);
  uncore_.raw_write32(isr + hw::kBankIer, 0);
  // Twice, each with a posting read: the IIR can hold a second latched event behind the first (14.3).
  uncore_.raw_write32(isr + hw::kBankIir, kAllOnes);
  (void)uncore_.raw_read32(isr + hw::kBankIir);
  uncore_.raw_write32(isr + hw::kBankIir, kAllOnes);
  (void)uncore_.raw_read32(isr + hw::kBankIir);
}

void IntelGen8Interrupts::publish_imr(uint32_t bank) {
  uint32_t value = load(imr_[bank]);
  for (;;) {
    uncore_.raw_write32(bank_base(bank) + hw::kBankImr, value);
    const uint32_t now = load(imr_[bank]);
    if (now == value) return;
    value = now;   // someone changed the shadow meanwhile: write the newer value
  }
}

void IntelGen8Interrupts::mask_bits(uint32_t bank, uint32_t bits) {
  __atomic_fetch_or(&imr_[bank], bits, __ATOMIC_ACQ_REL);
  publish_imr(bank);
}

void IntelGen8Interrupts::unmask_bits(uint32_t bank, uint32_t bits) {
  __atomic_fetch_and(&imr_[bank], ~bits, __ATOMIC_ACQ_REL);
  publish_imr(bank);
}

MemStatus IntelGen8Interrupts::write_ring_imr(Gen8Engine engine, bool waiting) {
  const uint32_t offset = gen8_engine_info(engine).base + reg::kRingImr;
  uint32_t readback = 0;
  if (!uncore_.write32(offset, ring_imr_value(engine, waiting)) || !uncore_.read32(offset, &readback)) [[unlikely]] {
    return MemStatus::NoWake;
  }
  if (readback == kAllOnes && ring_imr_value(engine, waiting) != kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- 14.3

// Step 2's display part, for standalone mode: the banks this document names reset and left disabled.
void IntelGen8Interrupts::reset_display_banks() {
  if (cherryview_) {
    uncore_.raw_write32(hw::kVlvIer, 0);
    uncore_.raw_write32(hw::kVlvIir, kAllOnes);
    (void)uncore_.raw_read32(hw::kVlvIir);
    uncore_.raw_write32(hw::kVlvIir, kAllOnes);
    (void)uncore_.raw_read32(hw::kVlvIir);
  } else {
    for (uint32_t pipe = 0; pipe < hw::kBroadwellPipes; ++pipe) reset_bank(hw::kDePipeIsr0 + hw::kDePipeStride * pipe);
    reset_bank(hw::kDePortIsr);
    reset_bank(hw::kDeMiscIsr);
  }
}

MemStatus IntelGen8Interrupts::hand_over_master(bool standalone) {
  kernel::ScopedMutex lock(mutex_);
  if (uncore_.raw_read32(hw::kMasterIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!standalone) {
    // The display object's install() resets its banks and sets the master enable when it is ready.
    uncore_.raw_write32(hw::kMasterIrq, 0);
    return MemStatus::Ok;
  }
  // The display gave up the master register (its uninstall wrote 0): its banks are reset here and stay disabled, the GT's are kept.
  reset_display_banks();
  uncore_.raw_write32(hw::kMasterIrq, hw::kMasterIrqEnable);
  return MemStatus::Ok;
}

MemStatus IntelGen8Interrupts::setup(bool standalone) {
  kernel::ScopedMutex lock(mutex_);
  // Step 1.
  uncore_.raw_write32(hw::kMasterIrq, 0);
  if (uncore_.raw_read32(hw::kMasterIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Step 2.
  for (uint32_t bank = 0; bank < kBanks; ++bank) {
    __atomic_store_n(&imr_[bank], kAllOnes, __ATOMIC_RELEASE);
    reset_bank(bank_base(bank));
  }
  reset_bank(hw::kPcuIsr);
  if (standalone) reset_display_banks();
  __atomic_store_n(&pm_enabled_, uint16_t{0}, __ATOMIC_RELEASE);
  // Step 3 (bank 2 stays masked: step 4).
  static constexpr uint32_t kEngineBanks[] = {0, 1, 3};
  for (uint32_t bank : kEngineBanks) {
    const uint32_t bits = bank_enable(bank);
    uncore_.raw_write32(bank_base(bank) + hw::kBankIer, bits);
    __atomic_store_n(&imr_[bank], ~bits, __ATOMIC_RELEASE);
    publish_imr(bank);
  }
  // Step 5.
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    if ((engines_ & engine_bit(engine)) == 0) continue;
    const MemStatus s = write_ring_imr(engine, waiters_[i] != 0);
    if (s != MemStatus::Ok) [[unlikely]] {
      for (uint32_t bank = 0; bank < kBanks; ++bank) {
        __atomic_store_n(&imr_[bank], kAllOnes, __ATOMIC_RELEASE);
        reset_bank(bank_base(bank));
      }
      return s;
    }
  }
  // Step 6.
  if (standalone) uncore_.raw_write32(hw::kMasterIrq, hw::kMasterIrqEnable);
  return MemStatus::Ok;
}

MemStatus IntelGen8Interrupts::teardown(bool standalone) {
  kernel::ScopedMutex lock(mutex_);
  if (standalone) uncore_.raw_write32(hw::kMasterIrq, 0);
  for (uint32_t bank = 0; bank < kBanks; ++bank) {
    __atomic_store_n(&imr_[bank], kAllOnes, __ATOMIC_RELEASE);
    reset_bank(bank_base(bank));
  }
  reset_bank(hw::kPcuIsr);
  __atomic_store_n(&pm_enabled_, uint16_t{0}, __ATOMIC_RELEASE);
  MemStatus result = MemStatus::Ok;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    if ((engines_ & engine_bit(engine)) == 0) continue;
    const uint32_t offset = gen8_engine_info(engine).base + reg::kRingImr;
    uint32_t readback = 0;
    if (!uncore_.write32(offset, kAllOnes) || !uncore_.read32(offset, &readback)) [[unlikely]] result = MemStatus::NoWake;
  }
  return result;
}

// ---------------------------------------------------------------- 14.4 (fast routine)

bool IntelGen8Interrupts::service_banks(uint32_t master) {
  bool found = false;
  for (uint32_t bank = 0; bank < kBanks; ++bank) {
    const BankEngines& b = kBankEngines[bank];
    if ((master & b.master_bits) == 0) continue;
    const uint32_t iir = uncore_.raw_read32(bank_base(bank) + hw::kBankIir);
    if (iir == kAllOnes) [[unlikely]] {
      __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
      return found;
    }
    if (iir == 0) continue;
    uncore_.raw_write32(bank_base(bank) + hw::kBankIir, iir);   // acknowledge
    found = true;
    if (bank == 2) {
      const uint32_t pm = iir & 0xffffu;   // the upper half is the GuC's (unused on Gen8)
      if (pm != 0) {
        mask_bits(2, pm);   // until the frequency-scaling worker is done (pm_events_done)
        __atomic_fetch_or(&pending_pm_, pm, __ATOMIC_ACQ_REL);
      }
      continue;
    }
    const Gen8Engine halves[2] = {b.low, b.high};
    for (uint32_t half = 0; half < 2; ++half) {
      const Gen8Engine engine = halves[half];
      const uint16_t events = static_cast<uint16_t>(iir >> (16 * half));
      if (events == 0 || engine == kNone) continue;
      const uint32_t index = static_cast<uint32_t>(engine);
      // A command streamer error repeats until EIR is cleared: masked in the bank until the deferred half has written EMR (14.4).
      if ((events & hw::kEngineError) != 0) mask_bits(bank, uint32_t{hw::kEngineError} << (16 * half));
      __atomic_fetch_or(&pending_events_[index], uint32_t{events}, __ATOMIC_ACQ_REL);
    }
  }
  if ((master & hw::kMasterPcu) != 0) {
    const uint32_t pcu = uncore_.raw_read32(hw::kPcuIsr + hw::kBankIir);
    if (pcu != 0 && pcu != kAllOnes) {
      uncore_.raw_write32(hw::kPcuIsr + hw::kBankIir, pcu);
      __atomic_fetch_or(&pending_pcu_, pcu, __ATOMIC_ACQ_REL);
      found = true;
    }
  }
  return found;
}

bool IntelGen8Interrupts::gt_interrupt(uint32_t master) { return service_banks(master & ~hw::kMasterIrqEnable); }

bool IntelGen8Interrupts::handle() {
  if (!cherryview_) {
    // Broadwell, 14.4 steps 1 to 5. The display banks are disabled in standalone mode: only the GT and the PCU are serviced.
    const uint32_t raw = uncore_.raw_read32(hw::kMasterIrq);
    if (raw == kAllOnes) [[unlikely]] {
      __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
      return false;
    }
    const uint32_t master = raw & ~hw::kMasterIrqEnable;
    if (master == 0) return false;
    uncore_.raw_write32(hw::kMasterIrq, 0);
    (void)service_banks(master);
    uncore_.raw_write32(hw::kMasterIrq, hw::kMasterIrqEnable);
    return true;
  }
  // Cherryview, 14.4 steps 1 to 7: the Valleyview IIR is level-sensitive towards the CPU, so VLV_IER is zeroed around the handling.
  const uint32_t raw = uncore_.raw_read32(hw::kMasterIrq);
  const uint32_t vlv_iir = uncore_.raw_read32(hw::kVlvIir);
  if (raw == kAllOnes && vlv_iir == kAllOnes) [[unlikely]] {
    __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  const uint32_t master = raw & ~hw::kMasterIrqEnable;
  if (master == 0 && vlv_iir == 0) return false;
  uncore_.raw_write32(hw::kMasterIrq, 0);
  const uint32_t vlv_ier = uncore_.raw_read32(hw::kVlvIer);
  uncore_.raw_write32(hw::kVlvIer, 0);
  (void)service_banks(master);
  if (vlv_iir != 0) uncore_.raw_write32(hw::kVlvIir, vlv_iir);   // (no display sources are enabled in standalone mode)
  uncore_.raw_write32(hw::kVlvIer, vlv_ier);
  uncore_.raw_write32(hw::kMasterIrq, hw::kMasterIrqEnable);
  return true;
}

// ---------------------------------------------------------------- deferred half

MemStatus IntelGen8Interrupts::take_work(Gen8InterruptWork* work) {
  kernel::ScopedMutex lock(mutex_);
  *work = Gen8InterruptWork{};
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    work->events[i] = static_cast<uint16_t>(__atomic_exchange_n(&pending_events_[i], 0u, __ATOMIC_ACQ_REL));
  }
  work->pm_events = static_cast<uint16_t>(__atomic_exchange_n(&pending_pm_, 0u, __ATOMIC_ACQ_REL));
  work->pcu = __atomic_exchange_n(&pending_pcu_, 0u, __ATOMIC_ACQ_REL);
  MemStatus result = MemStatus::Ok;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    const Gen8EngineInfo& info = gen8_engine_info(engine);
    if ((work->events[i] & hw::kEngineError) != 0) {
      uint32_t eir = 0;
      if (!uncore_.read32(info.base + reg::kRingEir, &eir)) [[unlikely]] {
        result = MemStatus::NoWake;
      } else if (eir == kAllOnes) [[unlikely]] {
        result = MemStatus::Dead;
      } else if ((eir & 0xffffu) != 0) {
        // Stop the storm, clear what was seen, and have the engine reset (14.4 step 3, 15.4).
        if (!uncore_.write32(info.base + reg::kRingEmr, kAllOnes) || !uncore_.write32(info.base + reg::kRingEir, eir & 0xffffu)) [[unlikely]] {
          result = MemStatus::NoWake;
        }
        work->eir[i] = eir & 0xffffu;
        work->reset = static_cast<Gen8EngineMask>(work->reset | engine_bit(engine));
      }
      unmask_bits(info.interrupt_bank, uint32_t{hw::kEngineError} << info.interrupt_shift);
    }
    if ((work->events[i] & hw::kEngineSemaphore) != 0) {
      uint32_t status = 0;
      if (!uncore_.read32(info.base + reg::kRingExeclistStatusHi, &status)) [[unlikely]] {
        result = MemStatus::NoWake;
      } else if (status != kAllOnes) {
        work->stalled_context[i] = status;
        work->stalled = static_cast<Gen8EngineMask>(work->stalled | engine_bit(engine));
      }
    }
  }
  return result;
}

MemStatus IntelGen8Interrupts::poll(bool standalone, Gen8InterruptWork* work) {
  if (standalone) {
    (void)handle();
  } else {
    const uint32_t master = uncore_.raw_read32(hw::kMasterIrq);
    if (master != kAllOnes) (void)gt_interrupt(master);
  }
  return take_work(work);
}

MemStatus IntelGen8Interrupts::set_pm_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (uncore_.raw_read32(hw::kMasterIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  __atomic_store_n(&pm_enabled_, events, __ATOMIC_RELEASE);
  uncore_.raw_write32(bank_base(2) + hw::kBankIer, events);
  __atomic_store_n(&imr_[2], ~uint32_t{events}, __ATOMIC_RELEASE);
  publish_imr(2);
  return MemStatus::Ok;
}

void IntelGen8Interrupts::pm_events_done() {
  kernel::ScopedMutex lock(mutex_);
  unmask_bits(2, pm_events());
}

// ---------------------------------------------------------------- waiters

MemStatus IntelGen8Interrupts::change_waiter(Gen8Engine engine, bool add) {
  if (engine >= Gen8Engine::Count || (engines_ & engine_bit(engine)) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[static_cast<uint32_t>(engine)];
  if (!add && count == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t next = add ? count + 1 : count - 1;
  if ((count == 0) != (next == 0)) {   // first waiter or last one gone
    const MemStatus s = write_ring_imr(engine, next != 0);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  count = next;
  return MemStatus::Ok;
}

MemStatus IntelGen8Interrupts::add_waiter(Gen8Engine engine) { return change_waiter(engine, true); }
MemStatus IntelGen8Interrupts::remove_waiter(Gen8Engine engine) { return change_waiter(engine, false); }

MemStatus IntelGen8Interrupts::restore_engine_imr(Gen8Engine engine) {
  if (engine >= Gen8Engine::Count || (engines_ & engine_bit(engine)) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  return write_ring_imr(engine, waiters_[static_cast<uint32_t>(engine)] != 0);
}

uint32_t IntelGen8Interrupts::waiters(Gen8Engine engine) const {
  if (engine >= Gen8Engine::Count) return 0;
  kernel::ScopedMutex lock(mutex_);
  return waiters_[static_cast<uint32_t>(engine)];
}

}  // namespace hardware::intel_gen8
