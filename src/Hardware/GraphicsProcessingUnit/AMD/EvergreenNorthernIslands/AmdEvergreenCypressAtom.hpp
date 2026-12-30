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

// The BIOS side of the Cypress DPM (AmdEvergreenCypressDpm.hpp):
//
//   - AmdEvergreenCypressAtom: IAmdEvergreenCypressAtom over RadeonKmsCore's ATOM runner (ComputeMemoryEnginePLL in its V3 engine and
//     V5 memory forms, DynamicMemorySettings for the engine DRAM timings and the AC timings of a memory clock) and the AtomBios unit's
//     ASIC_InternalSS_Info lookup;
//   - cy_read_vram_module: the module of VRAM_Info 1.4 (ATOM_VRAM_INFO_V4, ATOM_VRAM_MODULE_V4) that BIOS_SCRATCH_4 selects, its memory
//     type and the memory-clock ranges of its timing entries (the dynamic AC timing ranges), bounds-checked against the table;
//   - cy_board_from_bios / cy_state_from_power_state: the CyBoard and CyState values from the BIOS and the PowerPlay states of
//     AmdEvergreenPowerStates.
//
// The image is untrusted: every read goes through AmdAtomImage's bounds-checked reader and stays inside the table's declared size.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"

namespace hardware::amd_evergreen {

namespace cy_atom {
inline constexpr uint32_t kMemoryPllParam = 1, kEnginePllParam = 2;   // COMPUTE_MEMORY_PLL_PARAM / COMPUTE_ENGINE_PLL_PARAM
inline constexpr uint32_t kClockMask = 0x00FFFFFF;                   // SET_CLOCK_FREQ_MASK
// ComputeMemoryEnginePLL V3 / V5 (8 bytes): the clock parameters (out: usFbDivFrac at 0, usFbDiv at 2), ucRefDiv, ucPostDiv, ucCntlFlag
// (V5 in: ucInputFlag).
inline constexpr uint32_t kPllArgsBytes = 8, kPllRefDiv = 4, kPllPostDiv = 5, kPllFlags = 6;
inline constexpr uint8_t kFlagPostDivEn = 0x01, kFlagMpllVcoMode = 0x02, kFlagFractionDisable = 0x04, kInputStrobeModeEn = 0x01;
// DynamicMemorySettings: SET_ENGINE_CLOCK_PS_ALLOCATION / SET_MEMORY_CLOCK_PS_ALLOCATION (12 bytes).
inline constexpr uint32_t kDynamicMemoryArgsBytes = 12;
// VRAM_Info 1.4 (ATOM_VRAM_INFO_V4) and ATOM_VRAM_MODULE_V4.
inline constexpr uint32_t kVramModuleCount = 0x13, kVramModules = 0x14;
inline constexpr uint32_t kModuleSize = 0x04, kModuleMemoryType = 0x0B, kModuleTimings = 0x20;
inline constexpr uint32_t kTimingBytes = 24, kTimingBytesGddr5 = 36;   // ATOM_MEMORY_TIMING_FORMAT / _V2
inline constexpr uint8_t kMemoryTypeMask = 0xF0;
// The leakage flag the Evergreen tables use for "the board's maximum VDDC" (rv7xx clock info).
inline constexpr uint16_t kMaxVddcFlag = 0xFF01;
}  // namespace cy_atom

class AmdEvergreenCypressAtom final : public IAmdEvergreenCypressAtom {
 public:
  // `firmware_capability`: FirmwareInfo's usFirmwareCapability (the internal SS lookup honours its engine / memory SS bits).
  AmdEvergreenCypressAtom(amd_radeon::IAmdRadeonAtomRunner& runner, const amd_atom::AmdAtomImage& image, uint32_t firmware_capability)
      : runner_(runner), image_(image), capability_(firmware_capability) {}

  [[nodiscard]] bool engine_dividers(uint32_t sclk_10khz, CyDividers* out) override;
  [[nodiscard]] bool memory_dividers(uint32_t mclk_10khz, bool strobe_mode, CyDividers* out) override;
  [[nodiscard]] bool engine_spread(uint32_t vco_10khz, CySpread* out) override;
  [[nodiscard]] bool memory_spread(uint32_t vco_10khz, CySpread* out) override;
  [[nodiscard]] bool set_engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) override;
  [[nodiscard]] bool set_ac_timing(uint32_t mclk_10khz) override;
  amd_radeon::AtomCall last_call() const { return last_; }

