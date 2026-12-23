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

// Which Xe-HPG / Xe-LPG device this is (docs/Hardware/Intel/XeHPG.md section 1, 8.1, 12): the PCI device IDs of 1.2 with their platform,
// die and workaround group, the steppings of 1.3 (DG2 and ATS-M from the PCI revision ID, Meteor Lake and Arrow Lake from GMD_ID), the
// display version and stepping of section 12, the feature summary of 1.4 and the firmware names of 8.1.
//
// The result is an XeHpgIdentity: everything later steps decide on (workaround conditions, register layouts, which engines and memory
// regions can exist) comes from it, and identity.mem() is the intel_mem::IntelMemDevice the memory-and-submission unit takes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint16_t kIntelVendor = 0x8086;
inline constexpr uint8_t kDisplayClass = 0x03;

enum class Family : uint8_t { Dg2, AtsM, MeteorLake, ArrowLake };
// The DG2 die (ATS-M150 is G10 silicon, ATS-M75 G11 silicon: 1.1). None on the integrated parts.
enum class Die : uint8_t { None, G10, G11, G12 };
// Mesa's groups of 1.2, which the workaround conditions use.
enum class Group : uint8_t { None, MtlU, MtlH, ArlU, ArlH };

struct DeviceEntry {
  uint16_t id;
  Family family;
  Die die;
  Group group;
  const char* name;
};

// The table of 1.2, in its order.
inline constexpr DeviceEntry kDevices[] = {
    {0x5690, Family::Dg2, Die::G10, Group::None, "Arc A770M"},
    {0x5691, Family::Dg2, Die::G10, Group::None, "Arc A730M"},
    {0x5692, Family::Dg2, Die::G10, Group::None, "Arc A550M"},
    {0x56A0, Family::Dg2, Die::G10, Group::None, "Arc A770"},
    {0x56A1, Family::Dg2, Die::G10, Group::None, "Arc A750"},
    {0x56A2, Family::Dg2, Die::G10, Group::None, "Arc A580"},
    {0x56BE, Family::Dg2, Die::G10, Group::None, "Arc A750E"},
    {0x56BF, Family::Dg2, Die::G10, Group::None, "Arc A580E"},
    {0x5693, Family::Dg2, Die::G11, Group::None, "Arc A370M"},
    {0x5694, Family::Dg2, Die::G11, Group::None, "Arc A350M"},
    {0x5695, Family::Dg2, Die::G11, Group::None, "DG2-G11"},
    {0x56A5, Family::Dg2, Die::G11, Group::None, "Arc A380"},
    {0x56A6, Family::Dg2, Die::G11, Group::None, "Arc A310"},
    {0x56B0, Family::Dg2, Die::G11, Group::None, "Arc Pro A30M"},
    {0x56B1, Family::Dg2, Die::G11, Group::None, "Arc Pro A40 / A50"},
    {0x56BA, Family::Dg2, Die::G11, Group::None, "Arc A380E"},
    {0x56BB, Family::Dg2, Die::G11, Group::None, "Arc A310E"},
    {0x56BC, Family::Dg2, Die::G11, Group::None, "Arc A370E"},
    {0x56BD, Family::Dg2, Die::G11, Group::None, "Arc A350E"},
    {0x5696, Family::Dg2, Die::G12, Group::None, "Arc A570M"},
    {0x5697, Family::Dg2, Die::G12, Group::None, "Arc A530M"},
    {0x56A3, Family::Dg2, Die::G12, Group::None, "DG2-G12"},
    {0x56A4, Family::Dg2, Die::G12, Group::None, "DG2-G12"},
    {0x56B2, Family::Dg2, Die::G12, Group::None, "Arc Pro A60M"},
    {0x56B3, Family::Dg2, Die::G12, Group::None, "Arc Pro A60"},
    {0x56C0, Family::AtsM, Die::G10, Group::None, "Data Center GPU Flex 170"},
    {0x56C2, Family::AtsM, Die::G10, Group::None, "Data Center GPU Flex 170V"},
    {0x56C1, Family::AtsM, Die::G11, Group::None, "Data Center GPU Flex 140"},
    {0x7D40, Family::MeteorLake, Die::None, Group::MtlU, "Meteor Lake U"},
    {0x7D45, Family::MeteorLake, Die::None, Group::MtlU, "Meteor Lake U"},
    {0x7D55, Family::MeteorLake, Die::None, Group::MtlH, "Meteor Lake H (Arc graphics)"},
    {0x7D60, Family::MeteorLake, Die::None, Group::MtlU, "Meteor Lake"},
    {0x7DD5, Family::MeteorLake, Die::None, Group::MtlH, "Meteor Lake H"},
    {0x7D41, Family::ArrowLake, Die::None, Group::ArlU, "Arrow Lake U"},
    {0x7D51, Family::ArrowLake, Die::None, Group::ArlH, "Arrow Lake H"},
    {0x7DD1, Family::ArrowLake, Die::None, Group::ArlH, "Arrow Lake H"},
    {0x7D67, Family::ArrowLake, Die::None, Group::ArlU, "Arrow Lake S"},
    {0xB640, Family::ArrowLake, Die::None, Group::ArlU, "Arrow Lake S"},
};
inline constexpr uint32_t kDeviceCount = sizeof(kDevices) / sizeof(kDevices[0]);

