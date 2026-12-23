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

// The backlights of Valleyview/Cherryview DSI panels (docs/Hardware/Intel/DisplayLegacy.md section 12.22.3):
//
//   - DsiPmicPwm: the Crystal Cove PMIC PWM (6 MHz base clock, 7-bit divider, 8-bit duty) over the PMIC's registers.
//   - DsiLpssPwm: the SoC LPSS PWM (one register: enable, software update, 16-bit base unit, on-time divider), a separate SoC device
//     whose MMIO the family unit maps from ACPI (80860F09 on Valleyview, 80862288 on Cherryview).
//   - DsiDcsBacklight: DCS brightness commands to the panel through the DSI generic FIFO.
//   - DsiPanelBacklight: the choice by the VBT backlight type (PMIC, LPSS PWM, DSI DCS, or the display PWM of section 12.17 for the
//     others) behind one level interface used by the DSI encoder.
//
// Concurrency: the caller serialises calls (the panel's backlight lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiSequence.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// ---- Crystal Cove PMIC PWM

inline constexpr uint64_t kCrcPwmMaxPeriodNs = 5461334;   // divider 128: 128 * 256 / 6 MHz
// The 7-bit divider field for a period: 6 * period_ns / 256000 - 1 (0 stays 0). Empty above the longest period or for 0.
[[nodiscard]] Optional<uint8_t> crc_pwm_divider(uint64_t period_ns);
// duty_ns * 255 / period_ns (0 for a zero period, 255 at most).
[[nodiscard]] uint8_t crc_pwm_duty(uint64_t duty_ns, uint64_t period_ns);

class DsiPmicPwm {
 public:
  explicit DsiPmicPwm(IDsiPmic& pmic) : pmic_(pmic) {}

  // Applies a period and duty: from off the duty, the divider with the output enable, then BACKLIGHT_EN = 1; while on, a changed
  // period is written as 0 first, then the new divider with the enable; the duty always. InvalidArgument for a period the PWM cannot
  // make or a PMIC other than Crystal Cove (NotAvailable).
  [[nodiscard]] DisplayStatus apply(uint64_t period_ns, uint64_t duty_ns);
  // BACKLIGHT_EN = 0, then the divider without the output enable.
  [[nodiscard]] DisplayStatus disable();
  bool enabled() const { return enabled_; }

 private:
  IDsiPmic& pmic_;
  bool enabled_ = false;
  uint8_t divider_ = 0;
};

// ---- SoC LPSS PWM

namespace lpss_pwm {
inline constexpr uint32_t kEnable = 1u << 31;
inline constexpr uint32_t kSoftwareUpdate = 1u << 30;
inline constexpr uint32_t kBaseUnitShift = 8;
inline constexpr uint32_t kBaseUnitMask = 0xFFFFu << kBaseUnitShift;
inline constexpr uint32_t kOnTimeDividerMask = 0xFFu;
inline constexpr uint32_t kValleyviewClockHz = 25000000;
inline constexpr uint32_t kCherryviewClockHz = 19200000;
inline constexpr uint64_t kUpdatePollUs = 40;
inline constexpr uint64_t kUpdateTimeoutUs = 500000;
}  // namespace lpss_pwm

// clamp(round(65536 * freq_hz / clock_hz), 1, 65535).
[[nodiscard]] uint32_t lpss_pwm_base_unit(uint64_t freq_hz, uint64_t clock_hz);
// 255 - 255 * duty / period.
[[nodiscard]] uint8_t lpss_pwm_on_time_divider(uint64_t duty_ns, uint64_t period_ns);

class DsiLpssPwm {
 public:
  DsiLpssPwm(driver::IRegisterSpace& pwm, driver::ITimeSource& time, Platform platform) : pwm_(pwm), time_(time), platform_(platform) {}

  // Programs and enables: WrongState while a software update is still pending (the PWM can freeze when written then); the base unit
  // and divider, again with the software-update bit, the enable bit, then the update waited for (Timeout).
  [[nodiscard]] DisplayStatus apply(uint64_t period_ns, uint64_t duty_ns);
  // Clears the enable bit.
  void disable();

 private:
  driver::IRegisterSpace& pwm_;
  driver::ITimeSource& time_;
  Platform platform_;
};

// ---- DSI DCS backlight

