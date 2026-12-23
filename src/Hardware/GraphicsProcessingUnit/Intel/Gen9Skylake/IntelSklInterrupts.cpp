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
  (void)core_.reset();   // every bank masked, the master off (a device that is gone answers Dead: nothing to turn off then)
  stop_delivery();
  work_.stop();
  __atomic_store_n(&installed_, false, __ATOMIC_RELEASE);
  listener_ = nullptr;
}

bool IntelSklInterrupts::on_interrupt() {
  if (!installed()) return false;
  uint32_t master = 0;
  // Handler steps 1 and 2 (the master is enabled again at once when no GT group is pending: not ours).
  if (!core_.fast_check(&master, true)) {
    if (master == kAllOnes) [[unlikely]] __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    __atomic_add_fetch(&not_ours_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  __atomic_or_fetch(&pending_master_, master & irq::kMasterGtGroups, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&interrupts_, 1u, __ATOMIC_RELAXED);
  work_.signal();
  return true;
}

void IntelSklInterrupts::poll() {
  if (!installed()) return;
  if (!delivered()) (void)on_interrupt();
  if (!work_.threaded()) (void)work_.pump();
}

void IntelSklInterrupts::thread_half(void* context) { static_cast<IntelSklInterrupts*>(context)->run_thread_half(); }

void IntelSklInterrupts::run_thread_half() {
  const uint32_t master = __atomic_exchange_n(&pending_master_, 0u, __ATOMIC_ACQ_REL);
  if (master == 0) return;
  // Handler steps 3 and 5.
  intel_mem::InterruptReport report;
  if (core_.service(master, &report, true) != MemStatus::Ok) [[unlikely]] {
    __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    return;
  }
  IIntelSklInterruptListener* listener = listener_;
  if (listener == nullptr) [[unlikely]] return;
  // Step 6.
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
