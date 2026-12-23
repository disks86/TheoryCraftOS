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


// The plan of one output (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.1.2, 12.1.4, 12.4, 12.5.2, 12.5.6, 12.8.4, 12.10): which pipes,
// which link and whether the stream is compressed. The order follows the document's preference for an uncompressed picture:
//
//   1. the pipes for the mode uncompressed (one, or the version 13+ uncompressed joiner, plan_joiner);
//   2. the lowest link of the source's and the sink's rates (8b/10b, then 128b/132b) and the fewest lanes that carry 24 bpp;
//   3. otherwise DSC (version 11+, a sink that decodes RGB at 8 bpc): the pipes for a compressed stream (one, the big joiner or the
//      ultra joiner), the widest link (the highest rate, all lanes), FEC on an external 8b/10b link, the slice count of 12.10.1 and
//      the highest compressed bpp the source, the sink, the joiners and that link allow (12.10.1, 12.5.5's 72-bit interface cap on
//      128b/132b below version 20).
//   eDP MSO (12.5.2): an eDP panel of 2 or 4 links runs the transcoder on one segment's timing over all of its lanes, uncompressed and
//   on one pipe the splitter serves (mso_allowed).
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"

namespace hardware::intel_display_skl {

namespace {

constexpr uint32_t kDpRates[] = {162000, 270000, 540000, 810000};
constexpr uint32_t kUhbrRates[] = {1000000, 1350000, 2000000};
constexpr uint8_t kUhbrBits[] = {dpcd::kUhbr10, dpcd::kUhbr135, dpcd::kUhbr20};
constexpr uint32_t kHdmi14MaxKhz = 340000;
// 12.5.7: an LSPCON produces HDMI 2.0, whose highest TMDS character rate is 600 MHz (18 Gbit/s over three channels).
constexpr uint32_t kLspconMaxTmdsKhz = 600000;
constexpr uint32_t kUncompressedBppX16 = 24 * 16;
constexpr uint32_t kMinCompressedBppX16 = 8 * 16;

struct LinkChoice {
  uint32_t rate = 0;
  uint8_t lanes = 0;
  bool uhbr = false;
};

// The link's payload in kbit/s: 8b/10b carries 8 of 10 bits, 128b/132b 128 of 132 (12.1.2); the rate is in 10 kbit/s units.
uint64_t link_capacity(const LinkChoice& l) {
  return l.uhbr ? uint64_t(l.rate) * l.lanes * 1280u / 132u : uint64_t(l.rate) * l.lanes * 8u;
}

bool link_carries(const LinkChoice& l, uint32_t clock_khz, uint32_t bpp_x16, bool fec, DpMn* mn) {
  return compute_dp_m_n(clock_khz, bpp_x16, dp_bw_overhead_ppm(false, fec && !l.uhbr, l.uhbr), l.rate, l.lanes, l.uhbr, mn);
}

// 128b/132b SST: the stream's slots of the 64 of an MTP (12.5.2 payload table, PBN of 12.5.5); 0 when it does not fit.
uint8_t uhbr_slots(const LinkChoice& l, uint32_t clock_khz, uint32_t bpp_x16) {
  const uint32_t slots = dp_mst_slots(dp_pbn(clock_khz, bpp_x16, false), l.rate, l.lanes);
  return slots == 0 || slots > 64 ? uint8_t(0) : uint8_t(slots);
}

// eDP MSO M/N (12.1.2 with the splitter): link M/N from the segment's pixel clock, data M times the links. False when the scaled data
// M leaves its 24-bit field.
bool mso_m_n(const LinkChoice& l, uint32_t segment_khz, uint8_t links, DpMn* mn) {
  DpMn seg;
  if (!link_carries(l, segment_khz, kUncompressedBppX16, false, &seg)) [[unlikely]] return false;
  if (seg.data_m > kMnMask / links) [[unlikely]] return false;
  seg.data_m *= links;
  *mn = seg;
  return true;
}

// The highest slice count the sink's mask lists (eDP: "the panel's maximum slice count", 12.10.1).
uint8_t highest_slice_count(uint32_t mask) { return mask == 0 ? uint8_t(0) : uint8_t(31 - __builtin_clz(mask)); }

bool dsc_rgb8_sink(const DscSinkCaps& c) { return c.supported && c.rgb && (c.bpc_mask & 1u) != 0; }

// The ultra joiner's pipes (4) and a big joiner's (2) get one vertical slice each of the same width.
bool split_evenly(uint32_t hdisplay, uint8_t pipes) { return pipes != 0 && hdisplay % pipes == 0; }

}  // namespace

uint8_t skl_source_uhbr_rates(const DisplayInfo& info, uint8_t port, bool thunderbolt) {
  if (!info.has_port(port)) [[unlikely]] return 0;
  const PhyKind phy = port_phy_kind(info, port);
  if (phy != PhyKind::Synopsys && phy != PhyKind::C20 && phy != PhyKind::Lt) return 0;
  if (thunderbolt && info.version < 30) return 0;   // 12.6.5: no UHBR TBT clock below 30
  uint8_t bits = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t rate = kUhbrRates[i];
    if (thunderbolt && rate == 1350000) continue;   // TBT clock codes: 312.5 MHz (UHBR10) and 625 MHz (UHBR20) only
    bool state = false;
    if (phy == PhyKind::Synopsys) {
      pll_tables::SnpsState s;
      state = snps_state(PllOutput::Dp, rate, false, false, &s);
    } else if (phy == PhyKind::C20) {
      pll_tables::C20State s;
      state = c20_state(info, C20Variant{}, PllOutput::Dp, rate, &s);
    } else {
      pll_tables::LtState s;
      state = lt_state(PllOutput::Dp, rate, &s);
    }
    if (state || thunderbolt) bits = uint8_t(bits | kUhbrBits[i]);
  }
  return bits;
}