// The entry for a PCI device ID, or null if the ID is not one of this family.
const DeviceEntry* find_device(uint16_t device_id);
const char* family_name(Family family);
const char* die_name(Die die);

// A stepping: major * 4 + minor (A0 = 0, A1 = 1, B0 = 4, B1 = 5, C0 = 8), the encoding of the GMD_ID revision field (1.3), or kFuture.
struct Stepping {
  static constexpr uint8_t kA0 = 0, kA1 = 1, kB0 = 4, kB1 = 5, kC0 = 8, kFuture = 0xFF;
  uint8_t code = kA0;
  constexpr bool future() const { return code == kFuture; }
  constexpr uint8_t major() const { return static_cast<uint8_t>(code >> 2); }   // 0 = A, 1 = B, ...
  constexpr uint8_t minor() const { return static_cast<uint8_t>(code & 3u); }
  // "A0" .. "P3", or "future". Writes into `out` (3 bytes at least), returns it.
  const char* name(char (&out)[8]) const;
  friend constexpr bool operator==(Stepping a, Stepping b) { return a.code == b.code; }
  friend constexpr bool operator<(Stepping a, Stepping b) { return a.code < b.code; }
};

// 1.3: the stepping of a DG2 or ATS-M die from the PCI revision ID. A revision that is not in the table takes the stepping of the next
// higher listed revision; one above the last entry is a future stepping.
Stepping dg2_graphics_stepping(Die die, uint8_t revision);
// 12: the stepping of the DG2 display engine from the PCI revision ID (the same rule for revisions between the listed ones).
Stepping dg2_display_stepping(Die die, uint8_t revision);

// GMD_ID of the display (12): 0x510a0, bits 31:22 architecture, 21:14 release, 5:0 stepping; 0 means there is no display.
inline constexpr uint32_t kDisplayGmdId = 0x510a0;

struct XeHpgIdentity {
  const DeviceEntry* entry = nullptr;
  uint8_t revision = 0;                 // PCI revision ID
  uint16_t graphics_version = 0;        // x 100: 1255, 1270, 1271, 1274
  uint16_t media_version = 0;           // x 100: 1255 (in the primary GT) or 1300 (the media GT)
  Stepping graphics_stepping;
  Stepping media_stepping;
  bool has_display = false;
  uint16_t display_version = 0;         // x 100: 1300 (DG2 Xe_HPD), 1400 (Xe_LPD+); 0 without a display
  Stepping display_stepping;

  bool valid() const { return entry != nullptr && graphics_version != 0; }
  Family family() const { return entry->family; }
  Die die() const { return entry->die; }
  Group group() const { return entry->group; }
  bool dg2_class() const { return entry->family == Family::Dg2 || entry->family == Family::AtsM; }   // PLATFORM(DG2) includes ATS-M
  bool mtl_class() const { return entry->family == Family::MeteorLake || entry->family == Family::ArrowLake; }
  // The device as the memory-and-submission unit names it.
  intel_mem::IntelMemDevice mem() const;
};

// 1.2, 1.3, 7.1 step 2, 12. DG2 and ATS-M: from the device ID and revision alone (`bar0` is not read). Meteor Lake and Arrow Lake: GMD_ID of
// both GTs and of the display is read from `bar0` (no forcewake needed): the graphics architecture must be 12 with release 70 or 71
// (Meteor Lake) or 71 or 74 (Arrow Lake), the media IP 13.00. NoDevice for an ID not in 1.2, Dead when a GMD_ID reads all-ones,
// WrongVersion when it names another IP.
[[nodiscard]] XeHpgStatus identify(uint16_t device_id, uint8_t revision, driver::IRegisterSpace* bar0, XeHpgIdentity* out);

