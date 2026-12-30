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

// The display side of a Maxwell / Pascal VBIOS (docs/Hardware/Nvidia/MaxwellPascal.md 12: the display is DisplayEvo.md's; DisplayEvo.md
// 12.3, 12.5, 12.7.4, 12.10, 12.13 and VideoBios.md "DCB", "GPIO table", "I2C (CCB) table", "Connector table", "Display (IED) output
// table", "DisplayPort table", "DAC load detection", "PLL limits table", "Programming the PLLs", "Legacy flat-panel tables").
//
// NvMaxwellDisplayBios is the INvEvoBios the DisplayEvo unit asks for. It answers from the tables NvMaxwellVbios parsed (DCB, CCB, GPIO,
// connectors) and the display tables it parses itself (BIT 'U' IED, BIT 'd' DP, BIT 'L' LVDS, BIT 'i' / 'A' DAC load), and runs the
// scripts with the VideoBios unit's interpreter (NvMaxwellScripts, given the DP table so the DP-flag conditions work):
//
//   - DCB outputs in table order with unused entries (type 0xf) left out, so that one index names an output for DisplayEvo, the IED and DP
//     lookups and the scripts. A DP output is eDP when its connector table entry has type 0x47.
//   - GPIO and CCB entries decoded to DisplayEvo's fields (CCB 4.0 types 5 and 6 with the shared port, 4.1 the PMGR form, which GM200+
//     boards use: MaxwellPascal.md 12 "eight DP AUX channels").
//   - IED scripts ("Matching", the mode-set rule): Init, OffInt1 and OffInt2 are the output entry's scripts 0, 1 and 2; OnInt2 and OnInt3
//     take the configuration with the OR protocol and the flags, then the clock-compare list 0 / 1 entry below the clock. A null script,
//     list or entry runs nothing.
//   - VPLL h (four heads on GM107..GP108): limits of type 0x80 + h (BIT 'C', the fall-back limits when the board has no table), written as
//     VideoBios.md "Programming the PLLs" gives for GF100 to GP10x.
//   - LVDS: the panel record the flat-panel strap names in the BIT 'L' table (versions 0x30 / 0x40). On GM10x and later the strap is
//     0x001800 bits 3:0 (VideoBios.md 3, "Flat-panel strap"), not the NV50 - Kepler 0x101000 bits 27:24.
//   - DP: the output entry by its key, scripts 0 - 4, the link-compare list (below version 0x30 {u16 rate in 10 kHz, u16 script}; 0x30 on
//     {u8 bw, u16 script}; at most four entries), the drive level of a clamped request. Script 0 as a rate list is GA100's: never here.
//
// Status mapping: a table entry that is not there is NotFound; a table or script the image gets wrong (truncated, unknown opcode, bad
// operand, a loop) BadArgument; an opcode needing a service the board lacks Unsupported; a GPU that reads all-ones after a failed script
// DeviceLost.
//
// Not synchronized: the display device calls it under its own mutex, from one thread at a time. The VBIOS must stay loaded and alive.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kNvMaxwellFlatPanelStrap = 0x001800;   // GM10x+: bits 3:0 the flat-panel strap (VideoBios.md 3)
inline constexpr uint32_t kNvMaxwellDpLinkRates = 4;              // the walk bound of a link-compare list (four DP link rates)
inline constexpr uint32_t kNvMaxwellDisplayHeads = 4;             // VPLL0 - VPLL3

class NvMaxwellDisplayBios final : public nv_evo::INvEvoBios {
 public:
  // `vbios` must be loaded (an unloaded one gives a board without outputs) and outlive the object.
  NvMaxwellDisplayBios(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellVbios& vbios);
  NvMaxwellDisplayBios(const NvMaxwellDisplayBios&) = delete;
  NvMaxwellDisplayBios& operator=(const NvMaxwellDisplayBios&) = delete;

  uint32_t gpio_count() const override;
  [[nodiscard]] bool gpio_entry(uint32_t index, nv_evo::NvEvoGpioEntry& out) const override;
  [[nodiscard]] bool ccb_entry(uint32_t index, nv_evo::NvEvoCcbEntry& out) const override;
  uint8_t ccb_primary() const override;
  uint8_t ccb_secondary() const override;
  uint32_t dcb_output_count() const override { return count_; }
  [[nodiscard]] bool dcb_output(uint32_t index, nv_evo::NvEvoDcbOutput& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_ied_script(const nv_evo::NvEvoIedRequest& request) override;
  [[nodiscard]] nv_evo::NvEvoStatus set_vpll(uint32_t head, uint32_t khz) override;
  [[nodiscard]] bool vpll_limits(uint32_t head, nv_evo::NvEvoPllLimits& out) const override;
  [[nodiscard]] bool lvds_panel(nv_evo::NvEvoPanelInfo& out) const override;
  uint32_t dac_load_value() const override { return dac_.present ? dac_.dac_value : 0; }
  uint32_t tv_dac_load_value() const override { return dac_.present ? dac_.tv_dac_value : 0; }
  [[nodiscard]] nv_evo::NvEvoStatus dp_info(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpInfo& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_dp_script(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpScript script) override;
  [[nodiscard]] bool dp_list_entry(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpList list, uint32_t index,
                                   nv_evo::NvEvoDpListEntry& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_script_at(const nv_evo::NvEvoDpOutputKey& key, uint16_t script) override;
  [[nodiscard]] bool dp_drive_level(const nv_evo::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                    nv_evo::NvEvoDpDriveLevel& out) const override;

  // For the owner and the tests.
  bool has_ied_table() const { return has_ied_; }
  bool has_dp_table() const { return has_dp_; }
  bool has_lvds_table() const { return has_lvds_; }
  const nv_vbios::NvVbiosScriptResult& last_script() const { return last_; }
  uint32_t scripts_run() const { return scripts_run_; }
  // The VideoBios DCB entry behind DisplayEvo output `index` (null past the end).
  const nv_vbios::NvVbiosDcbOutput* vbios_output(uint32_t index) const;
  // The hot-plug index (0 to 6: DisplayEvo.md 12.13.2) of connector table entry `connector`: its lowest hot-plug bit (VideoBios.md
  // "Connector table" bits 0 - 6 = hot-plug A - G). Empty without a connector table, for a missing or skipped entry or one without a pin.
  Optional<uint32_t> hotplug_index(uint8_t connector) const;

 private:
  [[nodiscard]] nv_evo::NvEvoStatus run(uint16_t script, const nv_vbios::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link);
  [[nodiscard]] nv_evo::NvEvoStatus find_dp(const nv_evo::NvEvoDpOutputKey& key, nv_vbios::NvVbiosDpOutput& out) const;

  NvMaxwellChip chip_;
  driver::IRegisterSpace& bar0_;
  const NvMaxwellVbios& vbios_;
  uint8_t map_[nv_vbios::NvVbiosDcb::kMaxOutputs] = {};   // DisplayEvo output index -> VideoBios DCB list index
  uint32_t count_ = 0;
  nv_vbios::NvVbiosIedTable ied_;
  nv_vbios::NvVbiosDpTable dp_;
  nv_vbios::NvVbiosLvdsTable lvds_;
  nv_vbios::NvVbiosDacLoad dac_;
  bool has_ied_ = false, has_dp_ = false, has_lvds_ = false;
  Optional<NvMaxwellScripts> scripts_;   // made after dp_ is parsed (its environment points at it)
  nv_vbios::NvVbiosScriptResult last_;
  uint32_t scripts_run_ = 0;
};

}  // namespace hardware::nv_maxwell
