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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplayControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {

namespace {

using S = NvGspRpcStatus;

NvGspRmResult rm_fail(S status) {
  NvGspRmResult result;
  result.status = status;
  return result;
}

uint32_t u32(uint64_t value) { return static_cast<uint32_t>(value); }

bool one_display(uint32_t display_id) { return display_id != 0 && (display_id & (display_id - 1)) == 0; }

NvGspRmResult control(NvGspRmClient& client, uint64_t cmd, ByteView params) { return client.control(kDisplayCommonHandle, u32(cmd), params); }

constexpr uint8_t kPercent100 = static_cast<uint8_t>(r570::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_TYPE_PERCENT100);

// A small parameter block on the stack: the largest fixed-size structure sent from here (EDID and ELD use their own buffers).
struct Params {
  uint8_t bytes[0x80] = {};
  uint32_t size = 0;
  explicit Params(uint32_t n) : size(n) {}
  ByteView view() { return ByteView(bytes, size); }
  ConstByteView cview() const { return ConstByteView(bytes, size); }
};
// Every structure sent through Params fits it.
constexpr bool fits(uint32_t bytes) { return bytes <= sizeof(Params::bytes); }
static_assert(fits(r535::NV0073_CTRL_DFP_ASSIGN_SOR_PARAMS::kBytes) && fits(r535::NV0073_CTRL_SYSTEM_GET_ACTIVE_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_SYSTEM_GET_CONNECT_STATE_PARAMS::kBytes) && fits(r535::NV0073_CTRL_DFP_GET_INFO_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_DP_AUXCH_CTRL_PARAMS::kBytes) && fits(r535::NV0073_CTRL_DP_CTRL_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_DP_LANE_DATA_PARAMS::kBytes) && fits(r535::NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS::kBytes) &&
              fits(r570::NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS::kBytes) && fits(r535::NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS::kBytes) &&
              fits(r570::NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS::kBytes) && fits(r535::NV0073_CTRL_CMD_DP_TOPOLOGY_ALLOCATE_DISPLAYID_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_CMD_DP_TOPOLOGY_FREE_DISPLAYID_PARAMS::kBytes) && fits(r535::NV0073_CTRL_DFP_SET_ELD_AUDIO_CAP_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_DFP_SET_AUDIO_ENABLE_PARAMS::kBytes) && fits(r535::NV0073_CTRL_DP_SET_AUDIO_MUTESTREAM_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_AUDIO_MUTESTREAM_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_SPECIFIC_SET_HDMI_ENABLE_PARAMS::kBytes) && fits(r535::NV0073_CTRL_SPECIFIC_SET_HDMI_SINK_CAPS_PARAMS::kBytes) &&
              fits(r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_PARAMS::kBytes) && fits(r535::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS::kBytes));

// The retry protocol of 12.4 (DP AUX and DP_CTRL): RM answers busy and names a wait in `retryTimeMs` while the sink is not ready.
// `fill` writes the request into the parameter block before every attempt.
template <class Fill>
NvGspRmResult with_retries(NvGspRmClient& client, driver::ITimeSource& time, uint64_t cmd, Params& params, uint32_t retry_offset, Fill&& fill,
                           uint32_t* attempts) {
  NvGspRmResult result;
  for (uint32_t attempt = 1; attempt <= kDpAttempts; ++attempt) {
    params.view().fill(0);
    fill(params.view());
    *attempts = attempt;
    result = control(client, cmd, params.view());
    const uint32_t wait_ms = get32(params.cview(), retry_offset);
    if (result.status != S::Busy || wait_ms == 0) break;   // done, failed for good, or busy without being asked to retry
    if (attempt < kDpAttempts) time.delay_us(uint64_t{wait_ms} * 1000);
  }
  return result;
}

}  // namespace

// --- SOR assignment

NvGspRmResult nv_gsp_dfp_assign_sor(NvGspRmClient& client, uint32_t display_id, uint8_t sor_exclude_mask, bool audio_optimal, NvGspSorAssignment* out) {
  namespace A = r535::NV0073_CTRL_DFP_ASSIGN_SOR_PARAMS;   // the same in 570.144
  namespace I = r535::NV0073_CTRL_DFP_ASSIGN_SOR_INFO;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(A::kBytes);
  const ByteView p = params.view();
  put32(p, A::kDisplayId, display_id);
  put8(p, A::kSorExcludeMask, sor_exclude_mask);
  put32(p, A::kFlags, r535::NV0073_CTRL_DFP_ASSIGN_SOR_FLAGS_AUDIO.place(u32(audio_optimal ? r535::NV0073_CTRL_DFP_ASSIGN_SOR_FLAGS_AUDIO_OPTIMAL
                                                                                         : r535::NV0073_CTRL_DFP_ASSIGN_SOR_FLAGS_AUDIO_DEFAULT)));
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_DFP_ASSIGN_SOR, p);
  if (!result.ok()) [[unlikely]] return result;
  *out = NvGspSorAssignment{};
  bool found = false;
  for (uint32_t i = 0; i < r535::NV0073_CTRL_CMD_DFP_ASSIGN_SOR_MAX_SORS; ++i) {
    const uint64_t at = A::kSorAssignListWithTag + uint64_t{i} * I::kBytes;
    out->display_masks[i] = get32(params.cview(), at + I::kDisplayMask);
    out->sor_types[i] = get32(params.cview(), at + I::kSorType);
    if (!found && (out->display_masks[i] & display_id) != 0) {
      out->sor = i;
      found = true;
    }
  }
  out->reserved_sor_mask = get8(params.cview(), A::kReservedSorMask);
  if (!found) [[unlikely]] return rm_fail(S::BadReply);
  return result;
}

