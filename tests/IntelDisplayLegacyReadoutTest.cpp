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

// Firmware state readout (DisplayLegacy.md section 7.8) against the register and mailbox models: a pipe programmed with the unit's own
// encoders (timings, DPLL, PCH PLL selection, DPIO dividers, WRPLL, M/N, port values) reads back as the mode and clock that were set,
// on GMCH, PCH, Valleyview, Cherryview and Haswell; compare_readout() flags each kind of difference and accepts the fuzzy clock
// tolerance; sideband failures; and random register contents on every platform never fault (run under ASan/UBSan).
#include <stdint.h>
#include <stdio.h>
#include <random>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using intel_display_legacy_test::Rig;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static DisplayMode mode_1080p() {
  DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920; m.hsync_start = 2008; m.hsync_end = 2052; m.htotal = 2200;
  m.vdisplay = 1080; m.vsync_start = 1084; m.vsync_end = 1089; m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

static void write_timings(const DisplayIo& io, uint8_t transcoder, uint8_t pipe, const TimingRegisters& t) {
  io.write(reg::kTransHtotal, t.htotal, transcoder);
  io.write(reg::kTransHblank, t.hblank, transcoder);
  io.write(reg::kTransHsync, t.hsync, transcoder);
  io.write(reg::kTransVtotal, t.vtotal, transcoder);
  io.write(reg::kTransVblank, t.vblank, transcoder);
  io.write(reg::kTransVsync, t.vsync, transcoder);
  if (t.has_vsyncshift) io.write(reg::kTransVsyncshift, t.vsyncshift, transcoder);
  io.write(reg::kPipesrc, t.pipesrc, pipe);
}

static bool same_mode(const DisplayMode& a, const DisplayMode& b) {
  return a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end && a.htotal == b.htotal &&
         a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end && a.vtotal == b.vtotal;
}

