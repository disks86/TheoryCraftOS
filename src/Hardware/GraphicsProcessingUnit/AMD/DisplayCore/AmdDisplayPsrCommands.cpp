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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPsrCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"

namespace hardware::amd_display {

namespace {

// Payload sizes: the structure sizes of DisplayCore.DmubInterface.md less the 4-byte header.
constexpr uint8_t kPsrSetVersionPayload = 8, kPsrCopySettingsPayload = 41, kPsrWordPayload = 4, kPsrEightPayload = 8;
constexpr uint8_t kReplayCopySettingsPayload = 40, kReplayEightPayload = 8, kReplayFourPayload = 4, kReplayBothPayload = 16;
constexpr uint8_t kReplayGeneralPayload = 12;
constexpr uint8_t kPrEnablePayload = 8, kPrCopySettingsPayload = 52, kPrUpdateStatePayload = 24, kPrGeneralPayload = 8;

void put16(ByteView out, uint64_t offset, uint16_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
}
void put32(ByteView out, uint64_t offset, uint32_t value) {
  put16(out, offset, uint16_t(value));
  put16(out, offset + 2, uint16_t(value >> 16));
}

// Zero the slot and write the header; `data` is the payload that follows it. False for a short slot.
[[nodiscard]] bool begin(ByteView command64, uint8_t type, uint8_t sub_type, uint8_t payload, ByteView* data) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(type, sub_type, payload));
  *data = command64.subview(4, payload);
  return true;
}

// struct dmub_alpm_auxless_data at `offset`.
void put_auxless(ByteView d, uint64_t offset, const DmubAlpmAuxless& a) {
  put16(d, offset, a.lfps_setup_ns);
  put16(d, offset + 2, a.lfps_period_ns);
  put16(d, offset + 4, a.lfps_silence_ns);
  put16(d, offset + 6, a.lfps_t1_t2_override_us);
  put16(d, offset + 8, uint16_t(a.lfps_t1_t2_offset_us));
  d[offset + 10] = a.lttpr_count;
}

// struct dmub_cmd_replay_set_power_opt_data / ..._coasting_vtotal_data at `offset`.
void put_replay_power_opt(ByteView d, uint64_t offset, uint32_t power_opt, uint8_t panel) {
  d[offset] = panel;
  put32(d, offset + 4, power_opt);
}
void put_replay_coasting(ByteView d, uint64_t offset, uint32_t vtotal, uint16_t frame_skip, uint8_t panel) {
  put16(d, offset, uint16_t(vtotal));
  d[offset + 2] = kDmubPsrControlVersion1;
  d[offset + 3] = panel;
  put16(d, offset + 4, uint16_t(vtotal >> 16));
  put16(d, offset + 6, frame_skip);
}

// Valid state codes as sorted inclusive ranges.
struct Range {
  uint8_t first, last;
};
template <uint32_t N>
[[nodiscard]] bool in_ranges(const Range (&ranges)[N], uint32_t state) {
  bool found = false;
  for (const Range& r : ranges) found |= uint32_t(state - r.first) <= uint32_t(r.last - r.first);
  return found;
}

}  // namespace

bool dmub_build_psr_set_version(ByteView command64, DmubPsrVersion version, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::SetVersion), kPsrSetVersionPayload, &d)) [[unlikely]] return false;
  put32(d, 0, uint32_t(version));
  d[4] = kDmubPsrControlVersion1;
  d[5] = panel;
  return true;
}

bool dmub_build_psr_copy_settings(ByteView command64, const DmubPsrCopySettings& s) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::CopySettings), kPsrCopySettingsPayload, &d)) [[unlikely]] return false;
  put32(d, 0x00, s.debug);
  put16(d, 0x04, s.psr_level);
  d[0x06] = s.dpp;
  d[0x07] = s.mpcc;
  d[0x08] = s.opp;
  d[0x09] = s.otg;
  d[0x0A] = s.dig_fe;
  d[0x0B] = s.dig_be;
  d[0x0C] = s.dp_phy;
  d[0x0D] = s.aux;
  d[0x0E] = s.smu_optimizations;
  d[0x0F] = s.frame_delay;
  d[0x10] = s.frame_capture_indication;
  d[0x11] = s.su_y_granularity;
  d[0x12] = s.line_capture_indication;
  d[0x13] = s.multi_display_optimizations;
  put16(d, 0x14, s.init_sdp_deadline);
  d[0x16] = s.rate_control_caps;
  d[0x17] = s.force_ffu_mode;
  put32(d, 0x18, s.line_time_us);
  d[0x1C] = s.fec_enabled;
  d[0x1D] = s.fec_enable_delay_100us;
  d[0x1E] = kDmubPsrControlVersion1;
  d[0x1F] = s.panel;
  d[0x20] = s.dsc_enabled;
  d[0x21] = s.use_phy_fsm;
  d[0x22] = s.relock_delay_frames;
  d[0x23] = s.esd_recovery;
  put16(d, 0x24, s.dsc_slice_height);
  put16(d, 0x26, s.poweroff_before_vertical_line);
  d[0x28] = s.power_down_phy_before_disable_stream;
  return true;
}