// --- state queries

NvGspRmResult nv_gsp_display_get_active(NvGspRmClient& client, uint32_t head, uint32_t* display_id) {
  namespace A = r535::NV0073_CTRL_SYSTEM_GET_ACTIVE_PARAMS;   // the same layout in 570.144, renumbered
  if (head >= kMaxDisplayHeads) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(A::kBytes);
  put32(params.view(), A::kHead, head);
  const bool v535 = client.rpc().version() == NvGspVersion::R535;
  const NvGspRmResult result = control(client, v535 ? r535::NV0073_CTRL_CMD_SYSTEM_GET_ACTIVE : r570::NV0073_CTRL_CMD_SYSTEM_GET_ACTIVE, params.view());
  if (result.ok()) *display_id = get32(params.cview(), A::kDisplayId);
  return result;
}

NvGspRmResult nv_gsp_display_connect_state(NvGspRmClient& client, uint32_t mask, uint32_t* connected) {
  namespace C = r535::NV0073_CTRL_SYSTEM_GET_CONNECT_STATE_PARAMS;   // the same layout in 570.144, renumbered
  if (mask == 0) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(C::kBytes);
  put32(params.view(), C::kDisplayMask, mask);
  const bool v535 = client.rpc().version() == NvGspVersion::R535;
  const NvGspRmResult result =
      control(client, v535 ? r535::NV0073_CTRL_CMD_SYSTEM_GET_CONNECT_STATE : r570::NV0073_CTRL_CMD_SYSTEM_GET_CONNECT_STATE, params.view());
  // RM answers with the connected subset of the mask it was given; anything outside it is not believed.
  if (result.ok()) *connected = get32(params.cview(), C::kDisplayMask) & mask;
  return result;
}

NvGspRmResult nv_gsp_dfp_get_info(NvGspRmClient& client, uint32_t display_id, NvGspDfpInfo* out) {
  namespace D = r535::NV0073_CTRL_DFP_GET_INFO_PARAMS;   // 570.144 has UHBRSupportedByDfp where 535.113.01 has flags2
  static_assert(D::kFlags2 == r570::NV0073_CTRL_DFP_GET_INFO_PARAMS::kUHBRSupportedByDfp && D::kBytes == r570::NV0073_CTRL_DFP_GET_INFO_PARAMS::kBytes);
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(D::kBytes);
  put32(params.view(), D::kDisplayId, display_id);
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_DFP_GET_INFO, params.view());
  if (!result.ok()) [[unlikely]] return result;
  *out = NvGspDfpInfo{};
  out->flags = get32(params.cview(), D::kFlags);
  const uint32_t second = get32(params.cview(), D::kFlags2);
  if (client.rpc().version() == NvGspVersion::R535) {
    out->flags2 = second;
  } else {
    out->uhbr_supported = second;
  }
  out->signal = r535::NV0073_CTRL_DFP_FLAGS_SIGNAL.take(out->flags);
  out->lanes = r535::NV0073_CTRL_DFP_FLAGS_LANE.take(out->flags);
  out->link_bw = r535::NV0073_CTRL_DFP_FLAGS_DP_LINK_BW.take(out->flags);
  out->phy_repeaters = r535::NV0073_CTRL_DFP_FLAGS_DP_PHY_REPEATER_COUNT.take(out->flags);
  out->hdmi_capable = r535::NV0073_CTRL_DFP_FLAGS_HDMI_CAPABLE.take(out->flags) != 0;
  out->embedded_dp = r535::NV0073_CTRL_DFP_FLAGS_EMBEDDED_DISPLAYPORT.take(out->flags) != 0;
  return result;
}

