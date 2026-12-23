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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {
// Slots in i915 class order: render, copy, video, video enhance.
constexpr uint32_t kSlotBase[IntelGen7Pmu::kEngines] = {kRenderBase, kBlitterBase, kVideoBase, kVideoEnhanceBase};
static_assert(intel_mem::uapi_i915::kI915EngineClassRender == 0 && intel_mem::uapi_i915::kI915EngineClassCopy == 1 &&
              intel_mem::uapi_i915::kI915EngineClassVideo == 2 && intel_mem::uapi_i915::kI915EngineClassVideoEnhance == 3);
constexpr uint64_t kNsPerSecond = 1'000'000'000;
}  // namespace

IntelGen7Pmu::IntelGen7Pmu(IIntelGen7Mmio& mmio, const Gen7Variant& variant, IntelGen7Rps* rps, IntelGen7Rc6* rc6)
    : mmio_(mmio), variant_(variant), rps_(rps), rc6_(rc6) {}

int32_t IntelGen7Pmu::slot_of_class(uint32_t engine_class) { return engine_class < kEngines ? static_cast<int32_t>(engine_class) : -1; }

bool IntelGen7Pmu::has_engine(uint32_t engine_class, uint32_t instance) const {
  if (instance != 0 || engine_class >= kEngines) return false;
  return engine_class != intel_mem::uapi_i915::kI915EngineClassVideoEnhance || variant_.hsw();
}

MemStatus IntelGen7Pmu::sample(uint64_t period_ns, bool awake) {
  // Read everything first, so that a failed read adds nothing at all.
  bool busy[kEngines] = {}, wait[kEngines] = {}, sema[kEngines] = {};
  if (awake) {
    for (uint32_t slot = 0; slot < kEngines; ++slot) {
      if (!has_engine(slot, 0)) continue;
      const uint32_t base = kSlotBase[slot];
      uint32_t ctl = 0;
      if (!mmio_.read32(base + reg::kRingCtl, &ctl)) [[unlikely]] return MemStatus::NoWake;
      if (ctl == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
      if (ctl == 0) continue;   // no ring: idle
      wait[slot] = (ctl & kRingWait) != 0;
      sema[slot] = (ctl & kRingWaitSemaphore) != 0;
      busy[slot] = wait[slot] || sema[slot];
      if (!busy[slot]) {
        uint32_t mode = 0;
        if (!mmio_.read32(base + reg::kRingMiMode, &mode)) [[unlikely]] return MemStatus::NoWake;
        if (mode == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
        busy[slot] = (mode & kModeIdle) == 0;
      }
    }
  }
  uint32_t actual_mhz = 0, requested_mhz = 0;
  if (rps_ != nullptr) {
    requested_mhz = rps_->to_mhz(rps_->current());
    actual_mhz = requested_mhz;
    if (awake) {
      uint32_t f = 0;
      const MemStatus s = rps_->actual(&f);
      if (s != MemStatus::Ok) [[unlikely]] return s;
      actual_mhz = rps_->to_mhz(f);
    }
  }
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t slot = 0; slot < kEngines; ++slot) {
    // Branch-free accumulation: each flag adds the period or nothing.
    engines_[slot].busy_ns += period_ns & (0 - uint64_t{busy[slot]});
    engines_[slot].wait_ns += period_ns & (0 - uint64_t{wait[slot]});
    engines_[slot].sema_ns += period_ns & (0 - uint64_t{sema[slot]});
  }
  actual_mhz_ns_ += static_cast<unsigned __int128>(actual_mhz) * period_ns;
  requested_mhz_ns_ += static_cast<unsigned __int128>(requested_mhz) * period_ns;
  awake_ns_ += period_ns & (0 - uint64_t{awake});
  return MemStatus::Ok;
}

MemStatus IntelGen7Pmu::read(uint64_t config, uint64_t* value) {
  if ((config >> kPmuGtShift) != 0) [[unlikely]] return MemStatus::BadArgument;   // one GT on these chips
  if (config < kPmuOtherBase) {
    const uint32_t engine_class = static_cast<uint32_t>((config >> kPmuEngineClassShift) & 0xffu);
    const uint32_t instance = static_cast<uint32_t>((config >> kPmuEngineInstanceShift) & 0xffu);
    const uint32_t sample = static_cast<uint32_t>(config & 0xfu);
    if (!has_engine(engine_class, instance) || sample > static_cast<uint32_t>(Gen7PmuSample::Sema)) [[unlikely]] {
      return MemStatus::BadArgument;
    }
    kernel::ScopedMutex lock(mutex_);
    const EngineCounters& e = engines_[slot_of_class(engine_class)];
    *value = sample == 0 ? e.busy_ns : (sample == 1 ? e.wait_ns : e.sema_ns);
    return MemStatus::Ok;
  }
  const uint64_t other = config - kPmuOtherBase;
  switch (other) {
    case static_cast<uint64_t>(Gen7PmuOther::ActualFrequency):
    case static_cast<uint64_t>(Gen7PmuOther::RequestedFrequency): {
      if (rps_ == nullptr) [[unlikely]] return MemStatus::Unsupported;
      kernel::ScopedMutex lock(mutex_);
      const unsigned __int128 sum = other == 0 ? actual_mhz_ns_ : requested_mhz_ns_;
      const unsigned __int128 mhz_s = sum / kNsPerSecond;
      *value = mhz_s > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(mhz_s);
      return MemStatus::Ok;
    }
    case static_cast<uint64_t>(Gen7PmuOther::Interrupts):
      *value = __atomic_load_n(&interrupts_, __ATOMIC_RELAXED);
      return MemStatus::Ok;
    case static_cast<uint64_t>(Gen7PmuOther::Rc6Residency):
      if (rc6_ == nullptr) [[unlikely]] return MemStatus::Unsupported;
      return rc6_->residency_ns(value);
    case static_cast<uint64_t>(Gen7PmuOther::Awake): {
      kernel::ScopedMutex lock(mutex_);
      *value = awake_ns_;
      return MemStatus::Ok;
    }
    default: [[unlikely]] return MemStatus::BadArgument;
  }
}

}  // namespace hardware::intel_gen7
