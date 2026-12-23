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

// Identification of a Radeon from R100 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md sections 1, 4, 7.1, 14, 15.2, 16): the device
// table (generated from the PciIds companion into AmdRadeonPciIds.inc), the ordered family list, the flags, the display-generation and
// device predicates, the per-family engine counts, the bus resources and the configuration rules every later step asks about.
//
// Everything here is a pure function of the device table and what the PCI probe found: no registers are touched. The family units of
// wave 2 (R300, R600R700, EvergreenNorthernIslands, SouthernSeaIslands) build an AmdRadeonChip from their bind context and pass it to
// every other part of this unit.
#pragma once
#include <stdint.h>

namespace hardware::amd_radeon {

// The family order of section 1. Only the relative order matters: the rules compare with < and >=.
enum class Family : uint8_t {
  R100, RV100, RS100, RV200, RS200, R200, RV250, RS300, RV280, R300, R350, RV350, RV380, R420, R423, RV410, RS400, RS480, RS600, RS690,
  RS740, RV515, R520, RV530, RV560, RV570, R580, R600, RV610, RV630, RV670, RV620, RV635, RS780, RS880, RV770, RV730, RV710, RV740,
  Cedar, Redwood, Juniper, Cypress, Hemlock, Palm, Sumo, Sumo2, Barts, Turks, Caicos, Cayman, Aruba, Tahiti, Pitcairn, Verde, Oland,
  Hainan, Bonaire, Kaveri, Kabini, Hawaii, Mullins,
};
inline constexpr uint32_t kFamilyCount = static_cast<uint32_t>(Family::Mullins) + 1;
static_assert(kFamilyCount == 62);
const char* family_name(Family family);

// The flag bits: the upper 16 bits of the device's data word (section 1, "Flags").
namespace flag {
inline constexpr uint32_t kMobility = 0x00010000;
inline constexpr uint32_t kIgp = 0x00020000;
inline constexpr uint32_t kSingleCrtc = 0x00040000;
inline constexpr uint32_t kAgp = 0x00080000;
inline constexpr uint32_t kHasHierZ = 0x00100000;
inline constexpr uint32_t kPcie = 0x00200000;
inline constexpr uint32_t kNewMemoryMap = 0x00400000;
inline constexpr uint32_t kPci = 0x00800000;
inline constexpr uint32_t kIgpGart = 0x01000000;
inline constexpr uint32_t kPx = 0x02000000;
inline constexpr uint32_t kTableFlags = kMobility | kIgp | kSingleCrtc | kHasHierZ | kNewMemoryMap | kIgpGart;   // what the table holds
}  // namespace flag

// One row of the generated table. 8 bytes, so the 699 rows are 5.6 KiB and a binary search touches a handful of lines.
struct DeviceEntry {
  uint16_t device;
  uint8_t family;
  uint8_t reserved;
  uint32_t flags;
};
static_assert(sizeof(DeviceEntry) == 8);
inline constexpr uint32_t kDeviceCount = 699;

// The row of a device ID; false when the radeon driver does not know it.
[[nodiscard]] bool find_device(uint16_t device_id, DeviceEntry* out);
// Row i of the table in device order (for enumerating; false past the end).
[[nodiscard]] bool device_at(uint32_t index, DeviceEntry* out);

// What the PCI probe found about the function, beyond its device ID (section 7.1 step 1, section 16 for the subsystem quirks).
struct ProbeFacts {
  uint16_t device_id = 0;
  uint16_t subsystem_vendor = 0;
  uint16_t subsystem_device = 0;
  bool agp_capability = false;    // the function lists an AGP capability
  bool pcie_capability = false;   // the function lists a PCI Express capability
  bool atpx = false;              // the platform has a usable ATPX method for this GPU (hybrid graphics)
  bool virtual_machine = false;   // running as a guest (7.3: Bonaire and later then always need posting)
  bool apple_efi = false;         // an Apple EFI machine (7.3: chips before R600 always need posting)
};

// Interrupt choice (section 14).
enum class InterruptMode : uint8_t { Legacy, Msi };
// Power-management method (section 15.2).
enum class PowerMethod : uint8_t { Profile, DynamicProfile, Dpm };
// What the user asked for DPM (driver option "dpm"): automatic, forced on, forced off.
enum class DpmRequest : uint8_t { Automatic, On, Off };

// A chip: the device, its family and its flags with the bus flags of the probe added. Small and copied freely.
class AmdRadeonChip {
 public:
  // Builds the chip for a device of the table; false when the ID is not a Radeon of this range. Adds the bus flag (AGP capability ->
  // AGP, else PCI Express -> PCIE, else PCI; an IGP of RS400 and later is never AGP) and PX (ATPX present and the device not on the
  // quirk list of section 16).
  [[nodiscard]] static bool identify(const ProbeFacts& facts, AmdRadeonChip* out);
  // A chip from explicit values (tests, and a family unit that already identified the device).
  AmdRadeonChip(Family family, uint32_t flags, uint16_t device_id, uint16_t subsystem_vendor = 0, uint16_t subsystem_device = 0)
      : family_(family), flags_(flags), device_(device_id), subsystem_vendor_(subsystem_vendor), subsystem_device_(subsystem_device) {}
  AmdRadeonChip() = default;