// --- DP AUX and link training

NvGspRmResult nv_gsp_dp_aux(NvGspRmClient& client, driver::ITimeSource& time, NvGspAuxTransfer* t) {
  namespace X = r535::NV0073_CTRL_DP_AUXCH_CTRL_PARAMS;   // the same in 570.144
  if (!one_display(t->display_id) || t->data.size() > kDpAuxMaxBytes) [[unlikely]] return rm_fail(S::InvalidArgument);
  const uint32_t size = static_cast<uint32_t>(t->data.size());
  const bool address_only = size == 0;
  uint32_t cmd = t->cmd;
  if (address_only) {
    cmd = (cmd & ~r535::NV0073_CTRL_DP_AUXCH_CMD_REQ_TYPE.mask()) |
          r535::NV0073_CTRL_DP_AUXCH_CMD_REQ_TYPE.place(u32(r535::NV0073_CTRL_DP_AUXCH_CMD_REQ_TYPE_WRITE));
    cmd &= ~r535::NV0073_CTRL_DP_AUXCH_CMD_I2C_MOT.mask();
  }
  Params params(X::kBytes);
  const NvGspRmResult result = with_retries(
      client, time, r535::NV0073_CTRL_CMD_DP_AUXCH_CTRL, params, X::kRetryTimeMs,
      [&](ByteView p) {
        put32(p, X::kDisplayId, t->display_id);
        put8(p, X::kBAddrOnly, address_only ? 1 : 0);
        put32(p, X::kCmd, cmd);
        put32(p, X::kAddr, t->addr);
        put32(p, X::kSize, address_only ? 0 : size - 1);   // the AUX length field: bytes - 1
        if (!address_only) (void)p.subview(X::kData, size).copy_from(ConstByteView(t->data.data(), size));
      },
      &t->attempts);
  if (!result.ok()) [[unlikely]] return result;
  if (!address_only) (void)t->data.copy_from(params.cview().subview(X::kData, size));
  t->reply_type = get32(params.cview(), X::kReplyType);
  t->reply_size = get32(params.cview(), X::kSize);
  return result;
}

uint32_t nv_gsp_dp_train_cmd(const NvGspLinkTraining& t, uint32_t target) {
  uint32_t cmd = r535::NV0073_CTRL_DP_CMD_SET_LANE_COUNT.place(1) | r535::NV0073_CTRL_DP_CMD_SET_LINK_BW.place(1) |
                 r535::NV0073_CTRL_DP_CMD_TRAIN_PHY_REPEATER.place(1);   // the data word's TARGET picks the repeater or the sink
  cmd |= r535::NV0073_CTRL_DP_CMD_SET_FORMAT_MODE.place(u32(t.mst ? r535::NV0073_CTRL_DP_CMD_SET_FORMAT_MODE_MULTI_STREAM
                                                                 : r535::NV0073_CTRL_DP_CMD_SET_FORMAT_MODE_SINGLE_STREAM));
  cmd |= r535::NV0073_CTRL_DP_CMD_SET_ENHANCED_FRAMING.place(t.enhanced_framing ? 1u : 0u);
  cmd |= r535::NV0073_CTRL_DP_CMD_POST_LT_ADJ_REQ_GRANTED.place(t.post_lt_adjust && target == 0 ? 1u : 0u);
  return cmd;
}

