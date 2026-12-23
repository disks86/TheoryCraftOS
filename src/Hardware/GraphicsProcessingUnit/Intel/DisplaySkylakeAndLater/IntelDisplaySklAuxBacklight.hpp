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

#pragma once

// Backlight over the panel's own interfaces (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.5): eDP brightness over DPCD
// (the source OUI, the Intel HDR interface at 0x340-0x359, the VESA eDP interface at 0x700-0x736) and the MIPI DSI DCS backlight.
// The PWM path stays in IntelDisplaySklPanel; these classes report when it is still needed (`pwm_needed`). The DSI commands go
// through `IDsiDcs`, which the DSI host (F17) implements.
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] AuxBacklightStatus : uint8_t {
  Ok,
  AuxFailed,        // a DPCD transfer failed
  NotSupported,     // the panel does not offer this interface
  NotSetUp,         // set/enable before a successful probe
  BadLevel,         // above the maximum
  DcsFailed,        // a DSI command failed
};
[[nodiscard]] const char* aux_backlight_status_name(AuxBacklightStatus status);

// VBT block 43 backlight control types (BDB 191+). The document names them; the codes are the VBT's enumeration (status file).
enum class VbtBacklightControl : uint8_t { Pmic = 0, Lpss = 1, DisplayDdi = 2, DsiDcs = 3, PanelDriver = 4, VesaEdpAux = 5 };

// Which DPCD interfaces to try, in order (12.16.5 "Which interface"): Intel first (eDP 1.4b and older only), then VESA.
struct AuxBacklightChoice {
  bool try_intel = false, try_vesa = false;
};
// `edp_revision` is DPCD 0x700 (0 = 1.1 ... 5 = 1.4b, 6 = 1.5).
[[nodiscard]] AuxBacklightChoice aux_backlight_choice(VbtBacklightControl type, uint8_t edp_revision);
inline constexpr uint8_t kEdpRevision14b = 5, kEdpRevision15 = 6;

// ------------------------------------------------------------------ source OUI
inline constexpr uint32_t kDpcdSourceOui = 0x300;
inline constexpr uint8_t kIntelOui[3] = {0x00, 0xAA, 0x01};
// Reads DPCD 0x300-0x302 and writes the Intel OUI only if it differs; after a write waits `refresh_timeout_ms` (VBT block 43,
// 30 ms default). `written` (optional) says whether it was written. Call when the sink enters D0 and after a long hot-plug pulse.
[[nodiscard]] AuxBacklightStatus aux_write_source_oui(IDpcdAux& aux, driver::ITimeSource& time, uint32_t refresh_timeout_ms,
                                                      bool* written);

// ------------------------------------------------------------------ Intel HDR interface (0x340-0x359)
namespace intel_hdr {
inline constexpr uint32_t kTconCap0 = 0x340, kCtrl = 0x344, kContentLuminance = 0x346, kPanelLuminanceOverride = 0x34A,
                          kBrightnessNits = 0x354;
// CAP1 bits
inline constexpr uint8_t kCapPqDecode = 1u << 0, kCapBt2020 = 1u << 1, kCapToneMapping = 1u << 2, kCapSegmented = 1u << 3,
                         kCapNits = 1u << 4, kCapOptimisation = 1u << 5, kCapSdpColorimetry = 1u << 6, kCapSrgbToPanel = 1u << 7;
inline constexpr uint8_t kCap2SdrAux = 1u << 0;
// GETSET_CTRL_PARAMS bits
inline constexpr uint8_t kCtrlPqDecode = 1u << 0, kCtrlBt2020 = 1u << 1, kCtrlToneMapping = 1u << 2, kCtrlSegmented = 1u << 3,
                         kCtrlAuxBrightness = 1u << 4, kCtrlSrgbToPanel = 1u << 5, kCtrlSdpColorimetry = 1u << 7;
}  // namespace intel_hdr

struct IntelHdrCaps {
  uint8_t cap[4] = {};
  bool usable = false;          // CAP0 >= 1, CAP1 nits bit, and the EDID's HDR static metadata type 1
  bool sdr_uses_aux = false;    // CAP2 bit 0
};

// The enable's inputs: whether HDR metadata is being sent, and the port's gamut-metadata SDP ability.
struct IntelHdrState {
  bool hdr = false;
  bool port_sends_gamut_sdp = false;
  uint16_t max_cll = 0, max_fall = 0;   // HDR mode only
};

// The GETSET_CTRL_PARAMS value for `state` (12.16.5), from the value read; sRGB-to-panel (bit 5) and unknown bits are kept.
[[nodiscard]] uint8_t intel_hdr_ctrl_value(const IntelHdrCaps& caps, uint8_t display_version, const IntelHdrState& state,
                                           uint8_t current);

class IntelDisplaySklIntelHdrBacklight {
 public:
  IntelDisplaySklIntelHdrBacklight(IDpcdAux& aux, uint8_t display_version) : aux_(aux), version_(display_version) {}

  // Reads TCON_CAP0..3. `edid_hdr_type1` = the EDID has HDR static metadata type 1. NotSupported if unusable.
  [[nodiscard]] AuxBacklightStatus probe(bool edid_hdr_type1);
  // Writes the luminance range (the EDID's min/max in nits, or 0-512 when it gives none) to PANEL_LUMINANCE_OVERRIDE.
  [[nodiscard]] AuxBacklightStatus setup(uint16_t min_nits, uint16_t max_nits);
  [[nodiscard]] AuxBacklightStatus set_level(uint16_t nits);
  // Sets the control bits; `pwm_needed` says whether SDR brightness stays on the PWM (the caller enables it).
  [[nodiscard]] AuxBacklightStatus enable(const IntelHdrState& state, uint16_t nits, bool* pwm_needed);
  // Nothing over AUX; `pwm_needed` says whether the caller turns the PWM to 0.
  [[nodiscard]] AuxBacklightStatus disable(bool* pwm_needed) const;