 private:
  [[nodiscard]] bool dividers(uint32_t type, uint32_t clock, bool strobe_mode, CyDividers* out);
  [[nodiscard]] bool spread(amd_atom::AtomSsClock id, uint32_t vco, CySpread* out);

  amd_radeon::IAmdRadeonAtomRunner& runner_;
  const amd_atom::AmdAtomImage& image_;
  uint32_t capability_;
  amd_radeon::AtomCall last_ = amd_radeon::AtomCall::Ok;
};

// ---------------------------------------------------------------------------------------------------------------------------------
// VRAM_Info 1.4.

struct CyVramModule {
  uint8_t memory_type = 0;   // ucMemoryType & 0xF0
  uint32_t range_count = 0;
  uint32_t ranges[cy_dpm::kMaxMcRanges] = {};   // ulClkRange of each timing entry (10 kHz), up to the first 0
};
enum class CyVramStatus : uint8_t {
  Ok,
  NoTable,       // the image has no VRAM_Info
  BadRevision,   // not frev 1 crev 4 (1.3 is the R6xx form the Cypress DPM does not use; 2.x is the Northern Islands form)
  BadModule,     // the module index is not below ucNumOfVRAMModule
  Malformed,     // a module of size 0 or smaller than its header, a module or timing entry past the table, more than 16 entries
};
const char* cy_vram_status_name(CyVramStatus status);
// The module `module_index` (BIOS_SCRATCH_4 bits 23:16). The modules are walked by usModuleSize; the timing entries are 36 bytes on
// GDDR5 boards and 24 bytes otherwise; the count is (usModuleSize - 0x20) / entry size, and the ranges stop at the first entry of 0.
[[nodiscard]] CyVramStatus cy_read_vram_module(const amd_atom::AmdAtomImage& image, uint32_t module_index, bool gddr5, CyVramModule* out);
// BIOS_SCRATCH_4 bits 23:16.
inline uint32_t cy_memory_module_index(uint32_t bios_scratch4) { return (bios_scratch4 >> 16) & 0xFF; }

// ---------------------------------------------------------------------------------------------------------------------------------
// The board and the states.

struct CyBiosInputs {
  uint32_t spll_reference_10khz = 0, mpll_reference_10khz = 0;   // the device's engine and memory PLL references
  uint32_t firmware_capability = 0;
  uint32_t bios_scratch4 = 0;                                     // for the memory module index
  bool gddr5 = false;                                             // MC_SEQ_MISC0 memory type 5
  uint16_t max_vddc_mv = 0;                                       // GetVoltageInfo's maximum VDDC (0: unknown)
};
enum class CyBoardStatus : uint8_t {
  Ok,
  NoReference,     // an engine or memory PLL reference of 0
  BadVoltage,      // a voltage object or GPIO LUT that does not read
  BadPowerTable,   // the PowerPlay table did not give states (the Cypress DPM needs them)
};
const char* cy_board_status_name(CyBoardStatus status);
// The voltage tables (GPIO LUT objects of VDDC and VDDCI; MVDDC GPIO control), the internal SS presence (an entry for clock 0), the
// memory type and the memory-clock ranges (a VRAM_Info failure turns dynamic AC timing off, the ranges are then 0), and from the power
// table the platform caps, response times, thermal controller, the ACPI state's low level, and the VDDC range of every level that is
// millivolts.
[[nodiscard]] CyBoardStatus cy_board_from_bios(const amd_atom::AmdAtomImage& image, const CyBiosInputs& inputs, const PowerStateTable& table,
                                               CyBoard* board);
// A PowerPlay state as the three levels: modes 0, 1, 2 are low, medium, high; a state with fewer modes repeats its last mode in the higher
// levels. Voltage flag 0xFF01 becomes `max_vddc_mv`; another flag, or 0xFF01 without a maximum, is false (a voltage the DPM cannot set).
[[nodiscard]] bool cy_state_from_power_state(const PowerState& state, uint16_t max_vddc_mv, CyState* out);

}  // namespace hardware::amd_evergreen
