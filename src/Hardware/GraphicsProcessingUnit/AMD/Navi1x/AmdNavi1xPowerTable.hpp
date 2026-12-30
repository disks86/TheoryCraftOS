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

// The inputs of the SMU 11 bring-up of docs/Hardware/AMD/Navi1x.md 15.6 that come from the video BIOS and from the chip's identity:
//   - the two video-BIOS data tables (powerplayinfo, SMU 11.0 format, and smc_dpm_info, Navi1x.Smu.md section 4 and
//     AtomBios.FirmwareTables.md), each cut to its declared size;
//   - the PPTable_t the driver uploads: the copy embedded in the power-play table with the board section (I2cControllers to the end of
//     BoardReserved) overwritten from smc_dpm_info (format 4, content 5 on Navi 10/14, 7 on Navi 12), and DebugOverrides gaining
//     DPM_OVERRIDE_DISABLE_DFLL_PLL_SHUTDOWN when GFXOFF is allowed;
//   - what the rest of the bring-up reads from the tables: the platform capabilities (AC/DC by GPIO, BACO, MACO), the software shutdown
//     temperature, the edge/hotspot/memory limits, the two PCIe link levels;
//   - the allowed-feature mask of 15.6 (items 1 to 5) and the BACO rule (a capability bit and the PX strap).
//
// Both tables are untrusted bytes: every field is read through bounds-checked views of the declared size; a table shorter than its
// structure, or of another revision, is refused and the output left untouched. Pure functions: no state, no allocation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSmuTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

enum class PowerTableError : uint8_t {
  kNone,
  kNoPowerPlay,          // the image has no powerplayinfo table (or its header leaves the image)
  kPowerPlayRevision,    // format revision other than SMU_11_0_TABLE_FORMAT_REVISION (12)
  kPowerPlayTruncated,   // declared size below smu_11_0_powerplay_table
  kNoDpmInfo,            // no smc_dpm_info table
  kDpmInfoRevision,      // not format 4 with the chip's content revision (5 or 7)
  kDpmInfoTruncated,     // declared size below the structure
  kBadArgument,          // Cyan Skillfish (no power-play table), or an output of the wrong size
};
const char* power_table_error_name(PowerTableError error);

// The two tables of the image, each exactly its declared size.
struct VbiosPowerTables {
  ConstByteView powerplay;
  uint8_t powerplay_frev = 0, powerplay_crev = 0;
  ConstByteView dpm_info;
  uint8_t dpm_info_frev = 0, dpm_info_crev = 0;
};
// Finds powerplayinfo (master data entry 15) and smc_dpm_info (entry 2) of an open atomfirmware image. kNoPowerPlay / kNoDpmInfo when an
// entry is absent or malformed.
[[nodiscard]] PowerTableError find_power_tables(const amd_atom::AmdAtomImage& image, VbiosPowerTables* out);

// The smc_dpm_info content revision 15.6 accepts on a chip (5 on Navi 10 and 14, 7 on Navi 12; 0 on Cyan Skillfish).
uint8_t dpm_info_content_revision(Chip chip);

struct PowerTableInfo {
  uint32_t platform_caps = 0;
  uint16_t software_shutdown_temp_c = 0;
  uint16_t edge_limit_c = 0, hotspot_limit_c = 0, memory_limit_c = 0;   // TedgeLimit, ThotspotLimit, TmemLimit of PPTable_t
  amd_fw::PcieLevel pcie[smu::constant::kNumLinkLevels];                // PcieGenSpeed[i], PcieLaneCount[i]
  bool debug_override_added = false;                                    // DISABLE_DFLL_PLL_SHUTDOWN was set for GFXOFF

  bool acdc_gpio() const { return (platform_caps & smu::powerplay::kPpPlatformCapHardwaredc) != 0; }
  constexpr bool baco_capable() const { return (platform_caps & (smu::powerplay::kPpPlatformCapBaco | smu::powerplay::kPpPlatformCapMaco)) != 0; }
};

// 15.6 "Power-play table": builds the PPTable_t to upload into `pptable` (exactly smu::pptable::kBytes) and reads `info`. Nothing is
// written on failure.
[[nodiscard]] PowerTableError build_pptable(Chip chip, const VbiosPowerTables& tables, bool gfxoff_allowed, ByteView pptable,
                                            PowerTableInfo* info);

// 15.6 item 4: "secure" is bit 19 of MP0_FW_INTF (SMN 0x030101C0), read through the MP0 public aperture (0x03800000).
inline constexpr uint32_t kMp0FwIntfSmn = 0x030101C0u, kMp0PublicAperture = 0x03800000u;
inline constexpr uint32_t kMp0FwIntfAddress = kMp0PublicAperture | kMp0FwIntfSmn;
inline constexpr uint32_t kMp0FwIntfSecure = 1u << 19;

struct AllowedFeatureInputs {
  const ChipInfo* chip = nullptr;
  amd_fw::PpFeatureMask user;     // the user's power-feature mask (ppfeature bits)
  bool gfxoff_allowed = true;     // the chip and PCI revision allow GFXOFF (section 16)
  bool uclk_dpm = true;           // memory-clock DPM is wanted
  bool secure = false;            // MP0_FW_INTF bit 19
  uint8_t revision = 0;           // the strap revision of 1.2
  bool acdc_gpio = false;         // the power-play table's HARDWAREDC capability
};
// 15.6 items 1 to 5 as a 64-bit mask of Navi1x.Smu.md section 2 bits.
uint64_t allowed_features(const AllowedFeatureInputs& in);

}  // namespace hardware::amd_navi1x
