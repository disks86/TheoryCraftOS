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

// The encoders of the legacy (R100 to RS480) display engine (docs/Hardware/AMD/RadeonKmsCore.md 12.4 and the LegacyDisplay companion
// sections 5 to 8): the LVDS panel encoder with its power sequence and backlight polarity, the primary DAC and its load detection, the
// TV DAC (CRT 2 and TV routing, the R420-group bit layout, the R200 external DAC on the DVO port) with the CRT, TV and R200 probes, the
// internal TMDS with its PLL table, the external TMDS (DVO) with the transmitter set-up, and the output-lock flag around a mode set.
//
// Every call is a register sequence on the AmdRadeonRegisterAccess it is given; the caller (the family unit's mode-set code) holds its
// mode-set lock around a whole mode set or detection, so two calls on the same encoder never interleave. Waits go to the access's time
// source. The TV-out mode set that follows a TV DAC mode set for a TV is AmdRadeonLegacyTv.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"

namespace hardware::amd_radeon {

// The LVDS panel as the encoder needs it (LegacyDisplay 5), from the COMBIOS panel record.
struct LvdsPanel {
  uint32_t gen_cntl = 0;          // the BIOS LVDS_GEN_CNTL value (format, type, polarities, frame modulation)
  bool gen_from_register = false; // ATOM-BIOS board: the LVDS encoder table ran first; the register holds the value
  uint32_t digon_delay = 0, blon_delay = 0;   // LVDS_SS_GEN_CNTL power-sequence delays (4 bits each)
  uint32_t power_delay_ms = 2000; // LCD_INFO's delay; 200 when the registers supplied the panel; 2000 with no panel record
  bool mac_laptop = false;        // IBOOK, POWERBOOK_EXTERNAL, POWERBOOK_INTERNAL, POWERBOOK_VGA board tables: BL_MOD_EN
};
// The panel of a COMBIOS record (nullptr: the encoder has no panel record, so the 2000 ms default delay).
LvdsPanel lvds_panel_of(const CombiosPanel* panel, bool mac_laptop);

// The PowerPC Mac models the backlight polarity rule names (LegacyDisplay 5).
enum class MacModel : uint8_t { None, PowerBook4_3, PowerBook6_3, PowerBook6_5 };

// Which output a TV DAC drives.
enum class TvDacOutput : uint8_t { Crt, Tv };

// The result of a load detection.
enum class LoadDetect : uint8_t { Absent, Present, Skipped };

class AmdRadeonLegacyEncoders {
 public:
  static constexpr uint64_t kLvdsPllSettleUs = 1000;      // 5 power on step 2
  static constexpr uint64_t kDacDetectUs = 2000;          // 6 load detection step 7
  static constexpr uint64_t kTvDacCrtDetectUs = 10000;    // 7.1 CRT probe step 7
  static constexpr uint64_t kR200PollUs = 1000;           // 7.1 R200 probe
  static constexpr uint32_t kR200Polls = 200;
  static constexpr uint64_t kTvProbeFirstUs = 4000, kTvProbeSecondUs = 6000;   // 7.1 TV probe, R300 class
  static constexpr uint64_t kTvProbeOlderUs = 3000;                            // 7.1 TV probe, older chips

  // `scratch` may be null (no output-lock flag: a board without a video BIOS).
  AmdRadeonLegacyEncoders(AmdRadeonRegisterAccess& access, AmdRadeonBiosScratch* scratch) : access_(access), scratch_(scratch) {}

  // --- 8.3: the output lock around a mode set. prepare() sets the "driver critical" flag before the encoder's mode set, commit()
  // clears it after (the companion's recommendation for a new driver; see the status file for the mainline difference).
  void prepare();
  void commit();

