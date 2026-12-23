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

// Identification of an amdgpu-generation device (docs/Hardware/AMD/AmdgpuCore.md section 1): matching the PCI function against the
// generated ID table (1.2), the IP version encoding, and the family and APU classification by graphics-core version (1.3).
//
// Everything here is a pure function of its arguments: no state, no allocation, usable from any context.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"

namespace hardware::amd_core {

inline constexpr uint16_t kAmdVendorId = 0x1002;

// An IP version as the discovery table gives it (1.3). Compared as the integer `major << 24 | minor << 16 | revision << 8 | variant << 4 |
// subrevision`; the tables of the documents name major.minor.revision only, so `base()` drops the variant and sub-revision.
struct IpVersion {
  uint8_t major = 0, minor = 0, revision = 0, variant = 0, subrevision = 0;

  constexpr uint32_t encoded() const {
    return uint32_t{major} << 24 | uint32_t{minor} << 16 | uint32_t{revision} << 8 | uint32_t(variant & 0xF) << 4 | (subrevision & 0xFu);
  }
  constexpr uint32_t base() const { return encoded() & 0xFFFFFF00u; }
  constexpr bool present() const { return encoded() != 0; }
  static constexpr IpVersion decode(uint32_t value) {
    return IpVersion{static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8),
                     static_cast<uint8_t>((value >> 4) & 0xF), static_cast<uint8_t>(value & 0xF)};
  }
};
// IP_VERSION(major, minor, revision) without variant and sub-revision, the form every table of the document uses.
constexpr uint32_t ip_version(uint32_t major, uint32_t minor, uint32_t revision) { return major << 24 | minor << 16 | revision << 8; }

// The chip family. SI, CIK and VI come from the PCI table; from GC 9 on the GC version decides (1.3, "Linux family name").
enum class Family : uint8_t {
  kUnknown,
  kSi,
  kCik,
  kVi,
  kAi,          // Vega dGPU and data-centre parts
  kRv,          // Raven, Raven2/Picasso, Renoir
  kNv,          // Navi 1x, Navi 2x dGPUs
  kVgh,         // Van Gogh (GC 10.3.1)
  kYc,          // Yellow Carp (GC 10.3.3)
  kGc10_3_6,
  kGc10_3_7,
  kGc11_0_0,    // Navi 3x
  kGc11_0_1,    // GC 11.0.1, 11.0.4 APUs
  kGc11_5_0,    // GC 11.5.x APUs
  kGc11_5_4,    // GC 11.7.x APUs (the reference driver's name for that family)
  kGc12_0_0,    // Navi 4x and later
};
const char* family_name(Family family);

// What the driver knows about a PCI function before reading any register (1.2).
struct PciIdentity {
  uint16_t vendor = 0, device = 0;
  uint8_t revision = 0;
  uint8_t class_code = 0, subclass = 0;   // base class and sub-class of the PCI class code
};

enum class MatchKind : uint8_t {
  kTable,        // the device ID is in the table: `chip` and `flags` come from it
  kClass,        // not in the table, but a VGA, other-display or processing-accelerator function: identified later through IP discovery
  kRefused,      // an older Radeon-generation ID: must not be driven by this driver
  kNotAmd,       // another vendor
  kWrongClass,   // vendor 0x1002, not in the table, and not a display or accelerator function
};
struct PciMatch {
  MatchKind kind = MatchKind::kNotAmd;
  Chip chip = Chip::kUnknown;
  uint8_t flags = 0;   // kPciIsMobility | kPciIsApu | kPciNeedSwitcheroo | kPciExpHwSupport
  bool accepted() const { return kind == MatchKind::kTable || kind == MatchKind::kClass; }
};
// Steps 1 to 3 of 1.2. A refused ID is refused even when its class would match.
[[nodiscard]] PciMatch match_pci(const PciIdentity& identity);
// The table entry of a device ID, or nullptr (binary search of kPciEntries).
const PciEntry* find_pci_entry(uint16_t device);
bool is_refused_device(uint16_t device);

// The family of a chip of the PCI table. Chips from Vega 10 on are named here too (the family their GC version gives); kIpDiscovery and
// kUnknown give kUnknown: their family comes from family_of_gc().
Family family_of_chip(Chip chip);
// The family of a GC version (1.3 table), comparing major.minor.revision. kUnknown for a version the table does not list.
Family family_of_gc(IpVersion gc);
// Whether a GC version is an APU (1.3 list).
bool gc_is_apu(IpVersion gc);
// SI, CIK and VI: whether the family predates the SOC15 register layout (no segments, absolute legacy offsets, 5.1).
constexpr bool family_is_legacy(Family family) { return family == Family::kSi || family == Family::kCik || family == Family::kVi; }

// Raven variants (the fixed-table row and the discovery-override name depend on them). Raven2: a Raven whose PCI revision is at least 0x08;
// Picasso: device 0x15D8. (Facts the document leaves open, taken from the reference driver: see the status file.)
bool raven_is_raven2(const PciIdentity& identity);
bool raven_is_picasso(const PciIdentity& identity);
// Cyan Skillfish 2 (devices 0x13FE and 0x143F) has a usable discovery table; the other Cyan Skillfish IDs use the fixed table (same source).
bool cyan_skillfish_is_v2(const PciIdentity& identity);

// The PCI BARs of 4.1: which BAR holds what on this family. SI and the chips before Bonaire have their registers in BAR 2 and no doorbells.
struct BarLayout {
  uint8_t framebuffer = 0;
  uint8_t registers = 5;
  int8_t doorbells = 2;   // -1: none
};
BarLayout bar_layout(Family family);

}  // namespace hardware::amd_core
