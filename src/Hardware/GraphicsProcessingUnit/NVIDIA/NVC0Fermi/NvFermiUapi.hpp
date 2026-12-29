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

// The kernel-to-user facts of docs/Hardware/Nvidia/NVC0Fermi.md section 17, served through the MemoryAndFifo unit's uAPI
// (nvmf_uapi_getparam):
//  - GETPARAM: PCI vendor 0x10de and the device ID, bus type PCIe (Fermi is PCIe only, 4.2), FB_SIZE = the VRAM size, AGP_SIZE = 0 (no
//    AGP aperture on a PCIe board, no GART pool on this device), CHIPSET_ID from BOOT0, VM_VRAM_BASE 0, GRAPH_UNITS =
//    gpc_nr | tpc_total << 8 | rop_nr << 32 from the PGRAPH topology (7.6), PTIMER_TIME, VRAM_BAR_SIZE = the BAR1 size, VRAM_USED,
//    and the generic answers (HAS_BO_USAGE, HAS_PAGEFLIP, EXEC_PUSH_MAX = 510, HAS_VMA_TILEMODE);
//  - the classes of 1.4 per chip, narrowed to the engines that can take work now (nvf_channel_classes);
//  - ZBC table management (FERMI_A ZBC_COLOR / ZBC_DEPTH, 11.8) with nouveau's errors.
//
// Not synchronized beyond NvFermiDevice's own lock: one DRM file's lock serializes a NvFermiUapiDevice.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"

namespace hardware::nv_fermi {

// At most: the channel, 2D, M2MF, three 3D, two compute, two copy and three video classes.
inline constexpr uint32_t kNvfMaxClasses = 13;

struct NvFermiClassList {
  uint16_t classes[kNvfMaxClasses] = {};
  uint8_t count = 0;
  bool contains(uint16_t cls) const {
    for (uint8_t i = 0; i < count && i < kNvfMaxClasses; ++i) {
      if (classes[i] == cls) return true;
    }
    return false;
  }
};

// The classes of table 1.4 for `chip` that `up` allows, in the order: channel 0x906f (always), then with GR the 2D, M2MF, 3D and
// compute classes of the chip's GR implementation, the copy classes of the copy engines in `up.copy` that the chip has (CE0 0x90b5, CE1
// 0x90b8), and the video classes of `up.video` (MSVLD 0x90b1, MSPDEC 0x90b2, MSPPP 0x90b3).
NvFermiClassList nvf_channel_classes(const NvFermiChip& chip, const NvFermiEnginesUp& up);

class NvFermiUapiDevice final : public nv_memfifo::INvMemFifoUapiDevice {
 public:
  explicit NvFermiUapiDevice(NvFermiDevice& device) : device_(device) {}

  // GETPARAM (ioctl 0x00). Enodev while the device is not running or when the GPU fell off the bus during PTIMER_TIME or GRAPH_UNITS;
  // Einval for an unknown parameter and for GRAPH_UNITS when the topology does not make sense (DeviceError from 7.6).
  [[nodiscard]] nv_memfifo::NvMemFifoErrno getparam(uint64_t param, uint64_t* value);
  // FERMI_A ZBC_COLOR / ZBC_DEPTH (11.8): the entry's index in `index`. Enodev without PGRAPH (not running, firmware missing, PGRAPH
  // lost), Einval for a format outside 11.8 or a value that disagrees with an entry, Enospc when the 15 entries are used.
  [[nodiscard]] nv_memfifo::NvMemFifoErrno zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index);
  [[nodiscard]] nv_memfifo::NvMemFifoErrno zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index);
  // The classes CHANNEL_ALLOC may bind now.
  NvFermiClassList classes() { return nvf_channel_classes(device_.chip(), device_.engines_up()); }

  uint16_t pci_vendor() const override { return kNvfPciVendor; }
  uint16_t pci_device() const override { return device_.pci_device(); }
  nv_memfifo::NvMemFifoBusType bus_type() const override { return nv_memfifo::NvMemFifoBusType::Pcie; }
  uint64_t vram_for_buffers() const override { return device_.vram_bytes(); }
  uint64_t gart_for_buffers() const override { return 0; }
  uint64_t bar1_bytes() const override { return device_.bar1_bytes(); }
  uint64_t vram_in_use() const override { return device_.vram_in_use(); }
  uint64_t gpu_time_ns() override;
  Optional<uint64_t> graph_units() override;

 private:
  NvFermiDevice& device_;
  bool lost_ = false;   // a read in this call found the GPU gone
};

}  // namespace hardware::nv_fermi