bool skl_source_fec(const DisplayInfo& info, uint8_t port) { return info.version >= 12 || (info.version == 11 && port != kPortA); }

void skl_read_plan_extras(IDpcdAux& aux, SklPlanExtras* out) {
  out->sink_fec = false;
  out->dsc = DscSinkCaps{};
  uint8_t fec = 0;
  if (aux.dpcd_read(kDpcdFecCapability, ByteView(&fec, 1))) out->sink_fec = (fec & kDpcdFecCapable) != 0;
  DscSinkCaps caps;
  if (dsc_read_sink_caps(aux, &caps)) out->dsc = caps;
}

void skl_plan_cdclk_need(const DisplayInfo& info, const SklOutputPlan& plan, uint32_t* need_khz, uint8_t* voltage) {
  CdclkPlaneLoad plane;
  CdclkPipeLoad load;
  // Each pipe of a joined set handles its slice: the set's pixel rate divided between them (12.10.4).
  const uint32_t pipes = plan.pipes();
  load.pixel_rate_khz = (plan.modeset.mode.clock_khz + pipes - 1u) / pipes;
  load.planes = ArrayView<const CdclkPlaneLoad>(&plane, 1);
  load.other_min_khz = plan.dsc ? plan.dsc_min_cdclk_khz : 0u;
  load.dp_hbr2_4_lanes = (plan.drive == SklOutputKind::Dp || plan.drive == SklOutputKind::Edp) && !plan.uhbr && plan.port_clock >= 540000 &&
                         plan.lanes == 4;
  *need_khz = cdclk_pipe_minimum(info, load);
  *voltage = ddi_min_voltage_level(info, plan.port_clock);
}

