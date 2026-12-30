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

// The VBIOS half of the Fermi display (docs/Hardware/Nvidia/NVC0Fermi.md section 12: "the I2C/AUX channels used for EDID are covered in
// DisplayEvo.md and VideoBios.md (DCB, scripts)"). NvFermiDisplayBios is the INvEvoBios that the DisplayEvo unit asks the family unit
// for (DisplayEvo.md 12.3, 12.5, 12.7.4, 12.10, 12.13); it answers from the tables NvFermiVbios parsed (VideoBios.md section 6: DCB, CCB,
// GPIO and connector tables) and the display tables it parses itself (VideoBios.md section 12: IED table of BIT 'U', DP table of BIT 'd',
// LVDS table of BIT 'L', DAC load values of BIT 'i' +13, PLL limits of BIT 'C'), and it runs their scripts with the VideoBios unit's
// interpreter in the same environment DEVINIT uses (nvf_devinit: the Fermi GPIO generation of 15.7, the bit-banged CCB buses).
//
//   - DCB outputs in table order with the unused entries (type 0xf) left out, so that an output's index is one number for the display
//     device, the IED and DP lookups and the scripts. A DP output is eDP when its connector table entry has type 0x47.
//   - IED scripts (VideoBios.md "Matching", the mode-set rule): Init, OffInt1 and OffInt2 are the output entry's scripts 0, 1 and 2;
//     OnInt2 and OnInt3 take the configuration with the OR protocol and exactly the wanted flags, then its clock-compare list 0 / 1 with
//     the strict "below the clock" rule. A null script, a null list or no list entry runs nothing.
//   - VPLLs: head h's PLL is limits type 0x80 + h (the fall-back limits only for a board without a limits table), programmed with the
//     sequence of 7.2 and the fractional-N search of 15.3 (nvf_vpll_set). GT215-style display has two heads (section 12: "the head mask
//     is fixed at 2 heads"), GF119-style display up to four.
//   - LVDS: the record the flat-panel strap selects (PEXTDEV_BOOT_0 0x101000 bits 27:24, VideoBios.md: "NV50 - Kepler") in a version
//     0x30 or 0x40 table, with the table's dual-link transition clock.
//   - DP: the output entry by its key, scripts 0 - 4, the link-compare list (version below 0x30: {u16 rate in 10 kHz, u16 script}; 0x30
//     and later: {u8 bw, u16 script}; walked over at most the four DP link rates) and the drive level of a clamped request. Script 0 as a
//     rate list is GA100's: never on Fermi.
//
// Status mapping: a missing table or entry is NotFound; a table or script the image gets wrong (truncated, unknown opcode, bad operand,
// a loop) is BadArgument; an opcode that needs a service the board lacks is Unsupported; a GPU answering all-ones is DeviceLost.
//
// Not synchronized: the display device calls it under its own mutex. `vbios` must stay loaded and outlive the object; a VBIOS that was
// not loaded gives a board without outputs.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfFlatPanelStrap = 0x101000;   // PEXTDEV_BOOT_0, bits 27:24 the flat-panel strap
inline constexpr uint32_t kNvfDpLinkRates = 4;             // the walk bound of a link-compare list (VideoBios.md)

// The heads of the chip's display style (section 12).
constexpr uint32_t nvf_display_heads(NvFermiDisplayStyle style) { return style == NvFermiDisplayStyle::Gt215 ? 2u : 4u; }

class NvFermiDisplayBios final : public nv_evo::INvEvoBios {
 public:
  NvFermiDisplayBios(const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiVbios& vbios);
  NvFermiDisplayBios(const NvFermiDisplayBios&) = delete;
  NvFermiDisplayBios& operator=(const NvFermiDisplayBios&) = delete;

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

  // The hot-plug pin (HPD index 0 - 6, NvEvoHotplug::watch) of DCB connector `connector`, from the connector table; nothing when the
  // connector has none (it is looked at on refresh only).
  [[nodiscard]] Optional<uint32_t> hotplug_index(uint8_t connector) const;

  // For the owner and the tests.
  uint32_t heads() const { return heads_; }
  bool has_ied_table() const { return has_ied_; }
  bool has_dp_table() const { return has_dp_; }
  bool has_lvds_table() const { return has_lvds_; }
  // The last script run and how many ran.
  const nv_vbios::NvVbiosScriptResult& last_script() const { return last_; }
  uint32_t scripts_run() const { return scripts_run_; }
  // The VideoBios DCB entry behind display output `index` (null past the end).
  const nv_vbios::NvVbiosDcbOutput* vbios_output(uint32_t index) const;
  // The coefficients the last successful set_vpll() programmed.
  const nv_vbios::NvVbiosPllCoefficients& last_vpll() const { return last_vpll_; }

 private:
  [[nodiscard]] nv_evo::NvEvoStatus run(uint16_t script, const nv_vbios::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link);
  [[nodiscard]] nv_evo::NvEvoStatus find_dp(const nv_evo::NvEvoDpOutputKey& key, nv_vbios::NvVbiosDpOutput& out) const;
  [[nodiscard]] bool find_vpll(uint32_t head, nv_vbios::NvVbiosPllLimits& out) const;

  NvFermiChip chip_;
  driver::IRegisterSpace& bar0_;
  const NvFermiVbios& vbios_;
  uint32_t heads_;
  uint8_t map_[nv_vbios::NvVbiosDcb::kMaxOutputs] = {};   // display output index -> VideoBios DCB list index
  uint32_t count_ = 0;
  nv_vbios::NvVbiosIedTable ied_;
  nv_vbios::NvVbiosDpTable dp_;
  nv_vbios::NvVbiosLvdsTable lvds_;
  nv_vbios::NvVbiosDacLoad dac_;
  bool has_ied_ = false, has_dp_ = false, has_lvds_ = false;
  // The script services (as nvf_devinit's): kept here because the interpreter's environment points at them.
  nv_vbios::NvVbiosVga vga_;
  nv_vbios::NvVbiosGpio gpio_;
  nv_vbios::NvVbiosCcbTable empty_ccb_;
  // Held by value inside final boxes: Optional destroys its value through the static type, and both classes are polymorphic without a
  // virtual destructor (a box has no virtual functions, so its destructor names the member's exactly).
  struct HostBox final {
    nv_vbios::NvVbiosBitBangScriptHost host;
  };
  struct InterpreterBox final {
    nv_vbios::NvVbiosScriptInterpreter interpreter;
  };
  Optional<HostBox> host_;
  Optional<InterpreterBox> interpreter_;
  nv_vbios::NvVbiosScriptResult last_;
  uint32_t scripts_run_ = 0;
  nv_vbios::NvVbiosPllCoefficients last_vpll_;
};

}  // namespace hardware::nv_fermi
