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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaPortSpace.hpp"
#include "Utility/Bounds.hpp"
#if defined(__x86_64__)
#include "Hardware/IoPort.hpp"
#endif

namespace hardware::vmw_svga {

bool VmwSvgaPortSpace::open(uint32_t base, uint32_t ports) {
#if defined(__x86_64__)
  if (ports == 0 || base > 0xFFFFu || ports > 0x10000u - base) [[unlikely]] return false;
  base_ = static_cast<uint16_t>(base);
  ports_ = ports;
  return true;
#else
  (void)base;
  (void)ports;
  return false;   // no I/O ports on this architecture
#endif
}

uint64_t VmwSvgaPortSpace::read(uint64_t offset, uint8_t bytes) {
  if (offset > ports_ || bytes > ports_ - offset) [[unlikely]] bounds_violation("VmwSvgaPortSpace::read", offset, ports_);
#if defined(__x86_64__)
  const IoPort port(static_cast<uint16_t>(base_ + offset));
  switch (bytes) {
    case 1: return port.read8();
    case 2: return port.read16();
    case 4: return port.read32();
    default: return ~uint64_t{0};   // (no 64-bit port access)
  }
#else
  (void)base_;   // (no ports here: every read answers all-ones)
  return ~uint64_t{0};
#endif
}

void VmwSvgaPortSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (offset > ports_ || bytes > ports_ - offset) [[unlikely]] bounds_violation("VmwSvgaPortSpace::write", offset, ports_);
#if defined(__x86_64__)
  const IoPort port(static_cast<uint16_t>(base_ + offset));
  switch (bytes) {
    case 1: port.write8(static_cast<uint8_t>(value)); return;
    case 2: port.write16(static_cast<uint16_t>(value)); return;
    case 4: port.write32(static_cast<uint32_t>(value)); return;
    default: return;   // (no 64-bit port access: dropped, as the interface says)
  }
#else
  (void)value;
#endif
}

}  // namespace hardware::vmw_svga
