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

// The MSI-X table of a virtio-gpu PCI function (docs/Hardware/Virtual/VirtioGpu.md sections 4 "Interrupts" and 14): one vector for
// configuration changes and one per queue is the normal arrangement; the vector numbers the device uses are the table entries the driver
// writes into config_msix_vector and queue_msix_vector.
//
// IVgpuMessageTarget is what VgpuDevice programs: entry i of the table delivers interrupt vector vectors[i]. VgpuPciMessages is the kernel's
// target, over hardware::PciMsix (the PCI function's capability 0x11, its table reached through the register mapper). Message interrupts
// exist only in the x86-64 image (DriverArchitecture.md 3.11: the AArch64 kernel has no ITS driver, RISC-V and LoongArch no interrupt
// controller); elsewhere the target has no entries and the device polls.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ArrayView.hpp"
#if defined(__x86_64__)
#include "Hardware/Bus/Pci/PciMsix.hpp"
#endif

namespace hardware::virtio_gpu {

class IVgpuMessageTarget {
 public:
  // Entries of the function's MSI-X table (0: no MSI-X capability).
  virtual uint32_t message_slots() = 0;
  // Switches MSI-X on with entry i delivering vectors[i]; the other entries stay masked. False, with MSI-X left off, when that cannot be done.
  [[nodiscard]] virtual bool program_messages(ArrayView<const uint32_t> vectors) = 0;
  // MSI-X off (every entry masked first). Safe when not on.
  virtual void clear_messages() = 0;

 protected:
  constexpr IVgpuMessageTarget() = default;
  ~IVgpuMessageTarget() = default;
};

class VgpuPciMessages final : public IVgpuMessageTarget {
 public:
  // `destination`: what addresses the core that takes the messages (kernel::core_hardware_id: the local APIC id on x86).
  VgpuPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination);
  ~VgpuPciMessages() { clear_messages(); }
  VgpuPciMessages(const VgpuPciMessages&) = delete;
  VgpuPciMessages& operator=(const VgpuPciMessages&) = delete;

  uint32_t message_slots() override;
  [[nodiscard]] bool program_messages(ArrayView<const uint32_t> vectors) override;
  void clear_messages() override;
  bool enabled() const;

  // The largest number of entries the unit programs (configuration and two queues).
  static constexpr uint32_t kMaxMessages = 3;

 private:
  PciAddress function_;
  uint64_t destination_;
#if defined(__x86_64__)
  PciMsix msix_;
#endif
};

}  // namespace hardware::virtio_gpu