uint32_t nv_gsp_dp_train_data(const NvGspLinkTraining& t, uint32_t target) {
  return r535::NV0073_CTRL_DP_DATA_SET_LANE_COUNT.place(t.lanes) | r535::NV0073_CTRL_DP_DATA_SET_LINK_BW.place(t.link_bw) |
         r535::NV0073_CTRL_DP_DATA_SET_ENHANCED_FRAMING.place(t.enhanced_framing ? 1u : 0u) | r535::NV0073_CTRL_DP_DATA_TARGET.place(target);
}

NvGspLinkTrainingResult nv_gsp_dp_train(NvGspRmClient& client, driver::ITimeSource& time, const NvGspLinkTraining& t) {
  namespace C = r535::NV0073_CTRL_DP_CTRL_PARAMS;   // the same in 570.144
  NvGspLinkTrainingResult out;
  const bool lanes_ok = t.lanes == 1 || t.lanes == 2 || t.lanes == 4 || t.lanes == 8;
  if (!one_display(t.display_id) || !lanes_ok || t.link_bw == 0 || t.link_bw > 0xff || t.phy_repeaters > kDpMaxPhyRepeaters) [[unlikely]] {
    out.rm = rm_fail(S::InvalidArgument);
    return out;
  }
  for (uint32_t target = t.phy_repeaters + 1; target-- > 0;) {
    Params params(C::kBytes);
    uint32_t attempts = 0;
    out.rm = with_retries(
        client, time, r535::NV0073_CTRL_CMD_DP_CTRL, params, C::kRetryTimeMs,
        [&](ByteView p) {
          put32(p, C::kDisplayId, t.display_id);
          put32(p, C::kCmd, nv_gsp_dp_train_cmd(t, target));
          put32(p, C::kData, nv_gsp_dp_train_data(t, target));
        },
        &attempts);
    out.err = get32(params.cview(), C::kErr);
    if (!out.rm.ok() || out.err != 0) [[unlikely]] {
      out.failed_target = target;
      return out;
    }
  }
  return out;
}

NvGspRmResult nv_gsp_dp_set_lane_data(NvGspRmClient& client, uint32_t display_id, ArrayView<const NvGspLaneLevel> lanes) {
  namespace L = r535::NV0073_CTRL_DP_LANE_DATA_PARAMS;   // the same in 570.144
  if (!one_display(display_id) || lanes.size() == 0 || lanes.size() > kDpMaxLanes) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(L::kBytes);
  const ByteView p = params.view();
  put32(p, L::kDisplayId, display_id);
  put32(p, L::kNumLanes, static_cast<uint32_t>(lanes.size()));
  uint32_t i = 0;
  for (const NvGspLaneLevel& lane : lanes) {
    if (lane.pre_emphasis > 3 || lane.drive_current > 3) [[unlikely]] return rm_fail(S::InvalidArgument);
    put32(p, L::kData + uint64_t{i} * 4,
          r535::NV0073_CTRL_DP_LANE_DATA_PREEMPHASIS.place(lane.pre_emphasis) | r535::NV0073_CTRL_DP_LANE_DATA_DRIVECURRENT.place(lane.drive_current));
    ++i;
  }
  return control(client, r535::NV0073_CTRL_CMD_DP_SET_LANE_DATA, p);
}

NvGspRmResult nv_gsp_dp_indexed_link_rates(NvGspRmClient& client, uint32_t display_id, ArrayView<const uint32_t> rates_10khz, uint16_t* link_bw,
                                           uint32_t* count) {
  namespace R5 = r535::NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS;
  namespace R7 = r570::NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS;
  static_assert(R5::kLinkRateTbl == R7::kLinkRateTbl);
  if (!one_display(display_id) || rates_10khz.size() == 0 || rates_10khz.size() > kDpMaxIndexedRates) [[unlikely]] return rm_fail(S::InvalidArgument);
  const bool v535 = client.rpc().version() == NvGspVersion::R535;
  Params params(v535 ? R5::kBytes : R7::kBytes);
  const ByteView p = params.view();
  put32(p, R5::kDisplayId, display_id);
  uint32_t i = 0;
  for (const uint32_t rate : rates_10khz) {
    const uint64_t entry = uint64_t{rate} * 10 / 200;
    if (entry > UINT16_MAX) [[unlikely]] return rm_fail(S::InvalidArgument);
    put16(p, R5::kLinkRateTbl + uint64_t{i} * 2, static_cast<uint16_t>(entry));
    ++i;
  }
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES, p);
  if (!result.ok()) [[unlikely]] return result;
  const uint32_t n = get8(params.cview(), v535 ? R5::kLinkBwCount : R7::kLinkBwCount);
  if (n > kDpMaxIndexedRates) [[unlikely]] return rm_fail(S::BadReply);
  if (count != nullptr) *count = n;
  if (link_bw != nullptr) {
    for (uint32_t k = 0; k < n; ++k) {
      link_bw[k] = v535 ? get8(params.cview(), R5::kLinkBwTbl + k) : get16(params.cview(), R7::kLinkBwTbl + uint64_t{k} * 2);
    }
  }
  return result;
}

