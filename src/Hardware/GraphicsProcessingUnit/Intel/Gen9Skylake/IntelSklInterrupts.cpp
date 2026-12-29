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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"

namespace hardware::intel_skl {

using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}  // namespace

intel_mem::EngineSet engine_set_of(EngineMask engines) {
  intel_mem::EngineSet set;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const Engine engine = static_cast<Engine>(e);
    if ((engines & engine_bit(engine)) == 0) continue;
    const EngineInfo& info = engine_info(engine);
    const uint16_t bit = static_cast<uint16_t>(1u << info.instance);
    switch (info.engine_class) {
      case EngineClass::Render: set.render |= bit; break;
      case EngineClass::Video: set.video |= bit; break;
      case EngineClass::VideoEnhance: set.video_enhance |= bit; break;
      case EngineClass::Copy: set.copy |= bit; break;
      default: break;
    }
  }
  return set;
}

bool engine_of(EngineClass engine_class, uint32_t instance, Engine* out) {
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const EngineInfo& info = engine_info(static_cast<Engine>(e));
    if (info.engine_class == engine_class && info.instance == instance) {
      *out = info.engine;
      return true;
    }
  }
  return false;
}

intel_mem::InterruptConfig IntelSklInterrupts::config_of(EngineMask engines) {
  intel_mem::InterruptConfig config;
  config.engines = engine_set_of(engines);
  config.execlists = true;   // the unit submits through execlists itself (no GuC submission on Gen9: section 8)
  config.pm_events = 0;      // bank 2 stays off until RPS enables it (setup step 2)
  return config;
}

IntelSklInterrupts::IntelSklInterrupts(intel_mem::IntelMemUncore& uncore, EngineMask engines)
    : uncore_(uncore), engines_(engines), core_(uncore, config_of(engines)) {}

