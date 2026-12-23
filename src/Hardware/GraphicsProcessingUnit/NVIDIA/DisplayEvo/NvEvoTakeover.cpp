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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

// The DPCD rate code of a GA102+ LINK_SPEED code (12.7.3); 0 for a code with none.
constexpr uint8_t ga102_bw(uint32_t code) {
  constexpr uint8_t kTable[8] = {dp_bw::kRbr, dp_bw::kHbr, dp_bw::kHbr2, dp_bw::kHbr3, dp_bw::kEdp216, dp_bw::kEdp243, dp_bw::kEdp324, dp_bw::kEdp432};
  return code < 8 ? kTable[code] : 0;
}

uint32_t sor_limit(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return nv_evo_evo1_sors(chip);
    case NvEvoFamily::Evo2: return evo2::kMaxSors;
    case NvEvoFamily::NvDisplay: return nvd::kMaxSors;
    default: return 0;
  }
}

// One horizontal or vertical axis of 12.2.1 read backwards; false when the words describe no mode.
bool axis(uint32_t total, uint32_t sync_end, uint32_t blank_end, uint32_t blank_start, uint32_t& display, uint32_t& sync_start, uint32_t& sync_stop) {
  // blank_end < blank_start < total, and the sync (which starts blank_end + 1 before the total) ends inside the blanking.
  if (total == 0 || blank_start <= blank_end || blank_start >= total || sync_end > blank_end) [[unlikely]] return false;
  display = blank_start - blank_end;
  sync_start = total - blank_end - 1u;
  sync_stop = sync_start + sync_end + 1u;
  return display <= sync_start;
}

}  // namespace

NvEvoStatus nv_evo_mode_from_head_state(const NvEvoHeadState& s, NvEvoMode& out) {
  out = NvEvoMode{};
  if (s.pixel_clock_hz < 1000u) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoMode m;
  if (!axis(s.h_total, s.h_sync_end, s.h_blank_end, s.h_blank_start, m.hdisplay, m.hsync_start, m.hsync_end)) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!axis(s.v_total, s.v_sync_end, s.v_blank_end, s.v_blank_start, m.vdisplay, m.vsync_start, m.vsync_end)) [[unlikely]] return NvEvoStatus::BadArgument;
  m.htotal = s.h_total;
  m.vtotal = s.v_total;
  m.clock_khz = (s.pixel_clock_hz + 500u) / 1000u;
  m.hsync_negative = s.hsync_negative;
  m.vsync_negative = s.vsync_negative;
  out = m;
  return NvEvoStatus::Ok;
}

uint32_t nv_evo_head_refresh_millihz(const NvEvoHeadState& s) {
  const uint64_t pixels = uint64_t{s.h_total} * s.v_total;
  if (pixels == 0) return 0;
  return static_cast<uint32_t>((uint64_t{s.pixel_clock_hz} * 1000u + pixels / 2u) / pixels);
}