NvGspRmResult nv_gsp_dp_config_stream(NvGspRmClient& client, const NvGspStreamConfig& c) {
  namespace C = r535::NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS;
  namespace C7 = r570::NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS;
  static_assert(C::kSSTWaterMark == C7::kSSTWaterMark && C::kMSTSendACT == C7::kMSTSendACT);
  if (c.head >= kMaxDisplayHeads || c.sor >= r535::NV0073_CTRL_CMD_DFP_ASSIGN_SOR_MAX_SORS) [[unlikely]] return rm_fail(S::InvalidArgument);
  if (c.mst && (c.slot_end < c.slot_start || c.slot_end > 63)) [[unlikely]] return rm_fail(S::InvalidArgument);
  const bool v535 = client.rpc().version() == NvGspVersion::R535;
  Params params(v535 ? C::kBytes : C7::kBytes);
  const ByteView p = params.view();
  put32(p, C::kHead, c.head);
  put32(p, C::kSorIndex, c.sor);
  put32(p, C::kDpLink, c.dp_link);
  put8(p, C::kBEnableOverride, c.enable_override ? 1 : 0);
  put8(p, C::kBMST, c.mst ? 1 : 0);
  put32(p, C::kHBlankSym, c.hblank_sym);
  put32(p, C::kVBlankSym, c.vblank_sym);
  put32(p, C::kColorFormat, c.color_format);
  put8(p, C::kBEnableTwoHeadOneOr, c.two_head_one_or ? 1 : 0);
  if (c.mst) {
    put32(p, C::kMSTSlotStart, c.slot_start);
    put32(p, C::kMSTSlotEnd, c.slot_end);
    put32(p, C::kMSTPBN, c.pbn);
    put32(p, C::kMSTTimeslice, c.timeslice);
    put8(p, C::kMSTSendACT, c.send_act ? 1 : 0);
    put8(p, C::kMSTBEnableAudioOverRightPanel, c.audio_over_right_panel ? 1 : 0);
  } else {
    put8(p, C::kSSTBEnhancedFraming, c.enhanced_framing ? 1 : 0);
    put32(p, C::kSSTTuSize, c.tu_size);
    put32(p, C::kSSTWaterMark, c.watermark);
    if (v535) {
      put32(p, C::kSSTActualPclkHz, c.actual_pclk_hz);
      put32(p, C::kSSTLinkClkFreqHz, c.link_clk_hz);
      put8(p, C::kSSTBEnableAudioOverRightPanel, c.audio_over_right_panel ? 1 : 0);
    } else {
      put8(p, C7::kSSTBEnableAudioOverRightPanel, c.audio_over_right_panel ? 1 : 0);
    }
  }
  return control(client, r535::NV0073_CTRL_CMD_DP_CONFIG_STREAM, p);
}

NvGspRmResult nv_gsp_dp_allocate_display_id(NvGspRmClient& client, uint32_t display_id, uint32_t preferred, uint32_t* assigned) {
  namespace A = r535::NV0073_CTRL_CMD_DP_TOPOLOGY_ALLOCATE_DISPLAYID_PARAMS;
  if (!one_display(display_id) || (preferred != 0 && !one_display(preferred))) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(A::kBytes);
  put32(params.view(), A::kDisplayId, display_id);
  put32(params.view(), A::kPreferredDisplayId, preferred);
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_DP_TOPOLOGY_ALLOCATE_DISPLAYID, params.view());
  if (!result.ok()) [[unlikely]] return result;
  const uint32_t id = get32(params.cview(), A::kDisplayIdAssigned);
  if (!one_display(id)) [[unlikely]] return rm_fail(S::BadReply);
  *assigned = id;
  return result;
}

