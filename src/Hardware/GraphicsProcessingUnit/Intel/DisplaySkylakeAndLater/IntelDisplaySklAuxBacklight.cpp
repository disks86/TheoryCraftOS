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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAuxBacklight.hpp"

namespace hardware::intel_display_skl {
namespace {

bool read_bytes(IDpcdAux& aux, uint32_t address, ByteView out) { return aux.dpcd_read(address, out); }

bool write_bytes(IDpcdAux& aux, uint32_t address, ConstByteView data) { return aux.dpcd_write(address, data); }

bool write_byte(IDpcdAux& aux, uint32_t address, uint8_t value) {
  const uint8_t data[1] = {value};
  return aux.dpcd_write(address, ConstByteView(data));
}

}  // namespace

const char* aux_backlight_status_name(AuxBacklightStatus status) {
  switch (status) {
    case AuxBacklightStatus::Ok: return "ok";
    case AuxBacklightStatus::AuxFailed: return "AUX transfer failed";
    case AuxBacklightStatus::NotSupported: return "interface not offered";
    case AuxBacklightStatus::NotSetUp: return "not probed";
    case AuxBacklightStatus::BadLevel: return "level above maximum";
    case AuxBacklightStatus::DcsFailed: return "DCS command failed";
  }
  return "?";
}

AuxBacklightChoice aux_backlight_choice(VbtBacklightControl type, uint8_t edp_revision) {
  AuxBacklightChoice c;
  c.try_vesa = type == VbtBacklightControl::VesaEdpAux || edp_revision >= kEdpRevision15;
  c.try_intel = type == VbtBacklightControl::DisplayDdi && edp_revision <= kEdpRevision14b;
  return c;
}

// ------------------------------------------------------------------ source OUI

AuxBacklightStatus aux_write_source_oui(IDpcdAux& aux, driver::ITimeSource& time, uint32_t refresh_timeout_ms, bool* written) {
  if (written != nullptr) *written = false;
  uint8_t current[3] = {};
  if (!read_bytes(aux, kDpcdSourceOui, ByteView(current))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  if (current[0] == kIntelOui[0] && current[1] == kIntelOui[1] && current[2] == kIntelOui[2]) return AuxBacklightStatus::Ok;
  if (!write_bytes(aux, kDpcdSourceOui, ConstByteView(kIntelOui))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  if (written != nullptr) *written = true;
  time.delay_us(uint64_t{refresh_timeout_ms} * 1000);
  return AuxBacklightStatus::Ok;
}

// ------------------------------------------------------------------ Intel HDR

uint8_t intel_hdr_ctrl_value(const IntelHdrCaps& caps, uint8_t display_version, const IntelHdrState& state, uint8_t current) {
  using namespace intel_hdr;
  const uint8_t cap1 = caps.cap[1];
  const uint8_t managed = kCtrlPqDecode | kCtrlBt2020 | kCtrlToneMapping | kCtrlSegmented | kCtrlAuxBrightness | kCtrlSdpColorimetry;
  uint8_t v = uint8_t(current & ~managed);
  const bool hdr = state.hdr;
  v |= hdr && (cap1 & kCapPqDecode) != 0 ? kCtrlPqDecode : 0;
  v |= hdr && (cap1 & kCapBt2020) != 0 ? kCtrlBt2020 : 0;
  v |= hdr && (cap1 & kCapToneMapping) != 0 && display_version >= 11 ? kCtrlToneMapping : 0;
  // Segmented backlight goes with PQ decode whenever HDR metadata is sent.
  v |= hdr && (cap1 & kCapSegmented) != 0 ? kCtrlSegmented : 0;
  v |= hdr || caps.sdr_uses_aux ? kCtrlAuxBrightness : 0;
  v |= (cap1 & kCapSdpColorimetry) != 0 && state.port_sends_gamut_sdp ? kCtrlSdpColorimetry : 0;
  return v;
}

AuxBacklightStatus IntelDisplaySklIntelHdrBacklight::probe(bool edid_hdr_type1) {
  probed_ = false;
  caps_ = IntelHdrCaps{};
  uint8_t cap[4] = {};
  if (!read_bytes(aux_, intel_hdr::kTconCap0, ByteView(cap))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  for (uint32_t i = 0; i < 4; ++i) caps_.cap[i] = cap[i];
  caps_.sdr_uses_aux = (cap[2] & intel_hdr::kCap2SdrAux) != 0;
  caps_.usable = cap[0] >= 1 && (cap[1] & intel_hdr::kCapNits) != 0 && edid_hdr_type1;
  if (!caps_.usable) return AuxBacklightStatus::NotSupported;
  probed_ = true;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklIntelHdrBacklight::setup(uint16_t min_nits, uint16_t max_nits) {
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (max_nits == 0 || min_nits >= max_nits) {
    min_nits = 0;
    max_nits = 512;
  }
  const uint8_t data[4] = {uint8_t(min_nits), uint8_t(min_nits >> 8), uint8_t(max_nits), uint8_t(max_nits >> 8)};
  if (!write_bytes(aux_, intel_hdr::kPanelLuminanceOverride, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  min_ = min_nits;
  max_ = max_nits;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklIntelHdrBacklight::set_level(uint16_t nits) {
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (nits > max_) [[unlikely]] return AuxBacklightStatus::BadLevel;
  const uint8_t data[4] = {uint8_t(nits), uint8_t(nits >> 8), 0, 0};
  if (!write_bytes(aux_, intel_hdr::kBrightnessNits, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklIntelHdrBacklight::enable(const IntelHdrState& state, uint16_t nits, bool* pwm_needed) {
  *pwm_needed = false;
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (nits > max_) [[unlikely]] return AuxBacklightStatus::BadLevel;
  uint8_t current[1] = {};
  if (!read_bytes(aux_, intel_hdr::kCtrl, ByteView(current))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  const uint8_t value = intel_hdr_ctrl_value(caps_, version_, state, current[0]);
  if (value != current[0] && !write_byte(aux_, intel_hdr::kCtrl, value)) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  aux_brightness_ = (value & intel_hdr::kCtrlAuxBrightness) != 0;
  *pwm_needed = !aux_brightness_;
  if (state.hdr) {
    const uint8_t content[4] = {uint8_t(state.max_cll), uint8_t(state.max_cll >> 8), uint8_t(state.max_fall),
                                uint8_t(state.max_fall >> 8)};
    if (!write_bytes(aux_, intel_hdr::kContentLuminance, ConstByteView(content))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  }
  if (!aux_brightness_) return AuxBacklightStatus::Ok;   // SDR on the PWM: the caller sets the PWM level
  return set_level(nits);
}

AuxBacklightStatus IntelDisplaySklIntelHdrBacklight::disable(bool* pwm_needed) const {
  *pwm_needed = probed_ && !aux_brightness_;
  return probed_ ? AuxBacklightStatus::Ok : AuxBacklightStatus::NotSetUp;
}

// ------------------------------------------------------------------ VESA

AuxBacklightStatus IntelDisplaySklVesaBacklight::probe(uint16_t max_nits) {
  probed_ = false;
  caps_ = VesaBacklightCaps{};
  uint8_t regs[4] = {};
  if (!read_bytes(aux_, edp::kDpcdRev, ByteView(regs))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  VesaBacklightCaps c;
  c.revision = regs[0];
  c.cap1 = regs[1];
  c.backlight_cap = regs[2];
  c.cap2 = regs[3];
  c.aux_enable = (c.cap1 & edp::kCap1AuxEnable) != 0;
  c.aux_set = (c.backlight_cap & edp::kBlCapAuxSet) != 0;
  c.luminance = c.revision >= kEdpRevision15 && (c.cap2 & edp::kCap2LuminanceControl) != 0;
  if ((c.cap1 & edp::kCap1TconAdjust) == 0 || !(c.aux_set || c.luminance)) {
    caps_ = c;
    return AuxBacklightStatus::NotSupported;
  }
  c.max_level = c.luminance ? (max_nits != 0 ? max_nits : 512u) : (c.backlight_cap & edp::kBlCapByteCount) != 0 ? 0xFFFFu : 0xFFu;
  caps_ = c;
  probed_ = true;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklVesaBacklight::set_level(uint32_t level) {
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (level > caps_.max_level) [[unlikely]] return AuxBacklightStatus::BadLevel;
  if (caps_.luminance) {
    // PANEL_TARGET_LUMINANCE_VALUE: 24 bits, little endian, millinits.
    const uint32_t millinits = level * 1000u;
    const uint8_t data[3] = {uint8_t(millinits), uint8_t(millinits >> 8), uint8_t(millinits >> 16)};
    if (!write_bytes(aux_, edp::kTargetLuminance, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
    return AuxBacklightStatus::Ok;
  }
  if (caps_.max_level > 0xFF) {
    const uint8_t data[2] = {uint8_t(level >> 8), uint8_t(level)};
    if (!write_bytes(aux_, edp::kBrightnessMsb, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
    return AuxBacklightStatus::Ok;
  }
  if (!write_byte(aux_, edp::kBrightnessMsb, uint8_t(level))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklVesaBacklight::enable(uint32_t level, bool* pwm_needed) {
  *pwm_needed = false;
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (level > caps_.max_level) [[unlikely]] return AuxBacklightStatus::BadLevel;
  uint8_t mode[1] = {};
  if (!read_bytes(aux_, edp::kBacklightModeSet, ByteView(mode))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  const uint8_t wanted = caps_.luminance ? edp::kModeLuminanceEnable
                                         : uint8_t((mode[0] & ~(edp::kModeMask | edp::kModeLuminanceEnable)) | edp::kModeDpcd);
  if (wanted != mode[0] && !write_byte(aux_, edp::kBacklightModeSet, wanted)) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  const AuxBacklightStatus status = set_level(level);
  if (status != AuxBacklightStatus::Ok) [[unlikely]] return status;
  if (caps_.aux_enable) {
    uint8_t control[1] = {};
    if (!read_bytes(aux_, edp::kDisplayControl, ByteView(control))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
    if ((control[0] & edp::kDisplayControlBacklightEnable) == 0 &&
        !write_byte(aux_, edp::kDisplayControl, uint8_t(control[0] | edp::kDisplayControlBacklightEnable))) [[unlikely]] {
      return AuxBacklightStatus::AuxFailed;
    }
  }
  // Brightness over AUX without the enable over AUX: the PWM still runs, at full duty (12.16.5).
  *pwm_needed = !caps_.aux_enable;
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklVesaBacklight::disable(bool* pwm_needed) {
  *pwm_needed = false;
  if (!probed_) [[unlikely]] return AuxBacklightStatus::NotSetUp;
  if (!caps_.aux_enable) {
    *pwm_needed = true;
    return AuxBacklightStatus::Ok;
  }
  uint8_t control[1] = {};
  if (!read_bytes(aux_, edp::kDisplayControl, ByteView(control))) [[unlikely]] return AuxBacklightStatus::AuxFailed;
  if ((control[0] & edp::kDisplayControlBacklightEnable) != 0 &&
      !write_byte(aux_, edp::kDisplayControl, uint8_t(control[0] & ~edp::kDisplayControlBacklightEnable))) [[unlikely]] {
    return AuxBacklightStatus::AuxFailed;
  }
  return AuxBacklightStatus::Ok;
}

// ------------------------------------------------------------------ DSI DCS

IntelDisplaySklDcsBacklight::IntelDisplaySklDcsBacklight(IDsiDcs& dsi, uint8_t display_version, uint8_t precision_bits,
                                                         uint8_t backlight_ports, uint8_t cabc_ports)
    : dsi_(dsi), version_(display_version), ports_(backlight_ports), cabc_ports_(cabc_ports) {
  const uint8_t bits = precision_bits > 16 ? 16 : precision_bits;
  max_ = bits > 8 ? (1u << bits) - 1u : 255u;
}

bool IntelDisplaySklDcsBacklight::write(uint8_t port, ConstByteView payload) { return dsi_.dcs_write(port, payload, true); }

AuxBacklightStatus IntelDisplaySklDcsBacklight::set_level(uint32_t level) {
  if (level > max_) [[unlikely]] return AuxBacklightStatus::BadLevel;
  // One byte, or two big-endian bytes when the maximum is above 255.
  const uint8_t wide[3] = {dcs::kSetDisplayBrightness, uint8_t(level >> 8), uint8_t(level)};
  const uint8_t narrow[2] = {dcs::kSetDisplayBrightness, uint8_t(level)};
  const ConstByteView payload = max_ > 255 ? ConstByteView(wide) : ConstByteView(narrow);
  for (uint8_t port = 0; port < 8; ++port) {
    if (((ports_ >> port) & 1u) == 0) continue;
    if (!write(port, payload)) [[unlikely]] return AuxBacklightStatus::DcsFailed;
  }
  return AuxBacklightStatus::Ok;
}

AuxBacklightStatus IntelDisplaySklDcsBacklight::enable(uint32_t level) {
  if (level > max_) [[unlikely]] return AuxBacklightStatus::BadLevel;
  constexpr uint8_t kBits = dcs::kControlBctrl | dcs::kControlDd | dcs::kControlBl;
  for (uint8_t port = 0; port < 8; ++port) {
    if (((ports_ >> port) & 1u) == 0) continue;
    // Version 11+ hosts send the read request but receive nothing (12.15.1): the value written is just the three bits.
    uint8_t current[1] = {0};
    if (version_ < 11 && !dsi_.dcs_read(port, dcs::kGetControlDisplay, ByteView(current))) current[0] = 0;
    const uint8_t data[2] = {dcs::kWriteControlDisplay, uint8_t(current[0] | kBits)};
    if (!write(port, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::DcsFailed;
  }
  for (uint8_t port = 0; port < 8; ++port) {
    if (((cabc_ports_ >> port) & 1u) == 0) continue;
    const uint8_t data[2] = {dcs::kWritePowerSave, dcs::kPowerSaveMedium};
    if (!write(port, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::DcsFailed;
  }
  return set_level(level);
}

AuxBacklightStatus IntelDisplaySklDcsBacklight::disable() {
  AuxBacklightStatus status = set_level(0);
  if (status != AuxBacklightStatus::Ok) [[unlikely]] return status;
  for (uint8_t port = 0; port < 8; ++port) {
    if (((cabc_ports_ >> port) & 1u) == 0) continue;
    const uint8_t data[2] = {dcs::kWritePowerSave, 0};
    if (!write(port, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::DcsFailed;
  }
  constexpr uint8_t kBits = dcs::kControlBctrl | dcs::kControlDd | dcs::kControlBl;
  for (uint8_t port = 0; port < 8; ++port) {
    if (((ports_ >> port) & 1u) == 0) continue;
    uint8_t current[1] = {0};
    if (version_ < 11 && !dsi_.dcs_read(port, dcs::kGetControlDisplay, ByteView(current))) current[0] = 0;
    const uint8_t data[2] = {dcs::kWriteControlDisplay, uint8_t(current[0] & ~kBits)};
    if (!write(port, ConstByteView(data))) [[unlikely]] return AuxBacklightStatus::DcsFailed;
  }
  return AuxBacklightStatus::Ok;
}

}  // namespace hardware::intel_display_skl
