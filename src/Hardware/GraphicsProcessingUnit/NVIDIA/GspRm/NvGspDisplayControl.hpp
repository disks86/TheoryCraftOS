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

// Output control through GSP-RM (docs/Hardware/Nvidia/GspRm.md section 12.4): every NV0073 control of the table, sent on the client's
// NV04_DISPLAY_COMMON object (0x00730000, allocated by NvGspDisplay::bring_up) in the layout and with the number of the bound version.
// SOR assignment, active displays, connect state, DFP info, DP AUX transfers and link training with RM's retry protocol, lane drive
// levels, eDP indexed link rates, stream configuration (SST and MST), MST display IDs, audio, HDMI, EDID and the backlight.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplay.hpp"

namespace hardware::nv_gsp {

// RM asks the host to retry (busy status with a non-zero retryTimeMs in the reply): at most this many attempts in all, waiting
// retryTimeMs between them.
inline constexpr uint32_t kDpAttempts = 3;
inline constexpr uint32_t kDpAuxMaxBytes = 16;
inline constexpr uint32_t kDpMaxLanes = 8;
inline constexpr uint32_t kDpMaxIndexedRates = 8;
inline constexpr uint32_t kDpMaxPhyRepeaters = 8;
inline constexpr uint32_t kEdidMaxBytes = 2048;
inline constexpr uint32_t kEldMaxBytes = 96;
inline constexpr uint32_t kHdmiOdPacketBytes = 10;

// --- SOR assignment

struct NvGspSorAssignment {
  uint32_t sor = 0;                                         // the SOR that now drives the display
  uint32_t display_masks[4] = {}, sor_types[4] = {};        // sorAssignListWithTag
  uint8_t reserved_sor_mask = 0;
};
// NV0073_CTRL_CMD_DFP_ASSIGN_SOR: `audio_optimal` sets the AUDIO flag. BadReply when no SOR of the reply carries the display.
[[nodiscard]] NvGspRmResult nv_gsp_dfp_assign_sor(NvGspRmClient& client, uint32_t display_id, uint8_t sor_exclude_mask, bool audio_optimal,
                                                  NvGspSorAssignment* out);

// --- state queries

// SYSTEM_GET_ACTIVE (0x730126 / 0x73010c): the display driven by `head` (0 when none).
[[nodiscard]] NvGspRmResult nv_gsp_display_get_active(NvGspRmClient& client, uint32_t head, uint32_t* display_id);
// SYSTEM_GET_CONNECT_STATE (0x730122 / 0x730108): which displays of `mask` are connected.
[[nodiscard]] NvGspRmResult nv_gsp_display_connect_state(NvGspRmClient& client, uint32_t mask, uint32_t* connected);

struct NvGspDfpInfo {
  uint32_t flags = 0;
  uint32_t flags2 = 0;           // 535.113.01
  uint32_t uhbr_supported = 0;   // 570.144 (UHBRSupportedByDfp)
  uint32_t signal = 0, lanes = 0, link_bw = 0, phy_repeaters = 0;
  bool hdmi_capable = false, embedded_dp = false;
};
[[nodiscard]] NvGspRmResult nv_gsp_dfp_get_info(NvGspRmClient& client, uint32_t display_id, NvGspDfpInfo* out);

// --- DP AUX and link training

struct NvGspAuxTransfer {
  uint32_t display_id = 0;
  uint32_t cmd = 0;             // NV0073_CTRL_DP_AUXCH_CMD: TYPE 3, I2C_MOT 2, REQ_TYPE 1:0
  uint32_t addr = 0;
  ByteView data;                // 0 bytes: an address-only transfer; at most 16; read data comes back into it
  // Out:
  uint32_t reply_type = 0;      // RM's replyType
  uint32_t reply_size = 0;      // RM's size field after the transfer
  uint32_t attempts = 0;
};
// NV0073_CTRL_CMD_DP_AUXCH_CTRL with the retry protocol. An address-only transfer is sent as a write without MOT.
[[nodiscard]] NvGspRmResult nv_gsp_dp_aux(NvGspRmClient& client, driver::ITimeSource& time, NvGspAuxTransfer* transfer);

struct NvGspLinkTraining {
  uint32_t display_id = 0;
  uint32_t lanes = 0;           // 1, 2, 4 or 8
  uint32_t link_bw = 0;         // DPCD code (0x06, 0x0a, 0x14, 0x1e, ...)
  uint32_t phy_repeaters = 0;   // the LTTPR count: targets count .. 1, then the sink
  bool mst = false;
  bool enhanced_framing = false;
  bool post_lt_adjust = false;  // POST_LT_ADJ_REQ_GRANTED (sink target only)
};
struct NvGspLinkTrainingResult {
  NvGspRmResult rm;
  uint32_t failed_target = 0;   // the target being trained when it failed (0 = the sink)
  uint32_t err = 0;             // RM's `err` word of that attempt
  bool ok() const { return rm.ok() && err == 0; }
};
// The DP_CTRL command and data words for one target.
[[nodiscard]] uint32_t nv_gsp_dp_train_cmd(const NvGspLinkTraining& training, uint32_t target);
[[nodiscard]] uint32_t nv_gsp_dp_train_data(const NvGspLinkTraining& training, uint32_t target);
// NV0073_CTRL_CMD_DP_CTRL for each target from the LTTPR count down to 0, with the retry protocol; a non-zero `err` fails the training.
[[nodiscard]] NvGspLinkTrainingResult nv_gsp_dp_train(NvGspRmClient& client, driver::ITimeSource& time, const NvGspLinkTraining& training);

struct NvGspLaneLevel {
  uint8_t pre_emphasis = 0, drive_current = 0;   // 0..3 each
};
// NV0073_CTRL_CMD_DP_SET_LANE_DATA for `lanes` (1..8) lanes.
[[nodiscard]] NvGspRmResult nv_gsp_dp_set_lane_data(NvGspRmClient& client, uint32_t display_id, ArrayView<const NvGspLaneLevel> lanes);

// NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES: `rates_10khz` are the eDP sink's SUPPORTED_LINK_RATES in 10 kHz units, by their DPCD
// index; each entry sent is rate x 10 / 200. `link_bw` (may be null) receives RM's link-bandwidth table and `count` its length.
[[nodiscard]] NvGspRmResult nv_gsp_dp_indexed_link_rates(NvGspRmClient& client, uint32_t display_id, ArrayView<const uint32_t> rates_10khz,
                                                         uint16_t* link_bw, uint32_t* count);

struct NvGspStreamConfig {
  uint32_t head = 0, sor = 0, dp_link = 0;
  bool mst = false;
  bool enable_override = false;
  uint32_t hblank_sym = 0, vblank_sym = 0, color_format = 0;
  bool two_head_one_or = false;
  // SST
  bool enhanced_framing = false;
  uint32_t tu_size = 64, watermark = 0;
  uint32_t actual_pclk_hz = 0, link_clk_hz = 0;   // 535.113.01 only
  // MST
  uint32_t slot_start = 0, slot_end = 0, pbn = 0, timeslice = 0;
  bool send_act = false;
  bool audio_over_right_panel = false;
};
[[nodiscard]] NvGspRmResult nv_gsp_dp_config_stream(NvGspRmClient& client, const NvGspStreamConfig& config);

// MST display IDs: DP_TOPOLOGY_ALLOCATE_DISPLAYID on the root display ID (`preferred` 0 = any), DP_TOPOLOGY_FREE_DISPLAYID.
[[nodiscard]] NvGspRmResult nv_gsp_dp_allocate_display_id(NvGspRmClient& client, uint32_t display_id, uint32_t preferred, uint32_t* assigned);
[[nodiscard]] NvGspRmResult nv_gsp_dp_free_display_id(NvGspRmClient& client, uint32_t display_id);

// --- audio

struct NvGspEld {
  uint32_t display_id = 0;
  ConstByteView eld;            // at most 96 bytes
  uint32_t max_freq = 0;
  bool present = false;         // CTRL_PD
  bool eld_valid = false;       // CTRL_ELDV
  uint32_t device_entry = 0;
};
[[nodiscard]] NvGspRmResult nv_gsp_dfp_set_eld(NvGspRmClient& client, const NvGspEld& eld);
[[nodiscard]] NvGspRmResult nv_gsp_dfp_set_audio_enable(NvGspRmClient& client, uint32_t display_id, bool enable);
[[nodiscard]] NvGspRmResult nv_gsp_dp_set_audio_mute(NvGspRmClient& client, uint32_t display_id, bool mute);
[[nodiscard]] NvGspRmResult nv_gsp_hdmi_set_audio_mute(NvGspRmClient& client, uint32_t display_id, bool mute);

// --- HDMI

[[nodiscard]] NvGspRmResult nv_gsp_hdmi_enable(NvGspRmClient& client, uint32_t display_id, bool enable);
// SET_HDMI_SINK_CAPS with the NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_SINK_CAPS bits.
[[nodiscard]] NvGspRmResult nv_gsp_hdmi_set_sink_caps(NvGspRmClient& client, uint32_t display_id, uint32_t caps);
// The 10-byte OD packet of 12.4: a general control packet (type 0x03) whose byte 3 is 0x10 to enable, 0x01 to disable.
void nv_gsp_hdmi_od_packet(bool enable, ByteView packet);
// SET_OD_PACKET with that packet: transmitControl ENABLE, with OTHER_FRAME, SINGLE_FRAME and ON_HBLANK off and VIDEO_FMT software
// controlled (the other fields 0).
[[nodiscard]] NvGspRmResult nv_gsp_hdmi_set_od_packet(NvGspRmClient& client, uint32_t display_id, bool enable);

// --- EDID and backlight

// SPECIFIC_GET_EDID_V2: the EDID into `edid` (cleared first). BadReply for a reported size above 2048.
[[nodiscard]] NvGspRmResult nv_gsp_display_get_edid(NvGspRmClient& client, uint32_t display_id, ByteBuffer* edid);
// GET/SET_BACKLIGHT_BRIGHTNESS; 570.144 sends brightnessType PERCENT100 (0..100). 535.113.01 has no type field (its scale is RM's).
[[nodiscard]] NvGspRmResult nv_gsp_backlight_get(NvGspRmClient& client, uint32_t display_id, uint32_t* brightness);
[[nodiscard]] NvGspRmResult nv_gsp_backlight_set(NvGspRmClient& client, uint32_t display_id, uint32_t brightness);

}  // namespace hardware::nv_gsp
