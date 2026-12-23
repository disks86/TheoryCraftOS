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

// Which display engine a GPU has (docs/Hardware/AMD/DisplayCore.md section 1): the version, from the IP discovery table's DCE_HWIP entry on
// SOC15 parts or from the GPU family and internal revision otherwise (the table of section 1.1); and what follows from it: the register
// table (AmdDisplayRegisters.hpp), the default segment bases (section 4), the block counts (section 1.2, DisplayCore.Tables.md section 1),
// whether the part has a DMCUB or a DMCU and which firmware file the DMCUB loads (section 8.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisters.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_display {

enum class AmdDisplayVersion : uint8_t {
  Unknown,
  Dce60, Dce61, Dce64,              // Southern Islands
  Dce80, Dce81, Dce83,              // Sea Islands, Kaveri, Kabini/Mullins
  Dce100, Dce110, Dce112, Dce1122,  // Tonga/Fiji, Carrizo/Stoney, Polaris, Vega M
  Dce120, Dce121,                   // Vega 10/12, Vega 20
  Dcn10, Dcn101,                    // Raven/Picasso, Raven 2
  Dcn20, Dcn201, Dcn21,             // Navi 1x, Cyan Skillfish, Renoir/Green Sardine
  Dcn30, Dcn301, Dcn302, Dcn303,    // Navi 2x, Van Gogh
  Dcn31, Dcn314, Dcn315, Dcn316,    // Rembrandt-class APUs (Dcn31 = 3.1.2 and 3.1.3)
  Dcn32, Dcn321,                    // Navi 3x
  Dcn35, Dcn351, Dcn36,             // GC 11.5.x APUs
  Dcn401,                           // Navi 4x (IP discovery 4.1.0)
  Dcn42, Dcn421,                    // GC 11.5.4, "4.2B"
  Dcn60,                            // GC 13.0.1
  Count,
};

// The GPU family numbers of section 1.1 (the AMDGPU_FAMILY_* values the GPU's ASIC information reports).
enum class AmdGpuFamily : uint16_t {
  Si = 110, Ci = 120, Kv = 125, Vi = 130, Cz = 135, Ai = 141, Rv = 142, Nv = 143, Vgh = 144, Gc1100 = 145, YellowCarp = 146,
  Gc1101 = 148, Gc1036 = 149, Gc1150 = 150, Gc1037 = 151, Gc1200 = 152, Gc1301 = 153, Gc1154 = 154,
};

// How a version was learnt, and the numbers that refine it.
struct AmdDisplayIdentity {
  AmdDisplayVersion version = AmdDisplayVersion::Unknown;
  uint8_t ip_major = 0, ip_minor = 0, ip_revision = 0;   // the DCE_HWIP version (0.0.0 when identified by family)
  uint16_t family = 0;
  uint16_t pci_device = 0;
  uint8_t internal_revision = 0;                         // the GPU's external_rev_id
  bool yellow_carp_b0 = false;                           // DCN 3.1.2/3.1.3 B0 silicon: the DCN31B DMUB variant (section 8.1)
};

// Section 1.1 by family and internal revision. `pci_device` tells DCN 2.0.1 (Cyan Skillfish) from the rest of the NV family. Unknown for a
// family or revision range the table does not list (for example the VI parts without a display engine).
[[nodiscard]] AmdDisplayIdentity amd_display_identify_by_family(uint16_t family, uint8_t internal_revision, uint16_t pci_device);
// The IP discovery table's DCE_HWIP entry (instance 0). The family and revision are still needed for the firmware choice of DCN 2.1 and 3.0
// (Renoir or Green Sardine, Sienna Cichlid or Navy Flounder). Unknown for a version the display driver does not list (AmdgpuCore.IpBlocks:
// 1.0.0 1.0.1 2.0.0 2.0.2 2.0.3 2.1.0 3.0.0 3.0.1 3.0.2 3.0.3 3.1.2 3.1.3 3.1.4 3.1.5 3.1.6 3.2.0 3.2.1 3.5.0 3.5.1 3.6.0 4.1.0 4.2.0 4.2.1
// 6.0.0; DCN 4.0.1 is reported as 4.1.0).
[[nodiscard]] AmdDisplayIdentity amd_display_identify_by_ip(uint8_t major, uint8_t minor, uint8_t revision, uint16_t family, uint8_t internal_revision,
                                                            uint16_t pci_device);

[[nodiscard]] bool amd_display_is_dcn(AmdDisplayVersion version);
[[nodiscard]] StringView amd_display_version_name(AmdDisplayVersion version);
// The register table of the companions that describes the version (several versions share one).
[[nodiscard]] AmdDisplayRegisterTable amd_display_register_table(AmdDisplayVersion version);

// Section 4: the segment bases of the display IP. DCE 6 to 11.2 have none (absolute dword addresses: every base 0). DCE 12 and DCN 1.0 to
// 3.1.x use the constant table (SEG3 and SEG4 are 0 on DCE 12, SEG4 is 0 on Navi 10); DCN 3.2 and later take them from IP discovery, and
// the defaults here are the values every shipping part has. DCN 6.0's SEG3 is in no source (DisplayCore.Dcn60.md section 19): its default
// is 0 and `known` is false for that segment, so it must come from IP discovery.
inline constexpr uint32_t kAmdDisplaySegments = 6;
struct AmdDisplaySegmentBases {
  uint32_t base[kAmdDisplaySegments] = {};
  bool known[kAmdDisplaySegments] = {};
};
[[nodiscard]] AmdDisplaySegmentBases amd_display_default_segments(const AmdDisplayIdentity& identity);

// What the part has (section 1.2, from the resource pools of DisplayCore.Tables.md section 1), with the quirk of display IP 2.0.3 applied
// (2 CRTCs, 2 HPD lines, 2 DIGs: section 16).
struct AmdDisplayResources {
  uint8_t otgs = 0, pipes = 0, opps = 0, stream_encoders = 0, plls = 0, hpds = 0, aux = 0, dscs = 0, dwbs = 0, audios = 0;
  uint8_t hpo_dp_stream = 0, hpo_dp_link = 0, hpo_frl = 0, mpc_3dluts = 0, usb4_dpia = 0, dig_link_encoders = 0;
};
[[nodiscard]] bool amd_display_resources(const AmdDisplayIdentity& identity, AmdDisplayResources* out);

// Section 8.1 / 8.3: which microcontroller the part has.
enum class AmdDisplayMicrocontroller : uint8_t { None, Dmcu, Dmcub };
[[nodiscard]] AmdDisplayMicrocontroller amd_display_microcontroller(const AmdDisplayIdentity& identity);
// The firmware file (relative name, linux-firmware style) of the DMCUB (section 8.1) or of a PSP-loaded DMCU (raven_dmcu.bin, navi12_dmcu.bin);
// empty when the part has none or its DMCU comes with the VBIOS.
[[nodiscard]] StringView amd_display_firmware_name(const AmdDisplayIdentity& identity);

}  // namespace hardware::amd_display
