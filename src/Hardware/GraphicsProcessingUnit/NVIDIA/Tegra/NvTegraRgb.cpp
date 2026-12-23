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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRgb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using namespace dc_reg;

// 12.7 step 1.
constexpr uint32_t kPolarity[4] = {0, 0x01000000, 0, 0};
constexpr uint32_t kSelect[7] = {0, 0, 0, 0, 0x00210222, 0x00002200, 0x00020000};
// 12.7 disable.
constexpr uint32_t kDisabledOutputEnable[4] = {0x55555555, 0x55150005, 0x55555555, 0x55555555};

}  // namespace

Optional<NvTegraDcClock> rgb_clock(uint64_t pixel_hz, bool parent_is_pll_d, uint64_t current_dc_hz) {
  if (pixel_hz == 0) [[unlikely]] return Optional<NvTegraDcClock>();
  NvTegraDcClock clock;
  if (parent_is_pll_d) {
    clock.dc_hz = pixel_hz * 2;
    clock.shift_divider = 2;
    return clock;
  }
  const Optional<uint32_t> divider = shift_divider_for(current_dc_hz, pixel_hz);
  if (!divider.has_value()) [[unlikely]] return Optional<NvTegraDcClock>();
  clock.shift_divider = divider.value();
  return clock;
}

int rgb_enable(NvTegraDc& dc, const NvTegraMode& mode) {
  if (dc.nvdisplay() || !dc.enabled()) [[unlikely]] return E::kEinval;
  dc.locked([&](NvTegraDc& d) {
    for (uint32_t i = 0; i < 4; ++i) d.write(DC_COM_PIN_OUTPUT_ENABLE(i), 0);
    for (uint32_t i = 0; i < 4; ++i) d.write(DC_COM_PIN_OUTPUT_POLARITY(i), kPolarity[i]);
    for (uint32_t i = 0; i < 4; ++i) d.write(DC_COM_PIN_OUTPUT_DATA(i), 0);
    for (uint32_t i = 0; i < 7; ++i) d.write(DC_COM_PIN_OUTPUT_SELECT(i), kSelect[i]);
    d.write(DC_DISP_DATA_ENABLE_OPTIONS, DC_DISP_DATA_ENABLE_OPTIONS_::DE_SELECT_ACTIVE | DC_DISP_DATA_ENABLE_OPTIONS_::DE_CONTROL_NORMAL);
    namespace po = DC_COM_PIN_OUTPUT_POLARITY_;
    uint32_t polarity = d.read(DC_COM_PIN_OUTPUT_POLARITY(1)) & ~(po::LHS_OUTPUT_POLARITY_LOW | po::LVS_OUTPUT_POLARITY_LOW);
    if (mode.hsync_negative) polarity |= po::LHS_OUTPUT_POLARITY_LOW;
    if (mode.vsync_negative) polarity |= po::LVS_OUTPUT_POLARITY_LOW;
    d.write(DC_COM_PIN_OUTPUT_POLARITY(1), polarity);
    namespace ic = DC_DISP_DISP_INTERFACE_CONTROL_;
    d.write(DC_DISP_DISP_INTERFACE_CONTROL, ic::DISP_DATA_FORMAT_DF1P1C | ic::DISP_ALIGNMENT_MSB | ic::DISP_ORDER_RED_BLUE);
    d.commit_general();
  });
  return 0;
}

int rgb_disable(NvTegraDc& dc) {
  if (dc.nvdisplay() || !dc.enabled()) [[unlikely]] return E::kEinval;
  dc.locked([&](NvTegraDc& d) {
    for (uint32_t i = 7; i-- > 0;) d.write(DC_COM_PIN_OUTPUT_SELECT(i), 0);
    for (uint32_t i = 4; i-- > 0;) d.write(DC_COM_PIN_OUTPUT_DATA(i), 0xAAAAAAAA);
    for (uint32_t i = 4; i-- > 0;) d.write(DC_COM_PIN_OUTPUT_POLARITY(i), 0);
    for (uint32_t i = 4; i-- > 0;) d.write(DC_COM_PIN_OUTPUT_ENABLE(i), kDisabledOutputEnable[i]);
    d.commit_general();
  });
  return 0;
}

}  // namespace hardware::nv_tegra
