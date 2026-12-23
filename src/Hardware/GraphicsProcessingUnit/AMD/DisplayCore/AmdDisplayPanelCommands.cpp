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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanelCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"

namespace hardware::amd_display {

namespace {

// Payload sizes: the structure sizes of DisplayCore.DmubInterface.md less the 4-byte header.
constexpr uint8_t kAbmSetPipePayload = 8;
constexpr uint8_t kAbmSetBacklightPayload = 32;
constexpr uint8_t kAbmWordPayload = 8;        // set_level, set_ambient_level, set_pwm_frac, set_event
constexpr uint8_t kAbmPausePayload = 4;
constexpr uint8_t kAbmInitConfigPayload = 14;
constexpr uint8_t kAbmQueryCapsPayload = 32;
constexpr uint8_t kPanelCntlPayload = 32;
constexpr uint8_t kLvtmaControlPayload = 8;
constexpr uint32_t kBacklightFull = 0x10000;

void put_le16(ByteView out, uint64_t offset, uint16_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
}
void put_le32(ByteView out, uint64_t offset, uint32_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
  out[offset + 2] = uint8_t(value >> 16);
  out[offset + 3] = uint8_t(value >> 24);
}
uint32_t get_le32(ConstByteView in, uint64_t offset) {
  return uint32_t(in[offset]) | uint32_t(in[offset + 1]) << 8 | uint32_t(in[offset + 2]) << 16 | uint32_t(in[offset + 3]) << 24;
}

// Zero the slot and write the header; the payload view follows it. False for a short slot.
[[nodiscard]] bool begin(ByteView command64, uint8_t type, uint8_t sub_type, uint8_t payload, ByteView* data) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(type, sub_type, payload));
  *data = command64.subview(4, payload);
  return true;
}

[[nodiscard]] bool abm_word(ByteView command64, DmubAbmCommand sub, uint32_t value, uint8_t panel_mask) {
  if (panel_mask == 0) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(sub), kAbmWordPayload, &d)) [[unlikely]] return false;
  put_le32(d, 0, value);
  d[4] = kDmubAbmControlVersion1;
  d[5] = panel_mask;
  return true;
}

[[nodiscard]] bool known_option(DmubAbmPipeOption o) {
  switch (o) {
    case DmubAbmPipeOption::GraduallyDisable: case DmubAbmPipeOption::Normal:
    case DmubAbmPipeOption::ImmediateKeepGainDisable: case DmubAbmPipeOption::ImmediatelyDisable:
      return true;
  }
  return false;
}

[[nodiscard]] bool parse_format(ConstByteView in, DmubFixedPointFormat* out) {
  if (in[0] > 1 || uint32_t(in[1]) + in[2] > 32) [[unlikely]] return false;
  out->sign = in[0] != 0;
  out->integer_bits = in[1];
  out->fraction_bits = in[2];
  return true;
}

[[nodiscard]] bool parse_caps(ConstByteView in, DmubAbmCaps* out) {
  if (in[0] > kDmubAbmMaxHgBins || in[1] > kDmubAbmMaxAceSegments) [[unlikely]] return false;
  DmubAbmCaps caps;
  caps.num_hg_bins = in[0];
  caps.num_ace_segments = in[1];
  if (!parse_format(in.subview(4, 4), &caps.ace_thresholds) || !parse_format(in.subview(8, 4), &caps.ace_offsets) ||
      !parse_format(in.subview(12, 4), &caps.ace_slopes)) [[unlikely]] {
    return false;
  }
  *out = caps;
  return true;
}

}  // namespace

bool dmub_build_abm_set_pipe(ByteView command64, const DmubAbmSetPipe& p) {
  if (!known_option(p.option)) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::SetPipe), kAbmSetPipePayload, &d)) [[unlikely]] return false;
  d[0] = p.otg_instance;
  d[1] = p.panel_instance;
  d[2] = uint8_t(p.option);
  d[3] = p.ramping_boundary;
  d[4] = p.pwrseq_instance;
  return true;
}

bool dmub_build_abm_set_backlight(ByteView command64, const DmubAbmSetBacklight& b) {
  if (b.panel_mask == 0 || b.user_level > kBacklightFull) [[unlikely]] return false;
  if (b.control != DmubBacklightControl::Pwm && b.control != DmubBacklightControl::VesaAux && b.control != DmubBacklightControl::AmdAux) [[unlikely]] {
    return false;
  }
  if (b.min_luminance > b.max_luminance || b.min_backlight_pwm > b.max_backlight_pwm) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::SetBacklight), kAbmSetBacklightPayload, &d)) [[unlikely]] return false;
  put_le32(d, 0x00, b.frame_ramp);
  put_le32(d, 0x04, b.user_level);
  d[0x08] = kDmubAbmControlVersion1;
  d[0x09] = b.panel_mask;
  d[0x0A] = b.aux_instance;
  put_le32(d, 0x0C, uint32_t(b.control));
  put_le32(d, 0x10, b.min_luminance);
  put_le32(d, 0x14, b.max_luminance);
  put_le32(d, 0x18, b.min_backlight_pwm);
  put_le32(d, 0x1C, b.max_backlight_pwm);
  return true;
}

bool dmub_build_abm_set_level(ByteView command64, uint32_t level, uint8_t panel_mask) {
  return abm_word(command64, DmubAbmCommand::SetLevel, level, panel_mask);
}

