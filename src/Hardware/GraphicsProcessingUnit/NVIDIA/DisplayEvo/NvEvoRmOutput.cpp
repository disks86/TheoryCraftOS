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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRmOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"

namespace hardware::nv_evo {

namespace {

uint8_t depth_of_bpc(uint32_t bpc) { return bpc == 6 ? 2 : bpc == 10 ? 6 : 5; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// AUX through RM

bool NvEvoRmAux::transfer(uint32_t cmd, uint32_t address, ByteView data) {
  for (uint32_t attempt = 0; attempt < rm_aux::kTries; ++attempt) {
    uint32_t size = static_cast<uint32_t>(data.size());
    uint32_t reply = 0;
    if (rm_.dp_aux(display_, cmd, address, data, size, reply) != NvEvoStatus::Ok) [[unlikely]] return false;
    if (reply == rm_aux::kReplyDefer) continue;   // the sink is busy: ask again
    return reply == rm_aux::kReplyAck && size == data.size();
  }
  return false;
}

bool NvEvoRmAux::dpcd_read(uint32_t address, ByteView out) {
  for (uint64_t done = 0; done < out.size();) {
    const uint64_t left = out.size() - done;
    const uint32_t chunk = left < rm_aux::kMaxBytes ? static_cast<uint32_t>(left) : rm_aux::kMaxBytes;
    if (!transfer(rm_aux::kNative | rm_aux::kRead, address + static_cast<uint32_t>(done), out.subview(done, chunk))) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

bool NvEvoRmAux::dpcd_write(uint32_t address, ConstByteView data) {
  uint8_t buffer[rm_aux::kMaxBytes];
  for (uint64_t done = 0; done < data.size();) {
    const uint64_t left = data.size() - done;
    const uint32_t chunk = left < rm_aux::kMaxBytes ? static_cast<uint32_t>(left) : rm_aux::kMaxBytes;
    ByteView part(buffer, chunk);
    part.copy_from(data.subview(done, chunk));
    if (!transfer(rm_aux::kNative | rm_aux::kWrite, address + static_cast<uint32_t>(done), part)) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The engine

uint32_t NvEvoRmOutputEngine::display_id(uint32_t index) const {
  const NvEvoRmDisplayInfo* d = displays_.display(index);
  return d != nullptr ? d->id : 0u;
}

NvEvoStatus NvEvoRmOutputEngine::train(uint32_t display, uint32_t lttprs, uint32_t bw, uint32_t lanes, bool enhanced_framing) {
  // 12.4: from the LTTPR count down to 0 (the sink), each hop with TRAIN_PHY_REPEATER and its target, tried 3 times.
  for (uint32_t target = lttprs + 1; target-- > 0;) {
    bool trained = false;
    for (uint32_t attempt = 0; attempt < rm_dp_cmd::kTries && !trained; ++attempt) {
      NvEvoRmDpCtrl io;
      io.cmd = rm_dp_cmd::kSetLaneCount | rm_dp_cmd::kSetLinkBw | (enhanced_framing ? rm_dp_cmd::kEnhancedFraming : 0u) |
               (target != 0 ? rm_dp_cmd::kTrainPhyRepeater : 0u);
      io.data = nv_evo_rm_dp_data(lanes, bw, enhanced_framing, target);
      const NvEvoStatus s = rm_.dp_ctrl(display, io);
      if (s == NvEvoStatus::DeviceLost || s == NvEvoStatus::BadArgument || s == NvEvoStatus::Unsupported) [[unlikely]] return s;
      trained = s == NvEvoStatus::Ok && io.err == 0;
    }
    if (!trained) return NvEvoStatus::TrainingFailed;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoRmOutputEngine::attach_dp(const NvEvoOutputConfig& c, uint32_t display, NvEvoOutputRoute& r) {
  NvEvoRmAux aux(rm_, display);
  NvEvoDpSinkCaps caps;
  if (const NvEvoStatus s = nv_evo_dp_read_caps(aux, true, caps); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoDpLinkChoice configs[kNvEvoDpMaxLinkChoices];
  uint32_t count = 0, bpc = 0;
  if (const NvEvoStatus s = nv_evo_dp_link_configs(caps, c.output.dp_max_bw, c.output.dp_max_lanes, c.mode.clock_khz,
                                                   c.sink_max_bpc == 0 ? 8u : c.sink_max_bpc, configs, count, bpc);
      s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  const bool ef = caps.enhanced_framing();
  NvEvoStatus last = NvEvoStatus::TrainingFailed;
  uint32_t chosen = count;
  for (uint32_t i = 0; i < count; ++i) {
    last = train(display, caps.lttprs, configs[i].bw, configs[i].lanes, ef);
    if (last == NvEvoStatus::Ok) {
      chosen = i;
      break;
    }
    if (last != NvEvoStatus::TrainingFailed) [[unlikely]] return last;
  }
  if (chosen == count) [[unlikely]] return last;
  r.dp = NvEvoDpLinkConfig{configs[chosen].lanes, configs[chosen].bw, ef};
  r.bpc = bpc;
  r.depth = depth_of_bpc(bpc);
  r.protocol = (r.link & 1u) ? sor_protocol::kDpA : sor_protocol::kDpB;
  // The stream (12.7.7 with RM's watermark limits): SST, TU size 64.
  bool increased = false;
  if (const NvEvoStatus s = rm_.dp_caps(r.index, increased); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoDpSstInput in;
  in.pixel_hz = uint64_t{c.mode.clock_khz} * 1000u;
  in.bw = r.dp.bw;
  in.lanes = r.dp.lanes;
  in.depth_bits = bpc * 3u;
  in.enhanced_framing = ef;
  in.h_active = c.mode.hdisplay;
  in.h_total = c.mode.htotal;
  in.increased = increased;
  NvEvoDpSst sst;
  if (const NvEvoStatus s = nv_evo_dp_sst(in, sst); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoRmDpStream stream;
  stream.head = c.head;
  stream.sor = r.index;
  stream.link = (r.link & 1u) ? 0u : 1u;
  stream.h_blank_symbols = sst.h_symbols;
  stream.v_blank_symbols = sst.v_symbols;
  stream.enhanced_framing = ef;
  stream.watermark = sst.watermark;
  return rm_.dp_config_stream(stream);
}

NvEvoStatus NvEvoRmOutputEngine::prepare(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  r = NvEvoOutputRoute{};
  const uint32_t display = display_id(c.dcb_index);
  if (display == 0 || c.head >= kNvEvoMaxBootHeads || !(displays_.head_mask() >> c.head & 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
  const NvEvoRmDisplayInfo& info = *displays_.display(c.dcb_index);
  if (info.or_info.type != rm_or_type::kSor) [[unlikely]] return NvEvoStatus::Unsupported;   // no DACs or PIORs on NVDisplay
  if (c.output.type != dcb_type::kTmds && c.output.type != dcb_type::kLvds && c.output.type != dcb_type::kDp) [[unlikely]] {
    return NvEvoStatus::Unsupported;   // DSI and unknown protocols
  }
  uint32_t sor = 0;
  if (const NvEvoStatus s = rm_.dfp_assign_sor(display, c.sors_in_use & displays_.sor_mask(), c.audio, sor); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  if (sor >= 32 || !(displays_.sor_mask() >> sor & 1u) || (c.sors_in_use >> sor & 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
  r.type = NvEvoOrType::Sor;
  r.index = sor;
  r.link = c.output.link == 0 ? 1u : c.output.link;
  r.panel = c.output.type == dcb_type::kLvds || c.output.edp;
  r.valid = true;
  NvEvoStatus status = NvEvoStatus::Ok;
  if (c.output.type == dcb_type::kDp) {
    status = attach_dp(c, display, r);
  } else {
    NvEvoProtocolRequest q;
    q.output = c.output;
    q.pixel_clock_khz = c.mode.clock_khz;
    q.hdmi_sink = c.hdmi_sink;
    NvEvoProtocolChoice choice;
    status = nv_evo_choose_protocol(q, choice);
    if (status == NvEvoStatus::Ok) {
      r.protocol = choice.protocol;
      r.link = choice.link;
      r.depth = choice.depth;
      r.bpc = c.output.type == dcb_type::kLvds && choice.depth == 2 ? 6u : 8u;
    }
    // HDMI through RM, then the AVI infoframe (the infoframe registers stay the host's, 12.8).
    if (status == NvEvoStatus::Ok && c.hdmi_sink && c.output.type == dcb_type::kTmds && chip_.has_hdmi) {
      status = rm_.hdmi_enable(display, true);
      if (status == NvEvoStatus::Ok) {
        r.hdmi = true;
        if (parts_.bar0 != nullptr && parts_.time != nullptr) {
          uint8_t avi[Hdmi::kAviBytes] = {};
          HdmiMode hm;
          hm.clock_khz = c.mode.clock_khz;
          hm.hdisplay = c.mode.hdisplay;
          hm.vdisplay = c.mode.vdisplay;
          hm.htotal = c.mode.htotal;
          hm.vtotal = c.mode.vtotal;
          Hdmi::avi_infoframe(hm, ByteView(avi, sizeof(avi)));
          NvEvoHdmi hdmi(*parts_.bar0, *parts_.time, chip_, true);
          status = hdmi.avi(c.head, r.index, ConstByteView(avi, sizeof(avi)));
        }
      }
    }
  }
  if (status != NvEvoStatus::Ok) [[unlikely]] {
    (void)release(c, r);
    return status;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoRmOutputEngine::finish(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  if (!r.valid) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t display = display_id(c.dcb_index);
  if (display == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool carries = nv_evo_protocol_dp(r.protocol) || (r.hdmi && nv_evo_protocol_tmds(r.protocol));
  if (!c.audio || !carries || !chip_.has_hda) return NvEvoStatus::Ok;
  const ConstByteView eld = c.eld.size() > kNvEvoEldMaxBytes ? c.eld.first(kNvEvoEldMaxBytes) : c.eld;
  if (const NvEvoStatus s = rm_.eld_audio_caps(display, eld, true); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = rm_.audio_enable(display, true); s != NvEvoStatus::Ok) [[unlikely]] {
    (void)rm_.eld_audio_caps(display, ConstByteView(), false);
    return s;
  }
  r.audio = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoRmOutputEngine::release(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  if (!r.valid) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t display = display_id(c.dcb_index);
  if (display == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus first = NvEvoStatus::Ok;
  const auto keep = [&first](NvEvoStatus s) { first = first == NvEvoStatus::Ok ? s : first; };
  if (r.audio) {
    keep(rm_.audio_enable(display, false));
    keep(rm_.eld_audio_caps(display, ConstByteView(), false));
    r.audio = false;
  }
  if (r.hdmi) {
    keep(rm_.hdmi_enable(display, false));
    r.hdmi = false;
  }
  if (r.dp.lanes != 0) {
    // The link down: lane count 0.
    NvEvoRmDpCtrl io;
    io.cmd = rm_dp_cmd::kSetLaneCount | rm_dp_cmd::kSetLinkBw;
    io.data = nv_evo_rm_dp_data(0, r.dp.bw, false, 0);
    const NvEvoStatus s = rm_.dp_ctrl(display, io);
    keep(s != NvEvoStatus::Ok ? s : (io.err != 0 ? NvEvoStatus::TrainingFailed : NvEvoStatus::Ok));
    r.dp = NvEvoDpLinkConfig{};
  }
  r.valid = false;
  return first;
}

}  // namespace hardware::nv_evo