bool dmub_build_psr_enable(ByteView command64, bool enable, uint8_t panel) {
  ByteView d;
  const DmubPsrCommand sub = enable ? DmubPsrCommand::Enable : DmubPsrCommand::Disable;
  if (!begin(command64, kDmubCmdPsr, uint8_t(sub), kPsrWordPayload, &d)) [[unlikely]] return false;
  d[0] = kDmubPsrControlVersion1;
  d[1] = panel;
  return true;
}

bool dmub_build_psr_set_level(ByteView command64, uint16_t level, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::SetLevel), kPsrWordPayload, &d)) [[unlikely]] return false;
  put16(d, 0, level);
  d[2] = kDmubPsrControlVersion1;
  d[3] = panel;
  return true;
}

bool dmub_build_psr_force_static(ByteView command64, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::ForceStatic), kPsrWordPayload, &d)) [[unlikely]] return false;
  d[0] = kDmubPsrControlVersion1;
  d[1] = panel;
  return true;
}

bool dmub_build_psr_set_vtotal(ByteView command64, uint16_t vtotal_idle, uint16_t vtotal_su, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::SetSinkVtotalInPsrActive), kPsrEightPayload, &d)) [[unlikely]] return false;
  put16(d, 0, vtotal_idle);
  d[2] = kDmubPsrControlVersion1;
  d[3] = panel;
  put16(d, 4, vtotal_su);
  return true;
}

bool dmub_build_psr_set_power_opt(ByteView command64, uint32_t power_opt, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPsr, uint8_t(DmubPsrCommand::SetPowerOpt), kPsrEightPayload, &d)) [[unlikely]] return false;
  d[0] = kDmubPsrControlVersion1;
  d[1] = panel;
  put32(d, 4, power_opt);
  return true;
}

bool dmub_build_replay_copy_settings(ByteView command64, const DmubReplayCopySettings& s) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::CopySettings), kReplayCopySettingsPayload, &d)) [[unlikely]] return false;
  put32(d, 0x00, s.debug);
  put32(d, 0x04, s.flags);
  d[0x08] = s.dpp;
  d[0x09] = s.otg;
  d[0x0A] = s.dig_fe;
  d[0x0B] = s.dig_be;
  d[0x0C] = s.aux;
  d[0x0D] = s.panel;
  d[0x0E] = s.pixel_deviation_per_line;
  d[0x0F] = s.max_deviation_line;
  put32(d, 0x10, s.line_time_ns);
  d[0x14] = s.dp_phy;
  d[0x15] = s.smu_optimizations;
  d[0x16] = s.timing_sync_supported;
  d[0x17] = s.use_phy_fsm;
  put_auxless(d, 0x18, s.auxless);
  d[0x24] = s.hpo_stream_encoder;
  d[0x25] = s.hpo_link_encoder;
  d[0x26] = s.fast_resync_in_ultra_sleep;
  return true;
}

bool dmub_build_replay_enable(ByteView command64, bool enable, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::Enable), kReplayEightPayload, &d)) [[unlikely]] return false;
  d[0] = enable;
  d[1] = panel;
  return true;
}

bool dmub_build_replay_set_power_opt(ByteView command64, uint32_t power_opt, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetPowerOpt), kReplayEightPayload, &d)) [[unlikely]] return false;
  put_replay_power_opt(d, 0, power_opt, panel);
  return true;
}

bool dmub_build_replay_set_coasting_vtotal(ByteView command64, uint32_t vtotal, uint16_t frame_skip, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetCoastingVtotal), kReplayEightPayload, &d)) [[unlikely]] return false;
  put_replay_coasting(d, 0, vtotal, frame_skip, panel);
  return true;
}

bool dmub_build_replay_set_power_opt_and_coasting_vtotal(ByteView command64, uint32_t power_opt, uint32_t vtotal, uint16_t frame_skip,
                                                         uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetPowerOptAndCoastingVtotal), kReplayBothPayload, &d)) [[unlikely]] {
    return false;
  }
  put_replay_power_opt(d, 0, power_opt, panel);
  put_replay_coasting(d, 8, vtotal, frame_skip, panel);
  return true;
}

bool dmub_build_replay_set_timing_sync(ByteView command64, bool supported, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetTimingSyncSupported), kReplayFourPayload, &d)) [[unlikely]] return false;
  d[0] = panel;
  d[1] = supported;
  return true;
}

bool dmub_build_replay_set_frameupdate_timer(ByteView command64, bool enable, uint16_t frame_count, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetResidencyFrameupdateTimer), kReplayFourPayload, &d)) [[unlikely]] {
    return false;
  }
  d[0] = panel;
  d[1] = enable;
  put16(d, 2, frame_count);
  return true;
}

bool dmub_build_replay_set_pseudo_vtotal(ByteView command64, uint16_t vtotal, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetPseudoVtotal), kReplayFourPayload, &d)) [[unlikely]] return false;
  d[0] = panel;
  put16(d, 1, vtotal);   // the structure is packed: vtotal at byte 1
  return true;
}