bool dmub_build_abm_set_ambient_level(ByteView command64, uint32_t lux, uint8_t panel_mask) {
  return abm_word(command64, DmubAbmCommand::SetAmbientLevel, lux, panel_mask);
}

bool dmub_build_abm_set_pwm_frac(ByteView command64, bool fractional, uint8_t panel_mask) {
  return abm_word(command64, DmubAbmCommand::SetPwmFrac, fractional ? 1 : 0, panel_mask);
}

bool dmub_build_abm_set_event(ByteView command64, uint32_t scaling_strength_mapping, bool scaling_enable, uint8_t panel_mask) {
  if (panel_mask == 0) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::SetEvent), kAbmWordPayload, &d)) [[unlikely]] return false;
  put_le32(d, 0, scaling_strength_mapping);
  d[4] = scaling_enable ? 1 : 0;
  d[5] = panel_mask;
  return true;
}

bool dmub_build_abm_pause(ByteView command64, uint8_t panel_mask, uint8_t otg_instance, bool pause) {
  if (panel_mask == 0) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::Pause), kAbmPausePayload, &d)) [[unlikely]] return false;
  d[0] = panel_mask;
  d[1] = otg_instance;
  d[2] = pause ? 1 : 0;
  return true;
}

bool dmub_build_abm_init_config(ByteView command64, uint64_t address, uint16_t bytes, uint8_t panel_mask) {
  // The firmware copies an abm_config_table; a buffer smaller than one, or no address, is refused.
  if (panel_mask == 0 || address == 0 || bytes < kDmubAbmConfigTableBytes) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::InitConfig), kAbmInitConfigPayload, &d)) [[unlikely]] return false;
  put_le32(d, 0x0, uint32_t(address));
  put_le32(d, 0x4, uint32_t(address >> 32));
  put_le16(d, 0x8, bytes);
  d[0xA] = kDmubAbmControlVersion1;
  d[0xB] = panel_mask;
  return true;
}

bool dmub_build_abm_query_caps(ByteView command64, uint8_t panel_instance) {
  ByteView d;
  if (!begin(command64, kDmubCmdAbm, uint8_t(DmubAbmCommand::QueryCaps), kAbmQueryCapsPayload, &d)) [[unlikely]] return false;
  d[0] = panel_instance;
  return true;
}

bool dmub_parse_abm_caps(ConstByteView reply64, DmubAbmCaps* software, DmubAbmCaps* hardware) {
  if (reply64.size() < 4u + kAbmQueryCapsPayload) [[unlikely]] return false;
  if (reply64[0] != kDmubCmdAbm || reply64[1] != uint8_t(DmubAbmCommand::QueryCaps)) [[unlikely]] return false;
  const ConstByteView d = reply64.subview(4, kAbmQueryCapsPayload);
  DmubAbmCaps sw, hw;
  if (!parse_caps(d.subview(0, 16), &sw) || !parse_caps(d.subview(16, 16), &hw)) [[unlikely]] return false;
  *software = sw;
  *hardware = hw;
  return true;
}

bool dmub_build_panel_cntl(ByteView command64, DmubPanelCntlCommand command, uint32_t pwrseq_instance) {
  if (command != DmubPanelCntlCommand::HwInit && command != DmubPanelCntlCommand::QueryBacklightInfo) [[unlikely]] return false;
  ByteView d;
  if (!begin(command64, kDmubCmdPanelCntl, uint8_t(command), kPanelCntlPayload, &d)) [[unlikely]] return false;
  put_le32(d, 0, pwrseq_instance);
  return true;
}

bool dmub_parse_panel_cntl(ConstByteView reply64, DmubPanelInfo* info) {
  if (reply64.size() < 4u + kPanelCntlPayload) [[unlikely]] return false;
  if (reply64[0] != kDmubCmdPanelCntl || reply64[1] > uint8_t(DmubPanelCntlCommand::QueryBacklightInfo)) [[unlikely]] return false;
  const ConstByteView d = reply64.subview(4, kPanelCntlPayload);
  DmubPanelInfo out;
  out.pwrseq_instance = get_le32(d, 0x00);
  out.current_backlight = get_le32(d, 0x04);
  out.bl_pwm_cntl = get_le32(d, 0x08);
  out.bl_pwm_period_cntl = get_le32(d, 0x0C);
  out.bl_pwm_ref_div1 = get_le32(d, 0x10);
  out.backlight_on = (d[0x14] & 1) != 0;
  out.powered_on = (d[0x14] & 2) != 0;
  out.bl_pwm_ref_div2 = get_le32(d, 0x18);
  *info = out;
  return true;
}

bool dmub_build_lvtma_control(ByteView command64, DmubLvtmaAction action, bool bypass_wait, uint8_t pwrseq_instance) {
  switch (action) {
    case DmubLvtmaAction::BacklightOff: case DmubLvtmaAction::BacklightOn: case DmubLvtmaAction::PowerOn: case DmubLvtmaAction::PowerOff:
      break;
    default:
      return false;
  }
  ByteView d;
  if (!begin(command64, kDmubCmdVbios, kDmubVbiosLvtmaControl, kLvtmaControlPayload, &d)) [[unlikely]] return false;
  d[0] = uint8_t(action);
  d[1] = bypass_wait ? 1 : 0;
  d[4] = pwrseq_instance;
  return true;
}

}  // namespace hardware::amd_display