  // --- 5: LVDS.
  void lvds_on(const LvdsPanel& panel);
  void lvds_off(const LvdsPanel& panel);
  // CRTC 0 or 1; `rmx` when the panel scaler of CRTC 1 is active. False (nothing written) for another CRTC.
  [[nodiscard]] bool lvds_mode_set(const LvdsPanel& panel, uint32_t crtc, bool rmx);
  // The backlight polarity from the level field the firmware left (bits 15:8 of LVDS_GEN_CNTL at start-up).
  static bool backlight_negative(const AmdRadeonChip& chip, uint32_t firmware_level, MacModel mac);
  // Start-up: reads the firmware's level and decides the polarity (`mac` as above).
  void lvds_backlight_init(MacModel mac);
  // A level set through the backlight device (0 to 255); the register field gets 255 - level on a negative panel. Written now when the
  // LVDS is on, and used by the next lvds_on.
  void set_backlight_level(uint8_t level);
  bool backlight_is_negative() const { return backlight_negative_; }
  int32_t stored_backlight_field() const { return backlight_field_; }   // -1 while no level was set

  // --- 6: primary DAC. `single_crtc_chip` comes from the chip's flags.
  void dac_on();
  void dac_off();
  // `ps2_pdac_adj` the BIOS value (bandgap << 8 | DAC adjust) or, when `from_bios` is false, the register's current value is kept.
  [[nodiscard]] bool dac_mode_set(uint32_t crtc, uint32_t ps2_pdac_adj, bool from_bios);
  LoadDetect dac_detect();
  static uint32_t dac_detect_data(const AmdRadeonChip& chip);   // 0x1b6, 0x1ac or 0x180

  // --- 7: TV DAC.
  void tv_dac_on(TvDacOutput output);
  void tv_dac_off(TvDacOutput output);
  [[nodiscard]] bool tv_dac_mode_set(uint32_t crtc, TvDacOutput output, TvStandard standard, const TvDacAdjust& adjust);
  // 7.1: the CRT probe (R200: the external DAC probe). `crtc2_free`: CRTC 2 is idle or already drives this encoder (otherwise Skipped).
  // `monochrome`: drive green only.
  LoadDetect tv_dac_detect_crt(bool crtc2_free, bool monochrome = false);
  // 7.1: the TV probe (R300 class or older); Skipped on R200 (no TV DAC), RS400 and RS480 (false positives), or when CRTC 2 is busy.
  LoadDetect tv_dac_detect_tv(bool crtc2_free);
  // The TV_DAC_CNTL power-down bits (R420 group or the others).
  static uint32_t tv_dac_power_down_bits(const AmdRadeonChip& chip);
  static bool r420_tv_dac(const AmdRadeonChip& chip);

  // --- 8.1: internal TMDS.
  void tmds_on();
  void tmds_off();
  // `clock_khz` the mode's pixel clock; `table` the BIOS TMDS PLL table or the family defaults.
  [[nodiscard]] bool tmds_mode_set(uint32_t crtc, uint32_t clock_khz, const TmdsPllTable& table, bool rmx);
  // Step 1 to 3 alone: the TMDS_PLL_CNTL value for a clock, from the register's current value.
  static uint32_t tmds_pll_value(const AmdRadeonChip& chip, uint32_t current, uint32_t clock_khz, const TmdsPllTable& table);

  // --- 8.2: external TMDS (DVO).
  void ext_tmds_on();
  void ext_tmds_off();
  // The FP2_GEN_CNTL mode set, then the transmitter set-up through `scripts` (the BIOS script or the built-in SiI 164 sequence) when it
  // is given. Returns the script's status (Ok when no scripts object is given); nothing written for a bad CRTC (Absent).
  [[nodiscard]] ScriptStatus ext_tmds_mode_set(uint32_t crtc, bool rmx, AmdRadeonCombiosScripts* scripts, const ExternalTmds& tmds);
  static bool pad_flop_quirk(const AmdRadeonChip& chip);   // device 0x4850, subsystem 1028:2001

 private:
  LoadDetect r200_dac_detect();
  void lvds_wait(const LvdsPanel& panel);

  AmdRadeonRegisterAccess& access_;
  AmdRadeonBiosScratch* scratch_;
  bool backlight_negative_ = false;
  int32_t backlight_field_ = -1;
};

}  // namespace hardware::amd_radeon