// The feature summary of 1.4 and the facts of the other sections that only depend on the platform.
struct XeHpgFacts {
  bool discrete;                  // DG2, ATS-M
  bool local_memory;              // device memory behind BAR 2 (9.1)
  bool flat_ccs;                  // DG2, ATS-M (9.7)
  bool aux_map_ccs;               // Meteor Lake, Arrow Lake (9.9)
  bool media_gt;                  // a standalone media GT at 0x380000 (3.3)
  bool gsc_firmware_loaded;       // the driver loads GSC firmware (8.1): Meteor Lake, Arrow Lake
  bool huc_through_heci;          // DG2: HuC authenticated by the card's GSC through MEI/HECI (8.1)
  bool sriov;                     // ATS-M only (13.4)
  bool pxp;                       // full protected content: Meteor Lake, Arrow Lake (13.2)
  bool hwmon;                     // DG2, ATS-M (15.6)
  bool hardware_errors;           // GFX_MSTR_IRQ bits 26-28 (14.3): the discrete parts
  bool fp64;                      // 64-bit float in shaders (1.4)
  uint8_t compute_engines;        // CCS instances the platform can have: 4 on DG2, 1 on Meteor Lake (1.4)
  uint8_t pat_entries;            // usable PAT indices (9.5): 4 / 5
  uint8_t mocs_entries;           // 63 / 16 (9.6)
  uint8_t uncached_mocs;          // the MOCS index for RING_CMD_CCTL and BLIT_CCTL (7.6): 1 / 9
  uint8_t display_mocs;           // the MOCS index for scanout (12): none on DG2 (0xFF), 14 on Meteor Lake
  uint8_t display_pat;            // PAT index for scanout (12): 1 on both
  uint8_t guc_count;              // one GuC per GT (1.4)
  uint8_t dma_address_bits;       // 46 (4.4)
  uint16_t prefetch_render;       // bytes the command streamer prefetches past a batch (1.4)
  uint16_t prefetch_compute;
  uint16_t prefetch_other;
  uint32_t local_memory_page;     // minimum page for local memory in the GTTs (9.1): 64 KiB on DG2, 0 without local memory
};
const XeHpgFacts& facts(Family family);

// The Mesa limits of 1.4 (used only when the hwconfig table gives none).
struct XeHpgLimits {
  static constexpr uint32_t kMaxThreadsVs = 546, kMaxThreadsHs = 336, kMaxThreadsDs = 546, kMaxThreadsGs = 336;
  static constexpr uint32_t kPixelThreadsPerDispatcher = 64, kComputeThreadsPerDss = 112;
  static constexpr uint32_t kThreadsPerEu = 8, kEusPerDss = 16;
  static constexpr uint32_t kUrbBytes = 768 * 1024;
  static constexpr uint32_t kMinUrbVs = 64, kMinUrbDs = 34, kMinUrbGs = 2;
  static constexpr uint32_t kMaxUrbVs = 3832, kMaxUrbHs = 1548, kMaxUrbDs = 3576, kMaxUrbGs = 1548, kMaxUrbTask = 1548, kMaxUrbMesh = 1548;
};

// 8.2: what the GuC can address in the GGTT: [WOPCM size, 0xfee00000). Both platform groups assume a 4 MiB WOPCM.
inline constexpr uint64_t kGucGgttTop = 0xfee00000;
inline constexpr uint64_t kWopcmAssumedBytes = 4u * 1024 * 1024;
// 8.2: inside the WOPCM.
inline constexpr uint32_t kWopcmHardwareContextBytes = 36 * 1024, kWopcmGucReservedBytes = 16 * 1024, kWopcmGucStackBytes = 8 * 1024;

// 8.1: the firmware images (linux-firmware names). GSC is null where the driver loads none.
struct FirmwareNames {
  const char* guc;
  const char* huc;
  const char* gsc;
  uint16_t guc_min_major, guc_min_minor;   // 70.53 (xe's minimum)
};
const FirmwareNames& firmware_names(Family family);

}  // namespace hardware::intel_xehpg