OutputStatus skl_output_plan(const DisplayInfo& info, const SklConnector& connector, SklOutputKind drive, const ModeTiming& mode, bool hsync_high,
                             bool vsync_high, const DpSinkCaps* sink, const SklHdmiSink& hdmi, uint8_t pipe, SklOutputPlan* out,
                             const SklPlanExtras& extras) {
  SklOutputPlan p;
  p.connector = connector;
  p.drive = drive;
  p.pipe = pipe;
  p.hsync_high = hsync_high, p.vsync_high = vsync_high;
  if (mode.clock_khz == 0 || mode.hdisplay == 0 || mode.vdisplay == 0 || mode.interlace) [[unlikely]] return OutputStatus::BadMode;
  if (!info.has_pipe(pipe)) [[unlikely]] return OutputStatus::NoTranscoder;
  // 5: port A's eDP runs on transcoder EDP below version 12 (it has none from 12; transcoder n then drives pipe n).
  const bool edp = drive == SklOutputKind::Edp;
  const bool edp_transcoder = edp && info.has_transcoder(kTranscoderEdp) && info.version < 12;
  p.transcoder = edp_transcoder ? uint8_t(kTranscoderEdp) : pipe;
  if (!info.has_transcoder(p.transcoder)) [[unlikely]] return OutputStatus::NoTranscoder;
  p.bpc = 8;
  const bool dp = drive == SklOutputKind::Dp || edp;
  ModesetConfig& m = p.modeset;
  m.pipe = pipe, m.transcoder = p.transcoder;
  m.mode = mode;
  m.dp = dp;
  PipeMiscRequest misc;
  misc.pipe_bpp = 24;
  if (!pipe_misc(info, misc, &m.pipe_misc)) [[unlikely]] return OutputStatus::BadMode;
  // eDP MSO (12.5.2): version 12+ on the pipes 12.5.2 names; the transcoder runs one segment's timing, the pipe the whole picture;
  // never joined (12.10.4); every lane of the panel (each of its links takes its share of them).
  const uint8_t mso = edp && extras.edp_mso_links > 1 ? extras.edp_mso_links : uint8_t(0);
  if (mso != 0) {
    if (!mso_allowed(info, pipe)) [[unlikely]] return OutputStatus::NoTranscoder;
    if (!skl_mso_segment_timing(mode, mso, extras.edp_mso_overlap, &m.segment)) [[unlikely]] return OutputStatus::BadMode;
    m.mso_links = mso, m.mso_overlap = extras.edp_mso_overlap;
  }
  TimingRegisters encoded;
  if (encode_timings(info, p.transcoder, m.transcoder_timing(), m.options, &encoded) != TimingStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
  const uint32_t max_cdclk = cdclk_max_khz(info, cdclk_reference_khz(info));
  JoinerRequest jq;
  jq.pipe = pipe;
  jq.hdisplay = mode.hdisplay, jq.clock_khz = mode.clock_khz;
  jq.max_cdclk_khz = max_cdclk;
  jq.edp = edp;
  jq.vbt_allows_joiner = extras.edp_joiner_allowed;
  jq.edp_mso = mso != 0;
  jq.port = connector.port;
  JoinerPlan joined = plan_joiner(info, jq);
  if (joined.pipes != 0 && !split_evenly(mode.hdisplay, joined.pipes)) [[unlikely]] joined.pipes = 0;
  if (!dp) {
    if (joined.pipes == 0) [[unlikely]] return OutputStatus::BadMode;
    const bool dvi = drive == SklOutputKind::Dvi;
    uint32_t limit = skl_source_max_tmds_khz(info, dvi);
    if (connector.hdmi_max_tmds_khz != 0 && connector.hdmi_max_tmds_khz < limit) limit = connector.hdmi_max_tmds_khz;
    if (!dvi) {
      // Above 340 MHz only with SCDC and up to the sink's maximum character rate (HF-VSDB).
      const uint32_t sink_limit = hdmi.scdc ? (hdmi.max_tmds_khz != 0 ? hdmi.max_tmds_khz : kHdmi14MaxKhz) : kHdmi14MaxKhz;
      if (sink_limit < limit) limit = sink_limit;
    }
    if (mode.clock_khz > limit) [[unlikely]] return OutputStatus::LinkTooSlow;
    p.port_clock = mode.clock_khz;
    p.lanes = 4;
    p.hdmi_scrambling = !dvi && mode.clock_khz > kHdmi14MaxKhz;
    p.hdmi_infoframes = !dvi && hdmi.hdmi;
    m.joiner = joined;
    m.src_width = mode.hdisplay / joined.pipes, m.src_height = mode.vdisplay;
    *out = p;
    return OutputStatus::Ok;
  }
  if (sink == nullptr || sink->max_lanes == 0) [[unlikely]] return OutputStatus::NoSink;
  p.sink = *sink;
  // 12.5.7: behind an LSPCON the HDMI sink limits the mode as on an HDMI port (340 MHz without SCDC, else its HF-VSDB maximum; the
  // chip's HDMI 2.0 and the VBT's cap), and the chip takes an uncompressed 8b/10b stream only. The AVI infoframe goes through the chip.
  const bool lspcon = connector.lspcon && !edp;
  if (lspcon) {
    uint32_t limit = kLspconMaxTmdsKhz;
    if (connector.hdmi_max_tmds_khz != 0 && connector.hdmi_max_tmds_khz < limit) limit = connector.hdmi_max_tmds_khz;
    const uint32_t sink_limit = hdmi.scdc ? (hdmi.max_tmds_khz != 0 ? hdmi.max_tmds_khz : kHdmi14MaxKhz) : kHdmi14MaxKhz;
    if (sink_limit < limit) limit = sink_limit;
    if (mode.clock_khz > limit) [[unlikely]] return OutputStatus::LinkTooSlow;
    p.hdmi_infoframes = hdmi.hdmi;
  }
  // The links both ends offer, by rate and then lanes: 8b/10b (the eDP 1.4 rate table replaces the standard rates when the panel has
  // one), then 128b/132b.
  uint32_t max_rate = skl_source_max_dp_rate(info);
  if (connector.dp_max_rate_khz != 0 && connector.dp_max_rate_khz < max_rate) max_rate = connector.dp_max_rate_khz;
  uint32_t sink_8b10b = 0;
  for (uint32_t i = 0; i < sink->edp_rate_count && i < 8; ++i) sink_8b10b = sink->edp_rates[i] > sink_8b10b ? sink->edp_rates[i] : sink_8b10b;
  if (sink_8b10b == 0) sink_8b10b = uint32_t(sink->max_link_rate_code) * 27000u;
  const uint32_t max_8b10b = sink_8b10b < max_rate ? sink_8b10b : max_rate;
  uint8_t max_lanes = sink->max_lanes < connector.dp_max_lanes ? sink->max_lanes : connector.dp_max_lanes;
  if (max_lanes > 4) max_lanes = 4;
  LinkChoice links[(8 + 3) * 3];
  uint32_t link_count = 0;
  const bool table = edp && sink->edp_rate_count != 0;
  const uint32_t rates = table ? sink->edp_rate_count : uint32_t(sizeof(kDpRates) / sizeof(kDpRates[0]));
  for (uint32_t i = 0; i < rates && i < 8; ++i) {
    const uint32_t rate = table ? sink->edp_rates[i] : kDpRates[i];
    if (rate == 0 || rate > max_8b10b) continue;
    for (uint8_t lanes = 1; lanes <= max_lanes; lanes = uint8_t(lanes * 2)) {
      if (mso != 0 && lanes != max_lanes) continue;   // MSO: the panel's links over all its lanes
      links[link_count++] = LinkChoice{rate, lanes, false};
    }
  }
  if (mso != 0 && max_lanes % mso != 0) [[unlikely]] return OutputStatus::LinkTooSlow;   // a link without a lane of its own
  if (!edp && !lspcon && sink->coding_128b132b) {
    const uint8_t both = uint8_t(skl_source_uhbr_rates(info, connector.port, extras.thunderbolt) & sink->uhbr_rates);
    for (uint32_t i = 0; i < 3; ++i) {
      if (!(both & kUhbrBits[i])) continue;
      if (connector.dp_max_rate_khz != 0 && kUhbrRates[i] > connector.dp_max_rate_khz) continue;
      for (uint8_t lanes = 1; lanes <= max_lanes; lanes = uint8_t(lanes * 2)) links[link_count++] = LinkChoice{kUhbrRates[i], lanes, true};
    }
  }
  if (link_count == 0) [[unlikely]] return OutputStatus::LinkTooSlow;
  // 1-2: uncompressed, the lowest link that carries 24 bpp.
  if (joined.pipes != 0) {
    for (uint32_t i = 0; i < link_count; ++i) {
      DpMn mn;
      if (!link_carries(links[i], mode.clock_khz, kUncompressedBppX16, false, &mn)) continue;
      // MSO: the M/N of one segment's pixel clock, the data M scaled back up by the links (the transcoder's data rate is the whole
      // picture's; link M/N follow the segment timing it runs).
      if (mso != 0 && !mso_m_n(links[i], m.segment.clock_khz, mso, &mn)) [[unlikely]] continue;
      uint8_t slots = 64;
      if (links[i].uhbr && (slots = uhbr_slots(links[i], mode.clock_khz, kUncompressedBppX16)) == 0) continue;
      p.port_clock = links[i].rate, p.lanes = links[i].lanes, p.uhbr = links[i].uhbr, p.uhbr_slots = slots;
      m.m_n = mn;
      m.joiner = joined;
      m.src_width = mode.hdisplay / joined.pipes, m.src_height = mode.vdisplay;
      *out = p;
      return OutputStatus::Ok;
    }
  }
  if (lspcon) [[unlikely]] return joined.pipes == 0 ? OutputStatus::BadMode : OutputStatus::LinkTooSlow;
  // MSO panels are driven uncompressed: the document gives no DSC slice layout across the splitter's segments.
  if (mso != 0) [[unlikely]] return joined.pipes == 0 ? OutputStatus::BadMode : OutputStatus::LinkTooSlow;
  // 3: DSC (12.10). Where the source has engines for this transcoder and the sink decodes 8 bpc RGB.
  const DscSinkCaps& dsc = extras.dsc;
  const bool engines = dsc_supported(info) && dsc_bpc_supported(info, 8) && !(info.version == 11 && p.transcoder == kTranscoderA);
  if (!engines || !dsc_rgb8_sink(dsc) || (edp && !extras.edp_dsc_allowed)) [[unlikely]] {
    return joined.pipes == 0 ? OutputStatus::BadMode : OutputStatus::LinkTooSlow;
  }
  jq.dsc = true;
  joined = plan_joiner(info, jq);
  if (joined.pipes == 0 || !split_evenly(mode.hdisplay, joined.pipes)) [[unlikely]] return OutputStatus::BadMode;
  // The widest link.
  LinkChoice link = links[0];
  for (uint32_t i = 1; i < link_count; ++i) link = link_capacity(links[i]) > link_capacity(link) ? links[i] : link;
  // An external port needs FEC with DSC on 8b/10b (128b/132b has it in its coding); eDP does not.
  const bool fec = !edp && !link.uhbr;
  if (fec && (!skl_source_fec(info, connector.port) || !extras.sink_fec)) [[unlikely]] return OutputStatus::LinkTooSlow;
  const uint32_t fec_clock = uint32_t(uint64_t(mode.clock_khz) * dp_bw_overhead_ppm(false, fec, false) / 1'000'000u);
  DscSliceRequest sq;
  sq.clock_khz = mode.clock_khz, sq.hdisplay = mode.hdisplay;
  sq.max_cdclk_khz = max_cdclk;
  sq.joined_pipes = joined.pipes;
  sq.edp = edp;
  sq.edp_max_slices = highest_slice_count(dsc.slice_mask);
  sq.sink_slice_throughput_khz = dsc.throughput_444_khz;
  sq.sink_max_slice_width = dsc.max_slice_width;
  sq.sink_slice_mask = dsc.slice_mask;
  uint32_t slices = 0;
  uint8_t engines_per_pipe = 0;
  if (dsc_choose_slices(info, sq, &slices, &engines_per_pipe) != DscStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
  // The compressed bpp: below the uncompressed 24, at most the source's 23 (27 from 13), the sink's and the joiners' limits.
  uint32_t max_bpp = (info.version >= 13 ? 27u : 23u) * 16u;
  if (dsc.max_bpp_x16 != 0 && dsc.max_bpp_x16 < max_bpp) max_bpp = dsc.max_bpp_x16;
  const uint32_t joiner_bpp = dsc_max_bpp_x16(info, mode.hdisplay, joined.pipes, fec_clock, max_cdclk);
  max_bpp = joiner_bpp < max_bpp ? joiner_bpp : max_bpp;
  const uint32_t interface_bpp = link.uhbr ? mst_dpt_max_bpp_x16(info, link.rate, mode.clock_khz, true) : 0u;
  if (interface_bpp != 0 && interface_bpp < max_bpp) max_bpp = interface_bpp;
  if (max_bpp >= kUncompressedBppX16) max_bpp = kUncompressedBppX16 - 1u;
  const uint32_t step = info.version >= 14 && dsc.bpp_step_x16 != 0 ? dsc.bpp_step_x16 : 16u;
  uint32_t bpp = max_bpp - max_bpp % step;
  DpMn mn;
  uint8_t slots = 64;
  bool found = false;
  for (; bpp >= kMinCompressedBppX16 && !found; bpp -= step) {
    if (!dsc_bpp_supported(info, bpp, step) || !link_carries(link, mode.clock_khz, bpp, fec, &mn)) continue;
    if (link.uhbr && (slots = uhbr_slots(link, mode.clock_khz, bpp)) == 0) continue;
    found = true;
    break;
  }
  if (!found) [[unlikely]] return OutputStatus::LinkTooSlow;
  DscInput in;
  in.width = mode.hdisplay, in.height = mode.vdisplay;
  in.bpc = 8;
  in.bpp_x16 = bpp;
  in.output = DscOutput::Rgb;
  in.slices = slices;
  in.engines_per_pipe = engines_per_pipe;
  in.joined_pipes = joined.pipes;
  const uint8_t source_minor = dsc_source_minor(info);
  in.sink_minor = dsc.minor < source_minor ? dsc.minor : source_minor;
  in.line_buf_depth = dsc.line_buf_depth < 13 ? dsc.line_buf_depth : uint8_t(13);
  in.block_prediction = dsc.block_prediction;
  if (dsc_compute(info, in, &p.dsc_config) != DscStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
  p.dsc_min_cdclk_khz = dsc_min_cdclk_khz(info, p.dsc_config, mode.clock_khz, mode.htotal, fec_clock);
  if (p.dsc_min_cdclk_khz > max_cdclk) [[unlikely]] return OutputStatus::CdClock;
  p.dsc = true;
  p.fec = fec;
  p.link_bpp_x16 = bpp;
  p.port_clock = link.rate, p.lanes = link.lanes, p.uhbr = link.uhbr, p.uhbr_slots = slots;
  m.m_n = mn;
  m.joiner = joined;
  m.src_width = mode.hdisplay / joined.pipes, m.src_height = mode.vdisplay;
  *out = p;
  return OutputStatus::Ok;
}

}  // namespace hardware::intel_display_skl
