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

// The eDP panel of one power sequencer (docs/Hardware/AMD/DisplayCore.md 12.10): the power-sequencer state (12.10.1), the waits around
// a panel power change (HPD after power on/off, eDP T12, the OLED delays), the PWM backlight (12.10.2: init with the save/restore of the
// VBIOS's values, taking control from the VBIOS, the level as a 16.16 fraction under the group-1 lock) and the ABM of the DCE/DMCU path
// (12.10.3: the register init and the backlight through DMCU command 0x67 with the BIOS scratch copy).
//
// The panel power itself is switched by the VBIOS (the AtomBios unit's LVTMAEncoderControl / transmitter control) or by the DMUB
// (dmub_build_lvtma_control in AmdDisplayPanelCommands.hpp); this object does the register work around it. Register spellings:
// LVTMA_PWRSEQ_* / BL_PWM_* on DCE 6 to DCN 3.0.x, PANEL_PWRSEQ{n} / BL_PWM{n} (two sequencers) on DCN 3.0.1, PWRSEQ{n}_BL_PWM_* from
// DCN 3.1 (the companions list no sequencer state there: the DMUB PANEL_CNTL query answers it). DCN 2.0.1, 4.2, 4.2.1 and 6.0 list no
// backlight PWM registers: there the backlight is the DMUB's (DMUB ABM SET_BACKLIGHT) and the register calls return MissingRegister.
//
// One object per panel; its caller serialises it (the panel's worker). It keeps the PWM values it saved and the time of the last power
// off, so it must outlive suspend/resume to restore the PWM (the VBIOS can reset the period to 0 on resume).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"

namespace hardware::amd_display {

// 12.10.1 timings.
inline constexpr uint64_t kAmdEdpHpdPollIntervalUs = 10000;     // poll HPD every 10 ms
inline constexpr uint64_t kAmdEdpHpdOnTimeoutUs = 300000;       // after power on, up to 300 ms for HPD to assert
inline constexpr uint64_t kAmdEdpHpdOffTimeoutUs = 500000;      // after power off, up to 500 ms for it to drop
inline constexpr uint64_t kAmdEdpT12Us = 500000;                // panel off at least 500 ms before powering it again
inline constexpr uint64_t kAmdEdpOledAfterT7Us = 100000;        // OLED: 100 ms after T7
inline constexpr uint64_t kAmdEdpOledBeforeT11Us = 150000;      // OLED: 150 ms before T11

// 12.10.2 values.
inline constexpr uint32_t kAmdBlPwmCntlDefaultDce = 0x8000FA00;     // BL_PWM_EN, duty 0xFA00: DCE and the DCE-style panel control
inline constexpr uint32_t kAmdBlPwmCntlDefaultDcn301 = 0xC000FA00;  // also BL_PWM_FRACTIONAL_EN: the DCN 3.0.1 panel control
inline constexpr uint32_t kAmdBlPwmPeriodCntlDefault = 0x000C0FA0;  // period 0x0FA0, 12 bits
inline constexpr uint32_t kAmdBiosScratch2BrightEnable = 0x20000000;  // ATOM_S2_VRI_BRIGHT_ENABLE
inline constexpr uint32_t kAmdBiosScratch2BlLevelShift = 8;           // ATOM_S2_CURRENT_BL_LEVEL_MASK 0xFF00 (AtomBios.md 5.1)
inline constexpr uint32_t kAmdBiosScratch2BlLevelMask = 0xFF00;
inline constexpr uint32_t kAmdBacklightFull = 0x10000;               // a 16.16 level of 1.0
inline constexpr uint64_t kAmdBlPwmUpdateTimeoutUs = 10000;          // BL_PWM_GRP1_REG_UPDATE_PENDING: 1 us x 10000
inline constexpr uint64_t kAmdBlPwmUpdateIntervalUs = 1;

// The four values 12.10.2 saves from the VBIOS's programming and writes back on a later init.
struct AmdPanelPwmValues {
  uint32_t cntl = 0, cntl2 = 0, period_cntl = 0, ref_div = 0;   // ref_div: the BL_PWM_REF_DIV field only
};

// What init_backlight did.
enum class AmdPanelPwmInit : uint8_t { Restored, SavedFromVbios, Defaulted };

// The duty that 12.10.2 writes for a 16.16 level: round(level x period >> bits), bits = BL_PWM_PERIOD_BITCNT or 16 for 0, held to the
// 16-bit BL_ACTIVE_INT_FRAC_CNT. BadArgument for a level above 1.0.
[[nodiscard]] AmdDisplayStatus amd_backlight_duty(uint32_t level_16_16, uint32_t period, uint32_t bitcnt, uint32_t* duty);
// The inverse (the level a duty stands for); 0 for a period of 0.
[[nodiscard]] uint32_t amd_backlight_level_from_duty(uint32_t duty, uint32_t period, uint32_t bitcnt);
// The 8-bit level the VBIOS reads from BIOS_SCRATCH_2 bits 15:8: level >> 8, 0xFF at full scale.
[[nodiscard]] constexpr uint32_t amd_backlight_bios_level(uint32_t level_16_16) {
  return level_16_16 >= kAmdBacklightFull ? 0xFFu : level_16_16 >> 8;
}

struct AmdPanelConfig {
  uint32_t pwrseq = 0;         // the power sequencer (0 or 1 where there are two)
  uint32_t abm = 0;            // the ABM instance: the OPP of the panel's stream on DCN, 0 on DCE
  bool oled = false;
  // BIOS_SCRATCH_2 as a byte offset in the same MMIO space (the AtomBios unit finds BIOS_SCRATCH_0; register 2 is 8 bytes on).
  // Without it the VBIOS is not told about the driver's control or level (a part whose VBIOS does not share the backlight).
  bool has_bios_scratch2 = false;
  uint64_t bios_scratch2_offset = 0;
};

class AmdDisplayPanel {
 public:
  AmdDisplayPanel(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity, const AmdPanelConfig& config)
      : registers_(registers), time_(time), identity_(identity), config_(config) {}