bool dmub_build_replay_disable_adaptive_sync_sdp(ByteView command64, bool force_disabled, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::DisabledAdaptiveSyncSdp), kReplayFourPayload, &d)) [[unlikely]] return false;
  d[0] = panel;
  d[1] = force_disabled;
  return true;
}

bool dmub_build_replay_general(ByteView command64, DmubReplayGeneral subtype, uint32_t param1, uint32_t param2, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdReplay, uint8_t(DmubReplayCommand::SetGeneralCmd), kReplayGeneralPayload, &d)) [[unlikely]] return false;
  d[0] = panel;
  d[1] = uint8_t(subtype);
  put32(d, 4, param1);
  put32(d, 8, param2);
  return true;
}

bool dmub_build_panel_replay_copy_settings(ByteView command64, const DmubPanelReplayCopySettings& s) {
  ByteView d;
  if (!begin(command64, kDmubCmdPanelReplay, uint8_t(DmubPanelReplayCommand::CopySettings), kPrCopySettingsPayload, &d)) [[unlikely]] {
    return false;
  }
  put32(d, 0x00, s.debug);
  put32(d, 0x04, s.flags);
  d[0x08] = s.dpp;
  d[0x09] = s.otg;
  d[0x0A] = s.dig_fe;
  d[0x0B] = s.dig_be;
  d[0x0C] = s.aux;
  d[0x0D] = s.panel;
  d[0x0E] = s.dp_phy;
  d[0x0F] = s.smu_optimizations;
  put32(d, 0x10, s.line_time_ns);
  put32(d, 0x14, s.pixel_clock_100hz);
  put32(d, 0x18, s.sink_pixel_clock_100hz);
  put_auxless(d, 0x1C, s.auxless);
  put16(d, 0x28, s.dsc_slice_height);
  d[0x2A] = s.use_phy_fsm;
  d[0x2B] = s.hpo_stream_encoder;
  d[0x2C] = s.hpo_link_encoder;
  d[0x2D] = s.su_granularity_needed;
  put16(d, 0x2E, s.su_x_granularity);
  put16(d, 0x30, s.su_y_granularity_extended);
  d[0x32] = s.su_y_granularity;
  d[0x33] = s.main_link_activity_option;
  return true;
}

bool dmub_build_panel_replay_enable(ByteView command64, bool enable, uint8_t panel, uint8_t hpo_stream_encoder, uint8_t hpo_link_encoder) {
  ByteView d;
  if (!begin(command64, kDmubCmdPanelReplay, uint8_t(DmubPanelReplayCommand::Enable), kPrEnablePayload, &d)) [[unlikely]] return false;
  d[0] = enable;
  d[1] = panel;
  d[4] = hpo_stream_encoder;
  d[5] = hpo_link_encoder;
  return true;
}

bool dmub_build_panel_replay_update_state(ByteView command64, const DmubPanelReplayState& state, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPanelReplay, uint8_t(DmubPanelReplayCommand::UpdateState), kPrUpdateStatePayload, &d)) [[unlikely]] {
    return false;
  }
  d[0] = panel;
  put32(d, 4, state.update_flags);
  put32(d, 8, state.coasting_vtotal);
  put32(d, 12, state.sync_mode);
  put32(d, 16, state.pseudo_vtotal);
  put32(d, 20, state.runtime_flags);
  return true;
}

bool dmub_build_panel_replay_general(ByteView command64, uint8_t subtype, uint32_t data, uint8_t panel) {
  ByteView d;
  if (!begin(command64, kDmubCmdPanelReplay, uint8_t(DmubPanelReplayCommand::GeneralCmd), kPrGeneralPayload, &d)) [[unlikely]] return false;
  d[0] = panel;
  d[1] = subtype;
  put32(d, 4, data);
  return true;
}

bool dmub_psr_state_valid(uint32_t state) {
  static constexpr Range kRanges[] = {{0x00, 0x00}, {0x10, 0x11}, {0x20, 0x22}, {0x30, 0x31}, {0x40, 0x44},
                                      {0x4A, 0x4F}, {0x50, 0x53}, {0x60, 0x62}};
  return in_ranges(kRanges, state);
}

bool dmub_replay_state_valid(uint32_t state) {
  static constexpr Range kRanges[] = {{0x00, 0x00}, {0x10, 0x11}, {0x20, 0x21}, {0x30, 0x31}, {0x40, 0x45},
                                      {0x4A, 0x4B}, {0x50, 0x52}, {0x5A, 0x5B}, {0x60, 0x62}};
  return in_ranges(kRanges, state);
}

bool dmub_panel_replay_state_valid(uint32_t state) {
  static constexpr Range kRanges[] = {{0x00, 0x01}, {0x10, 0x10}, {0x20, 0x20}, {0x30, 0x36}};
  return in_ranges(kRanges, state);
}

}  // namespace hardware::amd_display
