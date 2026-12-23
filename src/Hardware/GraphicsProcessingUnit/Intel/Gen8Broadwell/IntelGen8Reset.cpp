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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Contexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GtSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemHangCheck;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

IntelMemHangCheck hang_check_of(intel_mem::IntelMemUncore& uncore, Gen8Engine engine) {
  const Gen8EngineInfo& info = gen8_engine_info(engine);
  return IntelMemHangCheck(uncore, info.engine_class, info.instance);
}

[[nodiscard]] MemStatus read(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t* value) {
  if (!uncore.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

[[nodiscard]] MemStatus write(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t value) {
  return uncore.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake;
}

}  // namespace

Gen8Fault gen8_decode_fault(uint32_t ring_fault, uint32_t tlb_data0, uint32_t tlb_data1) {
  Gen8Fault f;
  f.valid = (ring_fault & 1u) != 0;
  f.type = (ring_fault >> 1) & 0x3u;
  f.source = (ring_fault >> 3) & 0xFFu;
  f.engine_id = (ring_fault >> 12) & 0x1Fu;
  f.address = (uint64_t{tlb_data1 & 0xFu} << 44) | (uint64_t{tlb_data0} << 12);
  f.ggtt = (tlb_data1 & reg::kGen8FaultTlbData1_FaultGttSel) != 0;
  return f;
}

IntelGen8Recovery::IntelGen8Recovery(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, const Gen8RecoveryParts& parts)
    : uncore_(uncore),
      device_(device),
      parts_(parts),
      hang_{hang_check_of(uncore, Gen8Engine::Rcs), hang_check_of(uncore, Gen8Engine::Vcs0), hang_check_of(uncore, Gen8Engine::Vcs1),
            hang_check_of(uncore, Gen8Engine::Bcs), hang_check_of(uncore, Gen8Engine::Vecs)} {
  const Gen8EngineMask have = gen8_engines(device);
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8EngineSlot& slot = parts_.engines[i];
    const bool usable = (have & (1u << i)) != 0 && slot.execlists != nullptr && slot.scheduler != nullptr;
    present_ = static_cast<Gen8EngineMask>(present_ | (usable ? (1u << i) : 0u));
  }
}

intel_mem::EngineSet IntelGen8Recovery::engine_set(Gen8EngineMask engines) const {
  const Gen8EngineClasses c = gen8_engine_classes(engines);
  intel_mem::EngineSet set;
  set.render = c.render;
  set.video = c.video;
  set.video_enhance = c.video_enhance;
  set.copy = c.copy;
  return set;
}

// ---------------------------------------------------------------- step 1