NvGspRmResult nv_gsp_dp_free_display_id(NvGspRmClient& client, uint32_t display_id) {
  namespace F = r535::NV0073_CTRL_CMD_DP_TOPOLOGY_FREE_DISPLAYID_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(F::kBytes);
  put32(params.view(), F::kDisplayId, display_id);
  return control(client, r535::NV0073_CTRL_CMD_DP_TOPOLOGY_FREE_DISPLAYID, params.view());
}

// --- audio

NvGspRmResult nv_gsp_dfp_set_eld(NvGspRmClient& client, const NvGspEld& eld) {
  namespace E = r535::NV0073_CTRL_DFP_SET_ELD_AUDIO_CAP_PARAMS;
  if (!one_display(eld.display_id) || eld.eld.size() > kEldMaxBytes) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(E::kBytes);
  const ByteView p = params.view();
  put32(p, E::kDisplayId, eld.display_id);
  put32(p, E::kNumELDSize, static_cast<uint32_t>(eld.eld.size()));
  (void)p.subview(E::kBufferELD, eld.eld.size()).copy_from(eld.eld);
  put32(p, E::kMaxFreqSupported, eld.max_freq);
  put32(p, E::kCtrl, r535::NV0073_CTRL_DFP_ELD_AUDIO_CAPS_CTRL_PD.place(eld.present ? 1u : 0u) |
                         r535::NV0073_CTRL_DFP_ELD_AUDIO_CAPS_CTRL_ELDV.place(eld.eld_valid ? 1u : 0u));
  put32(p, E::kDeviceEntry, eld.device_entry);
  return control(client, r535::NV0073_CTRL_CMD_DFP_SET_ELD_AUDIO_CAPS, p);
}

NvGspRmResult nv_gsp_dfp_set_audio_enable(NvGspRmClient& client, uint32_t display_id, bool enable) {
  namespace A = r535::NV0073_CTRL_DFP_SET_AUDIO_ENABLE_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(A::kBytes);
  put32(params.view(), A::kDisplayId, display_id);
  put8(params.view(), A::kEnable, enable ? 1 : 0);
  return control(client, r535::NV0073_CTRL_CMD_DFP_SET_AUDIO_ENABLE, params.view());
}

NvGspRmResult nv_gsp_dp_set_audio_mute(NvGspRmClient& client, uint32_t display_id, bool mute) {
  namespace M = r535::NV0073_CTRL_DP_SET_AUDIO_MUTESTREAM_PARAMS;   // the same in 570.144
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(M::kBytes);
  put32(params.view(), M::kDisplayId, display_id);
  put32(params.view(), M::kMute, mute ? 1u : 0u);
  return control(client, r535::NV0073_CTRL_CMD_DP_SET_AUDIO_MUTESTREAM, params.view());
}

NvGspRmResult nv_gsp_hdmi_set_audio_mute(NvGspRmClient& client, uint32_t display_id, bool mute) {
  namespace M = r535::NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_AUDIO_MUTESTREAM_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(M::kBytes);
  put32(params.view(), M::kDisplayId, display_id);
  put8(params.view(), M::kMute, mute ? 1 : 0);
  return control(client, r535::NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_AUDIO_MUTESTREAM, params.view());
}

// --- HDMI

NvGspRmResult nv_gsp_hdmi_enable(NvGspRmClient& client, uint32_t display_id, bool enable) {
  namespace H = r535::NV0073_CTRL_SPECIFIC_SET_HDMI_ENABLE_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(H::kBytes);
  put32(params.view(), H::kDisplayId, display_id);
  put8(params.view(), H::kEnable, enable ? 1 : 0);
  return control(client, r535::NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_ENABLE, params.view());
}

NvGspRmResult nv_gsp_hdmi_set_sink_caps(NvGspRmClient& client, uint32_t display_id, uint32_t caps) {
  namespace H = r535::NV0073_CTRL_SPECIFIC_SET_HDMI_SINK_CAPS_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(H::kBytes);
  put32(params.view(), H::kDisplayId, display_id);
  put32(params.view(), H::kCaps, caps);
  return control(client, r535::NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_SINK_CAPS, params.view());
}

