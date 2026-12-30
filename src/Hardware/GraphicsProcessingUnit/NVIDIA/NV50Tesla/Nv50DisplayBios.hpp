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

// The display side of an NV50-family VBIOS (docs/Hardware/Nvidia/NV50Tesla.md 12: "the VBIOS output scripts (see also VideoBios.md)";
// DisplayEvo.md 12.3, 12.5, 12.7.4, 12.10, 12.13; VideoBios.md section 6 "DCB", "GPIO table", "I2C (CCB) table", "Connector table",
// section 12 "Display (IED) output table", "DisplayPort table", "DAC load detection", "PLL limits table", "Legacy flat-panel tables").
//
// Nv50DisplayBios is the INvEvoBios the DisplayEvo unit asks for. It answers from the tables Nv50Vbios read (C1) and runs the scripts with
// the VideoBios unit's interpreter, the same environment devinit uses (C2) plus the DP table for the DP-flag conditions:
//
//   - DCB outputs in table order, unused entries (type 0xf) left out, so that an output's index is the same for the DisplayEvo unit, the
//     IED and DP lookups and the scripts. A DP output (G94 and later) is eDP when its connector table entry has type 0x47.
//   - GPIO and CCB entries in DisplayEvo's fields (CCB types 0, 5 and 6 on this family: the NV04-style pads and the NVIO bit-bang and AUX
//     ports, 12 of NV50Tesla.md).
//   - IED scripts (VideoBios.md "Matching", the mode-set rule): Init, OffInt1 and OffInt2 are the output entry's scripts 0, 1 and 2; OnInt2
//     and OnInt3 take the first configuration with the OR protocol and exactly the wanted flags, then the first entry of its clock-compare
//     list 0 / 1 strictly below the SOR clock. A null script, list or entry runs nothing.
//   - VPLL h (heads 0 and 1): limits of type 0x80 + h (BIT 'C', or the fall-back limits of a board without a table), programmed by the
//     VideoBios unit: the two-stage PLL at 0x614100 + h x 0x800 on G80-G98 and MCP7x, the fractional one on the GT215 family and MCP89.
//   - LVDS: the panel record of the flat-panel strap (0x101000 bits 27:24) in the BIT 'L' table (the BMP form 0x0a with the BMP, 0x30 and
//     0x40: record bit 0 dual link, bit 1 24-bit) and the table's dual-link transition clock.
//   - DP: the output entry by its key, scripts 0 - 4, the link-compare list (version below 0x30: {u16 rate in 10 kHz, u16 script}; 0x30 and
//     later: {u8 bw, u16 script}; at most four entries), and the drive level of a clamped request. Script 0 is never a rate list here (a
//     GA100 form).
//
// Status mapping: an entry that is not there is NotFound; a table or script the image does not describe correctly is BadArgument (the
// DisplayEvo unit has no firmware status); an opcode that needs a service the board lacks is Unsupported; a GPU that answers all ones
// after a failed script is DeviceLost.
//
// Not synchronized: the display device calls it under its own mutex, one thread at a time. The Nv50Vbios must stay loaded and alive.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kNv50FlatPanelStrap = 0x101000;   // bits 27:24: the flat-panel strap
inline constexpr uint32_t kNv50DpLinkRates = 4;              // the walk bound of a link-compare list (VideoBios.md)
inline constexpr uint32_t kNv50DisplayHeads = 2;             // EVO1: two heads (DisplayEvo.md 1.3)

class Nv50DisplayBios final : public nv_evo::INvEvoBios {
 public:
  // `vbios` should be loaded (an unloaded one gives a board without outputs) and must outlive the object.
  Nv50DisplayBios(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv50Vbios& vbios);
  Nv50DisplayBios(const Nv50DisplayBios&) = delete;
  Nv50DisplayBios& operator=(const Nv50DisplayBios&) = delete;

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
  // The hot-plug index (0 to 6: GPIO functions 0x07, 0x08, 0x51, 0x52, 0x5e, 0x5f, 0x60, DisplayEvo.md 12.13.2) of connector table entry
  // `connector`: its lowest hot-plug bit (bits 0 - 6 = hot-plug A - G). Empty without a connector table, an entry, or a hot-plug pin.
  Optional<uint32_t> hotplug_index(uint8_t connector) const;

 private:
  [[nodiscard]] nv_evo::NvEvoStatus run(uint16_t script, const nv_vbios::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link);
  [[nodiscard]] nv_evo::NvEvoStatus find_dp(const nv_evo::NvEvoDpOutputKey& key, nv_vbios::NvVbiosDpOutput& out) const;
  nv_vbios::NvVbiosScriptEnvironment environment(driver::ITimeSource& time);

  Nv50Chip chip_;
  driver::IRegisterSpace& bar0_;
  const Nv50Vbios& vbios_;
  uint8_t map_[nv_vbios::NvVbiosDcb::kMaxOutputs] = {};   // DisplayEvo output index -> VideoBios DCB list index
  uint32_t count_ = 0;
  nv_vbios::NvVbiosIedTable ied_;
  nv_vbios::NvVbiosDpTable dp_;
  nv_vbios::NvVbiosLvdsTable lvds_;
  nv_vbios::NvVbiosDacLoad dac_;
  bool has_ied_ = false, has_dp_ = false, has_lvds_ = false;
  // The script services (declared in construction order: the interpreter's environment points at the others).
  nv_vbios::NvVbiosCcbTable empty_ccb_;
  nv_vbios::NvVbiosVga vga_;
  nv_vbios::NvVbiosGpio gpio_;
  nv_vbios::NvVbiosBitBangScriptHost host_;
  // Held through a final wrapper: the interpreter has virtual functions and no virtual destructor, so Optional's explicit destructor
  // call must not name it directly.
  struct Interpreter final {
    explicit Interpreter(const nv_vbios::NvVbiosScriptEnvironment& environment) : engine(environment) {}
    nv_vbios::NvVbiosScriptInterpreter engine;
  };
  Optional<Interpreter> interpreter_;
  nv_vbios::NvVbiosScriptResult last_;
  uint32_t scripts_run_ = 0;
};

}  // namespace hardware::nv_nv50
