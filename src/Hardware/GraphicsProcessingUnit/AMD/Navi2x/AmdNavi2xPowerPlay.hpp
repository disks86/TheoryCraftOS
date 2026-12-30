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

// The power-play table of the discrete GC 10.3 chips (MP1 11.0.7 to 11.0.13; FirmwarePspSmu.md 7.3 step 6, 8.8, 15.7; Navi1x.md "Power-play
// table", which Navi2x.md 15.6 follows):
//   - the source: the SMU firmware file's table whose ID is the VBIOS boot pptable ID (firmware_info 3.3+ pplib_pptable_id) when that ID is
//     not 0 and the function is not a virtual function, else the VBIOS powerplayinfo data table;
//   - the container (smu_11_0_7_powerplay_table, format revision 15) around the firmware's PPTable: its platform caps, thermal controller
//     type and software shutdown temperature, and the offset of the embedded PPTable (the container's table_size field);
//   - the PPTable copied out (PPTable_t on 11.0.7 / 11.0.11 / 11.0.12, PPTable_beige_goby_t on 11.0.13, layouts of the
//     FirmwarePspSmu.TablesSmu9to12.md companion, generated into AmdNavi2xPowerPlayLayouts.hpp) and its board section overlaid from the
//     VBIOS smc_dpm_info table 4.9 (from I2cControllers to the end of BoardReserved);
//   - the SMU start inputs: the table to upload, the AC/DC GPIO flag (platform cap HARDWAREDC), and the thermal range of 15.7 (minimum
//     -273 C, i.e. no lower limit, and the software shutdown temperature).
// The container's field positions are not in any document (the Navi1x one is SMU 11.0's, which differs): they are facts of the reference
// driver's smu_v11_0_7_pptable.h, listed as an open gap in the status file.
//
// Every input is untrusted: the views are bounds-checked, every size and offset is checked before use, and a table that breaks a rule is
// refused with the rule's error.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPowerPlayLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi2x {

namespace ppcontainer {
inline constexpr uint8_t kFormatRevision = 15;          // header.format_revision of smu_11_0_7_powerplay_table
inline constexpr uint32_t kTableSizeOffset = 0x05;      // u16: the offset of smc_pptable from the table start
inline constexpr uint32_t kPlatformCapsOffset = 0x11;   // u32
inline constexpr uint32_t kThermalControllerOffset = 0x15;   // u8
inline constexpr uint32_t kShutdownTempOffset = 0x1C;   // u16 software_shutdown_temp, degrees C
inline constexpr uint32_t kFixedBytes = 0x2E;           // the fields up to reserve[8]; smc_pptable cannot start before this
inline constexpr uint32_t kCapHardwareDc = 0x4, kCapBaco = 0x8, kCapMaco = 0x10;
}  // namespace ppcontainer

enum class PowerPlaySource : uint8_t { kNone, kVbios, kSmuFirmware };

enum class PowerPlayError : uint8_t {
  kNone,
  kNotDiscrete,     // an MP1 version without a power-play table of this kind (the APUs' firmware owns its tables)
  kNoTable,         // the VBIOS has no powerplayinfo table (or no image), or the SMU file has no table with the pptable ID
  kTruncated,       // the container is shorter than its fixed fields or than table_size plus the PPTable
  kBadRevision,     // the container's format revision is not 15
  kBadLayout,       // table_size points inside the fixed fields
  kBadThermal,      // a software shutdown temperature of 0 (it would turn the system off at once on the first THM interrupt)
  kNoDpmInfo,       // the VBIOS has no smc_dpm_info table
  kBadDpmInfo,      // smc_dpm_info is not revision 4.9 or is shorter than its structure
  kOutOfMemory,
};
const char* power_play_error_name(PowerPlayError error);

struct PowerPlayFacts {
  uint32_t platform_caps = 0;
  uint8_t thermal_controller_type = 0;
  uint16_t software_shutdown_c = 0;
  uint16_t temperature_limit[pplayout::kSiennaCichlid.temperature_count] = {};   // PPTable TemperatureLimit (edge, hotspot, ...)
  bool acdc_gpio() const { return (platform_caps & ppcontainer::kCapHardwareDc) != 0; }
  bool baco() const { return (platform_caps & ppcontainer::kCapBaco) != 0; }
  bool maco() const { return (platform_caps & ppcontainer::kCapMaco) != 0; }
};

// The PPTable layout of an MP1 version; nullptr when the version has no such table.
const pplayout::PpTableLayout* pptable_layout(IpVersion mp1);

class AmdNavi2xPowerPlay {
 public:
  explicit AmdNavi2xPowerPlay(allocators::IAllocator& allocator) : table_(allocator) {}

  // From the parts: `container` the whole smu_11_0_7_powerplay_table, `dpm_info` the whole smc_dpm_info data table (header included).
  [[nodiscard]] PowerPlayError build(ConstByteView container, ConstByteView dpm_info, IpVersion mp1, PowerPlaySource source);
  // The source rule of FirmwarePspSmu 7.3 step 6 / 8.8 over an opened VBIOS image and the SMU firmware file (may be empty).
  [[nodiscard]] PowerPlayError build_from(const amd_atom::AmdAtomImage& vbios, uint32_t pptable_id, ConstByteView smc_file,
                                          bool virtual_function, IpVersion mp1);

  bool ready() const { return source_ != PowerPlaySource::kNone; }
  PowerPlaySource source() const { return source_; }
  ConstByteView pptable() const { return table_.view(); }
  const PowerPlayFacts& facts() const { return facts_; }
  // What the SMU bring-up takes from the table; the view stays valid while this object lives and is not rebuilt.
  SmuStartInputs smu_inputs() const;
  void clear();

 private:
  ByteBuffer table_;
  PowerPlayFacts facts_;
  PowerPlaySource source_ = PowerPlaySource::kNone;
};

}  // namespace hardware::amd_navi2x
