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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
constexpr uint32_t masked_enable(uint32_t bits) { return (bits << 16) | bits; }

}  // namespace

IntelGen7Reset::IntelGen7Reset(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant)
    : mmio_(mmio), time_(time), variant_(variant) {
  for (Engine e : kEngines)
    if (has_engine(variant, e)) engines_ |= engine_bit(e);
}

uint32_t IntelGen7Reset::gdrst_bit(Engine engine) {
  switch (engine) {
    case Engine::Render: return kGdrstRender;
    case Engine::Video: return kGdrstMedia;
    case Engine::Blitter: return kGdrstBlitter;
    case Engine::VideoEnhance: return kGdrstVideoEnhance;
  }
  return 0;
}

Gen7ResetReport IntelGen7Reset::report() const {
  kernel::ScopedMutex lock(mutex_);
  return report_;
}

bool IntelGen7Reset::wait_idle(uint32_t mi_mode, uint64_t timeout_us, MemStatus* status) {
  *status = MemStatus::Ok;
  auto idle = [&] {
    uint32_t mode = 0;
    if (!mmio_.read32(mi_mode, &mode)) [[unlikely]] {
      *status = MemStatus::NoWake;
      return true;   // (stops the poll)
    }
    if (mode == kAllOnes) [[unlikely]] {
      *status = MemStatus::Dead;
      return true;
    }
    return (mode & kMiModeIdle) != 0;
  };
  // Section 10 step 2: busy-poll for 1 ms, then wait up to the caller's timeout. (Not idling is tolerable before a reset: no hint.)
  if (driver::IRegisterSpace::poll(time_, kIdleBusyPollUs, 1, idle)) return *status == MemStatus::Ok;
  if (timeout_us == 0) return false;
  return driver::IRegisterSpace::poll(time_, timeout_us, kPollIntervalUs, idle) && *status == MemStatus::Ok;
}

MemStatus IntelGen7Reset::stop_ring(Engine engine, uint64_t timeout_us, StopOutcome* out) {
  *out = StopOutcome{};
  if (static_cast<uint32_t>(engine) >= kEngineCount || (engines_ & engine_bit(engine)) == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t base = engine_base(engine);
  // Step 1.
  if (!mmio_.write32(base + reg::kRingMiMode, masked_enable(kMiModeStopRing))) [[unlikely]] return MemStatus::NoWake;
  // Step 2.
  MemStatus s = MemStatus::Ok;
  out->idle = wait_idle(base + reg::kRingMiMode, timeout_us, &s);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 3.
  uint32_t tail = 0;
  if (!mmio_.read32(base + reg::kRingTail, &tail)) [[unlikely]] return MemStatus::NoWake;
  if (tail == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!mmio_.write32(base + reg::kRingHead, tail) || !mmio_.write32(base + reg::kRingCtl, 0) ||
      !mmio_.write32(base + reg::kRingHead, 0) || !mmio_.write32(base + reg::kRingTail, 0)) [[unlikely]] {
    return MemStatus::NoWake;
  }
  // Step 4.
  uint32_t head = 0;
  if (!mmio_.read32(base + reg::kRingHead, &head)) [[unlikely]] return MemStatus::NoWake;
  if (head == kAllOnes) [[unlikely]] return MemStatus::Dead;
  out->head = head;
  out->stopped = (head & kRingHeadOffsetMask) == 0;
  return MemStatus::Ok;
}

MemStatus IntelGen7Reset::stop_for_reset(uint32_t engines, uint64_t stop_retry_us) {
  for (Engine e : kEngines) {
    if ((engines & engine_bit(e)) == 0) continue;
    StopOutcome o;
    MemStatus s = stop_ring(e, 0, &o);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if (o.idle && o.stopped) continue;
    report_.retried |= engine_bit(e);
    s = stop_ring(e, stop_retry_us, &o);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if (!o.idle) report_.not_idle |= engine_bit(e);
    if (!o.stopped) report_.not_stopped |= engine_bit(e);
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Reset::gdrst(uint32_t bits) {
  report_.gdrst = bits;
  // Step 3: the reset, and once more as a no-op reset that serializes with the first.
  for (uint32_t round = 0; round < 2; ++round) {
    if (!mmio_.write32(reg::kGen6Gdrst, bits)) [[unlikely]] return MemStatus::NoWake;   // (a plain write, not a masked one)
    ++report_.rounds;
    uint32_t last = 0;
    bool reachable = true;
    const bool done = driver::IRegisterSpace::poll(time_, kGdrstTimeoutUs, kPollIntervalUs, [&] {
      if (!mmio_.read32(reg::kGen6Gdrst, &last)) [[unlikely]] {
        reachable = false;
        return true;
      }
      return (last & bits) == 0;
    });
    if (!reachable) [[unlikely]] return MemStatus::NoWake;
    if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (!done) [[unlikely]] return MemStatus::Timeout;
  }
  time_.delay_us(kGdrstSettleUs);
  return MemStatus::Ok;
}

MemStatus IntelGen7Reset::reset_full(uint64_t stop_retry_us) {
  kernel::ScopedMutex lock(mutex_);
  report_ = Gen7ResetReport{};
  const MemStatus s = stop_for_reset(engines_, stop_retry_us);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return gdrst(kGdrstFull);
}

MemStatus IntelGen7Reset::reset_engines(uint32_t engines, uint64_t stop_retry_us) {
  if (engines == 0 || (engines & ~engines_) != 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  report_ = Gen7ResetReport{};
  const MemStatus s = stop_for_reset(engines, stop_retry_us);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t bits = 0;
  for (Engine e : kEngines)
    if ((engines & engine_bit(e)) != 0) bits |= gdrst_bit(e);
  return gdrst(bits);
}

MemStatus IntelGen7Reset::recover_full(IIntelGen7ResetHooks& hooks, const uint32_t (&heads)[kEngineCount]) {
  MemStatus s = hooks.reinit_gt();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (Engine e : kEngines) {
    if ((engines_ & engine_bit(e)) == 0) continue;
    s = hooks.bring_up_engine(e, heads[static_cast<uint32_t>(e)]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  if ((s = hooks.restore_fences()) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = hooks.restore_l3_remap()) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = hooks.restore_interrupts()) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = hooks.power_up()) != MemStatus::Ok) [[unlikely]] return s;
  hooks.force_context_reload();
  return MemStatus::Ok;
}

MemStatus IntelGen7Reset::recover_engines(IIntelGen7ResetHooks& hooks, uint32_t engines, const uint32_t (&heads)[kEngineCount]) {
  if (engines == 0 || (engines & ~engines_) != 0) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = MemStatus::Ok;
  for (Engine e : kEngines) {
    if ((engines & engine_bit(e)) == 0) continue;
    s = hooks.bring_up_engine(e, heads[static_cast<uint32_t>(e)]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  if ((s = hooks.restore_interrupts()) != MemStatus::Ok) [[unlikely]] return s;
  if ((engines & engine_bit(Engine::Render)) != 0) hooks.force_context_reload();
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
