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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"

namespace hardware::nv_evo {
namespace {

// SOR DP registers (12.7.2). The lane registers, DP_CTRL and the TU fields are the sublink's (+ loff); the training pattern registers
// (one per sublink at +0x110 and +0x12c), the power trigger and the audio registers are the SOR's (see Open gaps in the status file).
constexpr uint32_t kDpCtrl = 0x10c, kPatternA = 0x110, kPatternB = 0x12c, kDriveCurrent = 0x118, kPreEmphasis = 0x120;
constexpr uint32_t kLanePower = 0x130, kPowerTrigger = 0x034, kPostCursor2 = 0x13c, kDpAudio = 0x1e0;
constexpr uint32_t kTrigger = 0x80000000u;
constexpr uint32_t kAudioMask = 0x8000000du;

constexpr uint32_t evo1_sor_clk(uint32_t i) { return 0x614300u + i * 0x800u; }
constexpr uint32_t gf119_sor_clk(uint32_t i) { return 0x612300u + i * 0x800u; }
constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

uint32_t sor_limit(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return nv_evo_evo1_sors(chip);
    case NvEvoFamily::Evo2: return evo2::kMaxSors;
    case NvEvoFamily::NvDisplay: return nvd::kMaxSors;
    default: return 0;
  }
}
uint32_t head_limit(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return evo1::kMaxHeads;
    case NvEvoFamily::Evo2: return evo2::kMaxHeads;
    case NvEvoFamily::NvDisplay: return nvd::kMaxHeads;
    default: return 0;
  }
}

// GA102+ LINK_SPEED codes for the DPCD rate codes (12.7.3). 0xff: no code.
constexpr uint8_t ga102_rate_code(uint32_t bw) {
  switch (bw) {
    case dp_bw::kRbr: return 0;
    case dp_bw::kHbr: return 1;
    case dp_bw::kHbr2: return 2;
    case dp_bw::kHbr3: return 3;
    case dp_bw::kEdp216: return 4;
    case dp_bw::kEdp243: return 5;
    case dp_bw::kEdp324: return 6;
    case dp_bw::kEdp432: return 7;
    default: return 0xff;
  }
}

// EVO depth code from bits per colour (12.4.2).
constexpr uint8_t depth_from_bpc(uint32_t bpc) { return bpc == 6 ? 2 : bpc == 8 ? 5 : bpc == 10 ? 6 : 0; }

