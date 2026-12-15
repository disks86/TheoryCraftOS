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

// Follows nouveau (MIT license): dispnv50/head.c (nv50_head_atomic_check_mode), head907d.c, sor907d.c, corec37d.c, corec57d.c, headc37d.c,
// headc57d.c, sorc37d.c, wndwc37e.c, wimmc37b.c, disp.c (the SOR protocol choice), nvkm/engine/disp/nv50.c (the supervisor's stages and the
// video BIOS's output scripts), gf119.c (gf119_disp_super, gf119_head_rgclk), gv100.c (gv100_disp_super), outp.c and gm200.c (the SOR
// crossbar), the SOR functions of gf119.c .. ga102.c, dp.c and nouveau_dp.c (training). Checked against nouveau in Linux 7.2, function by
// function. Numbers are in NvDisplayHw.hpp.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayMode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayHw.hpp"

namespace hardware {
namespace nv {

using namespace disp_hw;

namespace {
uint32_t lowest_bit(uint32_t mask) { return static_cast<uint32_t>(__builtin_ctz(mask)); }
}  // namespace

bool compute_head_raster(const DisplayTiming& t, HeadRaster* out) {
  if (!out || t.clock_khz == 0 || t.hdisplay == 0 || t.vdisplay == 0) return false;
  if (t.hsync_start < t.hdisplay || t.hsync_end <= t.hsync_start || t.htotal < t.hsync_end || t.htotal > 0x7fff) return false;
  if (t.clock_khz > 0x7fffffffu / 1000) return false;     // (the pixel clock methods hold 31 bits of Hz)
  if (t.vsync_start < t.vdisplay || t.vsync_end <= t.vsync_start || t.vtotal < t.vsync_end || t.vtotal > 0x7fff) return false;
  // drm_mode_set_crtcinfo(mode, CRTC_INTERLACE_HALVE_V): an interlaced mode's vertical values count lines of one field.
  uint32_t vdisplay = t.vdisplay, vsync_start = t.vsync_start, vsync_end = t.vsync_end, vtotal = t.vtotal;
  if (t.interlaced) {
    vdisplay /= 2;
    vsync_start /= 2;
    vsync_end /= 2;
    vtotal /= 2;
    if (vsync_end <= vsync_start || vdisplay == 0) return false;
  }
  const uint32_t hblank_end = t.htotal, vblank_end = vtotal;     // max(sync end, total)
  HeadRaster r;
  r.h_total = t.htotal;
  r.h_sync_end = t.hsync_end - t.hsync_start - 1;
  r.h_blank_end = hblank_end - t.hsync_start - 1;
  r.h_blank_start = r.h_blank_end + t.hdisplay;
  r.v_total = vtotal;
  r.v_sync_end = vsync_end - vsync_start - 1;
  r.v_blank_end = vblank_end - vsync_start - 1;
  r.v_blank_start = r.v_blank_end + vdisplay;
  // "Safe underestimate, even 0 works"
  r.blank_us = vtotal > vdisplay + 2 ? static_cast<uint32_t>(uint64_t{vtotal - vdisplay - 2} * r.h_total * 1000 / t.clock_khz) : 0;
  if (t.interlaced) {
    r.v_blank2_end = r.v_total + r.v_blank_end;
    r.v_blank2_start = r.v_blank2_end + vdisplay;
    r.v_total = r.v_total * 2 + 1;
  } else {
    r.v_blank2_end = 0;
    r.v_blank2_start = 1;
  }
  r.clock_khz = t.clock_khz;
  r.hdisplay = t.hdisplay;
  r.vdisplay = t.vdisplay;
  r.interlaced = t.interlaced;
  *out = r;
  return true;
}

bool route_output(const DcbOutput& output, uint32_t sor_mask, uint32_t head_mask, uint32_t head_wanted, uint32_t clock_khz, OutputRoute* out) {
  if (!out) [[unlikely]] return false;
  if (output.type != DcbOutputType::Tmds && output.type != DcbOutputType::Dp && output.type != DcbOutputType::Lvds) return false;
  if (output.location != 0) return false;                      // an external encoder (PIOR) is not driven here
  const uint32_t sors = output.or_mask & sor_mask & 0xff;
  const uint32_t heads = output.heads & head_mask & 0xff;
  if (sors == 0 || heads == 0) return false;
  OutputRoute r;
  r.sor = lowest_bit(sors);
  r.head = (head_wanted < 8 && (heads & (1u << head_wanted))) ? head_wanted : lowest_bit(heads);
  const uint8_t link = output.sorconf_link ? output.sorconf_link : 1;
  switch (output.type) {
    case DcbOutputType::Tmds:
      // nv50_sor_atomic_enable: single link A or B; both links from 165 MHz when the entry has them (nouveau: unless the monitor is an HDMI one,
      // which this function is not told. HDMI connectors have one link; HDMI 2.0's high speed mode is not done here)
      if (link == 3 && clock_khz >= 165000) {
        r.protocol = kProtocolDualTmds;
        r.link = 3;
      } else {
        r.protocol = (link & 1) ? kProtocolTmdsA : kProtocolTmdsB;
        r.link = (link & 1) ? 1 : 2;
      }
      break;
    case DcbOutputType::Dp:
      r.protocol = (link & 1) ? kProtocolDpA : kProtocolDpB;
      r.link = (link & 1) ? 1 : 2;
      r.dp = true;
      break;
    default:
      r.protocol = kProtocolLvds;
      r.link = link;
      r.panel = true;
      break;
  }
  *out = r;
  return true;
}

bool gf119_mode_methods(const NvDisplayEngine& engine, uint32_t head, const HeadRaster& raster, const OutputRoute& route, uint32_t depth_bpp,
                        bool hsync_negative, bool vsync_negative, const ScanoutSurface& surface, MethodList* out) {
  if (!out || engine.display_class() != DisplayClass::Gf119 || head >= NvDisplayEngine::kMaxHeads || route.sor >= NvDisplayEngine::kMaxSors) return false;
  uint32_t depth = m907d::kDepthDefault;
  switch (depth_bpp) {
    case 18: depth = m907d::kDepth18; break;
    case 24: depth = m907d::kDepth24; break;
    case 30: depth = m907d::kDepth30; break;
    default: return false;
  }
  if (!route.dp) depth = m907d::kDepthDefault;      // nv50_sor_atomic_enable gives a depth for DisplayPort only
  const uint32_t h = head * m907d::kHeadStride;
  const uint32_t hz = raster.clock_khz * 1000;
  const uint32_t view_in = raster.vdisplay << 16 | raster.hdisplay;
  bool ok = out->add(m907d::kSorControl + route.sor * m907d::kSorStride, (1u << head) | route.protocol << 8) &&
            out->add(m907d::kHeadOutputResource + h, (hsync_negative ? 1u << 3 : 0) | (vsync_negative ? 1u << 4 : 0) | depth << 6) &&
            out->add(m907d::kHeadControl + h, m907d::kHeadControlBase | head << 25 | (raster.interlaced ? 1 : 0)) &&
            out->add(m907d::kHeadPresentControl + h, 0) && out->add(m907d::kHeadRasterSize + h, raster.raster_size()) &&
            out->add(m907d::kHeadSyncEnd + h, raster.sync_end()) && out->add(m907d::kHeadBlankEnd + h, raster.blank_end()) &&
            out->add(m907d::kHeadBlankStart + h, raster.blank_start()) && out->add(m907d::kHeadVertBlank2 + h, raster.vert_blank2()) &&
            out->add(m907d::kHeadDefaultBaseColor + h, 0) &&
            out->add(m907d::kHeadPixelClock + h, hz) && out->add(m907d::kHeadPixelClockConfig + h, m907d::kHeadPixelClockConfigValue) &&
            out->add(m907d::kHeadPixelClockMax + h, hz) && out->add(m907d::kHeadViewportPointOut + h, 0) &&
            out->add(m907d::kHeadViewportSizeIn + h, view_in) && out->add(m907d::kHeadViewportSizeOut + h, view_in) &&
            out->add(m907d::kHeadViewportSizeOut + 4 + h, view_in) && out->add(m907d::kHeadViewportSizeOut + 8 + h, view_in) &&
            // head907d_olut_clr, _dither, _procamp: no output LUT, no dithering, nouveau's default saturation (0 would be a grey picture)
            out->add(m907d::kHeadLut + h, 0) && out->add(m907d::kHeadLutContextDma + h, 0) && out->add(m907d::kHeadDither + h, 0) &&
            out->add(m907d::kHeadProcamp + h, m907d::kProcampDefault);
  if (!ok) return false;
  engine.surface_methods(head, surface, out);
  return !out->overflowed();
}

bool gv100_mode_methods(const NvDisplayEngine& engine, uint32_t head, const HeadRaster& raster, const OutputRoute& route, uint32_t depth_bpp,
                        bool hsync_negative, bool vsync_negative, MethodList* out) {
  const DisplayClass cls = engine.display_class();
  if (!out || (cls != DisplayClass::Gv100 && cls != DisplayClass::Tu102 && cls != DisplayClass::Ga102) || head >= NvDisplayEngine::kMaxHeads ||
      route.sor >= NvDisplayEngine::kMaxSors)
    return false;
  const bool c37d = cls == DisplayClass::Gv100;
  uint32_t depth = 0;
  switch (depth_bpp) {
    case 18: depth = mc37d::kDepth18; break;
    case 24: depth = mc37d::kDepth24; break;
    case 30: depth = mc37d::kDepth30; break;
    default: return false;
  }
  bool ok = true;
  // corec37d_init and corec37d_wndw_owner: every window's usage bounds, and its owner (two per head)
  for (uint32_t w = 0; w < mc37d::kWindowsAssigned && ok; ++w) {
    if (!(engine.window_mask() & (1u << w))) continue;
    const uint32_t b = w * mc37d::kWindowStride;
    ok = out->add(mc37d::kWindowControl + b, w / mc37d::kWindowsPerHead) &&
         out->add(mc37d::kWindowFormatUsage + b, c37d ? mc37d::kWindowFormatUsageC37d : mc37d::kWindowFormatUsageC57d) &&
         out->add(mc37d::kWindowRotatedUsage + b, 0) && out->add(mc37d::kWindowUsage + b, c37d ? mc37d::kWindowUsageC37d : mc37d::kWindowUsageC57d);
  }
  const uint32_t h = head * mc37d::kHeadStride;
  const uint32_t hz = raster.clock_khz * 1000;
  const uint32_t view = raster.vdisplay << 16 | raster.hdisplay;
  ok = ok && out->add(mc37d::kSorControl + route.sor * mc37d::kSorStride, (1u << head) | route.protocol << 8) &&
       out->add(mc37d::kHeadProcamp + h, c37d ? mc37d::kProcampC37dDefault : 0) &&
       out->add(mc37d::kHeadDither + h, 0) && out->add((c37d ? mc37d::kHeadOlutC37d : mc37d::kHeadOlutC57d) + h, 0) &&
       out->add(mc37d::kHeadOutputResource + h, (c37d ? 0u : mc37d::kOrC57dNoExtendedPacket) | (hsync_negative ? 1u : 0) << mc37d::kOrHsyncShift |
                                                     (vsync_negative ? 1u : 0) << mc37d::kOrVsyncShift | depth << mc37d::kOrDepthShift) &&
       out->add(mc37d::kHeadControl + h, raster.interlaced ? 1 : 0) && out->add(mc37d::kHeadPixelClock + h, hz) &&
       out->add(mc37d::kHeadPixelClockMax + h, hz) &&
       out->add(mc37d::kHeadUsageBounds + h, c37d ? mc37d::kHeadUsageBoundsC37d : mc37d::kHeadUsageBoundsC57d) &&
       out->add(mc37d::kHeadViewportSizeIn + h, view) && out->add(mc37d::kHeadViewportSizeOut + h, view) &&
       out->add(mc37d::kHeadRasterSize + h, raster.raster_size()) && out->add(mc37d::kHeadSyncEnd + h, raster.sync_end()) &&
       out->add(mc37d::kHeadBlankEnd + h, raster.blank_end()) && out->add(mc37d::kHeadBlankStart + h, raster.blank_start()) &&
       out->add(mc37d::kHeadVertBlank2 + h, raster.vert_blank2());
  return ok && !out->overflowed();
}

bool gv100_window_methods(const NvDisplayEngine& engine, const ScanoutSurface& surface, MethodList* out) {
  if (!out || !engine.volta_or_later()) return false;
  bool ok = out->add(mc37e::kPresentControl, mc37e::kPresentInterval1) &&
                  out->add(mc37e::kCompositionControl, mc37e::kCompositionDepthOpaque) &&
                  out->add(mc37e::kCompositionConstantAlpha, mc37e::kCompositionK1Opaque) &&
                  out->add(mc37e::kCompositionFactorSelect, mc37e::kCompositionFactorsOpaque) &&
                  out->add(mc37e::kKeyAlpha, mc37e::kKeyOpen) && out->add(mc37e::kKeyRed, mc37e::kKeyOpen) &&
                  out->add(mc37e::kKeyGreen, mc37e::kKeyOpen) && out->add(mc37e::kKeyBlue, mc37e::kKeyOpen);
  if (engine.display_class() == DisplayClass::Gv100) {
    ok = ok && out->add(mc37e::kContextDmaIlutC37e, 0);
  } else {
    // wndwc57e_csc_clr: the identity (the diagonal of three rows of four)
    for (uint32_t i = 0; i < mc37e::kCscWords && ok; ++i) ok = out->add(mc37e::kCscC57e + i * 4, i % 5 == 0 ? mc37e::kCscOne : 0);
    ok = ok && out->add(mc37e::kContextDmaIlutC57e, 0);
  }
  if (!ok) return false;
  engine.surface_methods(0, surface, out);      // (the window's methods do not depend on the head)
  return !out->overflowed();
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// DisplayPort
// ---------------------------------------------------------------------------------------------------------------------------------------
Optional<SorVariant> sor_variant(DisplayClass display_class, uint32_t chipset) {
  switch (display_class) {
    case DisplayClass::Gf119:
      if (chipset < 0xd0 || chipset >= 0x140) [[unlikely]] return Optional<SorVariant>();
      return chipset >= 0x120 ? SorVariant::Gm200 : chipset >= 0x110 ? SorVariant::Gm107 : SorVariant::Gf119;
    case DisplayClass::Gv100: return SorVariant::Gm200;
    case DisplayClass::Tu102: return SorVariant::Tu102;
    case DisplayClass::Ga102: return SorVariant::Ga102;
    default: return Optional<SorVariant>();
  }
}

Optional<uint32_t> ga102_link_rate_index(uint8_t bandwidth_code) {
  for (uint32_t i = 0; i < sizeof kGa102DpRateCodes; ++i)
    if (kGa102DpRateCodes[i] == bandwidth_code) return i;
  return Optional<uint32_t>();
}

uint32_t NvSorDp::lane_byte(uint32_t lane) const { return variant_ == SorVariant::Gf119 ? kGf119DpLaneMap[lane & 3] : kGm107DpLaneMap[lane & 3]; }

bool NvSorDp::set_link(uint8_t bandwidth_code, uint32_t lanes, bool enhanced_framing) {
  if (lanes != 1 && lanes != 2 && lanes != 4) return false;
  if (bandwidth_code == 0 || (bandwidth_code << kSorClockSpeedShift) & ~kSorClockSpeedMask) return false;
  uint32_t speed = bandwidth_code;
  if (variant_ == SorVariant::Ga102) {          // ga102_sor_dp_links: the rate's index
    const Optional<uint32_t> index = ga102_link_rate_index(bandwidth_code);
    if (!index) return false;
    speed = *index;
  }
  r_.mask(kGf119SorClock + sor_base(), kSorClockSpeedMask, speed << kSorClockSpeedShift);
  if (variant_ == SorVariant::Tu102 || variant_ == SorVariant::Ga102) {   // tu102/ga102_sor_dp_links: "XXX"
    r_.delay_us(kTu102DpLinkDelayUs);
    r_.mask(kGf119SorClock + sor_base(), kTu102SorClockEnableMask, kTu102SorClockEnable);
    r_.mask(kSorDpCtrl + link_base(), kTu102SorDpEnableMask, kTu102SorDpEnable);
  }
  r_.mask(kSorDpCtrl + link_base(), kSorDpCtrlMask, ((1u << lanes) - 1) << 16 | (enhanced_framing ? kSorDpEnhancedFraming : 0));
  // g94_sor_dp_power: the lanes in use powered, then the change kicked and waited for
  uint32_t power = 0;
  for (uint32_t i = 0; i < lanes; ++i) power |= 1u << lane_byte(i);
  r_.mask(kSorDpLaneEnable + link_base(), kSorDpPowerLaneMask, power);
  r_.mask(kSorDpPower + sor_base(), kSorDpPowerPending, kSorDpPowerPending);
  bool done = false;
  for (uint32_t i = 0; i < timeouts_.attempts && !done; ++i) {
    done = !(r_.read32(kSorDpPower + sor_base()) & kSorDpPowerPending);
    if (!done) r_.delay_us(timeouts_.poll_us);
  }
  if (!done) return false;
  lanes_ = lanes;
  bw_ = bandwidth_code;
  enhanced_ = enhanced_framing;
  return true;
}

bool NvSorDp::set_pattern(uint8_t pattern) {
  uint32_t data = 0;
  switch (pattern) {
    case 0: data = 0x10101010; break;
    case 1: data = 0x01010101; break;
    case 2: data = 0x02020202; break;
    case 3: data = 0x03030303; break;
    default: return false;                      // (the shared trainer knows no pattern 4)
  }
  // gf119_sor_dp_pattern: one register for both links; gm107_sor_dp_pattern: one each
  r_.mask((variant_ == SorVariant::Gf119 || (link_ & 1) ? kSorDpPatternA : kSorDpPatternB) + sor_base(), kSorDpPatternMask, data);
  return true;
}

bool NvSorDp::set_drive(uint8_t lane_set) {
  if (lanes_ == 0) return false;
  const uint32_t pre = (lane_set & Dpcd::kTrainPreEmphasisMask) >> Dpcd::kTrainPreEmphasisShift;
  const uint32_t wanted = lane_set & Dpcd::kTrainVoltageMask;
  const uint32_t swing = wanted < 3 - pre ? wanted : 3 - pre;       // nvkm_dp_train_drive: at most level 3 of both together
  const DpDriveLevel& level = drive_.level[swing][pre];
  const uint32_t l = link_base();
  // gf119_sor_dp_drive: TX_PU 15:8; gm200_sor_dp_drive: pu & 0x0f in 11:8
  const uint32_t pu_mask = variant_ == SorVariant::Gf119 || variant_ == SorVariant::Gm107 ? kGf119DpTxPuMask : kGm200DpTxPuMask;
  const uint32_t pu = (uint32_t{level.tx_pu} << 8) & pu_mask;
  for (uint32_t lane = 0; lane < lanes_; ++lane) {
    const uint32_t shift = lane_byte(lane) * 8;
    const uint32_t current = r_.read32(kSorDpDriveCurrent + l) & ~(0xffu << shift);
    const uint32_t emphasis = r_.read32(kSorDpPreEmphasis + l) & ~(0xffu << shift);
    uint32_t enable = r_.read32(kSorDpLaneEnable + l);
    if ((enable & pu_mask) < pu || lane == 0) enable = (enable & ~pu_mask) | pu;
    r_.write32(kSorDpDriveCurrent + l, current | uint32_t{level.drive_current} << shift);
    r_.write32(kSorDpPreEmphasis + l, emphasis | uint32_t{level.pre_emphasis} << shift);
    r_.write32(kSorDpLaneEnable + l, enable);
    const uint32_t post = r_.read32(kSorDpPostCursor + l) & ~(0xffu << shift);
    r_.write32(kSorDpPostCursor + l, post | uint32_t{level.post_cursor} << shift);
  }
  return true;
}

DpTrainResult train_dp_link(IDpcdAux& aux, NvSorDp& sor, const Dpcd::Capabilities& caps, const DcbOutput& output, uint64_t data_kBps, INvOutputBios* bios) {
  DpTrainResult result;
  if (!caps.valid) return result;
  uint32_t lanes_limit = caps.max_lanes;
  if (output.dp_max_lanes && output.dp_max_lanes < lanes_limit) lanes_limit = output.dp_max_lanes;
  lanes_limit = lanes_limit >= 4 ? 4 : lanes_limit >= 2 ? 2 : 1;
  auto attempt = [&](uint8_t sor_rate, uint32_t lanes, uint8_t rate_index) {
    if (result.attempts < DpTrainResult::kMaxAttempts) {
      result.tried_bandwidth[result.attempts] = sor_rate;
      result.tried_lanes[result.attempts] = static_cast<uint8_t>(lanes);
    }
    ++result.attempts;
    // nvkm_dp_train_init (the spread and pre-training scripts), nvkm_dp_train_links (the rate's script, the SOR, the training), nvkm_dp_train
    auto script = [&](DpScript which) { if (bios) bios->run_dp_script(which, output, sor.sor(), sor.link(), sor_rate); };
    script(caps.max_downspread ? DpScript::SpreadOn : DpScript::SpreadOff);
    script(DpScript::BeforeTraining);
    script(DpScript::LinkRate);
    bool trained = false;
    if (sor.set_link(sor_rate, lanes, caps.enhanced_framing)) {
      const DpLinkTrainer::Outcome o =
          DpLinkTrainer::train(aux, sor, caps, rate_index == DpLinkConfig::kNoRateIndex ? sor_rate : 0, lanes, rate_index);
      result.last = o.result;
      trained = o.trained();
    }
    script(DpScript::AfterTraining);
    if (!trained) return false;
    result.trained = true;
    result.bandwidth_code = sor_rate;
    result.rate_index = rate_index;
    result.lanes = lanes;
    return true;
  };
  if (caps.edp_revision != Dpcd::kNoEdp && caps.edp_revision >= Dpcd::kEdp14 && caps.edp_rate_count > 0) {
    // The panel's own rates, fastest first (each once), in the link clock's kHz (162000 for 1.62 Gbit/s, as Dpcd's parser gives them).
    const uint32_t count = caps.edp_rate_count < Dpcd::kMaxEdpRates ? caps.edp_rate_count : Dpcd::kMaxEdpRates;
    uint32_t rates[Dpcd::kMaxEdpRates] = {};
    for (uint32_t i = 0; i < count; ++i) rates[i] = caps.edp_rates_khz[i];
    // The table's entries in order of their rate, fastest first (it need not be sorted).
    uint32_t order[Dpcd::kMaxEdpRates] = {};
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t at = i;
      for (; at > 0 && rates[order[at - 1]] < rates[i]; --at) order[at] = order[at - 1];
      order[at] = i;
    }
    for (uint32_t lanes = lanes_limit; lanes >= 1; lanes >>= 1) {
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t khz = rates[order[i]];
        if (khz == 0 || khz % 27000 != 0) continue;              // the SOR's link speed is a multiple of 0.27 Gbit/s
        const uint32_t code = khz / 27000;
        if ((code << kSorClockSpeedShift) & ~kSorClockSpeedMask) continue;
        if (output.dp_max_link_rate && code > output.dp_max_link_rate) continue;
        if (uint64_t{lanes} * khz < data_kBps) break;            // slower ones carry less still
        if (attempt(static_cast<uint8_t>(code), lanes, static_cast<uint8_t>(order[i]))) return result;
      }
    }
    return result;
  }
  static constexpr uint8_t kRates[] = {0x1e, 0x14, 0x0a, 0x06};
  uint8_t max_rate = caps.max_link_rate_code;
  if (output.dp_max_link_rate && output.dp_max_link_rate < max_rate) max_rate = output.dp_max_link_rate;
  for (uint32_t lanes = lanes_limit; lanes >= 1; lanes >>= 1) {
    for (const uint8_t rate : kRates) {
      if (rate > max_rate) continue;
      if (uint64_t{lanes} * rate * 27000 < data_kBps) break;     // slower ones carry less still
      if (attempt(rate, lanes, DpLinkConfig::kNoRateIndex)) return result;
    }
  }
  return result;
}

DpTransferUnit compute_dp_transfer_unit(const HeadRaster& raster, uint8_t bandwidth_code, uint32_t lanes, bool enhanced_framing, uint32_t depth_bpp) {
  DpTransferUnit out;
  if (raster.clock_khz == 0 || bandwidth_code == 0 || (lanes != 1 && lanes != 2 && lanes != 4) || depth_bpp == 0) return out;
  const uint64_t khz = raster.clock_khz;
  const uint64_t link_kBps = uint64_t{bandwidth_code} * 27000;
  constexpr uint32_t symbol = 100000;
  // symbols per hblank / vblank ("algorithm taken from comments in tegra driver")
  int64_t h = static_cast<int64_t>(raster.h_blank_end) + raster.h_total - raster.h_blank_start - 7;
  h = h * static_cast<int64_t>(link_kBps) / static_cast<int64_t>(khz);
  h = h - 3 * (enhanced_framing ? 1 : 0) - static_cast<int64_t>(12 / lanes);
  int64_t v = static_cast<int64_t>(raster.v_blank_start) - raster.v_blank_end - 25;
  v = v * static_cast<int64_t>(link_kBps) / static_cast<int64_t>(khz);
  v = v - static_cast<int64_t>(36 / lanes + 3) - 1;
  out.hblank_symbols = h > 0 ? static_cast<uint32_t>(h) : 0;
  out.vblank_symbols = v > 0 ? static_cast<uint32_t>(v) : 0;

  const uint64_t link_data_rate = khz * depth_bpp / 8 / lanes;
  const uint64_t link_ratio = link_data_rate * symbol / link_kBps;
  if (link_ratio >= symbol) return out;      // the link cannot carry the mode
  // (nouveau's search for the best transfer unit is for the G94 and GT215 SORs only; the ones here have no activesym function and get 64)
  uint64_t unk = (symbol - link_ratio) * 64;
  unk *= link_ratio;
  unk /= symbol;
  unk /= symbol;
  unk += 6;
  out.valid = true;
  out.watermark = static_cast<uint32_t>(unk);
  return out;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// NvModeSetter
// ---------------------------------------------------------------------------------------------------------------------------------------
uint32_t NvModeSetter::armed_sor_control(uint32_t sor) const {
  INvRegisters& r = engine_.registers();
  return gv100() ? r.read32(kGv100Armed + mc37d::kSorControl + sor * mc37d::kSorStride) : r.read32(kGf119Armed + m907d::kSorControl + sor * m907d::kSorStride);
}

// nvkm_outp_acquire and nvkm_outp_route on GM200 and later: the output macro's SOR. Before GM200 the DCB entry's OR is the SOR.
bool NvModeSetter::acquire_sor(const DcbOutput& output, OutputRoute* route) {
  if (variant_ == SorVariant::Gf119 || variant_ == SorVariant::Gm107) return true;
  INvRegisters& r = engine_.registers();
  if ((output.or_mask & ((1u << kGm200SorRouteMacros) - 1)) == 0) [[unlikely]] return false;
  const uint32_t macro = lowest_bit(output.or_mask);
  const uint8_t links = output.sorconf_link ? output.sorconf_link & 3 : 1;
  auto routed = [&](uint32_t m, uint32_t link) { return r.read32(kGm200SorRoute + m * kGm200SorRouteStride + link * kGm200SorRouteLinkB) & kGm200SorRouteMask; };
  // The SOR the macro has already (gm200_sor_route_get): both links of a two-link entry must be on the same one, as its sublinks 0 and 1.
  int32_t sor = -1;
  if (links == 3) {
    const uint32_t a = routed(macro, 0), b = routed(macro, 1);
    if ((a & kGm200SorRouteSor) == (b & kGm200SorRouteSor) && !(a >> kGm200SorRouteSublinkShift) && (b >> kGm200SorRouteSublinkShift))
      sor = static_cast<int32_t>(a & kGm200SorRouteSor) - 1;
  } else {
    sor = static_cast<int32_t>(routed(macro, links == 2 ? 1 : 0) & kGm200SorRouteSor) - 1;
  }
  if (sor >= 0 && !(engine_.sor_mask() & (1u << sor))) sor = -1;
  if (sor < 0) {
    // A SOR no other macro is routed to and no head owns; the one with the macro's own number if it is free.
    uint32_t taken = 0;
    for (uint32_t m = 0; m < kGm200SorRouteMacros; ++m)
      for (uint32_t link = 0; link < 2; ++link) {
        const uint32_t s = routed(m, link) & kGm200SorRouteSor;
        if (m != macro && s != 0) taken |= 1u << (s - 1);
      }
    for (uint32_t s = 0; s < NvDisplayEngine::kMaxSors; ++s)
      if ((engine_.sor_mask() & (1u << s)) && armed_sor_control(s) != 0) taken |= 1u << s;
    const uint32_t free = engine_.sor_mask() & ~taken & 0xff;
    if (free == 0) return false;
    sor = static_cast<int32_t>((free & (1u << macro)) ? macro : lowest_bit(free));
  }
  // gm200_sor_route_set: the sublink counts up from the one the output's protocol uses
  uint32_t sublink = links == 2 ? 1 : 0;
  for (uint32_t link = 0; link < 2; ++link) {
    if (!(links & (1u << link))) continue;
    r.mask(kGm200SorRoute + macro * kGm200SorRouteStride + link * kGm200SorRouteLinkB, kGm200SorRouteMask,
           sublink << kGm200SorRouteSublinkShift | (static_cast<uint32_t>(sor) + 1));
    ++sublink;
  }
  route->sor = static_cast<uint32_t>(sor);
  return true;
}

// nv50_sor_power, which nvkm_disp_init calls for every SOR: the normal state, powered.
bool NvModeSetter::power_up_sor(uint32_t sor) {
  INvRegisters& r = engine_.registers();
  const uint32_t base = sor * kSorStride;
  auto clear = [&](uint32_t reg, uint32_t bit) {
    const DisplayTimeouts& t = engine_.timeouts();
    for (uint32_t i = 0; i < t.attempts; ++i) {
      if (!(r.read32(reg) & bit)) return true;
      r.delay_us(t.poll_us);
    }
    return false;
  };
  if (!clear(kSorPower + base, kSorPowerPending)) [[unlikely]] return false;
  r.mask(kSorPower + base, kSorPowerPending | kSorPowerOn, kSorPowerPending | kSorPowerOn);
  return clear(kSorPower + base, kSorPowerPending) && clear(kSorSequencer + base, kSorSequencerBusy);
}

// nv50_disp_super_ied_off: the "off" script of what each changing head shows now, if that is this output.
void NvModeSetter::scripts_off(OutputScript script, const uint32_t masks[NvDisplayEngine::kMaxHeads]) {
  if (!bios_ || !has_output_) return;
  const uint32_t control = armed_sor_control(route_.sor);
  const uint32_t protocol = (control >> 8) & 0xf;
  // gf119_sor_state, gv100_sor_state: the links of a protocol
  const uint8_t link = protocol == kProtocolDualTmds ? 3 : protocol == kProtocolTmdsB || protocol == kProtocolDpB ? 2 : 1;
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h)
    if ((masks[h] & kSuperHeadModeset) && (control & (gv100() ? 0xffu : 0x0fu) & (1u << h)))
      bios_->run_output_script(script, output_, h, route_.sor, link, protocol, 0, 0);
}

// nv50_disp_super_ied_on: the "on" script for the protocol and clock being set.
void NvModeSetter::script_on(OutputScript script) {
  if (!bios_ || !has_output_) return;
  const bool lvds24 = route_.protocol == kProtocolLvds && depth_ == 24;
  const uint8_t flags = static_cast<uint8_t>((route_.link == 3 ? 1 : 0) | (lvds24 ? 2 : 0));
  bios_->run_output_script(script, output_, route_.head, route_.sor, route_.link, route_.protocol, flags, raster_.clock_khz);
}

void NvModeSetter::supervisor_2(const uint32_t masks[NvDisplayEngine::kMaxHeads]) {
  INvRegisters& r = engine_.registers();
  // 2.1: the VPLL of every head whose clock changes, at the clock now in its assembly state
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h) {
    if (!(masks[h] & kSuperHeadClock)) continue;
    const uint32_t hz = gv100() ? r.read32(kGv100Assembly + mc37d::kHeadPixelClock + h * mc37d::kHeadStride)
                                : r.read32(kGf119Assembly + m907d::kHeadPixelClock + h * m907d::kHeadStride);
    if (hz >= 1000 && clock_ && !clock_->set_vpll(h, hz / 1000)) vpll_failed_ = true;
  }
  // 2.2: the head being set
  const uint32_t h = route_.head;
  if (!(masks[h] & kSuperHeadModeset)) return;
  script_on(OutputScript::On2);
  r.mask(kGf119HeadRgClk + h * 0x800, 0xf, 0);
  const uint32_t soff = route_.sor * kSorStride;
  if (route_.dp && tu_.valid) {
    r.mask((gv100() ? kGv100DpAudioH : kGf119DpAudioH) + h * 0x800, 0x0000ffff, tu_.hblank_symbols & 0xffff);
    r.mask((gv100() ? kGv100DpAudioV : kGf119DpAudioV) + h * 0x800, 0x00ffffff, tu_.vblank_symbols & 0xffffff);
    if (gv100()) r.mask(kGv100DpWatermark + h * 0x800, 0x0c00003f, 0x08000000 | (tu_.watermark & 0x3f));
    else r.mask(kGf119DpWatermark + h * 0x800, 0x0800003f, 0x08000000 | (tu_.watermark & 0x3f));
  }
  if (engine_.display_class() == DisplayClass::Ga102) {
    // ga102_sor_clock: div2 only for TMDS high speed (not done here), through the SOR's clock block at 0x00ec00
    r.write32(kGa102SorClockUnk + route_.sor * kGa102SorClockStride, 0);
    r.write32(kGa102SorClockDiv + route_.sor * kGa102SorClockStride, 0);
    return;
  }
  // gf119_sor_clock (also Volta's and Turing's)
  const uint32_t div1 = route_.link == 3 ? 1 : 0, div2 = div1;
  if (route_.protocol == kProtocolTmdsA || route_.protocol == kProtocolTmdsB || route_.protocol == kProtocolDualTmds)
    r.mask(kGf119SorClock + soff, kSorClockSpeedMask, 0x0au << kSorClockSpeedShift);
  r.mask(kGf119SorClock + soff, kSorClockDivMask, div2 << 8 | div1);
}