// G45: HDMI B on pipe B from DPLL B, plane B; the readout matches itself and each change is flagged.
static void test_g45_hdmi() {
  Rig rig(Platform::G45);
  const DisplayIo& io = rig.io;
  const DisplayMode mode = mode_1080p();
  const TimingRegisters t = encode_timings(Platform::G45, mode, false);
  write_timings(io, 1, 1, t);
  io.write(reg::kTransconf, reg::kTransconfEnable, 1);
  const Optional<PllDividers> d = find_pll(Platform::G45, select_pll_table(Platform::G45, PllOutput::Hdmi, false, false), 148500, 96000,
                                           false, false);
  CHECK(d.has_value());
  if (!d.has_value()) return;
  DpllConfig config;
  config.output = PllOutput::Hdmi;
  const Optional<DpllRegisters> dpll = encode_dpll(rig.chip, *d, config);
  CHECK(dpll.has_value());
  if (!dpll.has_value()) return;
  io.write(reg::kFp0, dpll->fp0, 1);
  io.write(reg::kDpll, dpll->dpll, 1);
  io.write(reg::kDpllMd, dpll->dpll_md, 1);
  HdmiPortSettings hs;
  hs.pipe = 1;
  const Optional<uint32_t> port = hdmi_port_value(HdmiPortLayout::G4x, hs);
  CHECK(port.has_value());
  io.write(reg::kGen3Sdvob, port.value_or(0) | reg::kSdvoEnable);
  io.write(reg::kDspcntr, reg::kDispEnable | (6u << 26), 1);
  io.write(reg::kDspstride, 7680, 1);
  io.write(reg::kDspsurf, 0x100000, 1);
  io.write(reg::kDsplinoff, 0, 1);

  PipeReadout r;
  CHECK(read_pipe(io, 1, ReadoutClocks{96000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.active && r.pipe == 1 && r.transcoder == 1 && r.bpc == 8 && !r.interlace);
  CHECK(same_mode(r.mode, mode));
  CHECK(r.source_width == 1920 && r.source_height == 1080);
  CHECK(r.clock.source == ClockSource::GmchDpll && r.clock.has_dividers);
  CHECK(r.clock.dividers.n == d->n && r.clock.dividers.m1 == d->m1 && r.clock.dividers.m2 == d->m2 && r.clock.dividers.p1 == d->p1 &&
        r.clock.dividers.p2 == d->p2);
  CHECK(r.clock.pixel_multiplier == 1 && fuzzy_clock_match(r.mode.clock_khz, 148500));
  CHECK(r.outputs == kOutputHdmiB && !r.dp && !r.has_mn);
  CHECK(r.plane.enabled && r.plane.plane == 1 && r.plane.stride == 7680 && r.plane.surface == 0x100000);
  CHECK(!r.fitter.enabled);
  CHECK(compare_readout(Platform::G45, r, r) == 0);

  // The SDVO encoding of the shared register reads as SDVO B.
  io.write(reg::kGen3Sdvob, (port.value_or(0) & ~(3u << 10)) | reg::kSdvoEnable);
  PipeReadout sdvo;
  CHECK(read_pipe(io, 1, ReadoutClocks{96000, 0, 0}, &sdvo) == DisplayStatus::Ok && sdvo.outputs == kOutputSdvoB);
  CHECK(compare_readout(Platform::G45, r, sdvo) == kMismatchOutputs);
  // Pipe A has nothing.
  PipeReadout a;
  CHECK(read_pipe(io, 0, ReadoutClocks{96000, 0, 0}, &a) == DisplayStatus::Ok && !a.active && a.outputs == 0);
  CHECK(a.clock.source == ClockSource::None && a.mode.clock_khz == 0);
  // A pipe the chip does not have.
  CHECK(read_pipe(io, 2, ReadoutClocks{96000, 0, 0}, &a) == DisplayStatus::InvalidArgument);
  // Without a reference the dividers are read but no clock is derived.
  PipeReadout no_ref;
  CHECK(read_pipe(io, 1, ReadoutClocks{}, &no_ref) == DisplayStatus::Ok && !no_ref.clock.has_dividers && no_ref.mode.clock_khz == 0);

  // Mismatches, one at a time.
  PipeReadout c = r;
  c.timings.hsync ^= 1;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchTimings);
  c = r;
  c.timings.pipesrc = 0;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchSource);
  c = r;
  c.active = false;
  c.transconf = 0;
  CHECK(compare_readout(Platform::G45, r, c) == (kMismatchActive | kMismatchTransconf));
  c = r;
  c.transconf |= reg::kTransconfStateEnable;   // read-only state bit: ignored
  CHECK(compare_readout(Platform::G45, r, c) == 0);
  c = r;
  c.bpc = 6;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchTransconf);
  c = r;
  c.clock.port_clock_khz += c.clock.port_clock_khz / 100;   // 1%: within tolerance
  c.mode.clock_khz += c.mode.clock_khz / 100;
  CHECK(compare_readout(Platform::G45, r, c) == 0);
  c.clock.port_clock_khz = r.clock.port_clock_khz * 12 / 10;   // 20%: not
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchClock);
  c = r;
  c.clock.pixel_multiplier = 2;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchClock);
  c = r;
  c.fitter.enabled = true;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchFitter);
  c = r;
  c.plane.stride = 8192;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchPlane);
  c = r;
  c.plane.surface = 0x200000;   // the framebuffer address is not compared
  CHECK(compare_readout(Platform::G45, r, c) == 0);
  c = r;
  c.plane.control |= reg::kDispTiled;
  CHECK(compare_readout(Platform::G45, r, c) == kMismatchPlane);
}

static void test_fuzzy_clock() {
  CHECK(fuzzy_clock_match(0, 0) && !fuzzy_clock_match(0, 1) && !fuzzy_clock_match(1, 0));
  CHECK(fuzzy_clock_match(148500, 148500) && fuzzy_clock_match(148500, 155000) && !fuzzy_clock_match(148500, 165000));
  // The 105% bound: diff * 100 / sum < 5.
  CHECK(fuzzy_clock_match(100000, 110000) && !fuzzy_clock_match(100000, 111000));
  CHECK(fuzzy_clock_match(0xFFFFFFFFu, 0xFFFFFFF0u) && !fuzzy_clock_match(0xFFFFFFFFu, 1));
}