  Family family() const { return family_; }
  uint32_t flags() const { return flags_; }
  uint16_t device_id() const { return device_; }
  uint16_t subsystem_vendor() const { return subsystem_vendor_; }
  uint16_t subsystem_device() const { return subsystem_device_; }
  bool has(uint32_t flag) const { return (flags_ & flag) != 0; }
  bool at_least(Family family) const { return family_ >= family; }
  bool before(Family family) const { return family_ < family; }
  bool is(Family family) const { return family_ == family; }
  bool mobility() const { return has(flag::kMobility); }
  bool igp() const { return has(flag::kIgp); }
  bool agp() const { return has(flag::kAgp); }
  bool pcie() const { return has(flag::kPcie); }
  // Clears the AGP flag and makes the chip PCI Express or PCI by its capability (7.1 step 7: the fallback after a failed AGP start).
  void drop_agp(bool pcie_capability);

  // --- Display generation predicates (section 1)
  bool legacy_display() const { return before(Family::RS600); }
  bool avivo() const { return at_least(Family::RS600); }
  bool dce2() const { return is(Family::RS600) || is(Family::RS690) || is(Family::RS740) || at_least(Family::R600); }
  bool dce3() const { return at_least(Family::RV620); }
  bool dce32() const { return at_least(Family::RV730); }
  bool dce4() const { return at_least(Family::Cedar); }
  bool dce41() const { return at_least(Family::Palm) && igp(); }
  bool dce5() const { return at_least(Family::Barts); }
  bool dce6() const { return at_least(Family::Aruba); }
  bool dce61() const { return at_least(Family::Aruba) && igp(); }
  bool dce64() const { return is(Family::Oland); }
  bool has_display() const { return !is(Family::Hainan); }
  bool dce8() const { return at_least(Family::Bonaire); }
  bool dce81() const { return is(Family::Kaveri); }
  bool dce82() const { return is(Family::Bonaire); }
  bool dce83() const { return is(Family::Kabini) || is(Family::Mullins); }

  // --- Other device predicates (section 1)
  bool rn50() const { return device_ == 0x515e || device_ == 0x5969; }
  bool rv100_class() const;
  bool r300_class() const;
  bool x2_board() const;
  bool lombok() const;

  // --- Engines per family (section 1, "Number of CRTCs and engines per family")
  uint32_t crtc_count() const;
  bool has_uvd() const;
  bool has_vce() const;