// gf119_disp_super / gv100_disp_super, called from the UPDATE's wait: one stage per call.
void NvModeSetter::poll() {
  if (!active_) return;
  INvRegisters& r = engine_.registers();
  const bool v = gv100();
  const uint32_t pending = r.read32(v ? kGv100SuperStatus : kGf119SuperStatus) & 0x7;
  if (pending == 0) return;
  r.write32(v ? kGv100SuperClear : kGf119SuperStatus, pending);   // as the interrupt handler clears it
  const uint32_t mask_at = v ? kGv100SuperHeadMask : kGf119SuperHeadMask, mask_stride = v ? 4 : 0x800;
  uint32_t masks[NvDisplayEngine::kMaxHeads] = {};
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h)
    if (engine_.head_mask() & (1u << h)) masks[h] = r.read32(mask_at + h * mask_stride);
  if (pending & 0x1) {
    stages_ |= 1;
    scripts_off(OutputScript::Off1, masks);     // 1.0 (nv50_disp_super_1_0)
  } else if (pending & 0x2) {
    stages_ |= 2;
    scripts_off(OutputScript::Off2, masks);     // 2.0 (nv50_disp_super_2_0)
    if (!disabling_) supervisor_2(masks);
  } else if (pending & 0x4) {
    stages_ |= 4;
    if (!disabling_ && (masks[route_.head] & kSuperHeadModeset)) script_on(OutputScript::On3);     // 3.0 (nv50_disp_super_3_0)
  }
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h)
    if (engine_.head_mask() & (1u << h)) r.write32(mask_at + h * mask_stride, 0);
  r.write32(v ? kGv100SuperAck : kGf119SuperAck, kSuperAckValue);
}