  // --- 12.10.1 power sequencer state
  // Powered: PANEL_PWRSEQ_TARGET_STATE_R = 1, or PANEL_DIGON with PANEL_DIGON_OVRD.
  [[nodiscard]] AmdDisplayStatus powered(bool* on);
  // Backlight on: PANEL_BLON when PANEL_BLON_OVRD is set, else PANEL_PWRSEQ_TARGET_STATE.
  [[nodiscard]] AmdDisplayStatus backlight_on(bool* on);

  // --- 12.10.1 waits around the VBIOS/DMUB power command
  // Before powering on: wait out what is left of T12 since the last power off this object saw (none: no wait).
  void wait_before_power_on();
  // After the power command: poll the pin's raw HPD every 10 ms until it is asserted (on, up to 300 ms) or dropped (off, up to
  // 500 ms). A power off starts T12 whether or not HPD dropped. Timeout when the panel did not follow.
  [[nodiscard]] AmdDisplayStatus wait_hpd_after_power(AmdDisplayHpd& hpd, uint32_t pin, bool on);
  // Record a power off done without wait_hpd_after_power (T12 starts now).
  void note_power_off() { last_off_us_ = time_.now_us(); has_off_ = true; }
  // The OLED delays (none for other panels).
  void wait_oled_after_t7();
  void wait_oled_before_t11();

  // --- 12.10.2 PWM backlight
  // Init (also on resume): restore saved values; else save the VBIOS's when BL_ACTIVE_INT_FRAC_CNT is neither 0 nor 1; else write the
  // defaults (0x8000FA00, or 0xC000FA00 on DCN 3.0.1, and period 0x000C0FA0). NotSupported for the defaults from DCN 3.1 on, where the
  // panel control is the DMUB's and the document gives no register default.
  [[nodiscard]] AmdDisplayStatus init_backlight(AmdPanelPwmInit* what = nullptr);
  // Take control from the VBIOS: BIOS_SCRATCH_2 |= ATOM_S2_VRI_BRIGHT_ENABLE, BL_PWM_EN = 1, BL_PWM_GRP1_REG_LOCK = 0.
  [[nodiscard]] AmdDisplayStatus take_control();
  // Set the level (16.16 fraction of full) under the group-1 lock and wait for BL_PWM_GRP1_REG_UPDATE_PENDING to clear.
  [[nodiscard]] AmdDisplayStatus set_level(uint32_t level_16_16);
  // The level the PWM is at now.
  [[nodiscard]] AmdDisplayStatus level(uint32_t* level_16_16);
  // PANEL_PWRSEQ_REF_DIV.BL_PWM_REF_DIV.
  [[nodiscard]] AmdDisplayStatus pwm_reference_divider(uint32_t* divider);
  bool saved() const { return saved_; }
  const AmdPanelPwmValues& saved_values() const { return saved_values_; }

  // --- 12.10.3 ABM, DCE/DMCU path
  // The register init of the ABM instance; `current_backlight` goes to the current and target ABM levels, `user_level` (16.16) to
  // BL1_PWM_USER_LEVEL.
  [[nodiscard]] AmdDisplayStatus abm_init(uint32_t current_backlight, uint32_t user_level);
  // Backlight through the DMCU: BL1_PWM_USER_LEVEL = level, command 0x67 with the frame ramp, then the 8-bit level into
  // BIOS_SCRATCH_2 bits 15:8.
  [[nodiscard]] AmdDisplayStatus abm_set_backlight(AmdDisplayDmcu& dmcu, uint32_t level_16_16, uint32_t frame_ramp);

 private:
  [[nodiscard]] AmdDisplayStatus read(AmdDisplayReg reg, uint32_t instance, uint32_t* value);
  [[nodiscard]] AmdDisplayStatus get(AmdDisplayField field, uint32_t instance, uint32_t* value);
  [[nodiscard]] AmdDisplayStatus write_pwm(const AmdPanelPwmValues& values);
  void store_bios_level(uint32_t level_16_16);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayIdentity identity_;
  AmdPanelConfig config_;
  AmdPanelPwmValues saved_values_;
  uint64_t last_off_us_ = 0;
  bool saved_ = false;
  bool has_off_ = false;
};

}  // namespace hardware::amd_display
