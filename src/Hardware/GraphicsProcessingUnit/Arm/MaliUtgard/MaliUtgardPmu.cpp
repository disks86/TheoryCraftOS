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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPmu.hpp"

namespace hardware::mali_utgard {

uint32_t MaliUtgardPmu::model_domains(Model model) {
  switch (model) {
    case Model::Mali400: return 0x3Fu;
    case Model::Mali450: return 0x0Fu;
    case Model::Mali470: return 0x03u;
  }
  return 0;
}

MaliUtgardPmu::Status MaliUtgardPmu::wait_command() {
  if (!pmu_.poll32(reg::kPmuIntRawstat, reg::kPmuIntCmdMask, reg::kPmuIntCmdMask, time_, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] return Status::Timeout;
  pmu_.write32(reg::kPmuIntClear, reg::kPmuIntCmdMask);
  return Status::Ok;
}

MaliUtgardPmu::Status MaliUtgardPmu::initialize() {
  pmu_.write32(reg::kPmuIntMask, 0);
  pmu_.write32(reg::kPmuSwDelay, kSwitchDelay);
  const uint32_t off = pmu_.read32(reg::kPmuStatus);
  if (off == 0) return Status::Ok;
  pmu_.write32(reg::kPmuPowerUp, off);
  return wait_command();
}

MaliUtgardPmu::Status MaliUtgardPmu::power_up(uint32_t mask) {
  const uint32_t off = pmu_.read32(reg::kPmuStatus) & mask;
  if (off == 0) return Status::Ok;
  pmu_.write32(reg::kPmuPowerUp, off);
  return wait_command();
}

MaliUtgardPmu::Status MaliUtgardPmu::power_down(uint32_t mask) {
  const uint32_t status = pmu_.read32(reg::kPmuStatus);
  const uint32_t on = ~status & mask;
  if (on == 0) return Status::Ok;
  pmu_.write32(reg::kPmuPowerDown, on);
  const uint32_t all = model_domains(model_);
  const bool all_off_after = ((status | on) & all) == all;
  if (model_ == Model::Mali400 && all_off_after) {
    // No completion comes when every domain is off (7.3): only the clear.
    pmu_.write32(reg::kPmuIntClear, reg::kPmuIntCmdMask);
    return Status::Ok;
  }
  return wait_command();
}

}  // namespace hardware::mali_utgard