void nv_gsp_hdmi_od_packet(bool enable, ByteView packet) {
  packet.fill(0);
  if (packet.size() < kHdmiOdPacketBytes) [[unlikely]] return;
  packet[0] = 0x03;   // general control packet
  packet[3] = enable ? 0x10 : 0x01;
}

NvGspRmResult nv_gsp_hdmi_set_od_packet(NvGspRmClient& client, uint32_t display_id, bool enable) {
  namespace O = r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_PARAMS;
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(O::kBytes);
  const ByteView p = params.view();
  put32(p, O::kDisplayId, display_id);
  put32(p, O::kTransmitControl,
        r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_ENABLE.place(1) |
            r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_OTHER_FRAME.place(u32(r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_OTHER_FRAME_DISABLE)) |
            r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_SINGLE_FRAME.place(u32(r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_SINGLE_FRAME_DISABLE)) |
            r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_ON_HBLANK.place(u32(r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_ON_HBLANK_DISABLE)) |
            r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_VIDEO_FMT.place(u32(r535::NV0073_CTRL_SPECIFIC_SET_OD_PACKET_TRANSMIT_CONTROL_VIDEO_FMT_SW_CONTROLLED)));
  put32(p, O::kPacketSize, kHdmiOdPacketBytes);
  nv_gsp_hdmi_od_packet(enable, p.subview(O::kAPacket, kHdmiOdPacketBytes));
  return control(client, r535::NV0073_CTRL_CMD_SPECIFIC_SET_OD_PACKET, p);
}

// --- EDID and backlight

NvGspRmResult nv_gsp_display_get_edid(NvGspRmClient& client, uint32_t display_id, ByteBuffer* edid) {
  namespace E = r535::NV0073_CTRL_SPECIFIC_GET_EDID_V2_PARAMS;
  edid->clear();
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  ByteBuffer params(client.rpc().allocator());
  if (!params.put_zeros(E::kBytes)) [[unlikely]] return rm_fail(S::OutOfMemory);
  put32(params.writable_view(), E::kDisplayId, display_id);
  put32(params.writable_view(), E::kBufferSize, kEdidMaxBytes);
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_SPECIFIC_GET_EDID_V2, params.writable_view());
  if (!result.ok()) [[unlikely]] return result;
  const uint32_t size = get32(params.view(), E::kBufferSize);
  if (size > kEdidMaxBytes) [[unlikely]] return rm_fail(S::BadReply);
  if (!edid->append(params.view().subview(E::kEdidBuffer, size))) [[unlikely]] return rm_fail(S::OutOfMemory);
  return result;
}

NvGspRmResult nv_gsp_backlight_get(NvGspRmClient& client, uint32_t display_id, uint32_t* brightness) {
  namespace B = r535::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS;
  namespace B7 = r570::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS;
  static_assert(B::kBrightness == B7::kBrightness && B::kBytes == B7::kBytes);
  if (!one_display(display_id)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(B::kBytes);
  put32(params.view(), B::kDisplayId, display_id);
  if (client.rpc().version() == NvGspVersion::R570) put8(params.view(), B7::kBrightnessType, kPercent100);
  const NvGspRmResult result = control(client, r535::NV0073_CTRL_CMD_SPECIFIC_GET_BACKLIGHT_BRIGHTNESS, params.view());
  if (result.ok()) *brightness = get32(params.cview(), B::kBrightness);
  return result;
}

NvGspRmResult nv_gsp_backlight_set(NvGspRmClient& client, uint32_t display_id, uint32_t brightness) {
  namespace B = r535::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS;
  namespace B7 = r570::NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS;
  const bool v570 = client.rpc().version() == NvGspVersion::R570;
  if (!one_display(display_id) || (v570 && brightness > 100)) [[unlikely]] return rm_fail(S::InvalidArgument);
  Params params(B::kBytes);
  put32(params.view(), B::kDisplayId, display_id);
  put32(params.view(), B::kBrightness, brightness);
  if (v570) put8(params.view(), B7::kBrightnessType, kPercent100);
  return control(client, r535::NV0073_CTRL_CMD_SPECIFIC_SET_BACKLIGHT_BRIGHTNESS, params.view());
}

}  // namespace hardware::nv_gsp
