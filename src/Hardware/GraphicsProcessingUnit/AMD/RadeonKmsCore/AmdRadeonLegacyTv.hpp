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

// TV-out of the legacy display engine, RV100 and later but not R200 (docs/Hardware/AMD/RadeonKmsCore.md 12.4 and the LegacyDisplay
// companion section 9): the 800x600 timing sets chosen by the TV standard and the pixel PLL reference, the code tables and picture
// position, every derived register value, the TV PLL with its lock test, the write order with the host FIFO, and the CRTC timing and
// pixel PLL values a TV output imposes.
//
// compute() is a pure function of its inputs (host-testable value by value); program() writes the result in the companion's order. The
// caller holds its mode-set lock; the TV DAC routing before it is AmdRadeonLegacyEncoders::tv_dac_mode_set.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {

// 9.2: one timing set.
struct TvTimingSet {
  uint16_t htotal, vtotal, hstart, hsync_start, vsync_start;
  uint32_t default_restart;
  uint16_t crtc_pll_n, crtc_pll_m, crtc_post_div;
  uint16_t pixels_per_tv_clock_x1000;
};

// Where the TV encoder takes its picture from (TV_RGB_CNTL source).
enum class TvSource : uint8_t { Crtc1, Crtc1Rmx, Crtc2 };

// The user's picture adjustments, each -5 to 5.
struct TvPosition {
  int32_t h_pos = 0, v_pos = 0, h_size = 0;
};

struct TvRegisters {
  static constexpr uint32_t kCodeEntries = 32;
  uint32_t set = 0;   // 9.2 set index
  uint32_t master_cntl = 0, modulator_cntl1 = 0, modulator_cntl2 = 0, rgb_cntl = 0;
  uint32_t vscaler_cntl1_set = 0, vscaler_cntl2_set = 0;   // merged with the kept bits of the register (9.5)
  uint32_t timing_cntl = 0, dac_cntl = 0, pll_cntl = 0, uv_adr = 0, ftotal = 0;
  uint32_t htotal = 0, hdisp = 0, hstart = 0, vtotal = 0, vdisp = 0;
  uint32_t hrestart = 0, vrestart = 0, frestart = 0;
  uint32_t y_saw_tooth_cntl = 0, y_fall_cntl = 0, y_rise_cntl = 0;
  uint32_t uv_inc = 0, h_inc = 0, flicker = 0;
  uint16_t h_code[kCodeEntries] = {}, v_code[kCodeEntries] = {};
};

struct TvProgramResult {
  uint32_t fifo_timeouts = 0;    // host FIFO writes whose acknowledge never cleared (10000 polls)
  uint32_t lock_tests_short = 0; // TV PLL lock tests that never reached their threshold (not an error, 9.6)
};

class AmdRadeonLegacyTv {
 public:
  static constexpr uint32_t kReference27MHz = 2700;   // 10 kHz
  static constexpr uint32_t kFifoPolls = 10000;
  static constexpr uint32_t kVscaler1Keep = 0xe3ff0000, kVscaler2Keep = 0x00fffff0;

  explicit AmdRadeonLegacyTv(AmdRadeonRegisterAccess& access) : access_(access) {}

  static const TvTimingSet& timing_set(uint32_t index);   // 0 to 3
  static uint32_t set_index(TvStandard standard, uint32_t reference_freq);
  // 9.1 to 9.5 for a chip, standard, pixel PLL reference (10 kHz), position, source and the BIOS TV DAC values. False when the chip has
  // no TV-out (before RV100, R200, or from RS600) or a position value is outside -5..5.
  [[nodiscard]] static bool compute(const AmdRadeonChip& chip, TvStandard standard, uint32_t reference_freq, const TvPosition& position,
                                    TvSource source, const TvDacAdjust& adjust, TvRegisters* out);
  static bool has_tv_out(const AmdRadeonChip& chip);

  // 9.8: the code-table addresses selected by TV_UV_ADR; false for a select value the companion does not define.
  [[nodiscard]] static bool code_table_addresses(uint32_t uv_adr, uint32_t* horizontal, uint32_t* vertical);

  // 9.6: everything, in order.
  [[nodiscard]] TvProgramResult program(const TvRegisters& regs);

  // 9.7: the CRTC timing words for a TV output, from the CRTC's current words (the sync widths are kept).
  static LegacyTiming crtc_timing(const TvTimingSet& set, const LegacyTiming& current);
  // Reads, adjusts and writes the timing registers of CRTC 0 or 1; false for another CRTC.
  [[nodiscard]] bool apply_crtc_timing(uint32_t crtc, const TvTimingSet& set);
  // 9.7: the pixel PLL settings (for AmdRadeonLegacyCrtc::program_pll), and the PIXCLKS_CNTL selection that follows it.
  static LegacyPllSettings pll_settings(uint32_t crtc, const TvTimingSet& set, uint32_t reference_freq);
  void apply_pixel_clock_source(uint32_t crtc);

  // 9.6: one TV PLL lock test (true when the count reached the threshold).
  bool pll_lock_test(uint32_t tests, uint32_t loops, uint8_t threshold);
  // 9.8: one host FIFO write; false on a time-out.
  bool fifo_write(uint32_t address, uint32_t value);

 private:
  AmdRadeonRegisterAccess& access_;
};

}  // namespace hardware::amd_radeon