constexpr uint64_t link_bytes_per_second(uint32_t bw) { return uint64_t{bw} * 27'000'000u; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Arithmetic (12.7.5, 12.7.7)

NvEvoStatus nv_evo_dp_choose_bpc(uint32_t pixel_khz, uint32_t sink_max_bpc, uint32_t lanes, uint32_t bw, uint32_t& bpc) {
  bpc = 0;
  if (sink_max_bpc < 6 || !nv_evo_dp_lanes_valid(lanes) || !nv_evo_dp_bw_valid(bw)) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t b = sink_max_bpc > 10 ? 10u : sink_max_bpc & ~1u;
  const uint64_t link_kbps = uint64_t{lanes} * bw * 27000u;
  const auto needs = [&](uint32_t c) { return uint64_t{pixel_khz} * c * 3u / 8u; };
  while (b > 6 && needs(b) > link_kbps) b -= 2;
  if (needs(b) > link_kbps) [[unlikely]] return NvEvoStatus::NoSpace;
  bpc = b;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dp_sst(const NvEvoDpSstInput& in, NvEvoDpSst& out) {
  out = NvEvoDpSst{};
  constexpr uint64_t P = 100000;
  if (!nv_evo_dp_lanes_valid(in.lanes) || !nv_evo_dp_bw_valid(in.bw) || in.pixel_hz == 0 || in.depth_bits == 0 || in.depth_bits > 64)
      [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  if (in.h_active > in.h_total || in.h_total > 0x10000u) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t nr = in.lanes;
  const uint64_t depth = in.depth_bits;
  const uint64_t link_rate = link_bytes_per_second(in.bw);
  // pclk * depth stays below 2^64: the pixel clock is checked against the link first (the link is at most 8.1 Gb/s * 4).
  if (in.pixel_hz >= (uint64_t{1} << 40)) [[unlikely]] return NvEvoStatus::BadArgument;
  if (in.pixel_hz * depth >= 8 * link_rate * nr) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t ratio_f = in.pixel_hz * depth * P / (8 * link_rate * nr);
  if (ratio_f >= P) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t adjust = in.increased ? 8 : 2;
  const uint64_t limit = in.increased ? 22 : 20;
  uint64_t wm = adjust + (2 * (depth * P / (8 * nr)) + ratio_f * 64 * (P - ratio_f) / P) / P;
  const uint64_t symbols_per_line = uint64_t{in.h_active} * depth / (8 * nr);
  if (wm > 39 || wm > symbols_per_line) [[unlikely]] return NvEvoStatus::BadArgument;
  wm = wm < limit ? limit : wm;

  // Minimum horizontal blank (step 3): BS/BE symbols per lane (doubled with enhanced framing), VBID/MVID/MAUD four times, and the
  // padding of the last pixel group when the active width is not a multiple of the lane count.
  const uint64_t remain = in.h_active % nr;
  const uint64_t steering = remain != 0 ? (nr - remain) * depth : 0;
  const uint64_t blank_bits = 24 * nr * (in.enhanced_framing ? 2 : 1) + 96 + steering;
  const uint64_t link_clocks = blank_bits * P / (8 * nr);
  const uint64_t min_hblank = link_clocks * in.pixel_hz / link_rate / P + 12;
  const uint64_t hblank = uint64_t{in.h_total} - in.h_active;
  if (min_hblank > hblank || in.h_active <= 60) [[unlikely]] return NvEvoStatus::BadArgument;

  const int64_t k = nr == 1 ? 9 : nr == 2 ? 6 : 3;
  int64_t h = static_cast<int64_t>((hblank - min_hblank) * link_rate / in.pixel_hz) - 1 - 3 - k;
  const int64_t k2 = nr == 1 ? 39 : nr == 2 ? 21 : 12;
  int64_t v = static_cast<int64_t>((uint64_t{in.h_active} - 40) * link_rate / in.pixel_hz) - 1 - k2;
  out.watermark = static_cast<uint32_t>(wm);
  out.h_symbols = h < 0 ? 0u : static_cast<uint32_t>(h);
  out.v_symbols = v < 0 ? 0u : static_cast<uint32_t>(v);
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// SOR registers

NvEvoDpSor::NvEvoDpSor(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm)
    : bar0_(bar0), time_(time), chip_(chip), gsp_rm_(gsp_rm) {}

NvEvoStatus NvEvoDpSor::usable(uint32_t sor) const {
  if (!chip_.has_dp) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (sor >= sor_limit(chip_)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::head_usable(uint32_t head) const {
  if (!chip_.has_dp) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (head >= head_limit(chip_)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::wait_clear(uint32_t reg) {
  uint32_t last = 0;
  if (bar0_.poll32(reg, kTrigger, 0, time_, kTimeoutUs, kPollUs, &last)) return NvEvoStatus::Ok;
  return all_ones(last) ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
}

uint32_t NvEvoDpSor::physical_lanes(uint32_t lanes) const {
  uint32_t mask = 0;
  for (uint32_t l = 0; l < lanes && l < 4; ++l) mask |= 1u << (chip_.dp_lane_map[l] & 3u);
  return mask;
}

NvEvoStatus NvEvoDpSor::links(uint32_t sor, uint8_t link_mask, uint32_t bw, uint32_t lanes, bool enhanced_framing, bool mst) {
  if (const NvEvoStatus s = usable(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!nv_evo_dp_bw_valid(bw) || !nv_evo_dp_lanes_valid(lanes) || (link_mask & 3u) == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t soff = nv_evo_sor_base(sor);
  const uint32_t ctrl = soff + nv_evo_dp_loff(link_mask) + kDpCtrl;
  const uint32_t lane_bits = ((1u << lanes) - 1u) << 16;
  const uint32_t ef = enhanced_framing ? 0x00004000u : 0u;
  if (chip_.family == NvEvoFamily::Evo1) {
    if (mst) [[unlikely]] return NvEvoStatus::BadArgument;   // MST needs DP_CTRL bit 30 (GF119+)
    bar0_.update32(evo1_sor_clk(sor), 0x000c0000u, bw > dp_bw::kRbr ? 0x00040000u : 0u);
    bar0_.update32(ctrl, 0x001f4000u, lane_bits | ef);
    return NvEvoStatus::Ok;
  }
  const uint32_t dpctrl = (mst ? 0x40000000u : 0u) | lane_bits | ef;
  uint32_t clk = bw << 18;
  if (chip_.display >= NvEvoDisplayImpl::Ga102) {
    const uint8_t code = ga102_rate_code(bw);
    if (code == 0xff) [[unlikely]] return NvEvoStatus::BadArgument;
    clk = uint32_t{code} << 18;
  }
  bar0_.update32(gf119_sor_clk(sor), 0x007c0000u, clk);
  if (chip_.display >= NvEvoDisplayImpl::Tu102) {
    time_.delay_us(kTu102LinkDelayUs);
    bar0_.update32(gf119_sor_clk(sor), 0x00030000u, 0x00010000u);
    bar0_.update32(ctrl, 0x00000003u, 0x00000001u);
  }
  bar0_.update32(ctrl, 0x401f4000u, dpctrl);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::power(uint32_t sor, uint8_t link_mask, uint32_t lanes) {
  if (const NvEvoStatus s = usable(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (lanes > 4) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t soff = nv_evo_sor_base(sor);
  bar0_.update32(soff + nv_evo_dp_loff(link_mask) + kLanePower, 0x0000000fu, physical_lanes(lanes));
  bar0_.update32(soff + kPowerTrigger, kTrigger, kTrigger);
  return wait_clear(soff + kPowerTrigger);
}

NvEvoStatus NvEvoDpSor::pattern(uint32_t sor, uint8_t link_mask, uint8_t pattern) {
  if (const NvEvoStatus s = usable(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (pattern > dp_pattern::kTps4) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t soff = nv_evo_sor_base(sor);
  if (chip_.family == NvEvoFamily::Evo1) {
    // DP_CTRL bits: pattern 0 = 0x1000, 1 = 0x01000000, 2 = 0x02000000 (12.7.2).
    static constexpr uint32_t kCtrl[3] = {0x00001000u, 0x01000000u, 0x02000000u};
    if (pattern > dp_pattern::kTps2) [[unlikely]] return NvEvoStatus::Unsupported;
    bar0_.update32(soff + nv_evo_dp_loff(link_mask) + kDpCtrl, 0x0f001000u, kCtrl[pattern]);
    return NvEvoStatus::Ok;
  }
  if (pattern == dp_pattern::kTps4 && chip_.display < NvEvoDisplayImpl::Gm107) [[unlikely]] return NvEvoStatus::Unsupported;
  static constexpr uint8_t kByte[5] = {0x10, 0x01, 0x02, 0x03, 0x1b};
  const uint32_t data = uint32_t{kByte[pattern]} * 0x01010101u;
  const bool b = chip_.display >= NvEvoDisplayImpl::Gm107 && (link_mask & 1u) == 0;
  bar0_.update32(soff + (b ? kPatternB : kPatternA), 0x1f1f1f1fu, data);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::drive(uint32_t sor, uint8_t link_mask, uint32_t lane, const NvEvoDpDriveLevel& level) {
  if (const NvEvoStatus s = usable(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (lane >= 4) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t base = nv_evo_sor_base(sor) + nv_evo_dp_loff(link_mask);
  const uint32_t shift = (chip_.dp_lane_map[lane] & 3u) * 8u;
  const uint32_t byte = 0xffu << shift;
  const bool gm200 = chip_.display >= NvEvoDisplayImpl::Gm200;
  const uint32_t pu_mask = gm200 ? 0x00000f00u : 0x0000ff00u;
  const uint32_t pu = (uint32_t{level.tx_pu} << 8) & pu_mask;
  bar0_.update32(base + kDriveCurrent, byte, uint32_t{level.drive_current} << shift);
  bar0_.update32(base + kPreEmphasis, byte, uint32_t{level.pre_emphasis} << shift);
  if (chip_.display >= NvEvoDisplayImpl::Gf119) bar0_.update32(base + kPostCursor2, byte, uint32_t{level.post_cursor} << shift);
  // The TX pull-up is the link's, not the lane's: lane 0 sets it, the other lanes only raise it.
  const uint32_t power = bar0_.read32(base + kLanePower);
  if (lane == 0 || (power & pu_mask) < pu) bar0_.write32(base + kLanePower, (power & ~pu_mask) | pu);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::sst(uint32_t head, const NvEvoDpSst& v) {
  if (const NvEvoStatus s = head_usable(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.family == NvEvoFamily::Evo1) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t hoff = head * 0x800u;
  if (chip_.family == NvEvoFamily::Evo2) {
    bar0_.update32(0x616610u + hoff, 0x0800003fu, 0x08000000u | (v.watermark & 0x3fu));
    bar0_.update32(0x616620u + hoff, 0x0000ffffu, v.h_symbols & 0xffffu);
    bar0_.update32(0x616624u + hoff, 0x00ffffffu, v.v_symbols & 0xffffffu);
    return NvEvoStatus::Ok;
  }
  bar0_.update32(0x616550u + hoff, 0x0c00003fu, 0x08000000u | (v.watermark & 0x3fu));
  bar0_.update32(0x616568u + hoff, 0x0001ffffu, v.h_symbols & 0x1ffffu);
  bar0_.update32(0x61656cu + hoff, 0x001fffffu, v.v_symbols & 0x1fffffu);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpSor::audio(uint32_t sor, uint32_t head, bool enable) {
  if (const NvEvoStatus s = usable(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = head_usable(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!chip_.has_hda) [[unlikely]] return NvEvoStatus::Unsupported;
  uint32_t reg = 0;
  switch (chip_.family) {
    case NvEvoFamily::Evo1: reg = nv_evo_sor_base(sor) + kDpAudio; break;
    case NvEvoFamily::Evo2: reg = 0x616618u + head * 0x800u; break;
    default: reg = 0x616560u + head * 0x800u; break;
  }
  bar0_.update32(reg, kAudioMask, kTrigger | (enable ? 1u : 0u));
  return wait_clear(reg);
}

NvEvoStatus NvEvoDpSor::vcpi(uint32_t head, uint32_t start_slot, uint32_t slot_count, uint16_t pbn, uint16_t aligned_pbn) {
  if (const NvEvoStatus s = head_usable(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.family == NvEvoFamily::Evo1) [[unlikely]] return NvEvoStatus::Unsupported;
  if (start_slot > 63 || slot_count > 63) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t hoff = head * 0x800u;
  const bool tu102 = chip_.display >= NvEvoDisplayImpl::Tu102;
  const uint32_t slots = tu102 ? 0x616578u : 0x616588u;
  bar0_.update32(slots + hoff, 0x00003f3fu, slot_count << 8 | start_slot);
  bar0_.write32(slots + 4u + hoff, uint32_t{aligned_pbn} << 16 | pbn);
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Capabilities

NvEvoStatus nv_evo_dp_link_configs(const NvEvoDpSinkCaps& caps, uint32_t dcb_max_bw, uint32_t dcb_max_lanes, uint32_t pixel_khz, uint32_t sink_max_bpc,
                                   NvEvoDpLinkChoice (&out)[kNvEvoDpMaxLinkChoices], uint32_t& count, uint32_t& bpc) {
  count = 0;
  bpc = 0;
  if (pixel_khz == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  // The fastest the link can go: the sink, the DCB entry and, with LTTPRs, the repeaters (0xf0001 rate, 0xf0004 lanes).
  uint32_t max_bw = caps.max_bw();
  uint32_t max_lanes = caps.max_lanes();
  const auto limit = [](uint32_t& v, uint32_t l) { v = l != 0 && l < v ? l : v; };
  limit(max_bw, dcb_max_bw);
  limit(max_lanes, dcb_max_lanes);
  if (caps.lttprs != 0) {
    limit(max_bw, caps.lttpr[1]);
    limit(max_lanes, caps.lttpr[4] & 0x1fu);
  }
  static constexpr uint8_t kRates[4] = {dp_bw::kHbr3, dp_bw::kHbr2, dp_bw::kHbr, dp_bw::kRbr};
  static constexpr uint8_t kLanes[3] = {4, 2, 1};
  uint32_t top_bw = 0, top_lanes = 0;
  for (uint8_t b : kRates) {
    if (b <= max_bw) {
      top_bw = b;
      break;
    }
  }
  for (uint8_t l : kLanes) {
    if (l <= max_lanes) {
      top_lanes = l;
      break;
    }
  }
  if (top_bw == 0 || top_lanes == 0) [[unlikely]] return NvEvoStatus::NoSpace;
  if (const NvEvoStatus s = nv_evo_dp_choose_bpc(pixel_khz, sink_max_bpc, top_lanes, top_bw, bpc); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint64_t needed = uint64_t{pixel_khz} * bpc * 3u / 8u;
  // Configurations from the most bandwidth down (more lanes first on a tie), skipping those that do not carry the mode (12.7.4 step 8).
  uint32_t n = 0;
  for (uint8_t b : kRates) {
    for (uint8_t l : kLanes) {
      if (b > top_bw || l > top_lanes || uint64_t{l} * b * 27000u < needed) continue;
      out[n++] = NvEvoDpLinkChoice{b, l};
    }
  }
  for (uint32_t i = 1; i < n; ++i) {   // insertion sort by bandwidth, then lanes (12 entries at most)
    const NvEvoDpLinkChoice c = out[i];
    uint32_t j = i;
    while (j > 0 && (uint32_t{out[j - 1].bw} * out[j - 1].lanes < uint32_t{c.bw} * c.lanes ||
                     (uint32_t{out[j - 1].bw} * out[j - 1].lanes == uint32_t{c.bw} * c.lanes && out[j - 1].lanes < c.lanes))) {
      out[j] = out[j - 1];
      --j;
    }
    out[j] = c;
  }
  if (n == 0) [[unlikely]] return NvEvoStatus::NoSpace;
  count = n;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dp_read_caps(IDpcdAux& aux, bool lttpr_training, NvEvoDpSinkCaps& out) {
  out = NvEvoDpSinkCaps{};
  if (!aux.dpcd_read(0x000, ByteView(out.dpcd, sizeof out.dpcd))) [[unlikely]] return NvEvoStatus::BusError;
  if (!aux.dpcd_read(0xf0000, ByteView(out.lttpr, sizeof out.lttpr))) {
    for (uint8_t& b : out.lttpr) b = 0;   // no LTTPR field: no repeaters to train
    return NvEvoStatus::Ok;
  }
  if (out.lttpr[0] < 0x14) return NvEvoStatus::Ok;
  const uint8_t count = out.lttpr[2];
  // One-hot: 0x80 = 1 repeater ... 0x01 = 8; anything else (none, or several bits) is no repeater.
  const bool one = count != 0 && (count & (count - 1u)) == 0;
  uint8_t mode = 0x55;   // transparent
  if (!aux.dpcd_write(0xf0003, ConstByteView(&mode, 1))) [[unlikely]] return NvEvoStatus::BusError;
  if (!one || !lttpr_training) return NvEvoStatus::Ok;
  mode = 0xaa;   // non-transparent
  if (!aux.dpcd_write(0xf0003, ConstByteView(&mode, 1))) [[unlikely]] {
    mode = 0x55;
    (void)aux.dpcd_write(0xf0003, ConstByteView(&mode, 1));   // back to transparent; the link trains through the repeaters as one
    return NvEvoStatus::Ok;
  }
  out.lttprs = 8u - static_cast<uint32_t>(__builtin_ctz(count));
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Training (12.7.4)

NvEvoDpTrainer::NvEvoDpTrainer(NvEvoDpSor& sor, IDpcdAux& aux, INvEvoBios& bios, driver::ITimeSource& time)
    : sor_(sor), aux_(aux), bios_(bios), time_(time) {}

NvEvoStatus NvEvoDpTrainer::read(uint32_t address, ByteView out) {
  return aux_.dpcd_read(address, out) ? NvEvoStatus::Ok : NvEvoStatus::BusError;
}
NvEvoStatus NvEvoDpTrainer::write(uint32_t address, ConstByteView data) {
  return aux_.dpcd_write(address, data) ? NvEvoStatus::Ok : NvEvoStatus::BusError;
}

NvEvoStatus NvEvoDpTrainer::run_rate_lists(const NvEvoDpOutputKey& key, uint32_t bw) {
  // Step 3. From GA100, script 0 is a list {bw8, script16}; then the link-compare list (10 kHz rates below version 0x30). The lists are
  // in descending rate order with no terminator: the walk is bounded by the number of DP rates.
  const auto walk = [&](NvEvoDpList list, bool rate_10khz) -> NvEvoStatus {
    for (uint32_t i = 0; i < kMaxListWalk; ++i) {
      NvEvoDpListEntry e;
      if (!bios_.dp_list_entry(key, list, i, e)) return NvEvoStatus::Ok;
      const uint64_t current = rate_10khz ? uint64_t{bw} * 2700u : bw;
      if (current < e.value) continue;
      return bios_.run_script_at(key, e.script);
    }
    return NvEvoStatus::Ok;
  };
  if (sor_.chip().chipset >= 0x170) {
    if (const NvEvoStatus s = walk(NvEvoDpList::Script0Rates, false); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  NvEvoDpInfo info;
  if (const NvEvoStatus s = bios_.dp_info(key, info); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return walk(NvEvoDpList::LinkCompare, info.version < 0x30);
}

NvEvoStatus NvEvoDpTrainer::set_pattern(const NvEvoDpTrainRequest& r, uint32_t hop, uint8_t pattern) {
  if (const NvEvoStatus s = sor_.pattern(r.key.or_index, r.key.link, pattern); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t addr = nv_evo_dp_pattern_addr(hop);
  uint8_t tp = 0;
  if (const NvEvoStatus s = read(addr, ByteView(&tp, 1)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  tp = static_cast<uint8_t>((tp & ~0x0fu) | (pattern == dp_pattern::kTps4 ? 7u : pattern));
  tp = pattern != dp_pattern::kOff ? static_cast<uint8_t>(tp | 0x20u) : static_cast<uint8_t>(tp & ~0x20u);
  return write(addr, ConstByteView(&tp, 1));
}

NvEvoStatus NvEvoDpTrainer::sense(uint32_t hop, bool pc2, uint64_t delay_us, uint8_t (&status)[3], uint8_t (&adjust)[2],
                                  uint8_t& pc2_request) {
  time_.delay_us(delay_us);
  if (const NvEvoStatus s = read(nv_evo_dp_status_addr(hop), ByteView(status, 3)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = read(nv_evo_dp_adjust_addr(hop), ByteView(adjust, 2)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  pc2_request = 0;
  if (pc2 && !aux_.dpcd_read(0x20c, ByteView(&pc2_request, 1))) pc2_request = 0;   // a failed read counts as no request
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpTrainer::drive(const NvEvoDpTrainRequest& r, uint32_t hop, uint32_t hops, bool pc2, const uint8_t (&adjust)[2],
                                  uint8_t pc2_request, uint8_t (&lane_set)[4]) {
  uint8_t pc2_set[2] = {0, 0};
  for (uint32_t l = 0; l < 4; ++l) lane_set[l] = 0;
  for (uint32_t l = 0; l < r.lanes; ++l) {
    const uint8_t req = static_cast<uint8_t>(adjust[l >> 1] >> ((l & 1u) * 4u));
    const uint8_t req_pc2 = pc2 ? static_cast<uint8_t>(pc2_request >> (l * 2u)) : 0;
    const NvEvoDpLaneDrive d = nv_evo_dp_clamp(req & 3u, (req >> 2) & 3u, req_pc2 & 3u);
    lane_set[l] = d.lane_set;
    pc2_set[l >> 1] = static_cast<uint8_t>(pc2_set[l >> 1] | (d.pc2_set << ((l & 1u) * 4u)));
    // The SOR drives the first hop: the sink, or the repeater next to the source (see Open gaps).
    if (hop != hops) continue;
    NvEvoDpDriveLevel level;
    if (!bios_.dp_drive_level(r.key, d.post_cursor2, d.swing, d.pre_emphasis, level)) continue;
    if (const NvEvoStatus s = sor_.drive(r.key.or_index, r.key.link, l, level); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  if (const NvEvoStatus s = write(nv_evo_dp_lane_set_addr(hop), ConstByteView(lane_set, 4)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (pc2) return write(0x10f, ConstByteView(pc2_set, 2));
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpTrainer::train_cr(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& r, uint32_t hop, NvEvoDpTrainResult& result,
                                     bool& done) {
  done = false;
  if (const NvEvoStatus s = set_pattern(r, hop, dp_pattern::kTps1); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint64_t delay = 0;
  if (caps.revision() < 0x14 && hop == 0) delay = uint64_t{caps.aux_rd_interval()} * kIntervalUnitUs;
  delay = delay != 0 ? delay : kCrDefaultUs;
  uint8_t status[3] = {}, adjust[2] = {}, pc2 = 0;
  uint8_t voltage = static_cast<uint8_t>(lane_set_[0] & 3u);
  uint32_t tries = 0;
  bool abort = false;
  const uint32_t hops = caps.lttprs;
  do {
    ++result.cr_loops;
    if (const NvEvoStatus s = drive(r, hop, hops, false, adjust, 0, lane_set_); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (const NvEvoStatus s = sense(hop, false, delay, status, adjust, pc2); s != NvEvoStatus::Ok) [[unlikely]] return s;
    done = true;
    for (uint32_t l = 0; l < r.lanes; ++l) {
      const uint8_t lane = static_cast<uint8_t>(status[l >> 1] >> ((l & 1u) * 4u));
      if (!(lane & 0x1u)) {   // CR_DONE
        done = false;
        abort = (lane_set_[l] & 0x04u) != 0;   // already at maximum swing
        break;
      }
    }
    if ((lane_set_[0] & 3u) != voltage) {
      voltage = static_cast<uint8_t>(lane_set_[0] & 3u);
      tries = 0;
    }
  } while (!done && !abort && ++tries < kCrTries);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpTrainer::train_eq(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& r, uint32_t hop, NvEvoDpTrainResult& result,
                                     bool& done) {
  done = false;
  uint8_t pattern = dp_pattern::kTps2;
  uint64_t delay = 0;
  if (hop != 0) {
    pattern = dp_pattern::kTps4;
    uint8_t interval = 0;
    if (aux_.dpcd_read(nv_evo_dp_interval_addr(hop), ByteView(&interval, 1))) delay = uint64_t{interval & 0x7fu} * kIntervalUnitUs;
  } else {
    if (caps.revision() >= 0x14 && caps.tps4()) pattern = dp_pattern::kTps4;
    else if (caps.revision() >= 0x12 && caps.tps3()) pattern = dp_pattern::kTps3;
    delay = uint64_t{caps.aux_rd_interval()} * kIntervalUnitUs;
    result.eq_pattern = pattern;
  }
  delay = delay != 0 ? delay : kEqDefaultUs;
  if (const NvEvoStatus s = set_pattern(r, hop, pattern); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const bool pc2 = caps.tps3();
  // The first round keeps the drive the clock recovery left; every later round drives with the requests the previous round read.
  uint8_t status[3] = {}, adjust[2] = {}, pc2_request = 0;
  bool cr_done = true;
  for (uint32_t tries = 0; tries < kEqTries && cr_done && !done; ++tries) {
    ++result.eq_loops;
    if (tries != 0) {
      if (const NvEvoStatus s = drive(r, hop, caps.lttprs, pc2, adjust, pc2_request, lane_set_); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
    if (const NvEvoStatus s = sense(hop, pc2, delay, status, adjust, pc2_request); s != NvEvoStatus::Ok) [[unlikely]] return s;
    bool eq = (status[2] & 0x01u) != 0;   // INTERLANE_ALIGN_DONE
    for (uint32_t l = 0; l < r.lanes; ++l) {
      const uint8_t lane = static_cast<uint8_t>(status[l >> 1] >> ((l & 1u) * 4u));
      cr_done = cr_done && (lane & 0x1u) != 0;
      eq = eq && (lane & 0x6u) == 0x6u;   // CHANNEL_EQ_DONE and SYMBOL_LOCKED
    }
    done = eq && cr_done;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoDpTrainer::train(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& r, NvEvoDpTrainResult& result) {
  result = NvEvoDpTrainResult{};
  const NvEvoChip& chip = sor_.chip();
  if (!nv_evo_dp_bw_valid(r.bw) || !nv_evo_dp_lanes_valid(r.lanes) || r.rate_index > 7 || caps.lttprs > kMaxLttprs) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  // Step 1: capability masking.
  NvEvoDpSinkCaps c = caps;
  if (chip.chipset < 0x110) c.dpcd[3] = static_cast<uint8_t>(c.dpcd[3] & ~0x80u);
  if (chip.chipset < 0xd0) c.dpcd[2] = static_cast<uint8_t>(c.dpcd[2] & ~0x40u);
  for (uint8_t& b : lane_set_) b = 0;

  // Step 2: spread script, then script 0 before GA100.
  const NvEvoDpScript spread = c.downspread() ? NvEvoDpScript::EnableSpread : NvEvoDpScript::DisableSpread;
  if (const NvEvoStatus s = bios_.run_dp_script(r.key, spread); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip.chipset < 0x170) {
    if (const NvEvoStatus s = bios_.run_dp_script(r.key, NvEvoDpScript::BeforeTraining); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  // Step 3: the rate scripts.
  if (const NvEvoStatus s = run_rate_lists(r.key, r.bw); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // Step 4: the source.
  if (const NvEvoStatus s = sor_.links(r.key.or_index, r.key.link, r.bw, r.lanes, c.enhanced_framing(), r.mst); s != NvEvoStatus::Ok)
      [[unlikely]] {
    return s;
  }
  if (const NvEvoStatus s = sor_.power(r.key.or_index, r.key.link, r.lanes); s != NvEvoStatus::Ok) [[unlikely]] return s;
  lanes_ = r.lanes;
  bw_ = r.bw;
  // Step 5: the sink.
  uint8_t sink[2] = {static_cast<uint8_t>(r.rate_index >= 0 ? 0u : r.bw), static_cast<uint8_t>(r.lanes)};
  if (c.enhanced_framing()) sink[1] = static_cast<uint8_t>(sink[1] | 0x80u);
  if (r.post_lt_adjust) sink[1] = static_cast<uint8_t>(sink[1] | 0x20u);
  if (const NvEvoStatus s = write(0x100, ConstByteView(sink, 2)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (r.rate_index >= 0) {
    uint8_t rate = 0;
    if (const NvEvoStatus s = read(0x115, ByteView(&rate, 1)); s != NvEvoStatus::Ok) [[unlikely]] return s;
    rate = static_cast<uint8_t>((rate & ~0x07u) | static_cast<uint32_t>(r.rate_index));
    if (const NvEvoStatus s = write(0x115, ConstByteView(&rate, 1)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  // Step 6: every hop from the furthest repeater down to the sink.
  bool trained = true;
  for (uint32_t i = 0; i <= c.lttprs; ++i) {
    const uint32_t hop = c.lttprs - i;
    bool cr = false, eq = false;
    NvEvoStatus phase = train_cr(c, r, hop, result, cr);
    if (phase == NvEvoStatus::Ok && cr) phase = train_eq(c, r, hop, result, eq);
    if (phase != NvEvoStatus::Ok) [[unlikely]] {
      // A failed AUX or register access mid-training: take the training pattern off the SOR and (if it still answers) the hop, so the
      // link is not left sending TPS1 to TPS4 with scrambling disabled.
      (void)set_pattern(r, hop, dp_pattern::kOff);
      result.failed_hop = hop;
      return phase;
    }
    if (const NvEvoStatus s = set_pattern(r, hop, dp_pattern::kOff); s != NvEvoStatus::Ok) [[unlikely]] return s;
    result.cr_done = cr;
    result.eq_done = eq;
    if (!cr || !eq) {
      result.failed_hop = hop;
      trained = false;
      break;
    }
  }
  for (uint32_t l = 0; l < 4; ++l) result.lane_set[l] = lane_set_[l];
  // Step 7: the post-training script, after every attempt.
  if (const NvEvoStatus s = bios_.run_dp_script(r.key, NvEvoDpScript::AfterTraining); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return trained ? NvEvoStatus::Ok : NvEvoStatus::TrainingFailed;
}

NvEvoStatus NvEvoDpTrainer::link_off(const NvEvoDpOutputKey& key) {
  const NvEvoStatus s = bios_.run_dp_script(key, NvEvoDpScript::DisableTraining);
  lanes_ = 0;
  bw_ = 0;
  return s;
}

NvEvoStatus NvEvoDpTrainer::first_start(const NvEvoDpOutputKey& key, bool routed, bool head_armed, bool& ran) {
  ran = false;
  if (!routed || head_armed) return NvEvoStatus::Ok;
  ran = true;
  return link_off(key);
}

NvEvoStatus NvEvoDpTrainer::enable(const NvEvoDpEnableRequest& q, NvEvoPanelPower* panel, NvEvoDpEnableResult& result) {
  result = NvEvoDpEnableResult{};
  if (q.pixel_khz == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  if (q.edp && panel != nullptr) {
    const NvEvoStatus s = panel->on();
    if (s != NvEvoStatus::Ok && s != NvEvoStatus::NotFound) [[unlikely]] return s;   // NotFound: no PANEL_POWER line to sequence
  }
  if (const NvEvoStatus s = nv_evo_dp_read_caps(aux_, sor_.chip().tps4, result.caps); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoDpSinkCaps& caps = result.caps;
  NvEvoDpLinkChoice configs[kNvEvoDpMaxLinkChoices];
  uint32_t n = 0, bpc = 0;
  if (const NvEvoStatus s = nv_evo_dp_link_configs(caps, q.dcb_max_bw, q.dcb_max_lanes, q.pixel_khz, q.sink_max_bpc, configs, n, bpc);
      s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  NvEvoStatus last = NvEvoStatus::TrainingFailed;
  for (uint32_t i = 0; i < n; ++i) {
    NvEvoDpTrainRequest r;
    r.key = q.key;
    r.bw = configs[i].bw;
    r.lanes = configs[i].lanes;
    r.mst = q.mst;
    NvEvoDpTrainResult tr;
    ++result.attempts;
    last = train(caps, r, tr);
    if (last == NvEvoStatus::Ok) {
      result.bw = r.bw;
      result.lanes = r.lanes;
      result.bpc = bpc;
      result.protocol = (q.key.link & 1u) ? sor_protocol::kDpA : sor_protocol::kDpB;
      result.depth = depth_from_bpc(bpc);
      return NvEvoStatus::Ok;
    }
    if (last != NvEvoStatus::TrainingFailed) [[unlikely]] return last;
  }
  lanes_ = 0;
  bw_ = 0;
  return last;
}

}  // namespace hardware::nv_evo
