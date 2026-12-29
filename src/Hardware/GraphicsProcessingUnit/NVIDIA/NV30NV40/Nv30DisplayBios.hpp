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

// What the NV30/NV40 display takes from the video BIOS (docs/Hardware/Nvidia/NV30NV40.md section 12, VideoBios.md), in one object over
// the loaded image (Nv30Vbios):
//   - nv_evo::INvEvoBios for DisplayEvo's head code: the GPIO, CCB and DCB tables decoded, the VPLL through the family's PLL procedure
//     (Nv30ScriptHost::program_pll: the VBIOS limits, the NV04 search, Nv30PllWriter), the VPLL limits, the LVDS panel facts, the DAC load
//     values. These chips have no IED ("U") or DisplayPort table: those calls answer NotFound, as INvEvoBios defines for a missing entry.
//   - INv30OutputScripts: the TMDS clock-table script (BIT 'T' or the BMP's tables) and the LVDS operation sequences (BIT 'L' / BMP +117,
//     the panel from the strap or, for a panel with EDID, from the pixel clock), run by the VideoBios interpreter with the family host.
//   - INv30DisplayBuses: the CCB's bit-banged buses (Nv30I2cBus), attached on first use.
//
// Not synchronized: the display's lock serializes every call.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Display.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Vbios.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

class Nv30DisplayBios final : public nv_evo::INvEvoBios, public INv30OutputScripts, public INv30DisplayBuses {
 public:
  static constexpr uint32_t kMaxBuses = 16;

  Nv30DisplayBios(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30Chip& chip,
                  const nv_evo::NvEvoNv04Config& display, const nv_vbios::NvVbiosPciIds& ids);
  Nv30DisplayBios(const Nv30DisplayBios&) = delete;
  Nv30DisplayBios& operator=(const Nv30DisplayBios&) = delete;

  // The DCB outputs of the image (empty without a DCB).
  ArrayView<const nv_vbios::NvVbiosDcbOutput> dcb_outputs() const { return ArrayView<const nv_vbios::NvVbiosDcbOutput>(outputs_, output_count_); }

  // ---- INvEvoBios ----
  uint32_t gpio_count() const override;
  [[nodiscard]] bool gpio_entry(uint32_t index, nv_evo::NvEvoGpioEntry& out) const override;
  [[nodiscard]] bool ccb_entry(uint32_t index, nv_evo::NvEvoCcbEntry& out) const override;
  uint8_t ccb_primary() const override;
  uint8_t ccb_secondary() const override;
  uint32_t dcb_output_count() const override { return output_count_; }
  [[nodiscard]] bool dcb_output(uint32_t index, nv_evo::NvEvoDcbOutput& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_ied_script(const nv_evo::NvEvoIedRequest& request) override;
  [[nodiscard]] nv_evo::NvEvoStatus set_vpll(uint32_t head, uint32_t khz) override;
  [[nodiscard]] bool vpll_limits(uint32_t head, nv_evo::NvEvoPllLimits& out) const override;
  [[nodiscard]] bool lvds_panel(nv_evo::NvEvoPanelInfo& out) const override;
  uint32_t dac_load_value() const override { return dac_load_.dac_value; }
  uint32_t tv_dac_load_value() const override { return dac_load_.tv_dac_value; }
  [[nodiscard]] nv_evo::NvEvoStatus dp_info(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpInfo& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_dp_script(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpScript script) override;
  [[nodiscard]] bool dp_list_entry(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpList list, uint32_t index,
                                   nv_evo::NvEvoDpListEntry& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_script_at(const nv_evo::NvEvoDpOutputKey& key, uint16_t script) override;
  [[nodiscard]] bool dp_drive_level(const nv_evo::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                    nv_evo::NvEvoDpDriveLevel& out) const override;

  // ---- INv30OutputScripts ----
  [[nodiscard]] Nv30Status run_tmds(const nv_vbios::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz, bool* dual_link) override;
  [[nodiscard]] Nv30Status run_lvds(nv_vbios::NvVbiosLvdsOp op, const nv_vbios::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz) override;
  [[nodiscard]] bool lvds_panel(uint32_t pixel_khz, uint8_t or_mask, nv_vbios::NvVbiosLvdsPanel* out) override;
  uint32_t min_front_porch() const override { return min_front_porch_; }

  // ---- INv30DisplayBuses ----
  INv30DdcBus* ddc(uint8_t index) override;
  INv30I2cBus* primary() override;
  INv30I2cBus* i2c(uint8_t index) override;

 private:
  static nv_vbios::NvVbiosScriptEnvironment environment(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                       const Nv30Chip& chip, nv_vbios::NvVbiosVga& vga, nv_vbios::NvVbiosGpio& gpio,
                                                       Nv30ScriptHost& host);
  Nv30I2cBus* bus(uint8_t index);

  const Nv30Vbios& vbios_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  Nv30Chip chip_;
  nv_evo::NvEvoNv04Config display_;
  nv_vbios::NvVbiosPciIds ids_;
  nv_vbios::NvVbiosDcbOutput outputs_[nv_vbios::NvVbiosDcb::kMaxOutputs];
  uint32_t output_count_ = 0;
  nv_vbios::NvVbiosDacLoad dac_load_;
  Optional<nv_vbios::NvVbiosTmdsTable> tmds_;
  Optional<nv_vbios::NvVbiosLvdsTable> lvds_table_;
  // The script interpreter of the output scripts (and its services); the LVDS sequences keep their history across mode sets.
  nv_vbios::NvVbiosVga script_vga_;
  nv_vbios::NvVbiosGpio script_gpio_;
  Nv30ScriptHost host_;
  nv_vbios::NvVbiosScriptInterpreter interpreter_;
  Optional<nv_vbios::NvVbiosLvds> lvds_;
  uint32_t min_front_porch_ = 0x4b;
  Optional<Nv30I2cBus> buses_[kMaxBuses];
  Optional<Nv30CcbDdcBus> ddc_[kMaxBuses];
};

}  // namespace hardware::nv_nv30
