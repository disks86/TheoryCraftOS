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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7S0ix.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}  // namespace

IntelGen7S0ix::IntelGen7S0ix(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant)
    : mmio_(mmio), time_(time), variant_(variant) {}

MemStatus IntelGen7S0ix::read(uint32_t offset, uint32_t* value) {
  if (!mmio_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen7S0ix::write(uint32_t offset, uint32_t value) {
  if (!mmio_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen7S0ix::update(uint32_t offset, uint32_t set, uint32_t clear) {
  uint32_t value = 0;
  const MemStatus s = read(offset, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return write(offset, (value & ~clear) | set);
}

MemStatus IntelGen7S0ix::wait(uint32_t offset, uint32_t mask, uint32_t want, uint64_t timeout_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    uint32_t value = 0;
    const MemStatus s = read(offset, &value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((value & mask) == want) return MemStatus::Ok;
    if (time_.now_us() - start >= timeout_us) return MemStatus::Timeout;
    time_.delay_us(kPollUs);
  }
}

MemStatus IntelGen7S0ix::force_clock(bool on) {
  MemStatus s = update(kSurvivability, on ? kForceGfxClock : 0u, on ? 0u : kForceGfxClock);
  if (s != MemStatus::Ok || !on) return s;
  s = wait(kSurvivability, kGfxClockRunning, kGfxClockRunning, kClockTimeoutUs);
  if (s != MemStatus::Ok) [[unlikely]] (void)update(kSurvivability, 0, kForceGfxClock);   // release the force we set
  return s;
}

MemStatus IntelGen7S0ix::allow_wake(bool allow) {
  MemStatus s = update(kWakeCtrl, allow ? kAllowWake : 0u, allow ? 0u : kAllowWake);
  uint32_t back = 0;
  if (s == MemStatus::Ok) s = read(kWakeCtrl, &back);   // posts the write before the acknowledge is polled
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return wait(kPwStatus, kAllowWakeAck, allow ? kAllowWakeAck : 0u, kWakeAckTimeoutUs);
}

MemStatus IntelGen7S0ix::clear_forbidden_access() {
  uint32_t status = 0;
  const MemStatus s = read(kPwStatus, &status);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (status == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((status & kAccessWhileForbidden) == 0) return MemStatus::Ok;
  notes_.access_while_forbidden = true;
  return write(kPwStatus, kAccessWhileForbidden);   // write 1 to clear
}

MemStatus IntelGen7S0ix::suspend() {
  if (!variant_.byt()) [[unlikely]] return MemStatus::Unsupported;
  notes_ = {};
  saved_valid_ = false;
  // Step 1: the GT wells down (only noted when they are not).
  MemStatus s = wait(kPwStatus, kMediaWellUp | kRenderWellUp, 0, kWellsTimeoutUs);
  if (s == MemStatus::Timeout) {
    notes_.wells_still_up = true;
  } else if (s != MemStatus::Ok) [[unlikely]] {
    return s;
  }
  uint32_t wake = 0;
  s = read(kWakeCtrl, &wake);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t contexts = kMediaContextExists | kRenderContextExists;
  notes_.contexts_missing = (wake & contexts) != contexts;
  s = clear_forbidden_access();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 2.
  s = force_clock(true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 3.
  s = allow_wake(false);
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)update(kWakeCtrl, kAllowWake, 0);
    (void)force_clock(false);
    return s;
  }
  // Step 4.
  for (uint32_t n = 0; n < doc::kS0ixRegisterCount; ++n) {
    s = read(doc::kS0ixRegisters[n].offset, &saved_[n]);
    if (s != MemStatus::Ok) [[unlikely]] {
      (void)allow_wake(true);
      (void)force_clock(false);
      return s;
    }
  }
  // Step 5.
  s = force_clock(false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  saved_valid_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7S0ix::resume(bool runtime) {
  if (!variant_.byt()) [[unlikely]] return MemStatus::Unsupported;
  if (!saved_valid_) [[unlikely]] return MemStatus::NotReady;
  notes_ = {};
  MemStatus s = force_clock(true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t n = 0; n < doc::kS0ixRegisterCount; ++n) {
    const doc::S0ixRegister& r = doc::kS0ixRegisters[n];
    uint32_t value = saved_[n];
    if (r.restore == doc::S0ixRestore::Masked) {
      value |= 0xFFFF0000u;
    } else if (r.restore != doc::S0ixRestore::Plain) {
      const uint32_t keep = r.restore == doc::S0ixRestore::KeepBit0 ? kAllowWake : kForceGfxClock;
      uint32_t live = 0;
      s = read(r.offset, &live);
      if (s != MemStatus::Ok) [[unlikely]] break;
      value = (value & ~keep) | (live & keep);
    }
    if ((s = write(r.offset, value)) != MemStatus::Ok) [[unlikely]] break;
  }
  if (s == MemStatus::Ok) s = allow_wake(true);
  const MemStatus released = force_clock(false);
  if (s == MemStatus::Ok) s = released;
  if (s == MemStatus::Ok) s = clear_forbidden_access();
  if (s == MemStatus::Ok && runtime) s = apply(mmio_, clock_gating_ops(variant_));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  saved_valid_ = false;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