  [[nodiscard]] const IntelHdrCaps& caps() const { return caps_; }
  [[nodiscard]] uint16_t min_nits() const { return min_; }
  [[nodiscard]] uint16_t max_nits() const { return max_; }

 private:
  IDpcdAux& aux_;
  uint8_t version_;
  IntelHdrCaps caps_;
  bool probed_ = false, aux_brightness_ = false;
  uint16_t min_ = 0, max_ = 512;
};

// ------------------------------------------------------------------ VESA eDP interface (eDP standard, 0x700-0x736)
namespace edp {
inline constexpr uint32_t kDpcdRev = 0x700, kGeneralCap1 = 0x701, kBacklightCap = 0x702, kGeneralCap2 = 0x703,
                          kDisplayControl = 0x720, kBacklightModeSet = 0x721, kBrightnessMsb = 0x722,
                          kTargetLuminance = 0x734;
inline constexpr uint8_t kCap1TconAdjust = 1u << 0, kCap1PinEnable = 1u << 1, kCap1AuxEnable = 1u << 2;
inline constexpr uint8_t kBlCapPwmPin = 1u << 0, kBlCapAuxSet = 1u << 1, kBlCapByteCount = 1u << 2;
inline constexpr uint8_t kCap2LuminanceControl = 1u << 4;
inline constexpr uint8_t kDisplayControlBacklightEnable = 1u << 0;
inline constexpr uint8_t kModeMask = 3, kModeDpcd = 2, kModeLuminanceEnable = 1u << 7;
}  // namespace edp

struct VesaBacklightCaps {
  uint8_t revision = 0, cap1 = 0, backlight_cap = 0, cap2 = 0;
  bool aux_enable = false;       // the backlight enable goes over AUX (else the pin)
  bool aux_set = false;          // brightness over AUX
  bool luminance = false;        // eDP 1.5 luminance control (level in nits)
  uint32_t max_level = 0;        // 0xFF, 0xFFFF, or the luminance maximum in nits
};

class IntelDisplaySklVesaBacklight {
 public:
  explicit IntelDisplaySklVesaBacklight(IDpcdAux& aux) : aux_(aux) {}

  // Reads 0x700-0x703. NotSupported unless the panel takes brightness over AUX (or luminance control) through a TCON that can
  // adjust it. `max_nits` is the luminance maximum used when luminance control is on (the EDID's, 0 = 512).
  [[nodiscard]] AuxBacklightStatus probe(uint16_t max_nits);
  [[nodiscard]] AuxBacklightStatus set_level(uint32_t level);
  // Selects the DPCD (or luminance) mode, enables the backlight over AUX when the panel offers it, and sets the level.
  // `pwm_needed`: the enable is not over AUX, so the caller drives the enable pin and the PWM at full duty.
  [[nodiscard]] AuxBacklightStatus enable(uint32_t level, bool* pwm_needed);
  [[nodiscard]] AuxBacklightStatus disable(bool* pwm_needed);

  [[nodiscard]] const VesaBacklightCaps& caps() const { return caps_; }

 private:
  IDpcdAux& aux_;
  VesaBacklightCaps caps_;
  bool probed_ = false;
};

// ------------------------------------------------------------------ DSI DCS backlight
// The DSI host's DCS transfers (F17 implements this over the DSI command FIFOs).
class IDsiDcs {
 public:
  // A DCS long or short write of `payload` (command byte first) on `port`, in high-speed mode when `high_speed`.
  [[nodiscard]] virtual bool dcs_write(uint8_t port, ConstByteView payload, bool high_speed) = 0;
  // A DCS read of `out.size()` bytes for `command`; false when nothing came back (always on version 11+, 12.15.1).
  [[nodiscard]] virtual bool dcs_read(uint8_t port, uint8_t command, ByteView out) = 0;

 protected:
  IDsiDcs() = default;
  ~IDsiDcs() = default;
};

namespace dcs {
inline constexpr uint8_t kSetDisplayBrightness = 0x51, kWriteControlDisplay = 0x53, kGetControlDisplay = 0x54,
                         kWritePowerSave = 0x55;
inline constexpr uint8_t kControlBctrl = 1u << 5, kControlDd = 1u << 3, kControlBl = 1u << 2;
inline constexpr uint8_t kPowerSaveMedium = 2;
}  // namespace dcs

class IntelDisplaySklDcsBacklight {
 public:
  // `backlight_ports` / `cabc_ports`: the VBT's port masks (bit n = DSI port n).
  IntelDisplaySklDcsBacklight(IDsiDcs& dsi, uint8_t display_version, uint8_t precision_bits, uint8_t backlight_ports,
                              uint8_t cabc_ports);

  [[nodiscard]] uint32_t max_level() const { return max_; }
  [[nodiscard]] AuxBacklightStatus set_level(uint32_t level);
  [[nodiscard]] AuxBacklightStatus enable(uint32_t level);
  [[nodiscard]] AuxBacklightStatus disable();

 private:
  [[nodiscard]] bool write(uint8_t port, ConstByteView payload);

  IDsiDcs& dsi_;
  uint8_t version_;
  uint8_t ports_, cabc_ports_;
  uint32_t max_;
};

}  // namespace hardware::intel_display_skl