// Gen3 (i945GM): plane A feeding pipe B through DISP_PIPE_SEL, the panel fitter fixed to pipe B, LVDS on pipe B with the SSC input.
static void test_gen3_lvds_plane_swap() {
  Rig rig(Platform::I945GM, Pch::None, true);
  const DisplayIo& io = rig.io;
  DisplayMode mode = mode_1080p();
  mode.clock_khz = 108000;
  write_timings(io, 1, 1, encode_timings(Platform::I945GM, mode, false, 1280, 1024));
  io.write(reg::kTransconf, reg::kTransconfEnable | reg::kTransconfDoubleWide, 1);
  const Optional<PllDividers> d = find_pll(Platform::I945GM, select_pll_table(Platform::I945GM, PllOutput::Lvds, false, false), 108000,
                                           96000, true, false);
  CHECK(d.has_value());
  if (!d.has_value()) return;
  DpllConfig config;
  config.output = PllOutput::Lvds;
  config.reference = PllReference::LvdsSsc;
  const Optional<DpllRegisters> dpll = encode_dpll(rig.chip, *d, config);
  CHECK(dpll.has_value());
  if (!dpll.has_value()) return;
  io.write(reg::kFp0, dpll->fp0, 1);
  io.write(reg::kDpll, dpll->dpll, 1);
  io.write(reg::kLvds, reg::kLvdsPortEn | (1u << 30));
  io.write(reg::kPfitControl, reg::kPfitEnable | reg::kPfitVertInterpBilinear | reg::kPfitHorizInterpBilinear);
  io.write(reg::kPfitPgmRatios, 0x12345670);
  io.write(reg::kDspcntr, reg::kDispEnable | reg::kDispPipeSelMask.place(1), 0);
  io.write(reg::kDspaddr, 0x40000, 0);
  io.write(reg::kDspstride, 5120, 0);

  PipeReadout r;
  CHECK(read_pipe(io, 1, ReadoutClocks{96000, 96000, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.active && r.double_wide && r.bpc == 8);
  CHECK(r.outputs == kOutputLvds);
  CHECK(r.source_width == 1280 && r.source_height == 1024);
  CHECK(r.fitter.enabled && r.fitter.ratios == 0x12345670);
  CHECK(r.plane.enabled && r.plane.plane == 0 && r.plane.surface == 0x40000 && r.plane.stride == 5120);
  CHECK(r.clock.source == ClockSource::GmchDpll && r.clock.has_dividers && fuzzy_clock_match(r.mode.clock_khz, 108000));
  // With the SSC input at another frequency the derived clock follows it.
  PipeReadout ssc;
  CHECK(read_pipe(io, 1, ReadoutClocks{96000, 100000, 0}, &ssc) == DisplayStatus::Ok);
  CHECK(ssc.clock.has_dividers && ssc.mode.clock_khz > r.mode.clock_khz);
  // Pipe A: no fitter (fixed to B), no plane enabled for it.
  PipeReadout a;
  CHECK(read_pipe(io, 0, ReadoutClocks{96000, 96000, 0}, &a) == DisplayStatus::Ok && !a.fitter.enabled && a.outputs == 0);
  CHECK(!a.plane.enabled);
}

// Sandy Bridge with Cougar Point: HDMI C on transcoder B from PCH PLL A (selected in PCH_DPLL_SEL), FDI M/N, the pipe's own fitter.
static void test_snb_pch_hdmi() {
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  const DisplayIo& io = rig.io;
  const DisplayMode mode = mode_1080p();
  write_timings(io, 1, 1, encode_timings(Platform::SandyBridge, mode, false, 1280, 720));
  io.write(reg::kTransconf, reg::kTransconfEnable | (2u << 5), 1);   // 6 bpc
  const Optional<PllDividers> d = find_pll(Platform::SandyBridge, select_pll_table(Platform::SandyBridge, PllOutput::Hdmi, false, false),
                                           148500, 120000, false, false);
  CHECK(d.has_value());
  if (!d.has_value()) return;
  DpllConfig config;
  config.output = PllOutput::Hdmi;
  config.pixel_multiplier = 2;
  const Optional<DpllRegisters> dpll = encode_dpll(rig.chip, *d, config);
  CHECK(dpll.has_value());
  if (!dpll.has_value()) return;
  io.write(reg::kPchFp0, dpll->fp0, 0);
  io.write(reg::kPchDpll, dpll->dpll, 0);
  io.write(reg::kPchDpllSel, 1u << 7);   // transcoder B enabled, PLL A
  HdmiPortSettings hs;
  hs.pipe = 1;
  const Optional<uint32_t> port = hdmi_port_value(HdmiPortLayout::Cpt, hs);
  CHECK(port.has_value());
  io.write(reg::kPchHdmic, port.value_or(0) | reg::kSdvoEnable);
  const Optional<LinkMN> mn = compute_link_mn(18, 2, 148500, 270000);
  CHECK(mn.has_value());
  if (!mn.has_value()) return;
  io.write(reg::kPipeDataM1, data_m_register(*mn), 1);
  io.write(reg::kPipeDataN1, mn->data_n, 1);
  io.write(reg::kPipeLinkM1, mn->link_m, 1);
  io.write(reg::kPipeLinkN1, mn->link_n, 1);
  io.write(reg::kPfCtl, reg::kPfEnable, 1);
  io.write(reg::kPfWinPos, 0, 1);
  io.write(reg::kPfWinSz, (1920u << 16) | 1080, 1);
  io.write(reg::kDspcntr, reg::kDispEnable, 1);
  io.write(reg::kDspstride, 5120, 1);

  PipeReadout r;
  CHECK(read_pipe(io, 1, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.active && r.bpc == 6 && r.outputs == kOutputHdmiC && !r.dp);
  CHECK(r.clock.source == ClockSource::PchDpll && r.clock.pll == 0 && r.clock.pixel_multiplier == 2);
  CHECK(r.clock.has_dividers && fuzzy_clock_match(r.clock.port_clock_khz, 148500));
  CHECK(fuzzy_clock_match(r.mode.clock_khz, 74250));
  CHECK(r.has_mn && r.mn.tu == mn->tu && r.mn.data_m == mn->data_m && r.mn.data_n == mn->data_n && r.mn.link_m == mn->link_m &&
        r.mn.link_n == mn->link_n);
  CHECK(r.fitter.enabled && r.fitter.instance == 1 && r.fitter.size == ((1920u << 16) | 1080));
  CHECK(compare_readout(Platform::SandyBridge, r, r) == 0);
  // M/N: the same ratio scaled matches; another ratio does not; another TU does not.
  PipeReadout c = r;
  c.mn.data_m *= 2;
  c.mn.data_n *= 2;
  CHECK(compare_readout(Platform::SandyBridge, r, c) == 0);
  c.mn.data_m = c.mn.data_m * 3 / 2;
  CHECK(compare_readout(Platform::SandyBridge, r, c) == kMismatchLinkMN);
  c = r;
  c.mn.tu = 32;
  CHECK(compare_readout(Platform::SandyBridge, r, c) == kMismatchLinkMN);
  c = r;
  c.has_mn = false;
  CHECK(compare_readout(Platform::SandyBridge, r, c) == kMismatchLinkMN);
  c = r;
  c.clock.pll = 1;
  CHECK(compare_readout(Platform::SandyBridge, r, c) == kMismatchClock);

  // PLL B selected instead: PLL B is off, so no clock.
  io.write(reg::kPchDpllSel, (1u << 7) | (1u << 4));
  PipeReadout b;
  CHECK(read_pipe(io, 1, ReadoutClocks{120000, 0, 0}, &b) == DisplayStatus::Ok && b.clock.source == ClockSource::None);
  // Transcoder B not enabled in PCH_DPLL_SEL: no clock either.
  io.write(reg::kPchDpllSel, 0);
  CHECK(read_pipe(io, 1, ReadoutClocks{120000, 0, 0}, &b) == DisplayStatus::Ok && b.clock.source == ClockSource::None);
  // The port on transcoder A is not this pipe's.
  io.write(reg::kPchHdmic, (port.value_or(0) & ~reg::kSdvoPipeSelMaskCpt.mask()) | reg::kSdvoEnable);
  CHECK(read_pipe(io, 1, ReadoutClocks{120000, 0, 0}, &b) == DisplayStatus::Ok && b.outputs == 0);
}

// Sandy Bridge CPU eDP: DP A on pipe A from the eDP PLL at 162 MHz; the pixel clock from the link M/N.
static void test_snb_cpu_edp() {
  Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
  const DisplayIo& io = rig.io;
  const DisplayMode mode = mode_1080p();
  write_timings(io, 0, 0, encode_timings(Platform::SandyBridge, mode, false));
  io.write(reg::kTransconf, reg::kTransconfEnable, 0);
  const Optional<reg::Reg> dpa = dp_port_register(rig.chip, kPortA);
  CHECK(dpa.has_value());
  if (!dpa.has_value()) return;
  io.write(dpa.value(), reg::kDpPortEn | reg::kEdpPllEnable | reg::kEdpPllFreq162MHZ);
  const Optional<LinkMN> mn = compute_link_mn(24, 4, 148500, 162000);
  CHECK(mn.has_value());
  if (!mn.has_value()) return;
  io.write(reg::kPipeDataM1, data_m_register(*mn), 0);
  io.write(reg::kPipeDataN1, mn->data_n, 0);
  io.write(reg::kPipeLinkM1, mn->link_m, 0);
  io.write(reg::kPipeLinkN1, mn->link_n, 0);
  PipeReadout r;
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.outputs == kOutputDpA && r.dp && r.has_mn);
  CHECK(r.clock.source == ClockSource::CpuEdpPll && r.clock.port_clock_khz == 162000);
  CHECK(fuzzy_clock_match(r.mode.clock_khz, 148500) && r.mode.clock_khz != 0);
  // At 270 MHz.
  io.write(dpa.value(), reg::kDpPortEn | reg::kEdpPllEnable | reg::kEdpPllFreq270MHZ);
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.clock.port_clock_khz == 270000);
  // eDP PLL off: no clock.
  io.write(dpa.value(), reg::kDpPortEn);
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::None);
  CHECK(r.mode.clock_khz == 0);
  // On pipe B the port is not this pipe's.
  io.write(dpa.value(), reg::kDpPortEn | reg::kEdpPllEnable | (1u << 30));
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.outputs == 0);
}

