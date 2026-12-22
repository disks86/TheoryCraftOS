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

// A device that is not on a bus that can be asked what is on it (PCI, USB): a GPU, NPU or display engine inside a system-on-chip, which the firmware
// describes in a flattened device tree (matched by its "compatible" strings) or in the ACPI namespace (matched by its _HID). This is what a driver
// unit is handed: where the registers are, which interrupts it raises, and the names of the clocks, resets, supplies, power domains and IOMMUs it
// depends on. The names are the device tree binding's ("aclk", "srst_a", ...); turning one on is IResourceControl's work (ResourceControl.hpp).
//
// Everything is fixed-size and copied out of the firmware's tables when the bus is built, so a device description stays valid without them.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::driver {

// A window of registers (device tree "reg" with "reg-names", translated through the parents' "ranges" to a CPU physical address; ACPI Memory32Fixed/QWordMemory).
struct PlatformRange {
  FixedString<24> name;   // empty when the firmware gives none
  uint64_t base = 0;
  uint64_t bytes = 0;
};

// One interrupt line, as the interrupt controller numbers it: the GIC INTID on ARM (SPI n is INTID n + 32, PPI n is n + 16), the PLIC/APLIC source on RISC-V,
// the GSI on ACPI machines.
struct PlatformInterrupt {
  FixedString<24> name;
  uint32_t number = 0;
  bool level = true;        // level (true) or edge triggered
  bool active_high = true;  // high / rising (true) or low / falling
};

enum class PlatformReferenceKind : uint8_t { Clock, Reset, PowerDomain, Iommu, Supply, Interconnect, Phy };

// "This device uses output `cells` of provider node `provider`": one entry of "clocks", "resets", "power-domains", "iommus", "<name>-supply",
// "interconnects" or "phys", with the name the matching "-names" property gives it.
struct PlatformReference {
  PlatformReferenceKind kind = PlatformReferenceKind::Clock;
  FixedString<24> name;
  uint32_t provider = 0;    // the provider's phandle (IPlatformBus::by_phandle finds its description, if it is a device of the bus)
  uint32_t cells[4] = {};
  uint8_t cell_count = 0;
};

struct PlatformDevice {
  static constexpr uint32_t kMaxCompatibles = 4, kMaxRanges = 8, kMaxInterrupts = 8, kMaxReferences = 24;

  FixedString<64> name;                          // the node's name with its unit address ("npu@fdab0000"), or the ACPI path
  FixedString<64> compatible[kMaxCompatibles];   // most specific first
  uint32_t compatible_count = 0;
  FixedString<16> hid;                           // ACPI _HID ("RKCP0001"); empty on device tree machines
  uint32_t uid = 0;                              // ACPI _UID
  uint32_t phandle = 0;                          // the node's own phandle, 0 if it has none
  uint32_t compatible_index = 0;                 // position among all nodes (enabled or not) whose first compatible is the same, in tree order from 0
  bool enabled = true;                           // status "okay" (or absent); a disabled device is listed, and must not be touched
  uint32_t node = 0;                             // where the node is in the tree (for IPlatformBus::property); 0 on ACPI

  PlatformRange ranges[kMaxRanges];
  uint32_t range_count = 0;
  PlatformInterrupt interrupts[kMaxInterrupts];
  uint32_t interrupt_count = 0;
  PlatformReference references[kMaxReferences];
  uint32_t reference_count = 0;

  ArrayView<const PlatformRange> range_view() const { return ArrayView<const PlatformRange>(ranges, range_count); }
  ArrayView<const PlatformInterrupt> interrupt_view() const { return ArrayView<const PlatformInterrupt>(interrupts, interrupt_count); }
  ArrayView<const PlatformReference> reference_view() const { return ArrayView<const PlatformReference>(references, reference_count); }

  bool is_compatible(StringView wanted) const {
    for (uint32_t i = 0; i < compatible_count; ++i)
      if (compatible[i].equals(wanted)) return true;
    return false;
  }
  // The range called `wanted`, or nullptr.
  const PlatformRange* range(StringView wanted) const {
    for (const PlatformRange& r : range_view())
      if (r.name.equals(wanted)) return &r;
    return nullptr;
  }
  const PlatformInterrupt* interrupt(StringView wanted) const {
    for (const PlatformInterrupt& i : interrupt_view())
      if (i.name.equals(wanted)) return &i;
    return nullptr;
  }
  // The reference of `kind` called `wanted` (an empty `wanted` takes the first of that kind), or nullptr.
  const PlatformReference* reference(PlatformReferenceKind kind, StringView wanted) const {
    for (const PlatformReference& r : reference_view())
      if (r.kind == kind && (wanted.empty() || r.name.equals(wanted))) return &r;
    return nullptr;
  }
  uint32_t reference_count_of(PlatformReferenceKind kind) const {
    uint32_t n = 0;
    for (const PlatformReference& r : reference_view()) n += r.kind == kind;
    return n;
  }
};

// The devices the firmware describes. Built once at boot (FdtPlatformBus from a device tree, AcpiPlatformBus from the ACPI namespace, FakePlatformBus in tests)
// and only read afterwards, from any thread.
class IPlatformBus {
 public:
  virtual uint32_t device_count() const = 0;
  // Device `index` (0..device_count()-1), or nullptr.
  virtual const PlatformDevice* device(uint32_t index) const = 0;
  // The device whose node has this phandle (a clock controller, an IOMMU, a power controller a reference points at), or nullptr.
  virtual const PlatformDevice* by_phandle(uint32_t phandle) const = 0;
  // A property of the device's node that the description does not carry, as the firmware stores it (device tree: big-endian cells). False if there is none
  // (always on ACPI).
  [[nodiscard]] virtual bool property(const PlatformDevice& device, StringView name, ConstByteView* out) const = 0;

  // The `nth` (from 0) device compatible with `wanted`, enabled or not; nullptr when there are fewer.
  const PlatformDevice* find_compatible(StringView wanted, uint32_t nth = 0) const {
    for (uint32_t i = 0, count = device_count(); i < count; ++i) {
      const PlatformDevice* d = device(i);
      if (d && d->is_compatible(wanted) && nth-- == 0) return d;
    }
    return nullptr;
  }
  const PlatformDevice* find_hid(StringView wanted, uint32_t nth = 0) const {
    for (uint32_t i = 0, count = device_count(); i < count; ++i) {
      const PlatformDevice* d = device(i);
      if (d && !d->hid.empty() && d->hid.equals(wanted) && nth-- == 0) return d;
    }
    return nullptr;
  }

 protected:
  constexpr IPlatformBus() = default;
  ~IPlatformBus() = default;
};

}  // namespace hardware::driver
