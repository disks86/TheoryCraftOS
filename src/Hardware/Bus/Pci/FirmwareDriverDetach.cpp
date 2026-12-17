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

#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Firmware.hpp"

namespace hardware {

namespace {
enum class Action { Disconnect, Connect };

bool g_released = false;   // atomic: release_devices_from_firmware() ran

bool moves_data(const PciDeviceInfo& d) {
  constexpr uint8_t kStorage = 0x01, kNetwork = 0x02, kMultimedia = 0x04, kSystemPeripheral = 0x08, kSerialBus = 0x0C, kWireless = 0x0D;
  constexpr uint8_t kSdHost = 0x05, kFireWire = 0x00, kUsb = 0x03;
  return d.class_code == kStorage || d.class_code == kNetwork || d.class_code == kMultimedia || d.class_code == kWireless ||
         (d.class_code == kSystemPeripheral && d.subclass == kSdHost) || (d.class_code == kSerialBus && (d.subclass == kFireWire || d.subclass == kUsb));
}

// Runs `action` on every firmware handle that represents this PCI function.
bool for_each_matching_handle(efi::SystemTable* st, PciAddress address, Action action) {
  efi::BootServices* bs = st ? st->boot_services : nullptr;
  if (!bs) return false;

  efi::Uintn count = 0;
  efi::Handle* handles = nullptr;
  if (bs->locate_handle_buffer(efi::LocateSearchType::ByProtocol, &efi::kPciIoGuid, nullptr,
                               &count, &handles) != efi::kSuccess)
    return true;  // no PCI I/O handles at all: nothing is bound

  bool ok = true;
  for (efi::Uintn i = 0; i < count; ++i) {
    efi::PciIo* io = nullptr;
    if (bs->handle_protocol(handles[i], &efi::kPciIoGuid, reinterpret_cast<void**>(&io)) !=
        efi::kSuccess)
      continue;
    efi::Uintn segment, bus, device, function;
    if (io->get_location(io, &segment, &bus, &device, &function) != efi::kSuccess) continue;
    if (segment != 0 || bus != address.bus || device != address.device || function != address.function)
      continue;
    const efi::Status status =
        action == Action::Disconnect
            // Disconnects every driver (and their child handles) from this controller.
            ? bs->disconnect_controller(handles[i], nullptr, nullptr)
            // Lets the firmware pick drivers again, recursively through child devices.
            : bs->connect_controller(handles[i], nullptr, nullptr, 1);
    if (status != efi::kSuccess) ok = false;
  }
  bs->free_pool(handles);
  return ok;
}
}  // namespace

void release_devices_from_firmware(efi::SystemTable* st, IPciBus& pci) {
  if (__atomic_load_n(&g_released, __ATOMIC_ACQUIRE)) return;
  PciDeviceInfo d;
  for (uint32_t i = 0; pci.pci_device(i, &d); ++i)
    if (moves_data(d)) (void)detach_firmware_drivers(st, d.address);   // (one that stays bound: its own driver here resets the device anyway)
  __atomic_store_n(&g_released, true, __ATOMIC_RELEASE);
}

bool firmware_drives(efi::SystemTable* st, PciAddress address) {
  efi::BootServices* bs = st ? st->boot_services : nullptr;
  if (!bs) return false;
  bool driven = false;
  kernel::firmware([&] {
    efi::Uintn count = 0;
    efi::Handle* handles = nullptr;
    if (bs->locate_handle_buffer(efi::LocateSearchType::ByProtocol, &efi::kPciIoGuid, nullptr, &count, &handles) != efi::kSuccess) return;
    for (efi::Uintn i = 0; i < count && !driven; ++i) {
      efi::PciIo* io = nullptr;
      if (bs->handle_protocol(handles[i], &efi::kPciIoGuid, reinterpret_cast<void**>(&io)) != efi::kSuccess) continue;
      efi::Uintn segment, bus, device, function;
      if (io->get_location(io, &segment, &bus, &device, &function) != efi::kSuccess) continue;
      if (segment != 0 || bus != address.bus || device != address.device || function != address.function) continue;
      efi::OpenProtocolInformationEntry* openers = nullptr;
      efi::Uintn opener_count = 0;
      if (bs->open_protocol_information(handles[i], &efi::kPciIoGuid, &openers, &opener_count) != efi::kSuccess) continue;
      for (efi::Uintn o = 0; o < opener_count; ++o) driven |= (openers[o].attributes & efi::kOpenProtocolByDriver) != 0;
      if (openers) bs->free_pool(openers);
    }
    bs->free_pool(handles);
  });
  return driven;
}

bool detach_firmware_drivers(efi::SystemTable* st, PciAddress address) {
  if (__atomic_load_n(&g_released, __ATOMIC_ACQUIRE)) {
    claim_device_dma(address);
    return true;
  }
  bool ok = false;
  kernel::firmware([&] { ok = for_each_matching_handle(st, address, Action::Disconnect); });
  claim_device_dma(address);   // (after its driver let go: until then its buffers must stay reachable)
  return ok;
}

bool reattach_firmware_drivers(efi::SystemTable* st, PciAddress address) {
  if (__atomic_load_n(&g_released, __ATOMIC_ACQUIRE)) return false;
  bool ok = false;
  release_device_dma(address);
  kernel::firmware([&] { ok = for_each_matching_handle(st, address, Action::Connect); });
  return ok;
}

}  // namespace hardware