namespace dcs {
inline constexpr uint8_t kSetDisplayBrightness = 0x51;
inline constexpr uint8_t kGetDisplayBrightness = 0x52;
inline constexpr uint8_t kWriteControlDisplay = 0x53;
inline constexpr uint8_t kGetControlDisplay = 0x54;
inline constexpr uint8_t kWritePowerSave = 0x55;
inline constexpr uint8_t kControlBrightness = 1u << 5;   // brightness control block
inline constexpr uint8_t kControlDimming = 1u << 3;
inline constexpr uint8_t kControlBacklight = 1u << 2;
inline constexpr uint8_t kPowerSaveMedium = 2;
}  // namespace dcs

class DsiDcsBacklight {
 public:
  // `backlight_ports` / `cabc_ports`: kDsiPortA / kDsiPortC bits. `precision_bits`: the VBT brightness precision (0 or 8: 255).
  DsiDcsBacklight(DsiPacketFifo& fifo, uint8_t backlight_ports, uint8_t cabc_ports, uint8_t precision_bits);

  uint32_t max_level() const { return max_; }
  // On each backlight port: DCS GET_CONTROL_DISPLAY, then WRITE_CONTROL_DISPLAY with the brightness, dimming and backlight bits set;
  // on each CABC port WRITE_POWER_SAVE medium; then the level.
  [[nodiscard]] DisplayStatus enable(uint32_t level);
  // SET_DISPLAY_BRIGHTNESS in HS mode, one byte, or two most significant first when the maximum is above 255.
  [[nodiscard]] DisplayStatus set_level(uint32_t level);
  // Level 0, WRITE_POWER_SAVE 0 on the CABC ports, WRITE_CONTROL_DISPLAY with the three bits cleared.
  [[nodiscard]] DisplayStatus disable();
  // GET_DISPLAY_BRIGHTNESS on the first backlight port (a DSI read).
  [[nodiscard]] DisplayStatus read_level(uint32_t* level);

 private:
  [[nodiscard]] DisplayStatus dcs_write(uint8_t port, DsiTransfer transfer, uint8_t command, ConstByteView parameters);
  [[nodiscard]] DisplayStatus write_control(bool on);

  DsiPacketFifo& fifo_;
  uint8_t backlight_ports_;
  uint8_t cabc_ports_;
  uint32_t max_ = 255;
};

// ---- The panel's backlight

enum class DsiBacklightKind : uint8_t { PmicPwm, LpssPwm, Dcs, DisplayPwm };
// Section 12.22.3: by the VBT backlight control type (block 43, BDB 191+; older VBTs: the display PWM).
[[nodiscard]] DsiBacklightKind dsi_backlight_kind(uint16_t bdb_version, uint8_t control_type);

class IDsiPanelBacklight {
 public:
  [[nodiscard]] virtual DisplayStatus on() = 0;
  [[nodiscard]] virtual DisplayStatus off() = 0;

 protected:
  constexpr IDsiPanelBacklight() = default;
  ~IDsiPanelBacklight() = default;
};

struct DsiPanelBacklightSetup {
  DsiBacklightKind kind = DsiBacklightKind::DisplayPwm;
  uint32_t pwm_hz = kDefaultPwmHz;     // PMIC and LPSS: the period is 1 s / pwm_hz
  bool active_low = false;             // PMIC and LPSS: the duty is inverted
  uint8_t min_level_255 = 0;           // the VBT minimum on a 0-255 scale (PMIC and LPSS levels are percent from it to 100)
  DsiPmicPwm* pmic = nullptr;
  DsiLpssPwm* lpss = nullptr;
  DsiDcsBacklight* dcs = nullptr;
  IntelDisplayLegacyBacklight* display = nullptr;
};

class DsiPanelBacklight final : public IDsiPanelBacklight {
 public:
  explicit DsiPanelBacklight(const DsiPanelBacklightSetup& setup);

  // The level range: percent (minimum from the VBT to 100) for the PMIC and LPSS PWMs, the DCS maximum, the display PWM's maximum.
  uint32_t min_level() const { return min_; }
  uint32_t max_level() const { return max_; }
  uint32_t level() const { return level_; }
  // Sets the level (clamped to the range); applied at once when on.
  [[nodiscard]] DisplayStatus set_level(uint32_t level);
  [[nodiscard]] DisplayStatus on() override;
  [[nodiscard]] DisplayStatus off() override;
  bool is_on() const { return on_; }

 private:
  [[nodiscard]] DisplayStatus apply_pwm();
  DsiPanelBacklightSetup setup_;
  uint32_t min_ = 0, max_ = 100, level_ = 100;
  bool on_ = false;
};

}  // namespace hardware::intel_display_legacy
