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

#pragma once
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace hardware {

// Who runs a PCI function. The kernel keeps the firmware's boot services, so a device that no driver of ours took may still be driven by the firmware,
// whose buffers lie anywhere: it reaches all of memory. A device that a driver of ours runs reaches only memory meant for devices.
class IDmaOwnership {
 public:
  virtual void claim(PciAddress function) = 0;     // a driver of ours has it
  virtual void release(PciAddress function) = 0;   // the firmware gets it back

 protected:
  constexpr IDmaOwnership() = default;
  ~IDmaOwnership() = default;
};

// The machine's (DmaProtection sets it), or nullptr without an IOMMU in use. Atomic: drivers start on several threads.
inline IDmaOwnership* g_dma_ownership = nullptr;

// A driver calls this before it gives the function its first address. detach_firmware_drivers() does it, and reattach_firmware_drivers() the opposite, so
// only a driver that does not use those calls it itself.
inline void claim_device_dma(PciAddress function) {
  if (IDmaOwnership* ownership = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE)) ownership->claim(function);
}
inline void release_device_dma(PciAddress function) {
  if (IDmaOwnership* ownership = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE)) ownership->release(function);
}

}  // namespace hardware
