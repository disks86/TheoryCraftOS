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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}  // namespace

const char* rc6_firmware_check_name(Rc6FirmwareCheck check) {
  switch (check) {
    case Rc6FirmwareCheck::Passed: return "passed";
    case Rc6FirmwareCheck::Unread: return "register unreadable";
    case Rc6FirmwareCheck::NotInDram: return "RC6 context not in DRAM";
    case Rc6FirmwareCheck::OutsideReserved: return "RC6 context outside reserved stolen memory";
    case Rc6FirmwareCheck::EngineIdleWait: return "engine idle wait not set";
    case Rc6FirmwareCheck::Pushbus: return "pushbus not set up";
    case Rc6FirmwareCheck::GfxPause: return "GFXPAUSE not set up";
    case Rc6FirmwareCheck::MiscCtrl0: return "MISC_CTRL0 not set up";
  }
  return "?";
}

IntelSklRc6::IntelSklRc6(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, const IntelSklRc6Config& config)
    : uncore_(uncore), identity_(identity), config_(config) {}

uint32_t IntelSklRc6::pg_enable_value() const {
  // Step 11: render and media power gating hang Skylake GT3 and GT4.
  return identity_.skylake() && identity_.gt3_or_gt4() ? 0u : rc6::kPgRenderMedia;
}

uint32_t IntelSklRc6::wake_rate_limit() const { return identity_.skylake() ? rc6::kSkylakeWakeRateLimit : rc6::kWakeRateLimit; }

Rc6State IntelSklRc6::state() const {
  kernel::ScopedMutex lock(mutex_);
  return state_;
}

MemStatus IntelSklRc6::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

bool IntelSklRc6::read(uint32_t offset, uint32_t* value) { return uncore_.read32(offset, value) && *value != kAllOnes; }

Rc6FirmwareCheck IntelSklRc6::check_firmware() {
  kernel::ScopedMutex lock(mutex_);
  if (identity_.big_core()) return firmware_check_ = Rc6FirmwareCheck::Passed;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return firmware_check_ = Rc6FirmwareCheck::Unread;
  return firmware_check_ = check_firmware_locked();
}

Rc6FirmwareCheck IntelSklRc6::check_firmware_locked() {
  if (identity_.big_core()) return Rc6FirmwareCheck::Passed;
  uint32_t location = 0, base = 0;
  if (!read(reg::kRc6Location, &location) || !read(reg::kRc6CtxBase, &base)) [[unlikely]] return Rc6FirmwareCheck::Unread;
  if ((location & reg::kRc6CtxInDram) == 0) [[unlikely]] return Rc6FirmwareCheck::NotInDram;
  // The context page lies inside the reserved part: base at or above its start, base + 4096 below its end.
  const uint64_t address = base & rc6::kCtxBaseMask;
  const uint64_t start = config_.reserved_base, size = config_.reserved_size;
  if (address < start || address - start >= size || size - (address - start) <= rc6::kContextBytes) [[unlikely]] {
    return Rc6FirmwareCheck::OutsideReserved;
  }
  static constexpr Engine kChecked[] = {Engine::Rcs0, Engine::Vcs0, Engine::Bcs0, Engine::Vecs0};
  for (Engine engine : kChecked) {
    uint32_t idle = 0;
    if (!read(engine_info(engine).base + rc6::kPwrctxMaxcnt, &idle)) [[unlikely]] return Rc6FirmwareCheck::Unread;
    if ((idle & rc6::kPwrctxMaxcntMask) <= 1) [[unlikely]] return Rc6FirmwareCheck::EngineIdleWait;
  }
  struct NonZero {
    uint32_t offset;
    Rc6FirmwareCheck failure;
  };
  static constexpr NonZero kNonZero[] = {{reg::kGen8PushbusControl, Rc6FirmwareCheck::Pushbus},
                                         {reg::kGen8PushbusEnable, Rc6FirmwareCheck::Pushbus},
                                         {reg::kGen8PushbusShift, Rc6FirmwareCheck::Pushbus},
                                         {reg::kGen6Gfxpause, Rc6FirmwareCheck::GfxPause},
                                         {reg::kGen8MiscCtrl0, Rc6FirmwareCheck::MiscCtrl0}};
  for (const NonZero& row : kNonZero) {
    uint32_t value = 0;
    if (!read(row.offset, &value)) [[unlikely]] return Rc6FirmwareCheck::Unread;
    if (value == 0) [[unlikely]] return row.failure;
  }
  return Rc6FirmwareCheck::Passed;
}

