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

// The Mali Utgard power management unit (docs/Hardware/Arm/MaliUtgard.md 5.5 and 7.3): one bit per power domain, commands POWER_UP / POWER_DOWN with a
// mask, completion seen in INT_RAWSTAT bit 0 (the PMU line is not used: the driver polls, 100 us steps, 100 ms at most).
//
// Not synchronized: the owner (the device's power path) serializes. Every wait goes through the ITimeSource and may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

class MaliUtgardPmu {
 public:
  static constexpr uint32_t kSwitchDelay = 0xFFFF;          // SW_DELAY (7.3): smaller values make the GPU unstable at high clocks
  static constexpr uint64_t kPollIntervalUs = 100, kPollTimeoutUs = 100'000;

  enum class Status : uint8_t { Ok, Timeout };

  MaliUtgardPmu(driver::IRegisterSpace& pmu, driver::ITimeSource& time, Model model) : pmu_(pmu), time_(time), model_(model) {}

  // Every domain the model has (5.5): Mali-400 bits 0-5, Mali-450 bits 0-3, Mali-470 bits 0-1.
  static uint32_t model_domains(Model model);

  // 7.3: INT_MASK = 0, SW_DELAY = 0xFFFF, then the domains STATUS shows off are powered up with one command (the value read is written to POWER_UP).
  [[nodiscard]] Status initialize();
  // Powers up the domains of `mask` that are off, all at once, and waits for the command. Nothing is written when they are all on.
  [[nodiscard]] Status power_up(uint32_t mask);
  // Powers down the domains of `mask` that are on. Mali-450 and Mali-470 wait for completion; Mali-300/400 raise no completion when every domain of the
  // GPU goes off, so the wait is skipped in exactly that case (the vendor driver's rule, 7.3) and INT_CLEAR is written either way.
  [[nodiscard]] Status power_down(uint32_t mask);
  // The domains that are off (STATUS: 1 = off).
  uint32_t off_domains() { return pmu_.read32(reg::kPmuStatus); }

 private:
  [[nodiscard]] Status wait_command();
  driver::IRegisterSpace& pmu_;
  driver::ITimeSource& time_;
  Model model_;
};

}  // namespace hardware::mali_utgard
