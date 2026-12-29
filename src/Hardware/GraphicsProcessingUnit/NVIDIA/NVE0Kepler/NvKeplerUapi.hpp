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

// The nouveau GETPARAM values of a Kepler device (docs/Hardware/Nvidia/NVE0Kepler.md 17), served through the MemoryAndFifo unit's uAPI
// (nvmf_uapi_getparam): PCI vendor 0x10de and the device ID, bus type 2 (PCIe), FB_SIZE = the VRAM size, AGP_SIZE = 0 (no AGP aperture
// and no GART buffer pool on this device), CHIPSET_ID from PMC_BOOT_0, GRAPH_UNITS = GPCs | total TPCs << 8 | ROPs << 32, PTIMER_TIME,
// VRAM_BAR_SIZE = the BAR1 size, VRAM_USED = the VRAM the device holds (the instance heap with the BAR page tables and every object in
// it, and the compression tag RAM), and the generic answers (HAS_BO_USAGE, HAS_PAGEFLIP, EXEC_PUSH_MAX, HAS_VMA_TILEMODE).
//
// Not synchronized: the owner of the device serializes it with start, stop and poll.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"

namespace hardware::nv_kepler {

class NvKeplerUapiDevice final : public nv_memfifo::INvMemFifoUapiDevice {
 public:
  explicit NvKeplerUapiDevice(NvKeplerDevice& device) : device_(device) {}

  // GETPARAM (ioctl 0x00). Enodev while the device is not running; Einval for an unknown parameter; DeviceLost turns PTIMER_TIME into
  // Enodev as well.
  [[nodiscard]] nv_memfifo::NvMemFifoErrno getparam(uint64_t param, uint64_t* value);

  uint16_t pci_vendor() const override { return 0x10de; }
  uint16_t pci_device() const override { return device_.pci_device(); }
  nv_memfifo::NvMemFifoBusType bus_type() const override { return nv_memfifo::NvMemFifoBusType::Pcie; }
  uint64_t vram_for_buffers() const override { return device_.vram_bytes(); }
  uint64_t gart_for_buffers() const override { return 0; }
  uint64_t bar1_bytes() const override { return device_.bar1_bytes(); }
  uint64_t vram_in_use() const override { return device_.vram_in_use(); }
  uint64_t gpu_time_ns() override;
  Optional<uint64_t> graph_units() override;

 private:
  NvKeplerDevice& device_;
  bool time_lost_ = false;
};

}  // namespace hardware::nv_kepler