MemStatus IntelSklRc6::program() {
  struct Row {
    uint32_t offset;
    uint32_t value;
  };
  // Steps 2 to 4.
  const Row head[] = {{reg::kGen6Rc6WakeRateLimit, wake_rate_limit()},
                      {reg::kGen6RcEvaluationInterval, rc6::kEvaluationInterval},
                      {reg::kGen6RcIdleHystersis, rc6::kIdleHysteresis}};
  for (const Row& row : head) {
    const MemStatus s = write(row.offset, row.value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  // Step 5: every engine the GT has, in the order of 3.1.
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const Engine engine = static_cast<Engine>(e);
    if ((config_.engines & engine_bit(engine)) == 0) continue;
    const MemStatus s = write(engine_info(engine).base + rc6::kPwrctxMaxcnt, rc6::kMaxIdle);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  // Steps 6 to 11.
  const Row tail[] = {{rc6::kGucMaxIdleCount, rc6::kGucMaxIdle},
                      {reg::kGen6RcSleep, 0},
                      {reg::kGen9MediaPgIdleHysteresis, rc6::kPgHysteresis},
                      {reg::kGen9RenderPgIdleHysteresis, rc6::kPgHysteresis},
                      {reg::kGen6Rc6Threshold, rc6::kThreshold},
                      {reg::kGen6RcControl, rc6::kControl},
                      {reg::kGen9PgEnable, pg_enable_value()}};
  for (const Row& row : tail) {
    const MemStatus s = write(row.offset, row.value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelSklRc6::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != Rc6State::Off) [[unlikely]] return MemStatus::Busy;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  uint32_t probe = 0;
  if (!uncore_.read32(reg::kGen6RcControl, &probe)) [[unlikely]] return MemStatus::NoWake;
  if (probe == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Step 1.
  firmware_check_ = check_firmware_locked();
  if (firmware_check_ != Rc6FirmwareCheck::Passed) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = program();
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)uncore_.write32(reg::kGen9PgEnable, 0);   // (best effort: leave RC6 and power gating off after a partial programming)
    (void)uncore_.write32(reg::kGen6RcControl, 0);
    return s;
  }
  state_ = Rc6State::Enabled;
  return MemStatus::Ok;
}

MemStatus IntelSklRc6::park() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != Rc6State::Enabled) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = write(reg::kGen6RcControl, rc6::kParkControl);
  if (s == MemStatus::Ok) s = write(reg::kGen6RcState, rc6::kParkState);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  state_ = Rc6State::Parked;
  return MemStatus::Ok;
}

MemStatus IntelSklRc6::unpark() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != Rc6State::Parked) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus s = write(reg::kGen6RcControl, rc6::kControl);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  state_ = Rc6State::Enabled;
  return MemStatus::Ok;
}

MemStatus IntelSklRc6::disable() {
  kernel::ScopedMutex lock(mutex_);
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = write(reg::kGen9PgEnable, 0);
  if (s == MemStatus::Ok) s = write(reg::kGen6RcControl, 0);
  if (s == MemStatus::Ok) s = write(reg::kGen6RcState, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  state_ = Rc6State::Off;
  return MemStatus::Ok;
}

uint64_t IntelSklRc6::counter_ns(uint64_t count) const {
  // Big core: 1.28 us (1280 ns) a tick; LP: 833.33 ns (count x 10000 / 12). Split so that no count below 2^64 overflows.
  if (identity_.big_core()) return count / 1000 * 1'280'000 + count % 1000 * 1280;
  return count / 12 * 10000 + count % 12 * 10000 / 12;
}

MemStatus IntelSklRc6::residency_ns(uint64_t* ns) {
  *ns = 0;
  kernel::ScopedMutex lock(mutex_);
  uint32_t raw = 0;
  if (!uncore_.read32(rc6::kResidency, &raw)) [[unlikely]] return MemStatus::NoWake;
  if (raw == kAllOnes) [[unlikely]] {
    // All-ones is also a counter value: the device is gone only if RC_CONTROL reads all-ones as well.
    uint32_t control = 0;
    if (!uncore_.read32(reg::kGen6RcControl, &control)) [[unlikely]] return MemStatus::NoWake;
    if (control == kAllOnes) [[unlikely]] return MemStatus::Dead;
  }
  if (counter_started_) counter_ticks_ += static_cast<uint32_t>(raw - counter_last_);   // (unsigned: one wrap since the last sample)
  counter_started_ = true;
  counter_last_ = raw;
  *ns = counter_ns(counter_ticks_);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
