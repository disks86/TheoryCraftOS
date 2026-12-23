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

// The profiling registers of a Vivante GC core (GCSeries.md section 5 MC_PROFILE_*, section 15 "Performance counters") on a RegisterModel:
// each MC_PROFILE_*_READ register shows the counter its domain's field of MC_PROFILE_CONFIGn selects, for the pixel pipe selected in
// HI_CLOCK_CONTROL.DEBUG_PIXEL_PIPE; the direct counters (HI_PROFILE_READ/WRITE_BYTES8, the cycle counters) show the selected pipe too.
//
// Assumptions of this model: a counter's value is made up so that a test can tell which register, selector and pipe were read:
// value(register, selector, pipe) = (register & 0xFFF) << 16 | pipe << 8 | selector (selector 0 for direct registers). Each read also
// records the clock-gating state (PM_POWER_CONTROLS.ENABLE_MODULE_CLOCK_GATING) at that moment, so a test can check that sampling ran with
// gating off.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeVivGcProfile {
 public:
  struct Read {
    uint32_t reg, selector, pipe;
    bool gating;
  };

  static uint32_t value(uint32_t reg, uint32_t selector, uint32_t pipe) { return (reg & 0xFFF) << 16 | pipe << 8 | selector; }

  explicit FakeVivGcProfile(RegisterModel& model, uint32_t pm_offset = 0) : model_(model), pm_offset_(pm_offset) {
    using namespace hardware::viv_gc::reg;
    struct Source {
      uint32_t read, config;
      hardware::driver::RegisterField field;
    };
    const Source sources[] = {
        {kMcProfileFeRead, kMcProfileConfig0, kMcProfileConfig0_Fe}, {kMcProfileDeRead, kMcProfileConfig0, kMcProfileConfig0_De},
        {kMcProfilePeRead, kMcProfileConfig0, kMcProfileConfig0_Pe}, {kMcProfileShRead, kMcProfileConfig0, kMcProfileConfig0_Sh},
        {kMcProfilePaRead, kMcProfileConfig1, kMcProfileConfig1_Pa}, {kMcProfileSeRead, kMcProfileConfig1, kMcProfileConfig1_Se},
        {kMcProfileRaRead, kMcProfileConfig1, kMcProfileConfig1_Ra}, {kMcProfileTxRead, kMcProfileConfig1, kMcProfileConfig1_Tx},
        {kMcProfileMcRead, kMcProfileConfig2, kMcProfileConfig2_Mc}, {kMcProfileHiRead, kMcProfileConfig2, kMcProfileConfig2_Hi},
    };
    for (const Source& source : sources) {
      model_.define(source.read).read_only().on_read([this, source](uint64_t) -> uint64_t {
        return note(source.read, source.field.take(static_cast<uint32_t>(model_.peek(source.config))));
      });
    }
    for (uint32_t reg : {kHiProfileReadBytes8, kHiProfileWriteBytes8, kHiProfileTotalCycles, kHiProfileIdleCycles, kMcProfileCycleCounter}) {
      model_.define(reg).read_only().on_read([this, reg](uint64_t) -> uint64_t { return note(reg, 0); });
    }
  }

  std::vector<Read> reads() {
    std::lock_guard<std::mutex> guard(mutex_);
    return reads_;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    reads_.clear();
  }

 private:
  uint32_t note(uint32_t reg, uint32_t selector) {
    using namespace hardware::viv_gc::reg;
    const uint32_t pipe = kHiClockControl_DebugPixelPipe.take(static_cast<uint32_t>(model_.peek(kHiClockControl)));
    const bool gating = (model_.peek(kPmPowerControls + pm_offset_) & kPmPowerControls_EnableModuleClockGating.mask()) != 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      reads_.push_back({reg, selector, pipe, gating});
    }
    return value(reg, selector, pipe);
  }

  RegisterModel& model_;
  uint32_t pm_offset_;
  std::mutex mutex_;
  std::vector<Read> reads_;
};

}  // namespace drivertest