// Cougar Point DP D: TRANS_DP_CTL names the port.
static void test_cpt_dp() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  const DisplayIo& io = rig.io;
  const Optional<reg::Reg> dpd = dp_port_register(rig.chip, 3);
  CHECK(dpd.has_value());
  if (!dpd.has_value()) return;
  io.write(dpd.value(), reg::kDpPortEn);
  const Optional<uint32_t> ctl = cpt_trans_dp_ctl(3, 8, false, false, false);
  CHECK(ctl.has_value());
  io.write(reg::kTransDpCtl, ctl.value_or(0), 2);
  PipeReadout r;
  CHECK(read_pipe(io, 2, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.outputs == kOutputDpD && r.dp && r.has_mn);
  CHECK(read_pipe(io, 1, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.outputs == 0);
  // Ivy Bridge: a fitter assigned to another pipe with its pipe select.
  io.write(reg::kPfCtl, reg::kPfEnable | reg::kPfPipeSelMaskIvb.place(2), 0);
  CHECK(read_pipe(io, 2, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.fitter.enabled && r.fitter.instance == 0);
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && !r.fitter.enabled);
}

// Ironlake PCH DisplayPort port B on transcoder A: the CPU M/N are the FDI link's (here at a 2.16 GHz FDI clock), so the pixel clock
// comes from the PCH transcoder's link M/N against the PCH PLL's link rate.
static void test_ilk_pch_dp() {
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  const DisplayIo& io = rig.io;
  const DisplayMode mode = mode_1080p();
  write_timings(io, 0, 0, encode_timings(Platform::Ironlake, mode, false));
  io.write(reg::kTransconf, reg::kTransconfEnable, 0);
  const Optional<PllDividers> d = dp_fixed_pll(Platform::Ironlake, 270000, 120000);
  CHECK(d.has_value());
  if (!d.has_value()) return;
  DpllConfig config;
  config.output = PllOutput::DisplayPort;
  const Optional<DpllRegisters> dpll = encode_dpll(rig.chip, *d, config);
  CHECK(dpll.has_value());
  if (!dpll.has_value()) return;
  io.write(reg::kPchFp0, dpll->fp0, 0);
  io.write(reg::kPchDpll, dpll->dpll, 0);
  const Optional<reg::Reg> dpb = dp_port_register(rig.chip, 1);
  CHECK(dpb.has_value());
  if (!dpb.has_value()) return;
  io.write(dpb.value(), reg::kDpPortEn);   // pipe select 0: transcoder A
  const Optional<LinkMN> fdi = compute_link_mn(24, 4, 148500, 216000);
  const Optional<LinkMN> dp = compute_link_mn(24, 4, 148500, 270000);
  CHECK(fdi.has_value() && dp.has_value());
  if (!fdi.has_value() || !dp.has_value()) return;
  io.write(reg::kPipeDataM1, data_m_register(*fdi), 0);
  io.write(reg::kPipeDataN1, fdi->data_n, 0);
  io.write(reg::kPipeLinkM1, fdi->link_m, 0);
  io.write(reg::kPipeLinkN1, fdi->link_n, 0);
  io.write(reg::kPchTransDataM1, data_m_register(*dp), 0);
  io.write(reg::kPchTransDataN1, dp->data_n, 0);
  io.write(reg::kPchTransLinkM1, dp->link_m, 0);
  io.write(reg::kPchTransLinkN1, dp->link_n, 0);
  PipeReadout r;
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.active && r.dp && r.outputs == kOutputDpB && r.clock.source == ClockSource::PchDpll && r.clock.port_clock_khz == 270000);
  CHECK(r.has_mn && r.mn.link_m == fdi->link_m);   // the CPU M/N read back are the FDI link's
  CHECK(fuzzy_clock_match(r.mode.clock_khz, 148500));
  // The FDI ratio against the DP link rate would have been 25% off.
  CHECK(!fuzzy_clock_match(static_cast<uint32_t>(uint64_t{270000} * fdi->link_m / fdi->link_n), 148500));
  // A PCH M/N of zero gives no pixel clock rather than a wrong one.
  io.write(reg::kPchTransLinkN1, 0, 0);
  CHECK(read_pipe(io, 0, ReadoutClocks{120000, 0, 0}, &r) == DisplayStatus::Ok && r.mode.clock_khz == 0);
}