NvEvoStatus nv_evo_read_dp_link(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t sor, uint8_t link_mask, NvEvoDpLinkConfig& out) {
  out = NvEvoDpLinkConfig{};
  if (!chip.has_dp) [[unlikely]] return NvEvoStatus::Unsupported;
  if (sor >= sor_limit(chip) || (link_mask & 3u) == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t ctrl = bar0.read32(nv_evo_sor_base(sor) + nv_evo_dp_loff(link_mask) + 0x10cu);
  const uint32_t clk = bar0.read32(chip.family == NvEvoFamily::Evo1 ? 0x614300u + sor * 0x800u : 0x612300u + sor * 0x800u);
  if (all_ones(ctrl) || all_ones(clk)) [[unlikely]] return NvEvoStatus::DeviceLost;
  const uint32_t lane_mask = (ctrl >> 16) & 0x1fu;
  if (lane_mask == 0) return NvEvoStatus::Ok;   // the SOR's DP side is not set up: no link
  uint8_t bw;
  if (chip.family == NvEvoFamily::Evo1) {
    bw = (clk >> 18 & 1u) ? dp_bw::kHbr : dp_bw::kRbr;
  } else if (chip.display >= NvEvoDisplayImpl::Ga102) {
    bw = ga102_bw((clk >> 18) & 0x1fu);
    if (bw == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  } else {
    bw = static_cast<uint8_t>((clk >> 18) & 0x1fu);
    if (!nv_evo_dp_bw_valid(bw)) [[unlikely]] return NvEvoStatus::BadArgument;
  }
  out.lanes = static_cast<uint8_t>(__builtin_popcount(lane_mask));
  out.bw = bw;
  out.enhanced_framing = (ctrl >> 14 & 1u) != 0;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_read_boot_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoSuperStage& stage, uint32_t head_mask, bool gsp_rm,
                                   NvEvoBootState& out) {
  out = NvEvoBootState{};
  if (gsp_rm || chip.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::GspOwned;
  if (chip.family != NvEvoFamily::Evo1 && chip.family != NvEvoFamily::Evo2 && chip.family != NvEvoFamily::NvDisplay) [[unlikely]] {
    return NvEvoStatus::Unsupported;
  }
  for (uint32_t mask = head_mask; mask != 0; mask &= mask - 1u) {
    const uint32_t head = static_cast<uint32_t>(__builtin_ctz(mask));
    NvEvoHeadOr o;
    if (const NvEvoStatus s = stage.head_or(head, true, o); s != NvEvoStatus::Ok) [[unlikely]] {
      if (s == NvEvoStatus::BadArgument) continue;   // a mask bit past the family's heads
      return s;
    }
    if (!o.found) continue;   // no armed OR: the head is off
    NvEvoBootHead b;
    b.head = head;
    b.output = o;
    if (const NvEvoStatus s = nv_evo_read_head_state(bar0, chip, head, true, b.state); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (nv_evo_mode_from_head_state(b.state, b.mode) != NvEvoStatus::Ok) [[unlikely]] {
      out.undecodable |= 1u << head;
      continue;
    }
    b.refresh_millihz = nv_evo_head_refresh_millihz(b.state);
    const bool dp = o.type == NvEvoOrType::Sor && (o.state.protocol == sor_protocol::kDpA || o.state.protocol == sor_protocol::kDpB);
    if (dp) {
      if (const NvEvoStatus s = nv_evo_read_dp_link(bar0, chip, o.index, o.state.link_mask, b.dp_link); s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (o.has_output) {
        if (const NvEvoStatus s = stage.set_dp_link(o.dcb_index, b.dp_link); s != NvEvoStatus::Ok) [[unlikely]] return s;
      }
    }
    if (out.count >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::NoSpace;
    out.heads[out.count++] = b;
    out.lit_heads |= 1u << head;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_takeover_methods(const NvEvoChip& chip, const NvEvoBootHead& boot, NvEvoMethodList& out) {
  if (!boot.output.found) [[unlikely]] return NvEvoStatus::BadArgument;
  const NvEvoOrState& os = boot.output.state;
  const bool evo1 = chip.family == NvEvoFamily::Evo1;
  NvEvoOrControl control;
  control.type = boot.output.type;
  control.index = boot.output.index;
  control.head_mask = os.head_mask;
  control.protocol = os.protocol;
  if (evo1) {
    control.hsync_negative = os.hsync_negative;
    control.vsync_negative = os.vsync_negative;
    control.de_sync_negative = os.de_sync_negative;
    control.pixel_depth = os.depth;
  }
  if (const NvEvoStatus s = nv_evo_or_control(chip, control, out); s != NvEvoStatus::Ok) [[unlikely]] return s;

  // The raster words as they are armed (not through nv_evo_raster, so nothing is rounded), with the exact clock.
  NvEvoRaster r;
  r.h_active = boot.state.h_total;
  r.v_active = boot.state.v_total;
  r.h_synce = boot.state.h_sync_end;
  r.v_synce = boot.state.v_sync_end;
  r.h_blanke = boot.state.h_blank_end;
  r.v_blanke = boot.state.v_blank_end;
  r.h_blanks = boot.state.h_blank_start;
  r.v_blanks = boot.state.v_blank_start;
  r.clock_khz = boot.mode.clock_khz;
  r.clock_hz = boot.state.pixel_clock_hz;
  if (boot.mode.vtotal >= boot.mode.vdisplay + 2u && boot.mode.clock_khz != 0) {
    r.blank_dmi_us = static_cast<uint32_t>(uint64_t{boot.mode.vtotal - boot.mode.vdisplay - 2u} * boot.mode.htotal * 1000u / boot.mode.clock_khz);
  }
  if (const NvEvoStatus s = nv_evo_head_mode(chip, boot.head, r, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (evo1) return NvEvoStatus::Ok;   // 507d to 887d keep polarities and depth in the OR's SET_CONTROL

  NvEvoHeadOutput ho;
  ho.hsync_negative = boot.state.hsync_negative;
  ho.vsync_negative = boot.state.vsync_negative;
  ho.crc_mode = boot.state.crc_mode;
  if (chip.family == NvEvoFamily::NvDisplay) {
    // The armed word holds the NVDisplay code; the builder takes the EVO one and subtracts 1 (nv_evo_nvd_depth), so code + 1 restates it.
    if (boot.state.depth > 8) [[unlikely]] return NvEvoStatus::BadArgument;
    ho.depth = static_cast<uint8_t>(boot.state.depth + 1u);
  } else {
    ho.depth = boot.state.depth;
  }
  return nv_evo_head_output_resource(chip, boot.head, ho, out);
}

}  // namespace hardware::nv_evo
