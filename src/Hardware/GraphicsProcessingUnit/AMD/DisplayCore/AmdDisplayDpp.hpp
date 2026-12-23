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
// The DCN display pipe and plane processor (DPP, docs/Hardware/AMD/DisplayCore.md sections 5.2, 11.1 and 11.3): its clock, the input
// format conversion (CNVC), and the scaler with its coefficient RAM, initial phases, tap counts, line buffer configuration and memory
// power. The filter coefficients are generated from DisplayCore.Tables.md section 2 (AmdDisplayScalerTables.cpp). Colour management
// (11.2) is not here. No per-DPP state is kept; each DPP must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// One coefficient table of Tables section 2: rows of phases 0..phases/2, `taps` 14-bit S1.12 values per row.
enum class AmdScalerRatioClass : uint8_t { Upscale = 0, R116 = 1, R149 = 2, R183 = 3 };
struct AmdDisplayScalerTable {
  uint8_t taps;
  uint8_t phases;
  uint8_t ratio_class;   // AmdScalerRatioClass
  bool any_ratio;        // the 2-tap tables serve every ratio
  ArrayView<const uint16_t> coefficients;
};
inline constexpr uint32_t kAmdDisplayScalerTableCount = 34;
extern const AmdDisplayScalerTable kAmdDisplayScalerTables[kAmdDisplayScalerTableCount];

// Ratios are unsigned 3.19 fixed point (source / destination).
inline constexpr uint32_t kAmdScalerOne = 1u << 19;
// source / destination in 3.19; false for a zero size or a ratio of 8 or more.
[[nodiscard]] bool amd_display_scale_ratio(uint32_t source, uint32_t destination, uint32_t* ratio);
// The ratio class of 11.3: r < 1 upscale; 1 <= r < 4/3; 4/3 <= r < 5/3; r >= 5/3.
[[nodiscard]] AmdScalerRatioClass amd_display_ratio_class(uint32_t ratio);
// The DCN (64-phase) table for `taps` (2..8) at `ratio`; null for another tap count.
[[nodiscard]] const AmdDisplayScalerTable* amd_display_scaler_table(uint32_t taps, uint32_t ratio);
// init = (ratio + taps + 1) / 2 + offset (3.19 each; offset: the fractional viewport offset of an ODM or MPC slice), truncated to 19
// fraction bits: INIT_FRAC = fraction << 5, INIT_INT = integer part.
struct AmdDisplayScalerInit {
  uint32_t frac, integer;
};
[[nodiscard]] AmdDisplayScalerInit amd_display_scaler_init(uint32_t ratio, uint32_t taps, uint32_t offset = 0);

// Line buffer (11.3). `lb_bpc` 10 (30 bpp), 8, 6 or 12.
struct AmdDisplayLineBuffer {
  uint32_t viewport_width = 0, destination_width = 0, lb_bpc = 10;
  uint32_t v_taps = 1, v_taps_c = 1;
  uint32_t v_ratio = kAmdScalerOne, v_ratio_c = kAmdScalerOne;
  bool alpha = false, yuv420 = false;
};
// MEMORY_CONFIG for DCN 1.x, 2.x and 3.0 (sizes of the document): config 1, 2, 3 (4:2:0) then 0. BadArgument for a bad depth or tap
// count; NotSupported on later versions, whose memory sizes the document does not give.
[[nodiscard]] AmdDisplayStatus amd_display_lb_memory_config(AmdDisplayVersion version, const AmdDisplayLineBuffer& lb, uint32_t* config);

// DSCL_MODE (11.3).
enum class AmdDisplayScalerMode : uint8_t {
  Bypass = 0, Rgb = 1, YCbCr444 = 2, YCbCr420 = 3, YCbCr420LumaBypass = 4, YCbCr420ChromaBypass = 5, DsclBypass = 6,
};
struct AmdDisplayScalerDirection {
  uint32_t ratio = kAmdScalerOne;   // 3.19
  uint32_t taps = 1;                // 1..8
  uint32_t init_offset = 0;         // 3.19, added to the initial phase
};
struct AmdDisplayScaler {
  AmdDisplayScalerMode mode = AmdDisplayScalerMode::Bypass;
  AmdDisplayScalerDirection h, v, h_c, v_c;
  bool interlaced = false;          // SCL_V_INIT_*_BOT = init + ratio
  bool h_2tap_hardcode = false, v_2tap_hardcode = false;   // built-in 2-tap coefficients (taps must be 2)
  bool load_coefficients = true;    // reload the coefficient RAM (only needed when the chosen tables changed)
  AmdDisplayRect recout;            // RECOUT_START/SIZE
  uint32_t mpc_width = 0, mpc_height = 0;
  uint32_t lb_memory_config = 0;    // from amd_display_lb_memory_config (or the caller's choice on later versions)
  uint32_t lb_bpc = 10;
  bool alpha = false;
};

class AmdDisplayDpp {
 public:
  AmdDisplayDpp(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)) {}

  // 12.4 step 1: DPP_CLOCK_ENABLE, with DPPCLK_RATE_CONTROL = 1 when DPPCLK is half of DISPCLK (DCN 1.x only: NotSupported elsewhere).
  [[nodiscard]] AmdDisplayStatus set_clock(uint32_t dpp, bool on, bool half_rate = false);
  // 11.1: CNVC_SURFACE_PIXEL_FORMAT (and its alpha plane), FORMAT_CONTROL {CNVC_BYPASS = 0, FORMAT_EXPANSION_MODE, ALPHA_EN, and
  // OUTPUT_FP for FP16 where the field exists (DCN 1.x)}.
  [[nodiscard]] AmdDisplayStatus set_format(uint32_t dpp, AmdDisplaySurfaceFormat format, bool zero_fill_expansion, bool alpha);
  // 11.3 memories: LUT_MEM_PWR_FORCE = 0 and wait LUT_MEM_PWR_STATE = 0 (1 us x 5), or 3 to power them down.
  [[nodiscard]] AmdDisplayStatus power_memories(uint32_t dpp, bool on);
  // 11.3: memories on, mode, ratios, initial phases, taps, the 2-tap hard-coded coefficients, the coefficient RAM (luma H, luma V,
  // chroma H, chroma V) and the bank switch, the line buffer, RECOUT and MPC size. BadArgument for a tap count outside 1..8, a hard-coded
  // direction whose taps are not 2, or a value outside its field.
  [[nodiscard]] AmdDisplayStatus set_scaler(uint32_t dpp, const AmdDisplayScaler& scaler);
  // One coefficient RAM load (11.3): TAP_SELECT {pair 0, phase 0, filter type}, then every pair of every stored phase.
  [[nodiscard]] AmdDisplayStatus load_coefficients(uint32_t dpp, uint32_t filter_type, const AmdDisplayScalerTable& table);

 private:
  [[nodiscard]] AmdDisplayStatus program_direction(uint32_t dpp, AmdDisplayField ratio, AmdDisplayField frac, AmdDisplayField integer,
                                                   AmdDisplayField frac_bot, AmdDisplayField integer_bot, const AmdDisplayScalerDirection& d,
                                                   bool interlaced);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
};

}  // namespace hardware::amd_display