DisplayStatus NvModeSetter::set_mode(const Request& request) {
  stages_ = 0;
  vpll_failed_ = false;
  dp_ = DpTrainResult();
  tu_ = DpTransferUnit();
  const DisplayClass cls = engine_.display_class();
  if (cls != DisplayClass::Gf119 && cls != DisplayClass::Gv100 && cls != DisplayClass::Tu102 && cls != DisplayClass::Ga102)
    return DisplayStatus::NotImplemented;
  const Optional<SorVariant> variant = sor_variant(cls, (engine_.registers().read32(kPmcBoot0) >> 20) & 0x1ff);
  if (!variant) [[unlikely]] return DisplayStatus::NotImplemented;
  variant_ = *variant;
  HeadRaster raster;
  if (!compute_head_raster(request.timing, &raster)) [[unlikely]] return DisplayStatus::BadArgument;
  if (request.depth_bpp != 18 && request.depth_bpp != 24 && request.depth_bpp != 30) [[unlikely]] return DisplayStatus::BadArgument;
  OutputRoute route;
  if (!route_output(request.output, engine_.sor_mask(), engine_.head_mask(), request.head, request.timing.clock_khz, &route)) return DisplayStatus::NoOutput;
  if (request.edp && route.dp) route.panel = true;
  // DisplayPort needs the board's own drive levels: refused before anything is touched when there are none.
  DpDriveTable drive;
  if (route.dp && (!aux_ || !bios_ || !bios_->drive_table(request.output, &drive))) return DisplayStatus::NoOutput;
  if (!engine_.claimed()) {
    // (Volta+: the core channel and the window channel of the head's first window)
    const DisplayStatus s = engine_.claim(gv100() ? window_for_head(route.head) : 0);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
  } else if (gv100() && engine_.claimed_window() != static_cast<int32_t>(window_for_head(route.head))) {
    return DisplayStatus::NotImplemented;   // (one window channel: another head would need its own)
  }
  const ScanoutSurface& s = request.surface;
  if (!s.valid() || !s.linear_32bpp() || (s.offset & 0xff) || (s.pitch_bytes & 0xff) || s.pitch_bytes > 0x3ff00 || s.width != request.timing.hdisplay ||
      s.height != request.timing.vdisplay || uint64_t{s.width} * 4 > s.pitch_bytes) [[unlikely]]
    return DisplayStatus::UnsupportedSurface;

  INvRegisters& r = engine_.registers();
  if (!acquire_sor(request.output, &route)) return DisplayStatus::NoOutput;
  if (!power_up_sor(route.sor)) [[unlikely]] return DisplayStatus::NotLatched;
  if (route.panel && !request.panel_powered) {   // nvkm_dp_enable: the line switched on if it reads off, and 300 ms whether it was or not
    if (!gpio_) return DisplayStatus::NoOutput;
    const Optional<bool> on = gpio_->get_function(kGpioPanelPower);
    if ((!on || !*on) && !gpio_->set_function(kGpioPanelPower, true)) return DisplayStatus::NoOutput;
    r.delay_us(300000);
  }
  if (route.dp) {
    Dpcd::Capabilities caps;
    if (!Dpcd::read_capabilities(*aux_, request.edp, &caps)) return DisplayStatus::LinkTraining;
    NvSorDp sor(r, route.sor, route.link, drive, engine_.timeouts(), variant_);
    dp_ = train_dp_link(*aux_, sor, caps, request.output, uint64_t{request.timing.clock_khz} * request.depth_bpp / 8, bios_);
    if (!dp_.trained) {
      bios_->run_dp_script(DpScript::Disable, request.output, route.sor, route.link, 0);     // nvkm_dp_release
      return DisplayStatus::LinkTraining;
    }
    tu_ = compute_dp_transfer_unit(raster, dp_.bandwidth_code, dp_.lanes, caps.enhanced_framing, request.depth_bpp);
  }
  output_ = request.output;
  has_output_ = true;
  if (gv100()) return set_mode_gv100(request, raster, route);
  MethodList methods;
  ScanoutSurface surface = s;
  if (surface.context_dma == 0) surface.context_dma = NvDisplayEngine::vram_handle();
  if (!gf119_mode_methods(engine_, route.head, raster, route, request.depth_bpp, request.timing.hsync_negative, request.timing.vsync_negative, surface, &methods)) [[unlikely]]
    return DisplayStatus::BadArgument;
  route_ = route;
  raster_ = raster;
  depth_ = request.depth_bpp;
  active_ = true;
  engine_.set_poller(this);
  const DisplayStatus status = engine_.core_update(methods);
  engine_.set_poller(nullptr);
  active_ = false;
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (vpll_failed_) return DisplayStatus::NotLatched;
  // The armed state has to hold the new raster.
  const uint32_t h = route.head * m907d::kHeadStride;
  if (r.read32(kGf119Armed + m907d::kHeadRasterSize + h) != raster.raster_size() || r.read32(kGf119Armed + m907d::kHeadPixelClock + h) != raster.clock_khz * 1000)
    return DisplayStatus::NotLatched;
  return DisplayStatus::Ok;
}