MemStatus IntelGen8Recovery::stop_engine(Gen8Engine engine, bool* timed_out, bool* by_head) {
  *timed_out = *by_head = false;
  if (engine >= Gen8Engine::Count || !gen8_has_engine(device_, engine)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t base = gen8_engine_info(engine).base;
  const uint32_t mi_mode = base + reg::kRingMiMode;
  MemStatus s = write(uncore_, mi_mode, hw::masked_set(reg::kRingMiMode_StopRing));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  MemStatus failure = MemStatus::Ok;
  auto idle = [&] {
    uint32_t mode = 0;
    const MemStatus r = read(uncore_, mi_mode, &mode);
    if (r != MemStatus::Ok) [[unlikely]] {
      failure = r;
      return true;   // stop polling: the device does not answer
    }
    return (mode & reg::kRingMiMode_ModeIdle) != 0;
  };
  const bool stopped = driver::IRegisterSpace::poll(uncore_.time(), kStopBusyUs, kStopBusyPollUs, idle) ||
                       driver::IRegisterSpace::poll(uncore_.time(), kStopTimeoutUs, kStopPollUs, idle);
  if (failure != MemStatus::Ok) [[unlikely]] return failure;
  uint32_t posting = 0;
  if ((s = read(uncore_, mi_mode, &posting)) != MemStatus::Ok) [[unlikely]] return s;
  if (stopped) return MemStatus::Ok;
  *timed_out = true;
  uint32_t head = 0, tail = 0;
  if ((s = read(uncore_, base + reg::kRingHead, &head)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = read(uncore_, base + reg::kRingTail, &tail)) != MemStatus::Ok) [[unlikely]] return s;
  if ((head & reg::kRingHead_HeadAddr) == (tail & reg::kRingTail_TailAddr)) {
    *timed_out = false;
    *by_head = true;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- step 6

MemStatus IntelGen8Recovery::read_fault(Gen8Fault* fault) {
  *fault = Gen8Fault{};
  uint32_t ring_fault = 0, data0 = 0, data1 = 0;
  if (!uncore_.read32(reg::kGen8RingFaultReg, &ring_fault) || !uncore_.read32(reg::kGen8FaultTlbData0, &data0) ||
      !uncore_.read32(reg::kGen8FaultTlbData1, &data1)) [[unlikely]] {
    return MemStatus::NoWake;
  }
  if (ring_fault == kAllOnes && data0 == kAllOnes && data1 == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *fault = gen8_decode_fault(ring_fault, data0, data1);
  return MemStatus::Ok;
}

MemStatus IntelGen8Recovery::clear_errors(Gen8EngineMask engines, uint32_t* eir) {
  uint32_t ring_fault = 0;
  MemStatus s = read(uncore_, reg::kGen8RingFaultReg, &ring_fault);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((ring_fault & 1u) != 0) {
    if ((s = write(uncore_, reg::kGen8RingFaultReg, ring_fault & ~1u)) != MemStatus::Ok) [[unlikely]] return s;
  }
  uint32_t posting = 0;
  if ((s = read(uncore_, reg::kGen8RingFaultReg, &posting)) != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    eir[i] = 0;
    if ((engines & (1u << i)) == 0) continue;
    const uint32_t offset = gen8_engine_info(static_cast<Gen8Engine>(i)).base + reg::kRingEir;
    uint32_t value = 0;
    if (!uncore_.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    eir[i] = value;
    if (value != 0 && (s = write(uncore_, offset, value)) != MemStatus::Ok) [[unlikely]] return s;   // write one to clear
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- the whole reset

Gen8SchedContext* IntelGen8Recovery::running_context(Gen8Engine engine) {
  const Gen8EngineSlot& slot = parts_.engines[static_cast<uint32_t>(engine)];
  intel_mem::ExeclistStatus status;
  if (slot.execlists->status(&status) == MemStatus::Ok && status.context_id != 0) {
    if (Gen8SchedContext* ctx = slot.scheduler->context_of_id(status.context_id)) return ctx;
  }
  return slot.scheduler->running_context();   // the driver's own record
}

MemStatus IntelGen8Recovery::gt_setup_again() {
  MemStatus s = IntelGen8GtSetup::apply_gtt_part(uncore_);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = IntelGen8GtSetup::apply(uncore_, device_, parts_.edram)) != MemStatus::Ok) [[unlikely]] return s;
  if (parts_.ggtt != nullptr && (s = parts_.ggtt->restore()) != MemStatus::Ok) [[unlikely]] return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8Recovery::reset(Gen8EngineMask hung, bool full, Gen8ResetReport* report) {
  *report = Gen8ResetReport{};
  if (parts_.reset == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if ((hung & ~present_) != 0 || (hung == 0 && !full)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  return reset_locked(hung, full, report);
}

MemStatus IntelGen8Recovery::reset_locked(Gen8EngineMask hung, bool full, Gen8ResetReport* report) {
  Gen8EngineMask targets = full ? present_ : hung;
  // Step 0: who was running. A guilty context needs its image rebuilt: refuse before anything is touched if that cannot be done.
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((hung & (1u << i)) == 0) continue;
    report->guilty[i] = running_context(static_cast<Gen8Engine>(i));
    if (report->guilty[i] != nullptr && parts_.rebuild == nullptr) [[unlikely]] return MemStatus::NotReady;
  }
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  ++resets_;

  // Step 1.
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((targets & (1u << i)) == 0) continue;
    bool timed_out = false, by_head = false;
    const MemStatus s = stop_engine(static_cast<Gen8Engine>(i), &timed_out, &by_head);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    report->stop_timeouts = static_cast<Gen8EngineMask>(report->stop_timeouts | (timed_out ? 1u << i : 0u));
    report->stopped_by_head = static_cast<Gen8EngineMask>(report->stopped_by_head | (by_head ? 1u << i : 0u));
  }

  // Steps 2 to 5.
  MemStatus s;
  if (!full) {
    s = parts_.reset->reset_engines(engine_set(targets));
    report->mem = parts_.reset->report();
    if (s == MemStatus::Timeout) {   // an engine did not get ready: the whole GT (which goes on without readiness)
      report->escalated = true;
      full = true;
      targets = present_;
      for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
        if ((targets & ~hung & (1u << i)) == 0) continue;
        bool timed_out = false, by_head = false;
        if ((s = stop_engine(static_cast<Gen8Engine>(i), &timed_out, &by_head)) != MemStatus::Ok) [[unlikely]] return s;
        report->stop_timeouts = static_cast<Gen8EngineMask>(report->stop_timeouts | (timed_out ? 1u << i : 0u));
        report->stopped_by_head = static_cast<Gen8EngineMask>(report->stopped_by_head | (by_head ? 1u << i : 0u));
      }
    }
  }
  if (full) {
    s = parts_.reset->reset_full();
    report->mem = parts_.reset->report();
  }
  report->scope = full ? Gen8ResetScope::Full : Gen8ResetScope::Engines;
  if (s != MemStatus::Ok) [[unlikely]] return s;
  report->engines = targets;

  // Step 6.
  if ((s = read_fault(&report->fault)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = clear_errors(targets, report->eir)) != MemStatus::Ok) [[unlikely]] return s;

  // Step 8.
  if (full && (s = gt_setup_again()) != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((targets & (1u << i)) == 0) continue;
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    Gen8EngineEnable enabled;
    if ((s = gen8_enable_execlists(*parts_.engines[i].execlists, uncore_, engine, &enabled)) != MemStatus::Ok) [[unlikely]] return s;
    report->needs_reset = static_cast<Gen8EngineMask>(report->needs_reset | (enabled.needs_reset ? 1u << i : 0u));
    if (parts_.interrupts != nullptr && (s = parts_.interrupts->restore_engine_imr(engine)) != MemStatus::Ok) [[unlikely]] return s;
  }

  // Step 7.
  MemStatus result = MemStatus::Ok;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((targets & (1u << i)) == 0) continue;
    Gen8RecoveryReport r;
    const MemStatus recovered = parts_.engines[i].scheduler->recover(report->guilty[i], parts_.rebuild, &r);
    report->cancelled += r.cancelled;
    report->replayed_contexts += r.replayed_contexts;
    if (recovered != MemStatus::Ok && result == MemStatus::Ok) [[unlikely]] result = recovered;
    watch_[i] = Watch{};   // the hang deadline starts again
  }
  return result;
}

// ---------------------------------------------------------------- detection

MemStatus IntelGen8Recovery::check(Gen8Engine engine, Gen8HangVerdict* verdict) {
  *verdict = Gen8HangVerdict::Idle;
  if (engine >= Gen8Engine::Count || (present_ & engine_bit(engine)) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  return check_locked(engine, verdict);
}

MemStatus IntelGen8Recovery::check_locked(Gen8Engine engine, Gen8HangVerdict* verdict) {
  const uint32_t i = static_cast<uint32_t>(engine);
  IntelGen8Scheduler& scheduler = *parts_.engines[i].scheduler;
  Watch& w = watch_[i];
  const bool busy = scheduler.busy();
  const uint32_t retired = scheduler.retired_total();
  const uint64_t now = uncore_.time().now_us();
  if (busy && (!w.busy || retired != w.retired)) w.deadline_us = now + kHangTimeoutUs;   // newly busy, or something completed
  w.busy = busy;
  w.retired = retired;
  intel_mem::HangVerdict v = intel_mem::HangVerdict::Idle;
  const MemStatus s = hang_[i].check(retired, busy, w.deadline_us, &v);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  switch (v) {
    case intel_mem::HangVerdict::Idle: *verdict = Gen8HangVerdict::Idle; break;
    case intel_mem::HangVerdict::Progressing: *verdict = Gen8HangVerdict::Progressing; break;
    case intel_mem::HangVerdict::Suspect: *verdict = Gen8HangVerdict::Suspect; break;
    case intel_mem::HangVerdict::Hung: *verdict = Gen8HangVerdict::Hung; break;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Recovery::check_all(Gen8EngineMask* hung) {
  *hung = 0;
  kernel::ScopedMutex lock(mutex_);
  MemStatus first = MemStatus::Ok;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((present_ & (1u << i)) == 0) continue;
    Gen8HangVerdict v = Gen8HangVerdict::Idle;
    const MemStatus s = check_locked(static_cast<Gen8Engine>(i), &v);
    if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
    *hung = static_cast<Gen8EngineMask>(*hung | (v == Gen8HangVerdict::Hung ? 1u << i : 0u));
  }
  return first;
}

}  // namespace hardware::intel_gen8