// Valleyview: the DPIO dividers over the IOSF sideband.
static void test_vlv_dpio() {
  Rig rig(Platform::Valleyview);
  const DisplayIo& io = rig.io;
  PllDividers d;
  d.n = 1; d.m1 = 3; d.m2 = 0x51; d.p1 = 2; d.p2 = 2;
  PllDividers want = d;
  CHECK(compute_pll(PllFormula::Valleyview, 100000, want));
  const uint32_t dw3 = sb::kDpioM1DivMask.place(d.m1) | sb::kDpioM2DivMask.place(d.m2) | sb::kDpioP1DivMask.place(d.p1) |
                       sb::kDpioP2DivMask.place(d.p2) | sb::kDpioNDivMask.place(d.n) | sb::kDpioKDivMask.place(1);
  rig.boxes.set_iosf(iosf::kDpio.port, sb::address(sb::kVlvPllDw3, 1), dw3);
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Valleyview, 1, false) | reg::kDpllVcoEnable, 1);
  io.write(reg::kDpllMd, 0, 1);
  io.write(reg::kTransconf, reg::kTransconfEnable, 1);
  PipeReadout r;
  CHECK(read_pipe(io, 1, ReadoutClocks{100000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.clock.source == ClockSource::VlvDpio && r.clock.has_dividers);
  CHECK(r.clock.dividers.m1 == 3 && r.clock.dividers.m2 == 0x51 && r.clock.dividers.n == 1 && r.clock.dividers.p1 == 2 &&
        r.clock.dividers.p2 == 2);
  CHECK(r.clock.port_clock_khz == want.dot && r.mode.clock_khz == want.dot);
  // The pixel multiplier in DPLL_MD.
  io.write(reg::kDpllMd, reg::kDpllMdUdiMultiplierMask.place(1), 1);
  CHECK(read_pipe(io, 1, ReadoutClocks{100000, 0, 0}, &r) == DisplayStatus::Ok && r.clock.pixel_multiplier == 2);
  CHECK(r.mode.clock_khz == want.dot / 2);
  // The mailbox never answers: SidebandFailed, the rest of the readout filled.
  rig.boxes.iosf_never_completes(true);
  PipeReadout failed;
  CHECK(read_pipe(io, 1, ReadoutClocks{100000, 0, 0}, &failed) == DisplayStatus::SidebandFailed);
  CHECK(failed.active && !failed.clock.has_dividers);
  rig.boxes.iosf_never_completes(false);
  // Without a sideband.
  Rig bare(Platform::Valleyview, Pch::None, false, false, false);
  bare.io.write(reg::kDpll, reg::kDpllVcoEnable, 0);
  CHECK(read_pipe(bare.io, 0, ReadoutClocks{100000, 0, 0}, &failed) == DisplayStatus::NoSideband);
  // PLL off: the sideband is not touched.
  bare.io.write(reg::kDpll, 0, 0);
  CHECK(read_pipe(bare.io, 0, ReadoutClocks{100000, 0, 0}, &failed) == DisplayStatus::Ok && failed.clock.source == ClockSource::None);
}

// Cherryview: the DPIO dividers of pipe C on PHY1, with the fractional M2.
static void test_chv_dpio() {
  Rig rig(Platform::Cherryview);
  const DisplayIo& io = rig.io;
  PllDividers d;
  d.n = 1; d.m1 = 2; d.m2 = (0x1Fu << 22) | 0x123456u; d.p1 = 2; d.p2 = 1;
  PllDividers want = d;
  CHECK(compute_pll(PllFormula::Cherryview, 100000, want));
  const uint8_t port = iosf::kDpio2.port;
  rig.boxes.set_iosf(port, sb::address(sb::kChvCmnDw13, 0), sb::kDpioChvP1DivMask.place(2) | sb::kDpioChvP2DivMask.place(1));
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw0, 0), sb::kDpioChvM2DivMask.place(0x1F));
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw1, 0), sb::kDpioChvM1DivMask.place(sb::kDpioChvM1DivBy2) | sb::kDpioChvNDivMask.place(1));
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw2, 0), sb::kDpioChvM2FracDivMask.place(0x123456));
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw3, 0), sb::kDpioChvFracDivEn);
  io.write(reg::kDpll, reg::kDpllVcoEnable, 2);
  PipeReadout r;
  CHECK(read_pipe(io, 2, ReadoutClocks{100000, 0, 0}, &r) == DisplayStatus::Ok);
  CHECK(r.clock.source == ClockSource::ChvDpio && r.clock.has_dividers && r.clock.dividers.m2 == d.m2);
  CHECK(r.clock.port_clock_khz == want.dot);
  // Fraction disabled: the integer M2 only.
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw3, 0), 0);
  CHECK(read_pipe(io, 2, ReadoutClocks{100000, 0, 0}, &r) == DisplayStatus::Ok && r.clock.dividers.m2 == (0x1Fu << 22));
  // An M1 code other than "divide by 2": dividers not reported.
  rig.boxes.set_iosf(port, sb::address(sb::kChvPllDw1, 0), sb::kDpioChvM1DivMask.place(5) | sb::kDpioChvNDivMask.place(1));
  CHECK(read_pipe(io, 2, ReadoutClocks{100000, 0, 0}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::ChvDpio &&
        !r.clock.has_dividers);
}