// Volta+: the core methods through the supervisor first (the head runs, showing the background), then the image on the head's window, then
// the window's place on the head (its immediate channel). The window is not interlocked with the core: it follows the core's UPDATE.
DisplayStatus NvModeSetter::set_mode_gv100(const Request& request, const HeadRaster& raster, const OutputRoute& route) {
  INvRegisters& r = engine_.registers();
  MethodList methods;
  if (!gv100_mode_methods(engine_, route.head, raster, route, request.depth_bpp, request.timing.hsync_negative, request.timing.vsync_negative, &methods)) [[unlikely]]
    return DisplayStatus::BadArgument;
  ScanoutSurface surface = request.surface;
  if (surface.context_dma == 0) surface.context_dma = NvDisplayEngine::vram_handle();
  surface.point_in = 0;
  surface.size_in = surface.size_out = surface.height << 16 | (surface.width & 0xffff);
  MethodList window;
  if (!gv100_window_methods(engine_, surface, &window)) [[unlikely]] return DisplayStatus::BadArgument;
  route_ = route;
  raster_ = raster;
  depth_ = request.depth_bpp;
  active_ = true;
  engine_.set_poller(this);
  DisplayStatus status = engine_.core_update(methods);
  engine_.set_poller(nullptr);
  active_ = false;
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (vpll_failed_) return DisplayStatus::NotLatched;
  const uint32_t h = route.head * mc37d::kHeadStride;
  if (r.read32(kGv100Armed + mc37d::kHeadRasterSize + h) != raster.raster_size() ||
      r.read32(kGv100Armed + mc37d::kHeadPixelClock + h) != raster.clock_khz * 1000)
    return DisplayStatus::NotLatched;
  status = engine_.window_update(window);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  MethodList point;
  if (!point.add(mc37b::kPointOut, 0)) [[unlikely]] return DisplayStatus::BadArgument;
  status = engine_.window_immediate_update(point);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  const uint32_t w = window_for_head(route.head) * kWindowUserStride;
  if (r.read32(kGv100WindowArmed + w + mc37e::kIso) != surface.context_dma ||
      r.read32(kGv100WindowArmed + w + mc37e::kOffset) != static_cast<uint32_t>(surface.offset >> 8) ||
      r.read32(kGv100WindowArmed + w + mc37e::kSize) != surface.size_in)
    return DisplayStatus::NotLatched;
  return DisplayStatus::Ok;
}

