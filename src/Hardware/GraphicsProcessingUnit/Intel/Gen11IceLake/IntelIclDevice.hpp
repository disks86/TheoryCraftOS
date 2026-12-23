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

// Which Gen11 part a PCI function is (docs/Hardware/Intel/Gen11IceLake.md section 1): the device ID table of Ice Lake, Elkhart Lake and
// Jasper Lake with each ID's GT level and design topology, the steppings behind the PCI revision, and the facts the "differences between
// the family members" table gives per platform (engines, PPGTT width, ports, PLLs, CD clock limits, the platform-dependent workarounds,
// the firmware file names).
//
// The design topology of the tables is a maximum: the driver takes the real one from the fuses (IntelIclTopology).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

enum class IclPlatform : uint8_t { IceLake, ElkhartLake, JasperLake };

// The GT levels Mesa and Linux give the Ice Lake IDs. Unknown: 0x8A70, for which no source gives one (document 19).
enum class GtLevel : uint8_t { Unknown, Gt0_5, Gt1, Gt1_5, Gt2 };

// The engines of the family (bit per engine): what a platform may have before the fuses are read.
enum class IclEngine : uint8_t { Rcs0 = 0, Bcs0 = 1, Vcs0 = 2, Vcs2 = 3, Vecs0 = 4 };
inline constexpr uint32_t kIclEngineCount = 5;
constexpr uint32_t engine_bit(IclEngine engine) { return 1u << static_cast<uint32_t>(engine); }

// Display ports (bit per port, A = bit 0).
enum class IclPort : uint8_t { A = 0, B, C, D, E, F };
constexpr uint32_t port_bit(IclPort port) { return 1u << static_cast<uint32_t>(port); }

struct IclDeviceId {
  uint16_t device_id;
  IclPlatform platform;
  GtLevel gt;
  uint8_t subslices;        // design maximum (Ice Lake: of one slice)
  uint8_t eus_per_subslice;
  uint8_t l3_banks;         // 0: no source gives it (0x8A70)
  bool port_f;              // Ice Lake: the ID has display port F (all but 0x8A51 and 0x8A5D)
  const char* name;         // marketing name ("" where the platform table gives none)
};

// All 26 IDs of section 1, Ice Lake first, in the document's order.
ArrayView<const IclDeviceId> device_table();
// The entry for a PCI device ID; null for anything that is not a Gen11 GPU.
const IclDeviceId* find_device(uint16_t device_id);

// The registry patterns: one per ID, vendor 0x8086, display class (0x03, any subclass: 0x00 when it is the boot display, 0x80 otherwise).
ArrayView<const driver::PciMatch> pci_matches();

// Intel's media driver adds per-GT sizes that Mesa and Linux do not state (section 1): L3 size in KiB (0 where it gives none) and the
// largest EU count it assumes.
struct MediaSysInfo {
  uint32_t l3_kib;
  uint8_t l3_banks;
  uint8_t max_eus;
};
MediaSysInfo media_sysinfo(const IclDeviceId& id);
inline constexpr uint32_t kThreadsPerEu = 7;

enum class Stepping : uint8_t { PreProduction, A0, B0, D0, Unknown };
const char* stepping_name(Stepping stepping);
// Section 1 "Revisions": Ice Lake 7 = D0 (below 7 pre-production); Elkhart and Jasper Lake 0 = A0, 1 = B0. Any other revision is
// Unknown (later than the table: workarounds that name a stepping are applied as for the last one listed).
Stepping stepping_of(IclPlatform platform, uint8_t revision);
// Pre-production Ice Lake silicon (revision below 7): the reference drivers refuse it; so does this unit.
bool revision_supported(IclPlatform platform, uint8_t revision);

// The "differences between the family members" table.
struct IclPlatformFacts {
  const char* name;
  intel_mem::Platform mem_platform;
  uint32_t engines;            // IclEngine bits before fusing
  uint32_t ppgtt_address_bits; // usable PPGTT addresses (tables are 4-level on all three)
  uint32_t max_subslices;
  uint32_t ports;              // IclPort bits (Ice Lake: F only where the ID has it)
  uint32_t combo_ports;        // ports on combo PHYs (the rest are Type-C)
  uint32_t max_cdclk_khz;      // with a 19.2 or 38.4 MHz reference
  uint32_t max_cdclk_24mhz_khz;
  bool disable_repacking;      // CACHE_MODE_0 bit 15 (16.3, 11.4 step 9)
  const char* guc_firmware;
  const char* huc_firmware;
  const char* dmc_firmware;
  uint32_t dmc_max_payload;
};
const IclPlatformFacts& platform_facts(IclPlatform platform);
const char* platform_name(IclPlatform platform);

// Wa_1607087056 (16.1): Ice Lake on every stepping, Elkhart and Jasper Lake on stepping A0 only.
bool needs_wa_1607087056(IclPlatform platform, Stepping stepping);
// Wa_22010492432 (12.6): Elkhart Lake from stepping B0 halves the DCO fraction with a 38.4 MHz reference.
bool needs_wa_22010492432(IclPlatform platform, Stepping stepping);

// One identified device: the table entry, the platform facts, the revision and the intel_mem device the shared code takes.
struct IclDevice {
  const IclDeviceId* id = nullptr;
  uint8_t revision = 0;
  Stepping stepping = Stepping::Unknown;
  intel_mem::IntelMemDevice mem;

  [[nodiscard]] bool valid() const { return id != nullptr; }
  IclPlatform platform() const { return id->platform; }
  const IclPlatformFacts& facts() const { return platform_facts(id->platform); }
  // The ports of this ID (Ice Lake without port F where the ID lacks it).
  uint32_t ports() const;
};

// 9.2: the private PAT, written at 0x40E0 + 4i (by intel_mem's IntelMemPat, whose Ice Lake table the unit's test holds against this one).
inline constexpr uint32_t kPrivatePatBase = 0x40E0;
inline constexpr uint32_t kPrivatePat[8] = {0x07, 0x09, 0x03, 0x00, 0x0B, 0x1B, 0x2B, 0x3B};

enum class IdentifyResult : uint8_t { Ok, NotGen11, PreProduction };
// Identifies a PCI function from its vendor, device and revision.
[[nodiscard]] IdentifyResult identify(uint16_t vendor, uint16_t device_id, uint8_t revision, IclDevice* out);

}  // namespace hardware::intel_icl