MemStatus IntelSklInterrupts::install(driver::IInterruptLines* lines, IIntelSklMessageTarget* target, IIntelSklInterruptListener* listener) {
  if (installed()) [[unlikely]] return MemStatus::Busy;
  if (listener == nullptr || (engines_ & engine_bit(Engine::Rcs0)) == 0) [[unlikely]] return MemStatus::BadArgument;
  // Setup steps 1 to 3 and 5.
  MemStatus s = core_.reset();
  if (s == MemStatus::Ok) s = core_.enable();
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)core_.reset();   // (best effort: nothing left enabled)
    return s;
  }
  listener_ = listener;
  __atomic_store_n(&pending_master_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&dead_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&installed_, true, __ATOMIC_RELEASE);
  (void)work_.start("intel-skl irq", &IntelSklInterrupts::thread_half, this);   // (false: pumped from poll())
  if (lines == nullptr || target == nullptr) return MemStatus::Ok;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value()) return MemStatus::Ok;
  if (!target->program_message(message.value().vector)) return MemStatus::Ok;
  // A message interrupt is an edge: one per message the device sends.
  if (!lines->attach(message.value().number, false, true, &IntelSklInterrupts::fast_routine, this, "intel-skl")) {
    target->clear_message();
    return MemStatus::Ok;
  }
  lines_ = lines;
  target_ = target;
  line_ = message.value().number;
  __atomic_store_n(&delivered_, true, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

void IntelSklInterrupts::stop_delivery() {
  if (!__atomic_load_n(&delivered_, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&delivered_, false, __ATOMIC_RELEASE);
  if (lines_) lines_->detach(line_, &IntelSklInterrupts::fast_routine, this);
  if (target_) target_->clear_message();
  lines_ = nullptr;
  target_ = nullptr;
}

void IntelSklInterrupts::uninstall() {
  if (!installed()) return;
  {
    kernel::ScopedMutex lock(bank2_mutex_);
    __atomic_store_n(&guc_events_, uint16_t{0}, __ATOMIC_RELEASE);
    pm_events_ = 0;
  }
  (void)core_.reset();   // every bank masked, the master off (a device that is gone answers Dead: nothing to turn off then)
  stop_delivery();
  work_.stop();
  __atomic_store_n(&installed_, false, __ATOMIC_RELEASE);
  listener_ = nullptr;
}

bool IntelSklInterrupts::on_interrupt() {
  if (!installed()) return false;
  uint32_t master = 0;
  // Handler steps 1 and 2: the master read with the master disabled.
  const bool gt = core_.fast_check(&master, false);
  if (master == kAllOnes) [[unlikely]] {
    __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    __atomic_add_fetch(&not_ours_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  // The display groups are taken only while the display unit is linked (without it nothing enabled them).
  const bool display = (master & irq::kMasterDisplayGroups) != 0 && display_linked();
  if (!gt && !display) {
    core_.enable_master();   // not ours: the master on again at once
    __atomic_add_fetch(&not_ours_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  __atomic_or_fetch(&pending_master_, master & (irq::kMasterGtGroups | irq::kMasterDisplayGroups), __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&interrupts_, 1u, __ATOMIC_RELAXED);
  work_.signal();
  return true;
}

void IntelSklInterrupts::poll() {
  if (!installed()) return;
  if (!delivered()) (void)on_interrupt();
  if (work_.threaded()) return;
  // Twice at most: GT bits the display's routine handed back (defer) are serviced in the same poll.
  if (work_.pump()) (void)work_.pump();
}

void IntelSklInterrupts::thread_half(void* context) { static_cast<IntelSklInterrupts*>(context)->run_thread_half(); }

void IntelSklInterrupts::run_thread_half() {
  const uint32_t master = __atomic_exchange_n(&pending_master_, 0u, __ATOMIC_ACQ_REL);
  const bool requested = __atomic_exchange_n(&display_requested_, false, __ATOMIC_ACQ_REL);
  if (master == 0 && !requested) return;
  const uint32_t gt_bits = master & irq::kMasterGtGroups;
  const bool display_bits = (master & irq::kMasterDisplayGroups) != 0;
  // Handler step 3: the shared banks, then bank 2 when it is this class's (GuC mode).
  intel_mem::InterruptReport report;
  uint16_t guc_vector = 0;
  if (gt_bits != 0) {
    if (core_.service(gt_bits, &report, false) != MemStatus::Ok) [[unlikely]] {
      __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
      return;
    }
    if (guc_events() != 0 && (gt_bits & (irq::kMasterPm | irq::kMasterGuc)) != 0) {
      uint16_t pm = 0;
      if (!service_bank2(&pm, &guc_vector)) [[unlikely]] {
        __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
        return;
      }
      report.pm_events |= pm;
    }
  }
  // Step 4 (the display unit's routine, which enables the master at its end), else step 5 here. A pass for a display service request
  // alone did not disable the master.
  {
    kernel::ScopedMutex lock(link_mutex_);
    IIntelSklDisplayLink* link = display_;
    bool enabled = false;
    if (link != nullptr && display_bits) {
      enabled = link->display_interrupt();
      __atomic_add_fetch(&display_interrupts_, 1u, __ATOMIC_RELAXED);
    }
    if (master != 0 && !enabled) core_.enable_master();
  }
  // Step 6.
  IIntelSklInterruptListener* listener = listener_;
  if (listener != nullptr) {
    for (uint32_t i = 0; i < report.engine_count; ++i) {
      const intel_mem::EngineEvent& event = report.engines[i];
      Engine engine = Engine::Rcs0;
      if (!engine_of(event.engine_class, event.instance, &engine)) [[unlikely]] continue;
      if (event.events & intel_mem::kEventError) {
        const uint32_t eir_offset = engine_info(engine).base + irq::kEir;
        uint32_t eir = 0;
        if (uncore_.read32(eir_offset, &eir) && eir != kAllOnes) {
          if (eir != 0) (void)uncore_.write32(eir_offset, eir);   // write ones to clear (5.1)
          listener->on_engine_error(engine, eir, (eir & irq::kEirInstructionError) != 0);
        } else {
          // The EIR could not be read: report the error as a hang, so the engine is reset rather than left in an unknown state.
          listener->on_engine_error(engine, kAllOnes, true);
        }
      }
      listener->on_engine_events(engine, event.events);
    }
    if (report.pm_events != 0) listener->on_pm_events(report.pm_events);
    if (guc_vector != 0) listener->on_guc_events(guc_vector);
  }
  // The display's thread half.
  if (display_bits || requested) {
    kernel::ScopedMutex lock(link_mutex_);
    if (display_ != nullptr) {
      display_->display_service();
      __atomic_add_fetch(&display_services_, 1u, __ATOMIC_RELAXED);
    }
  }
}

void IntelSklInterrupts::set_display(IIntelSklDisplayLink* link) {
  kernel::ScopedMutex lock(link_mutex_);
  __atomic_store_n(&display_, link, __ATOMIC_RELEASE);
  if (link == nullptr) __atomic_store_n(&display_requested_, false, __ATOMIC_RELEASE);
}

void IntelSklInterrupts::defer(uint32_t master) {
  const uint32_t bits = master & irq::kMasterGtGroups;
  if (bits == 0 || master == kAllOnes) return;
  __atomic_add_fetch(&deferred_, 1u, __ATOMIC_RELAXED);
  __atomic_or_fetch(&pending_master_, bits, __ATOMIC_ACQ_REL);
  if (installed()) work_.signal();
}

void IntelSklInterrupts::request_display_service() {
  __atomic_store_n(&display_requested_, true, __ATOMIC_RELEASE);
  if (installed()) work_.signal();
}

bool IntelSklInterrupts::service_bank2(uint16_t* pm, uint16_t* guc) {
  const uint32_t iir = uncore_.raw_read32(irq::bank_iir(2));
  if (iir == kAllOnes) [[unlikely]] return false;
  if (iir == 0) return true;
  uncore_.raw_write32(irq::bank_iir(2), iir);
  *pm = static_cast<uint16_t>(iir & intel_mem::kPmRpsEvents);
  *guc = static_cast<uint16_t>((iir >> irq::kGucShift) & guc_events());
  return true;
}

// IER = the wanted bits, IMR = the others (setup step 2), both halves at once.
void IntelSklInterrupts::write_bank2_locked() {
  const uint32_t bits = uint32_t{pm_events_} | (uint32_t{guc_events()} << irq::kGucShift);
  uncore_.raw_write32(irq::bank_ier(2), bits);
  uncore_.raw_write32(irq::bank_imr(2), ~bits);
}

MemStatus IntelSklInterrupts::set_pm_events(uint16_t events) {
  kernel::ScopedMutex lock(bank2_mutex_);
  pm_events_ = static_cast<uint16_t>(events & intel_mem::kPmRpsEvents);
  if (guc_events() == 0) return core_.set_pm_events(pm_events_);
  write_bank2_locked();
  return MemStatus::Ok;
}

MemStatus IntelSklInterrupts::set_guc_events(uint16_t vector) {
  if (!installed()) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(bank2_mutex_);
  const uint16_t before = guc_events();
  if (vector == before) return MemStatus::Ok;
  if (vector == 0) {
    // Bank 2 back to the shared code, with the RPS events as they are.
    __atomic_store_n(&guc_events_, uint16_t{0}, __ATOMIC_RELEASE);
    return core_.set_pm_events(pm_events_);
  }
  if (before == 0) {
    // The shared code keeps no PM events from here on, so its handler never reads (and clears) bank 2.
    const MemStatus st = core_.set_pm_events(0);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  __atomic_store_n(&guc_events_, vector, __ATOMIC_RELEASE);
  write_bank2_locked();
  return MemStatus::Ok;
}

MemStatus IntelSklInterrupts::add_waiter(Engine engine) {
  const EngineInfo& info = engine_info(engine);
  return core_.add_waiter(info.engine_class, info.instance);
}

MemStatus IntelSklInterrupts::remove_waiter(Engine engine) {
  const EngineInfo& info = engine_info(engine);
  return core_.remove_waiter(info.engine_class, info.instance);
}

}  // namespace hardware::intel_skl