// Haswell: HDMI on DDI B from WRPLL 1; eDP transcoder fed by pipe B from an LCPLL tap; SPLL.
static void test_hsw_ddi() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  const DisplayIo& io = rig.io;
  const Optional<WrpllDividers> w = find_wrpll(148500000);
  CHECK(w.has_value());
  if (!w.has_value()) return;
  io.write(reg::kWrpllCtl, encode_wrpll(*w) | reg::kWrpllPllEnable, 0);
  io.write(reg::kPortClkSel, reg::kPortClkSelWrpll1, 1);
  io.write(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.place(1) | reg::kTransDdiModeSelectHdmi | (1u << 20), 0);
  io.write(reg::kTransconf, reg::kTransconfEnable, 0);
  write_timings(io, 0, 0, encode_timings(Platform::Haswell, mode_1080p(), false));
  PipeReadout r;
  CHECK(read_pipe(io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok);
  CHECK(r.transcoder == 0 && r.active && r.bpc == 10 && r.outputs == kOutputDdiB && !r.dp && !r.has_mn);
  CHECK(r.clock.source == ClockSource::Wrpll && r.clock.pll == 0 && r.clock.wrpll.r2 == w->r2 && r.clock.wrpll.p == w->p &&
        r.clock.wrpll.n2 == w->n2);
  CHECK(fuzzy_clock_match(r.mode.clock_khz, 148500) && r.mode.clock_khz != 0);
  // WRPLL 2 selected but off.
  io.write(reg::kPortClkSel, reg::kPortClkSelWrpll2, 1);
  CHECK(read_pipe(io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::None);
  // SPLL at 1350.
  io.write(reg::kSpllCtl, reg::kSpllPllEnable | reg::kSpllFreq1350MHz);
  io.write(reg::kPortClkSel, reg::kPortClkSelSpll, 1);
  CHECK(read_pipe(io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::Spll &&
        r.clock.port_clock_khz == 270000);   // the 2.7 Gbit/s FDI link
  // PORT_CLK_SEL none.
  io.write(reg::kPortClkSel, reg::kPortClkSelNone, 1);
  CHECK(read_pipe(io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::None);

  // The eDP transcoder on pipe B, DP SST on DDI A at 2.7 Gbit/s (the LCPLL 1350 MHz tap).
  io.write(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.place(0) | reg::kTransDdiModeSelectDpSst |
                                      reg::kTransDdiEdpInputBOnoff, kTranscoderEdp);
  io.write(reg::kPortClkSel, reg::kPortClkSelLcpll1350, 0);
  io.write(reg::kTransconf, reg::kTransconfEnable, kTranscoderEdp);
  const Optional<LinkMN> mn = compute_link_mn(24, 4, 148500, 270000);
  CHECK(mn.has_value());
  if (!mn.has_value()) return;
  io.write(reg::kPipeDataM1, data_m_register(*mn), kTranscoderEdp);
  io.write(reg::kPipeDataN1, mn->data_n, kTranscoderEdp);
  io.write(reg::kPipeLinkM1, mn->link_m, kTranscoderEdp);
  io.write(reg::kPipeLinkN1, mn->link_n, kTranscoderEdp);
  write_timings(io, kTranscoderEdp, 1, encode_timings(Platform::Haswell, mode_1080p(), false));
  PipeReadout e;
  CHECK(read_pipe(io, 1, ReadoutClocks{}, &e) == DisplayStatus::Ok);
  CHECK(e.transcoder == kTranscoderEdp && e.active && e.bpc == 8 && e.outputs == kOutputDdiA && e.dp && e.has_mn);
  CHECK(e.clock.source == ClockSource::Lcpll && e.clock.port_clock_khz == 270000);
  CHECK(fuzzy_clock_match(e.mode.clock_khz, 148500) && same_mode(e.mode, mode_1080p()));
  // The other taps: 1.62 and 5.4 Gbit/s.
  io.write(reg::kPortClkSel, reg::kPortClkSelLcpll810, 0);
  CHECK(read_pipe(io, 1, ReadoutClocks{}, &e) == DisplayStatus::Ok && e.clock.port_clock_khz == 162000);
  io.write(reg::kPortClkSel, reg::kPortClkSelLcpll2700, 0);
  CHECK(read_pipe(io, 1, ReadoutClocks{}, &e) == DisplayStatus::Ok && e.clock.port_clock_khz == 540000);
  CHECK(ddi_dp_port_clock(162000).value_or(0) == reg::kPortClkSelLcpll810 && ddi_dp_port_clock(540000).value_or(0) == reg::kPortClkSelLcpll2700);
  // Pipe A no longer sees the eDP transcoder.
  CHECK(read_pipe(io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.transcoder == 0);
}

// Random register contents on every platform and pipe: read_pipe never faults and compare_readout of a readout with itself is 0.
static void test_random_registers() {
  std::mt19937 rng(20261222);
  const Platform platforms[] = {Platform::I830, Platform::I845G, Platform::I85x, Platform::I865G, Platform::I915G, Platform::I915GM,
                                Platform::I945G, Platform::I945GM, Platform::G33, Platform::Pineview, Platform::I965G, Platform::I965GM,
                                Platform::G45, Platform::GM45, Platform::Ironlake, Platform::SandyBridge, Platform::IvyBridge,
                                Platform::Valleyview, Platform::Haswell, Platform::Broadwell, Platform::Cherryview};
  for (const Platform platform : platforms) {
    Pch pch = Pch::None;
    if (platform == Platform::Ironlake) pch = Pch::IbexPeak;
    if (platform == Platform::SandyBridge || platform == Platform::IvyBridge) pch = Pch::CougarPoint;
    if (platform == Platform::Haswell || platform == Platform::Broadwell) pch = Pch::LynxPointH;
    for (int round = 0; round < 40; ++round) {
      Rig rig(platform, pch, (round & 1) != 0);
      // Fill the display register ranges the readout touches with random values (the mailbox registers left alone).
      const uint64_t ranges[][2] = {{0x6000, 0x6100}, {0x46000, 0x46120}, {0x60000, 0x60500}, {0x61000, 0x61300}, {0x61000 + 0x180000, 0x61300 + 0x180000},
                                    {0x68000, 0x69100}, {0x70000, 0x72200}, {0xC6000, 0xC7010}, {0xE0000, 0xE3000}, {0xE1100, 0xE1200},
                                    {0x64000, 0x64200}, {0x1E1100, 0x1E1200}, {0x180000 + 0x6000, 0x180000 + 0x6100},
                                    {0x180000 + 0x60000, 0x180000 + 0x62200}, {0x180000 + 0x70000, 0x180000 + 0x72200}};
      for (const auto& range : ranges) {
        for (uint64_t offset = range[0]; offset < range[1]; offset += 4) {
          const bool mailbox = (offset >= 0xC6000 && offset <= 0xC6008) || (offset >= 0x182100 && offset <= 0x182108);
          if (!mailbox && (rng() & 3) == 0) rig.mmio.poke(offset, rng());
        }
      }
      for (uint32_t address = 0x8000; address < 0x8200; address += 4) rig.boxes.set_iosf(iosf::kDpio.port, address, rng());
      for (uint32_t address = 0x8000; address < 0x8200; address += 4) rig.boxes.set_iosf(iosf::kDpio2.port, address, rng());
      const ReadoutClocks clocks{static_cast<uint32_t>(rng() % 200000), static_cast<uint32_t>(rng() % 200000), static_cast<uint32_t>(rng() % 200000)};
      for (uint8_t pipe = 0; pipe < rig.map.pipes(); ++pipe) {
        PipeReadout r;
        const DisplayStatus status = read_pipe(rig.io, pipe, clocks, &r);
        CHECK(status == DisplayStatus::Ok);
        CHECK(compare_readout(platform, r, r) == 0);
        CHECK(r.bpc == 6 || r.bpc == 8 || r.bpc == 10 || r.bpc == 12 || r.bpc == 0);
      }
    }
  }
}

int main() {
  test_fuzzy_clock();
  test_g45_hdmi();
  test_gen3_lvds_plane_swap();
  test_snb_pch_hdmi();
  test_snb_cpu_edp();
  test_cpt_dp();
  test_ilk_pch_dp();
  test_vlv_dpio();
  test_chv_dpio();
  test_hsw_ddi();
  test_random_registers();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyReadoutTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyReadoutTest: all passed\n");
  return 0;
}
