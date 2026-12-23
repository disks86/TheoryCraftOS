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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPowerOps.hpp"

namespace hardware::mali_csf {

Status MaliCsfPowerOps::soft_reset() {
  if (family_ == PowerFamily::GpuControl) return control_.soft_reset();
  if (!pwr_ready()) [[unlikely]] return Status::Unsupported;
  return pwr_->soft_reset();
}

Status MaliCsfPowerOps::l2_power_on() {
  if (family_ == PowerFamily::GpuControl) return control_.l2_power_on(l2_);
  if (!pwr_ready()) [[unlikely]] return Status::Unsupported;
  return pwr_->l2_power_on();
}

Status MaliCsfPowerOps::l2_power_off() {
  if (family_ == PowerFamily::GpuControl) return control_.l2_power_off();
  if (!pwr_ready()) [[unlikely]] return Status::Unsupported;
  return pwr_->power_off();
}

void MaliCsfPowerOps::enable_interrupts() {
  if (pwr_ready()) pwr_->enable_interrupts();
  control_.enable_interrupts();
}

void MaliCsfPowerOps::mask_interrupts() {
  control_.mask_interrupts();
  if (pwr_ready()) pwr_->mask_interrupts();
}

}  // namespace hardware::mali_csf
