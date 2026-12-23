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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuMessages.hpp"

namespace hardware::virtio_gpu {

#if defined(__x86_64__)

VgpuPciMessages::VgpuPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination)
    : function_(function), destination_(destination), msix_(bus, mapper) {}

uint32_t VgpuPciMessages::message_slots() { return msix_.table_size(function_); }

bool VgpuPciMessages::program_messages(ArrayView<const uint32_t> vectors) {
  if (vectors.size() == 0 || vectors.size() > kMaxMessages || msix_.enabled()) [[unlikely]] return false;
  if (destination_ > 0xFF) [[unlikely]] return false;   // physical destination mode carries an 8-bit APIC id
  uint8_t numbers[kMaxMessages] = {};
  uint32_t count = 0;
  for (const uint32_t vector : vectors) {
    if (vector > 0xFF) [[unlikely]] return false;
    numbers[count++] = static_cast<uint8_t>(vector);
  }
  return msix_.enable(function_, numbers, count, static_cast<uint32_t>(destination_));
}

void VgpuPciMessages::clear_messages() { msix_.disable(); }

bool VgpuPciMessages::enabled() const { return msix_.enabled(); }

#else

// Message-signalled interrupts are delivered only by the x86-64 kernel (DriverArchitecture.md 3.11); here the function has no usable table.
VgpuPciMessages::VgpuPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination)
    : function_(function), destination_(destination) {
  (void)bus;
  (void)mapper;
  (void)function_;
  (void)destination_;
}

uint32_t VgpuPciMessages::message_slots() { return 0; }

bool VgpuPciMessages::program_messages(ArrayView<const uint32_t>) { return false; }

void VgpuPciMessages::clear_messages() {}

bool VgpuPciMessages::enabled() const { return false; }

#endif

}  // namespace hardware::virtio_gpu
