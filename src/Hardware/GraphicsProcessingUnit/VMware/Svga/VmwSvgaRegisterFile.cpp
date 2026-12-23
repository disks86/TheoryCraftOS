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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

bool VmwSvgaRegisterFile::space_fits() const {
  if (personality_ == Personality::Svga2) return space_.length() >= kIrqStatusPort + 4;
  return space_.length() >= uint64_t{reg::kRegTop} * 4;
}

uint32_t VmwSvgaRegisterFile::raw_read(uint32_t index) {
  if (personality_ == Personality::Svga2) {
    space_.write32(kIndexPort, index);
    return space_.read32(kValuePort);
  }
  return space_.read32(uint64_t{index} * 4);
}

void VmwSvgaRegisterFile::raw_write(uint32_t index, uint32_t value) {
  if (personality_ == Personality::Svga2) {
    space_.write32(kIndexPort, index);
    space_.write32(kValuePort, value);
    return;
  }
  space_.write32(uint64_t{index} * 4, value);
}

uint32_t VmwSvgaRegisterFile::read(uint32_t index) {
  if (personality_ == Personality::Svga3) return raw_read(index);   // one access: no pair to protect
  kernel::ScopedMutex guard(mutex_);
  return raw_read(index);
}

void VmwSvgaRegisterFile::write(uint32_t index, uint32_t value) {
  if (personality_ == Personality::Svga3) {
    raw_write(index, value);
    return;
  }
  kernel::ScopedMutex guard(mutex_);
  raw_write(index, value);
}

uint32_t VmwSvgaRegisterFile::read_dev_cap(uint32_t index) {
  Locked locked(*this);
  locked.write(reg::kRegDevCap, index);
  return locked.read(reg::kRegDevCap);
}

uint32_t VmwSvgaRegisterFile::irq_status() {
  if (personality_ == Personality::Svga2) return space_.read32(kIrqStatusPort);
  return space_.read32(uint64_t{reg::kRegIrqStatus} * 4);
}

void VmwSvgaRegisterFile::acknowledge_irq(uint32_t flags) {
  if (personality_ == Personality::Svga2) {
    space_.write32(kIrqStatusPort, flags);
    return;
  }
  space_.write32(uint64_t{reg::kRegIrqStatus} * 4, flags);
}

}  // namespace hardware::vmw_svga