  // --- Bus resources (section 4)
  uint32_t register_bar() const { return at_least(Family::Bonaire) ? 5 : 2; }
  bool has_doorbells() const { return at_least(Family::Bonaire); }   // BAR 2, 32-bit doorbells
  static constexpr uint32_t kMaxDoorbells = 1024;
  static constexpr uint32_t kMinRegisterAperture = 0x10000;
  uint32_t dma_address_bits() const;    // 40, or 32 on AGP and on plain PCI chips up to RS740
  uint32_t gpu_address_bits() const;    // 40 from Cayman, 36 from Cedar, else 32
  uint64_t gpu_address_mask() const { return (uint64_t{1} << gpu_address_bits()) - 1; }

  // --- Configuration rules
  // 7.1 step 2: the GART size in MiB when none is given (2048 from Tahiti, 1024 from RV770, else 512).
  uint32_t default_gart_mib() const;
  // 14: whether MSI may be used.
  InterruptMode interrupt_mode() const;
  // 15.2: the power-management method. DPM needs the RLC firmware, and on discrete RV770 and later the SMC firmware too; RV6xx, RS780,
  // RS880 and RV770 use it only on request, RV730 and later unless refused (the quirk list refuses only the automatic choice). Without
  // DPM the profile method, or dynpm when that was asked for.
  PowerMethod power_method(DpmRequest request, bool rlc_firmware, bool smc_firmware, bool dynpm_requested = false) const;
  static bool dpm_quirk(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device);
  // 7.4: write-back is used (not on AGP, not before R300); with event (fence) slots from R600; always with events from Palm.
  bool writeback_enabled() const;
  bool writeback_events() const;
  // 7.1 step 9 / 16: a mobile Turks disables and re-enables DPM once after start.
  bool needs_dpm_restart() const { return is(Family::Turks) && mobility(); }
  // 16: hybrid-graphics laptops on which ATPX runtime power-off must not be used.
  static bool px_quirk(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device);
  // 16: Evergreen (Cedar to Hemlock) answers no to the first "accel working" query.
  bool accel_working_query_answers_no() const { return at_least(Family::Cedar) && !at_least(Family::Palm); }
  // 6.2: the PLL errata of this chip (R300 A11 also needs the revision, see AmdRadeonRegisterAccess).
  bool pll_dummy_reads() const { return is(Family::RV200) || is(Family::RS200); }
  bool pll_delay() const { return is(Family::RV100) || is(Family::RS100) || is(Family::RS200); }
  // 5.1: scratch registers the CP can write (5 before R300, 7 from R300).
  uint32_t scratch_register_count() const { return at_least(Family::R300) ? 7 : 5; }
  // 12.1: limits of the display.
  uint32_t max_framebuffer_dimension() const { return dce5() ? 16384 : avivo() ? 8192 : 4096; }
  uint32_t max_cursor_size() const { return at_least(Family::Bonaire) ? 128 : 64; }
  uint32_t vblank_counter_bits() const { return avivo() ? 24 : 21; }

 private:
  Family family_ = Family::R100;
  uint32_t flags_ = 0;
  uint16_t device_ = 0, subsystem_vendor_ = 0, subsystem_device_ = 0;
};

// 7.1 step 3: the per-process VM size and page-table block size.
struct VmGeometry {
  uint32_t size_gib = 8;        // power of two, 1 to 1024
  uint32_t block_size = 0;      // log2 of the pages one page table covers
  uint64_t max_pfn = 0;         // GPU pages in a VM: size_gib << 18
};
// `requested_gib` 0 means the default (8 GiB); `requested_block` -1 means automatic. An invalid size falls back to 4 GiB; a block
// size below 9 becomes 9, one above 24 or one whose 2^block exceeds size_gib * 1024 falls back to 9.
VmGeometry vm_geometry(uint32_t requested_gib, int32_t requested_block);
// 7.1 step 2: a requested GART size is used when it is a power of two of at least 32 MiB; otherwise the family default.
uint32_t gart_size_mib(const AmdRadeonChip& chip, uint32_t requested_mib);

}  // namespace hardware::amd_radeon
