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

// The platform bus of a machine described by ACPI: one PlatformDevice for every Device object of the namespace that has a _HID, in namespace order.
//
//   name              the object's path, "\_SB.PCI0.NPU0" (trailing underscores of a segment left out)
//   hid               _HID as text (an EISA ID integer is decoded, 0x0A0CD041 -> "PNP0C0A")
//   compatible[]      _HID, then every _CID, so find_compatible("PNP0C50") finds a device by either
//   uid               _UID (an integer, or a string of decimal digits; any other string leaves 0)
//   enabled           _STA says present and functioning (no _STA: enabled)
//   ranges[]          the memory descriptors of _CRS (Memory24, Memory32, Memory32Fixed, Word/DWord/QWord/Extended address space of the memory
//                     type), base with the translation offset added; no names
//   interrupts[]      the IRQ and Extended Interrupt descriptors of _CRS: the global system interrupt, trigger and polarity; no names
//
// A device that is not present is listed without ranges and interrupts (its _CRS must not be evaluated), and the devices below one that is neither
// present nor functioning are not listed (ACPI 6.4, section 6.3.7). There are no references on ACPI (clocks, resets and power are the firmware's
// business: _PS0/_PS3, power resources), phandle is 0 and by_phandle() finds nothing. property() finds nothing either: _DSD device properties are
// not read.
//
// build() evaluates _STA, _HID, _CID, _UID and _CRS, which runs firmware code: call it from a thread, after the interpreter's tables are loaded and
// its host can serve operation regions. The built bus is read-only and may be read from any number of threads.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "ObjectContainer/List.hpp"

namespace acpi {
class AmlInterpreter;
struct Node;
}  // namespace acpi

namespace hardware::driver {

// Adds the memory ranges and interrupts of a resource template (the buffer _CRS returns; ACPI 6.4, section 6.4) to `device`. Descriptors of other kinds
// are skipped by their length; ones that do not fit the record are counted in `*dropped`. False if a descriptor runs past the end of the buffer (what
// was read before it stays). A template without an end tag is accepted: some firmware leaves it out.
[[nodiscard]] bool acpi_resources_to_device(ConstByteView crs, PlatformDevice& device, uint32_t* dropped);

class AcpiPlatformBus final : public IPlatformBus {
 public:
  explicit AcpiPlatformBus(allocators::IAllocator& allocator) : devices_(allocator) {}

  // Walks the namespace and replaces what was built before. False (and an empty bus) if memory ran out.
  [[nodiscard]] bool build(acpi::AmlInterpreter& aml);
  // How many things did not fit a record or could not be read (names cut, more ranges or IDs than a record holds, a _CRS that failed or is malformed).
  uint32_t truncated() const { return truncated_; }

  uint32_t device_count() const override { return static_cast<uint32_t>(devices_.count()); }
  const PlatformDevice* device(uint32_t index) const override { return devices_.get(index); }
  const PlatformDevice* by_phandle(uint32_t) const override { return nullptr; }
  [[nodiscard]] bool property(const PlatformDevice&, StringView, ConstByteView*) const override { return false; }

 private:
  void describe(acpi::AmlInterpreter& aml, acpi::Node* node, acpi::Node* hid, bool present, bool functioning, PlatformDevice& device);

  List<PlatformDevice> devices_;
  uint32_t truncated_ = 0;
};

}  // namespace hardware::driver