// Volta+: the image taken off the window (wndwc37e_image_clr: no ISO context DMA), then the SOR let go through the supervisor.
DisplayStatus NvModeSetter::disable_gv100(uint32_t head, uint32_t sor) {
  INvRegisters& r = engine_.registers();
  const int32_t window = engine_.claimed_window();
  if (window >= 0) {
    MethodList clear;
    if (!clear.add(mc37e::kPresentControl, 0) || !clear.add(mc37e::kIso, 0)) [[unlikely]] return DisplayStatus::BadArgument;
    const DisplayStatus s = engine_.window_update(clear);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  MethodList methods;
  if (!methods.add(mc37d::kSorControl + sor * mc37d::kSorStride, 0)) [[unlikely]] return DisplayStatus::BadArgument;
  (void)head;
  disabling_ = true;
  active_ = true;
  engine_.set_poller(this);
  const DisplayStatus status = engine_.core_update(methods);
  engine_.set_poller(nullptr);
  active_ = false;
  disabling_ = false;
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (r.read32(kGv100Armed + mc37d::kSorControl + sor * mc37d::kSorStride) != 0) return DisplayStatus::NotLatched;
  if (window >= 0 && r.read32(kGv100WindowArmed + static_cast<uint32_t>(window) * kWindowUserStride + mc37e::kIso) != 0) return DisplayStatus::NotLatched;
  return DisplayStatus::Ok;
}

DisplayStatus NvModeSetter::disable(uint32_t head, uint32_t sor, const DcbOutput* output) {
  stages_ = 0;
  const DisplayClass cls = engine_.display_class();
  if (cls != DisplayClass::Gf119 && cls != DisplayClass::Gv100 && cls != DisplayClass::Tu102 && cls != DisplayClass::Ga102)
    return DisplayStatus::NotImplemented;
  if (!engine_.claimed()) return DisplayStatus::NotClaimed;
  if (head >= NvDisplayEngine::kMaxHeads || !(engine_.head_mask() & (1u << head)) || sor >= NvDisplayEngine::kMaxSors) [[unlikely]] return DisplayStatus::BadArgument;
  route_.sor = sor;
  route_.head = head;
  has_output_ = output != nullptr;
  if (output) output_ = *output;
  const bool dp = output && output->type == DcbOutputType::Dp;
  const uint8_t link = ((armed_sor_control(sor) >> 8) & 0xf) == kProtocolDpB ? 2 : 1;
  const DisplayStatus status = gv100() ? disable_gv100(head, sor) : disable_gf119(head, sor);
  if (dp && bios_ && status == DisplayStatus::Ok) bios_->run_dp_script(DpScript::Disable, *output, sor, link, 0);     // nvkm_dp_disable
  return status;
}

DisplayStatus NvModeSetter::disable_gf119(uint32_t head, uint32_t sor) {
  MethodList methods;
  if (!methods.add(m907d::kSorControl + sor * m907d::kSorStride, 0) || !methods.add(m907d::kHeadIso + head * m907d::kHeadStride, 0)) [[unlikely]]
    return DisplayStatus::BadArgument;
  disabling_ = true;
  active_ = true;
  engine_.set_poller(this);
  const DisplayStatus status = engine_.core_update(methods);
  engine_.set_poller(nullptr);
  active_ = false;
  disabling_ = false;
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  INvRegisters& r = engine_.registers();
  if (r.read32(kGf119Armed + m907d::kSorControl + sor * m907d::kSorStride) != 0 || r.read32(kGf119Armed + m907d::kHeadIso + head * m907d::kHeadStride) != 0)
    return DisplayStatus::NotLatched;
  return DisplayStatus::Ok;
}

}  // namespace nv
}  // namespace hardware
