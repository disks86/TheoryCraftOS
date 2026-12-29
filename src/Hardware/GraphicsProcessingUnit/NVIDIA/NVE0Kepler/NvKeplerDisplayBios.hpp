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

// The display side of the Kepler VBIOS (NVE0Kepler.md 12: "the full description ... is in DisplayEvo.md"; DisplayEvo.md 12.3, 12.5,
// 12.7.4, 12.10, 12.13 and VideoBios.md section 6 "DCB", "GPIO table", "I2C (CCB) table", "Connector table", section 12 "Display (IED)
// output table", "DisplayPort table", "DAC load detection", "PLL limits table", "Programming the PLLs", "Legacy flat-panel tables").
//
// NvKeplerDisplayBios is the INvEvoBios the DisplayEvo unit asks for: it answers from the tables NvKeplerVbios parsed and runs the
// scripts with the VideoBios unit's interpreter (NvKeplerScripts, with the DP table so that the DP-flag conditions work).
//
//   - DCB outputs in table order, unused entries (type 0xf) left out, so that an output's index is the same for the DisplayEvo unit, the
//     IED and DP lookups and the scripts. A DP output is eDP when its connector table entry has type 0x47.
//   - GPIO and CCB entries decoded to DisplayEvo's fields (CCB 4.0: types 5 and 6 with the shared port; 4.1: the PMGR form).
//   - IED scripts (VideoBios.md "Matching", the mode-set rule): Init, OffInt1 and OffInt2 are the output entry's scripts 0, 1 and 2;
//     OnInt2 and OnInt3 take the first configuration with the OR protocol (or 0xff) and exactly the wanted flags, then the first entry of
//     its clock-compare list 0 / 1 strictly below the SOR clock. A null script or list, or no list entry, runs nothing.
//   - VPLL h: limits of type 0x80 + h (BIT 'C'; the fall-back limits when the board has no table), GT215-style fractional search,
//     programmed with the GF100 - GP10x writes (+0x0c |= 0x100, +4 = P << 16 | N << 8 | M, +0x10 = fN << 16).
//   - LVDS: the panel record of the flat-panel strap (0x101000 bits 27:24 on NV50 - Kepler) in the BIT 'L' table (versions 0x30/0x40:
//     record bit 0 dual link, bit 1 24-bit) and the table's dual-link transition clock.
//   - DP: the output entry by its key, scripts 0 - 4, the link-compare list (version below 0x30: {u16 rate in 10 kHz, u16 script};
//     0x30 and later: {u8 bw, u16 script}; at most four entries, as there are four DP link rates and no terminator), and the drive level
//     of a clamped request. Script 0 read as a rate list is GA100's and does not exist on Kepler.
//
// Status mapping: a table entry that is not there is NotFound; a table or script the image does not describe correctly (truncated,
// unknown opcode, bad operand, a loop) is BadArgument, as the DisplayEvo unit has no firmware status; an opcode needing a service the
// board lacks is Unsupported; a GPU that answers all ones after a failed script is DeviceLost.
//
// Not synchronized: the display device calls it under its own mutex, from one thread at a time. The VBIOS must stay loaded and alive.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerFlatPanelStrap = 0x101000;   // PEXTDEV_BOOT_0: bits 27:24 the flat-panel strap (NV50 - Kepler)
inline constexpr uint32_t kNvKeplerDpLinkRates = 4;              // the walk bound of a link-compare list (VideoBios.md)

class NvKeplerDisplayBios final : public nv_evo::INvEvoBios {
 public:
  // `vbios` must be loaded (an unloaded one gives a board without outputs) and outlive the object.
  NvKeplerDisplayBios(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerVbios& vbios);
  NvKeplerDisplayBios(const NvKeplerDisplayBios&) = delete;
  NvKeplerDisplayBios& operator=(const NvKeplerDisplayBios&) = delete;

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
  // The last script run, and how many ran.
  const nv_vbios::NvVbiosScriptResult& last_script() const { return last_; }
  uint32_t scripts_run() const { return scripts_run_; }
  // The VideoBios DCB entry behind DisplayEvo output `index` (null past the end).
  const nv_vbios::NvVbiosDcbOutput* vbios_output(uint32_t index) const;
  // The hot-plug index (0 to 6, DisplayEvo.md 12.13.2: GPIO functions 0x07, 0x08, 0x51, 0x52, 0x5e, 0x5f, 0x60) of connector table entry
  // `connector`: its lowest hot-plug bit (VideoBios.md "Connector table": bits 0 - 6 = hot-plug A - G). Empty when the board has no
  // connector table, the entry is missing or skipped, or it has no hot-plug pin.
  Optional<uint32_t> hotplug_index(uint8_t connector) const;

 private:
  [[nodiscard]] nv_evo::NvEvoStatus run(uint16_t script, const nv_vbios::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link);
  [[nodiscard]] nv_evo::NvEvoStatus find_dp(const nv_evo::NvEvoDpOutputKey& key, nv_vbios::NvVbiosDpOutput& out) const;

  NvKeplerChip chip_;
  driver::IRegisterSpace& bar0_;
  const NvKeplerVbios& vbios_;
  uint8_t map_[nv_vbios::NvVbiosDcb::kMaxOutputs] = {};   // DisplayEvo output index -> VideoBios DCB list index
  uint32_t count_ = 0;
  nv_vbios::NvVbiosIedTable ied_;
  nv_vbios::NvVbiosDpTable dp_;
  nv_vbios::NvVbiosLvdsTable lvds_;
  nv_vbios::NvVbiosDacLoad dac_;
  bool has_ied_ = false, has_dp_ = false, has_lvds_ = false;
  Optional<NvKeplerScripts> scripts_;   // made after dp_ is parsed (its environment points at it)
  nv_vbios::NvVbiosScriptResult last_;
  uint32_t scripts_run_ = 0;
};

}  // namespace hardware::nv_kepler
