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

#include "Arch/DeviceProtection.hpp"
#include "BootLog.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace arch {

namespace {
using bootlog::Entry;
using bootlog::Level;

// QEMU's "edu" device (docs/specs/edu.rst there): it copies between memory and 4 KiB of its own, at the address it is told.
class EduDevice {
 public:
  explicit EduDevice(const hardware::MmioRegion& registers) : registers_(registers) {}
  static constexpr uint32_t kVendorDevice = 0x11E81234;
  static constexpr uint64_t kRegisterBytes = 1u << 20, kBytes = 256;

  bool read_from(uint64_t address) const { return copy(address, kOwnMemory, kStart); }
  bool write_to(uint64_t address) const { return copy(kOwnMemory, address, kStart | kToMemory); }

 private:
  static constexpr uint64_t kOwnMemory = 0x40000, kStart = 1, kToMemory = 2;
  bool copy(uint64_t from, uint64_t to, uint64_t command) const {
    registers_.write64(0x80, from);
    registers_.write64(0x88, to);
    registers_.write64(0x90, kBytes);
    registers_.write64(0x98, command);
    for (uint32_t i = 0; i < 200; ++i) {                    // (a copy takes 100 ms)
      if (!(registers_.read64(0x98) & kStart)) return true;
      kernel::sleep_ms(10);
    }
    return false;
  }
  hardware::MmioRegion registers_;
};

void fill(ArrayView<uint8_t> bytes, uint8_t seed) {
  for (uint64_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(seed + i);
}
bool holds(ArrayView<const uint8_t> bytes, uint8_t seed) {
  bool same = true;
  for (uint64_t i = 0; i < bytes.size(); ++i) same &= *const_cast<const volatile uint8_t*>(&bytes[i]) == static_cast<uint8_t>(seed + i);   // (a device writes here)
  return same;
}
}  // namespace

// Has a real device ask for memory it may and may not reach. The line in the log names the first thing that went wrong.
void DeviceProtection::check() {
  hardware::PciDeviceInfo device;
  bool found = false;
  for (uint32_t i = 0; !found && pci_.pci_device(i, &device); ++i) found = pci_.read32(device.address, 0) == EduDevice::kVendorDevice;
  if (!found || !protection_.on()) {
    Entry(Level::Info, "IOMMU").text(found ? "check: skipped, no unit runs" : "check: skipped, there is no edu device");
    return;
  }
  hardware::MmioRegion registers;
  if (!mapper_.map_registers(pci_.memory_bar(device.address, 0), EduDevice::kRegisterBytes, &registers)) {
    Entry(Level::Fault, "IOMMU").text("check: the registers of the edu device cannot be reached");
    return;
  }
  pci_.write32(device.address, 0x04, (pci_.read32(device.address, 0x04) & 0xFFFF) | 6);
  const EduDevice edu(registers);
  constexpr uint64_t kPage = 4096, kBytes = EduDevice::kBytes;
  const ArrayView<uint8_t> shared(static_cast<uint8_t*>(allocator_.allocate_dma(kPage, kPage)), kPage);
  const ArrayView<uint8_t> secret(static_cast<uint8_t*>(allocator_.allocate(2 * kPage)), 2 * kPage);   // (has a whole page somewhere)
  if (!shared.data() || !secret.data()) {
    Entry(Level::Fault, "IOMMU").text("check: no memory");
    allocator_.deallocate(shared.data());
    allocator_.deallocate(secret.data());
    return;
  }
  const uint64_t shared_at = reinterpret_cast<uint64_t>(shared.data()), secret_start = reinterpret_cast<uint64_t>(secret.data()), secret_at = (secret_start + kPage - 1) & ~(kPage - 1);
  const ArrayView<uint8_t> source = shared.subview(0, kBytes), target = shared.subview(2048, kBytes), hidden = secret.subview(secret_at - secret_start, kBytes);
  const uint16_t id = static_cast<uint16_t>(device.address.bus << 8 | device.address.device << 3 | device.address.function);
  const auto refused = [&](uint64_t address, bool write) {  // was it, and was it noted?
    hardware::IommuFault fault;
    bool lost = false, seen = false;
    while (protection_.next_fault(&fault, &lost)) seen |= fault.request && fault.pci && fault.requester == id && fault.write == write && (fault.address & ~(kPage - 1)) == address;
    return seen;
  };
  const char* wrong = nullptr;
  const auto expect = [&](bool ok, const char* what) { if (!ok && !wrong) wrong = what; };

  fill(source, 1);
  fill(target, 99);
  fill(hidden, 50);
  expect(edu.read_from(shared_at) && edu.write_to(shared_at + 2048), "the device does not answer");
  expect(holds(target, 1), "the device did not reach its own memory");
  expect(!refused(shared_at, true) && !refused(shared_at, false), "a good request was refused");
  expect(edu.write_to(secret_at) && holds(hidden, 50), "the device wrote to memory that is not its own");
  expect(refused(secret_at, true), "a refused write was not noted");
  (void)edu.read_from(secret_at);
  expect(refused(secret_at, false), "a read of memory that is not the device's was not refused");
  expect(edu.read_from(shared_at), "the device stopped after it was refused");
  hardware::release_device_dma(device.address);
  expect(edu.write_to(secret_at) && holds(hidden, 1), "a device given to the firmware does not reach all memory");
  hardware::claim_device_dma(device.address);
  fill(hidden, 50);
  expect(edu.write_to(secret_at) && holds(hidden, 50) && refused(secret_at, true), "a device taken back still reaches all memory");
  allocator_.deallocate(shared.data());
  allocator_.trim();
  expect(edu.write_to(shared_at) && refused(shared_at, true), "the device still reaches memory that was freed");
  allocator_.deallocate(secret.data());
  expect(!protection_.broken(), "a unit stopped answering");

  if (wrong) Entry(Level::Fault, "IOMMU").text("check failed: ").text(wrong);
  else Entry(Level::Ok, "IOMMU").text("check passed: a device was kept to its own memory, and what it tried was noted");
}

}  // namespace arch
