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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint8_t kEdpTranscoder = kTranscoderEdp;
constexpr uint32_t kInterlaceField = 7u << 21;     // TRANSCONF 23:21 (Haswell uses 22:21; 23 reads 0)
constexpr uint32_t kBpcField = 7u << 5;            // TRANSCONF 7:5
constexpr uint32_t kPllRefSsc = 3u << 13;          // PLLB_REF_INPUT_SPREADSPECTRUMIN
constexpr uint32_t kDpllMultiplier945 = 0xFu << 4; // i945/G33/Pineview SDVO/HDMI multiplier - 1
constexpr uint32_t kDpllMultiplierPch = 7u << 9;   // PCH DPLL multiplier - 1

// TRANSCONF 7:5 and TRANS_DDI_FUNC_CTL 22:20 use the same codes: 0 8 bpc, 1 10, 2 6, 3 12.
constexpr uint8_t kBpcCodes[8] = {8, 10, 6, 12, 0, 0, 0, 0};

[[nodiscard]] bool has_bpc_field(Platform p) { return is_g4x(p) || is_vlv_or_chv(p) || is_pch_split(p); }

// The pipe a port value selects, by layout: bit 30, 30:29 (Cougar Point, Ivy Bridge port A), 25:24 (Cherryview HDMI), 17:16
// (Cherryview DP).
enum class PipeSelect : uint8_t { Bit30, Cpt, ChvHdmi, ChvDp, None };

[[nodiscard]] uint8_t selected_pipe(PipeSelect select, uint32_t value) {
  switch (select) {
    case PipeSelect::Bit30: return (value >> 30) & 1;
    case PipeSelect::Cpt: return static_cast<uint8_t>(reg::kSdvoPipeSelMaskCpt.take(value));
    case PipeSelect::ChvHdmi: return static_cast<uint8_t>(reg::kSdvoPipeSelMaskChv.take(value));
    case PipeSelect::ChvDp: return static_cast<uint8_t>(reg::kDpPipeSelMaskChv.take(value));
    case PipeSelect::None: return 0;
  }
  return 0;
}

struct PortScan {
  uint32_t outputs = 0;
  bool dp = false;
  bool lvds = false;
  bool lvds_dual = false;
  bool cpu_edp = false;
  uint32_t dp_a_value = 0;
  uint32_t sdvo_multiplier = 0;   // i915G/GM: SDVO_PORT_MULTIPLY + 1 of an SDVO port on the pipe
  int8_t ddi_port = -1;           // Haswell/Broadwell
  bool ddi_dp = false;
};

// Which ports are enabled with this pipe (or, for the PCH ports, its transcoder) selected.
void scan_ports(const DisplayIo& io, uint8_t pipe, uint8_t transcoder, PortScan* scan) {
  const Chip& chip = io.chip();
  const Platform p = chip.platform;
  const Capabilities caps = capabilities(chip);
  const bool cpt = chip.pch == Pch::CougarPoint;
  if (is_ddi(p)) {
    const uint32_t func = io.read(reg::kTransDdiFuncCtl, transcoder);
    if (func & reg::kTransDdiFuncEnable) {
      const uint32_t port = reg::kTransDdiPortMask.take(func);
      const uint32_t mode = func & (7u << 24);
      if (port <= 4) {
        scan->ddi_port = static_cast<int8_t>(port);
        scan->outputs |= kOutputDdiA << port;
        scan->ddi_dp = mode == reg::kTransDdiModeSelectDpSst || mode == reg::kTransDdiModeSelectDpMst;
        scan->dp = scan->ddi_dp;
      }
    }
    return;
  }
  // Analog VGA: GMCH/VLV/IBX bit 30, Cougar Point 30:29 (the PCH port goes with the transcoder).
  if (const Optional<reg::Reg> adpa = crt_register(chip); adpa.has_value()) {
    const uint32_t v = io.read(adpa.value());
    const uint8_t want = is_pch_split(p) ? transcoder : pipe;
    if ((v & reg::kAdpaDacEnable) && selected_pipe(cpt ? PipeSelect::Cpt : PipeSelect::Bit30, v) == want) scan->outputs |= kOutputVga;
  }
  if (const Optional<reg::Reg> lvds = lvds_register(chip); lvds.has_value() && (caps.outputs & kOutputLvds)) {
    const uint32_t v = io.read(lvds.value());
    const uint8_t want = is_pch_split(p) ? transcoder : pipe;
    if ((v & reg::kLvdsPortEn) && selected_pipe(cpt ? PipeSelect::Cpt : PipeSelect::Bit30, v) == want) {
      scan->outputs |= kOutputLvds;
      scan->lvds = true;
      scan->lvds_dual = reg::kLvdsClkbPowerMask.take(v) == 3;
    }
  }
  // Gen2 DVO A/B/C.
  if (is_gen2(p)) {
    for (uint32_t i = 0; i < 3; ++i) {
      if (!(caps.outputs & (kOutputDvoA << i))) continue;
      const uint32_t v = io.read(reg::kDvo, i);
      if ((v & reg::kDvoEnable) && selected_pipe(PipeSelect::Bit30, v) == pipe) scan->outputs |= kOutputDvoA << i;
    }
  }
  // TV encoder.
  if (caps.outputs & kOutputTv) {
    const uint32_t v = io.read(reg::kTvCtl);
    if ((v & reg::kTvEncEnable) && selected_pipe(PipeSelect::Bit30, v) == pipe) scan->outputs |= kOutputTv;
  }
  // SDVO/HDMI B, C (D on PCH and Cherryview).
  for (uint8_t port = 1; port <= 3; ++port) {
    const Optional<HdmiPortLayout> layout = hdmi_port_layout(chip, port);
    const Optional<reg::Reg> where = hdmi_port_register(chip, port);
    const bool sdvo_only = !layout.has_value() && (is_gen3(p) || is_gen4(p)) && port <= 2 &&
                           (caps.outputs & (kOutputSdvoB << (port - 1)));
    if (!(layout.has_value() && where.has_value()) && !sdvo_only) continue;
    const reg::Reg r = sdvo_only ? (port == 1 ? reg::kGen3Sdvob : reg::kGen3Sdvoc) : where.value();
    const uint32_t v = io.read(r);
    if (!(v & reg::kSdvoEnable)) continue;
    PipeSelect select = PipeSelect::Bit30;
    if (layout.has_value() && layout.value() == HdmiPortLayout::Cpt) select = PipeSelect::Cpt;
    if (layout.has_value() && layout.value() == HdmiPortLayout::Chv) select = PipeSelect::ChvHdmi;
    const uint8_t want = is_pch_split(p) ? transcoder : pipe;
    if (selected_pipe(select, v) != want) continue;
    // G4x shares the register between SDVO and HDMI: the encoding field says which.
    const bool hdmi = !sdvo_only && (!is_g4x(p) || (v & (3u << 10)) == reg::kSdvoEncodingHdmi);
    scan->outputs |= hdmi ? (kOutputHdmiB << (port - 1)) : (kOutputSdvoB << (port - 1));
    if (!hdmi && (p == Platform::I915G || p == Platform::I915GM)) scan->sdvo_multiplier = reg::kSdvoPortMultiplyMask.take(v) + 1;
  }
  // DisplayPort A to D.
  for (uint8_t port = kPortA; port <= 3; ++port) {
    const Optional<DpPortLayout> layout = dp_port_layout(chip, port);
    const Optional<reg::Reg> where = dp_port_register(chip, port);
    if (!layout.has_value() || !where.has_value()) continue;
    const uint32_t v = io.read(where.value());
    if (!(v & reg::kDpPortEn)) continue;
    bool on_pipe = false;
    switch (layout.value()) {
      case DpPortLayout::Cpt: {
        // No pipe select: TRANS_DP_CTL of the transcoder names the port (0 B, 1 C, 2 D).
        const uint32_t ctl = io.read(reg::kTransDpCtl, transcoder);
        on_pipe = (ctl & reg::kTransDpOutputEnable) && reg::kTransDpPortSelMask.take(ctl) == static_cast<uint32_t>(port - 1);
        break;
      }
      case DpPortLayout::IvbPortA: on_pipe = selected_pipe(PipeSelect::Cpt, v) == pipe; break;
      case DpPortLayout::Chv: on_pipe = selected_pipe(PipeSelect::ChvDp, v) == pipe; break;
      case DpPortLayout::Ibx: on_pipe = selected_pipe(PipeSelect::Bit30, v) == transcoder; break;
      default: on_pipe = selected_pipe(PipeSelect::Bit30, v) == pipe; break;
    }
    if (!on_pipe) continue;
    scan->outputs |= kOutputDpA << port;
    scan->dp = true;
    if (port == kPortA) {
      scan->cpu_edp = true;
      scan->dp_a_value = v;
    }
  }
}

// GMCH and PCH DPLL readback into `clock`.
void read_dpll(const Chip& chip, uint32_t fp, uint32_t dpll, bool lvds, bool lvds_dual, const ReadoutClocks& clocks, ClockReadout* clock) {
  const Optional<PllDividers> d = decode_dpll(chip, fp, dpll, lvds, lvds_dual);
  if (!d.has_value()) return;
  const uint32_t reference_select = dpll & (3u << 13);
  uint32_t reference = clocks.dref_khz;
  if (reference_select == kPllRefSsc) reference = clocks.ssc_khz;
  else if (reference_select == reg::kPllRefInputTvclkinbc) reference = clocks.tvclk_khz;
  PllDividers dividers = d.value();
  if (reference == 0 || !compute_pll(pll_formula(chip.platform), reference, dividers)) return;
  clock->has_dividers = true;
  clock->dividers = dividers;
  clock->port_clock_khz = dividers.dot;
}

DisplayStatus read_dpio(const DisplayIo& io, uint8_t pipe, const ReadoutClocks& clocks, ClockReadout* clock) {
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  Sideband& sideband = *io.sideband();
  PllDividers d;
  if (io.platform() == Platform::Valleyview) {
    uint32_t dw3 = 0;
    if (sideband.iosf_read(iosf::kDpio, sb::address(sb::kVlvPllDw3, pipe), &dw3) != SidebandStatus::Ok) [[unlikely]] {
      return DisplayStatus::SidebandFailed;
    }
    clock->source = ClockSource::VlvDpio;
    d.m1 = sb::kDpioM1DivMask.take(dw3);
    d.m2 = sb::kDpioM2DivMask.take(dw3);
    d.n = sb::kDpioNDivMask.take(dw3);
    d.p1 = sb::kDpioP1DivMask.take(dw3);
    d.p2 = sb::kDpioP2DivMask.take(dw3);
  } else {
    const Optional<ChvPhyChannel> where = chv_phy_channel(pipe);
    if (!where.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
    const uint32_t ch = where.value().channel;
    uint32_t cmn13 = 0, dw0 = 0, dw1 = 0, dw2 = 0, dw3 = 0;
    const IosfUnit unit = where.value().unit;
    if (sideband.iosf_read(unit, sb::address(sb::kChvCmnDw13, ch), &cmn13) != SidebandStatus::Ok ||
        sideband.iosf_read(unit, sb::address(sb::kChvPllDw0, ch), &dw0) != SidebandStatus::Ok ||
        sideband.iosf_read(unit, sb::address(sb::kChvPllDw1, ch), &dw1) != SidebandStatus::Ok ||
        sideband.iosf_read(unit, sb::address(sb::kChvPllDw2, ch), &dw2) != SidebandStatus::Ok ||
        sideband.iosf_read(unit, sb::address(sb::kChvPllDw3, ch), &dw3) != SidebandStatus::Ok) [[unlikely]] {
      return DisplayStatus::SidebandFailed;
    }
    clock->source = ClockSource::ChvDpio;
    // M1 has the one code "divide by 2" (section 12.5); any other code is not a divider this engine programs.
    if (sb::kDpioChvM1DivMask.take(dw1) != sb::kDpioChvM1DivBy2) return DisplayStatus::Ok;
    d.m1 = 2;
    d.n = sb::kDpioChvNDivMask.take(dw1);
    d.m2 = sb::kDpioChvM2DivMask.take(dw0) << 22;
    if (dw3 & sb::kDpioChvFracDivEn) d.m2 |= sb::kDpioChvM2FracDivMask.take(dw2);
    d.p1 = sb::kDpioChvP1DivMask.take(cmn13);
    d.p2 = sb::kDpioChvP2DivMask.take(cmn13);
  }
  if (clocks.dref_khz != 0 && compute_pll(pll_formula(io.platform()), clocks.dref_khz, d)) {
    clock->has_dividers = true;
    clock->dividers = d;
    clock->port_clock_khz = d.dot;
  }
  return DisplayStatus::Ok;
}

// PORT_CLK_SEL of a DDI port and the PLL it names (section 12.9).
void read_ddi_clock(const DisplayIo& io, uint8_t port, ClockReadout* clock) {
  const uint32_t select = io.read(reg::kPortClkSel, port) & (7u << 29);
  switch (select) {
    // The taps are the DDI bit clock, which runs at half the link bit rate (both edges): 1350 MHz carries a 2.7 Gbit/s link, whose
    // symbol clock (the unit's link rate, as ddi_dp_port_clock() takes it) is 270000 kHz.
    case reg::kPortClkSelLcpll2700: clock->source = ClockSource::Lcpll; clock->port_clock_khz = 540000; return;
    case reg::kPortClkSelLcpll1350: clock->source = ClockSource::Lcpll; clock->port_clock_khz = 270000; return;
    case reg::kPortClkSelLcpll810: clock->source = ClockSource::Lcpll; clock->port_clock_khz = 162000; return;
    case reg::kPortClkSelSpll: {
      const uint32_t spll = io.read(reg::kSpllCtl);
      if (!(spll & reg::kSpllPllEnable)) return;
      clock->source = ClockSource::Spll;
      const uint32_t freq = spll & reg::kSpllFreqMask.mask();
      clock->port_clock_khz = freq == reg::kSpllFreq810MHz ? 162000 : freq == reg::kSpllFreq1350MHz ? 270000 : freq == reg::kSpllFreq2700MHz ? 540000 : 0;
      return;
    }
    case reg::kPortClkSelWrpll1:
    case reg::kPortClkSelWrpll2: {
      const uint8_t pll = select == reg::kPortClkSelWrpll1 ? 0 : 1;
      const uint32_t ctl = io.read(reg::kWrpllCtl, pll);
      if (!(ctl & reg::kWrpllPllEnable)) return;
      clock->source = ClockSource::Wrpll;
      clock->pll = pll;
      clock->wrpll.r2 = reg::kWrpllDividerRefMask.take(ctl);
      clock->wrpll.p = reg::kWrpllDividerPostMask.take(ctl);
      clock->wrpll.n2 = reg::kWrpllDividerFbMask.take(ctl);
      if (clock->wrpll.r2 != 0 && clock->wrpll.p != 0) clock->port_clock_khz = wrpll_clock_khz(clock->wrpll);
      return;
    }
    default: return;   // PORT_CLK_SEL_NONE or a reserved code
  }
}

}  // namespace

DisplayStatus read_pipe(const DisplayIo& io, uint8_t pipe, const ReadoutClocks& clocks, PipeReadout* out) {
  const Chip& chip = io.chip();
  const Platform p = chip.platform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeReadout r;
  r.pipe = pipe;
  r.transcoder = pipe;
  // Haswell/Broadwell: the eDP transcoder may be fed by this pipe (TRANS_DDI_FUNC_CTL(EDP) input select).
  if (is_ddi(p)) {
    const uint32_t edp = io.read(reg::kTransDdiFuncCtl, kEdpTranscoder);
    if (edp & reg::kTransDdiFuncEnable) {
      const uint32_t input = edp & reg::kTransDdiEdpInputMask.mask();
      const uint8_t edp_pipe = input == reg::kTransDdiEdpInputBOnoff ? 1 : input == reg::kTransDdiEdpInputCOnoff ? 2 : 0;
      if (edp_pipe == pipe) r.transcoder = kEdpTranscoder;
    }
  }
  const uint8_t t = r.transcoder;
  r.transconf = io.read(reg::kTransconf, t);
  r.active = (r.transconf & reg::kTransconfEnable) != 0;
  r.interlace = (r.transconf & kInterlaceField) != 0;
  r.double_wide = display_generation(p) < 4 && (r.transconf & reg::kTransconfDoubleWide) != 0;
  r.bpc = 8;
  if (is_ddi(p)) r.bpc = kBpcCodes[(io.read(reg::kTransDdiFuncCtl, t) >> 20) & 7];
  else if (has_bpc_field(p)) r.bpc = kBpcCodes[(r.transconf & kBpcField) >> 5];

  // Timings and PIPESRC (each field + 1, section 5.1).
  TimingRegisters& tr = r.timings;
  tr.htotal = io.read(reg::kTransHtotal, t);
  tr.hblank = io.read(reg::kTransHblank, t);
  tr.hsync = io.read(reg::kTransHsync, t);
  tr.vtotal = io.read(reg::kTransVtotal, t);
  tr.vblank = io.read(reg::kTransVblank, t);
  tr.vsync = io.read(reg::kTransVsync, t);
  tr.has_vsyncshift = display_generation(p) >= 4;
  if (tr.has_vsyncshift) tr.vsyncshift = io.read(reg::kTransVsyncshift, t);
  tr.pipesrc = io.read(reg::kPipesrc, pipe);
  r.mode = decode_timings(tr, r.interlace);
  r.source_width = static_cast<uint16_t>(((tr.pipesrc >> 16) & 0xFFFF) + 1);
  r.source_height = static_cast<uint16_t>((tr.pipesrc & 0xFFFF) + 1);

  // Panel fitter.
  if (is_pch_split(p)) {
    const bool assignable = p == Platform::IvyBridge || is_ddi(p);
    for (uint8_t i = 0; i < io.map().pipes(); ++i) {
      const uint32_t ctl = io.read(reg::kPfCtl, i);
      if (!(ctl & reg::kPfEnable)) continue;
      const uint8_t fitted = assignable ? static_cast<uint8_t>(reg::kPfPipeSelMaskIvb.take(ctl)) : i;
      if (fitted != pipe) continue;
      r.fitter = {true, i, ctl, io.read(reg::kPfWinPos, i), io.read(reg::kPfWinSz, i)};
      break;
    }
  } else if ((capabilities(chip).outputs & kOutputLvds) || is_vlv_or_chv(p)) {   // the chips compute_gmch_fit() fits on
    const uint32_t ctl = io.read(reg::kPfitControl);
    // Gen4, Valleyview and Cherryview name the pipe in 30:29; before Gen4 the fitter is fixed to pipe B (section 5.5).
    const uint8_t fitted = display_generation(p) >= 4 ? static_cast<uint8_t>(reg::kPfitPipeMask.take(ctl)) : 1;
    if ((ctl & reg::kPfitEnable) && fitted == pipe) r.fitter = {true, 0, ctl, io.read(reg::kPfitPgmRatios), 0};
  }

  // Ports.
  PortScan scan;
  scan_ports(io, pipe, t, &scan);
  r.outputs = scan.outputs;
  r.dp = scan.dp;

  // Clock.
  DisplayStatus status = DisplayStatus::Ok;
  ClockReadout& clock = r.clock;
  if (is_ddi(p)) {
    // Port E (FDI to the PCH VGA DAC) is clocked like the others through PORT_CLK_SEL(E).
    if (scan.ddi_port >= 0) read_ddi_clock(io, static_cast<uint8_t>(scan.ddi_port), &clock);
    // The HDMI pixel multiplier: TRANS_MULT (multiplier - 1) of the transcoder; the eDP transcoder has none.
    if (scan.ddi_port >= 0 && !scan.ddi_dp && t != kTranscoderEdp) clock.pixel_multiplier = (io.read(reg::kTransMult, t) & 7) + 1;
  } else if (is_vlv_or_chv(p)) {
    const uint32_t dpll = io.read(reg::kDpll, pipe);
    if (dpll & reg::kDpllVcoEnable) {
      status = read_dpio(io, pipe, clocks, &clock);
      clock.pixel_multiplier = reg::kDpllMdUdiMultiplierMask.take(io.read(reg::kDpllMd, pipe)) + 1;
    }
  } else if (is_pch_split(p)) {
    if (scan.cpu_edp) {
      if (scan.dp_a_value & reg::kEdpPllEnable) {
        clock.source = ClockSource::CpuEdpPll;
        clock.port_clock_khz = (scan.dp_a_value & reg::kEdpPllFreqMask.mask()) == reg::kEdpPllFreq162MHZ ? 162000 : 270000;
      }
    } else {
      uint8_t pll = t;
      bool selected = true;
      if (chip.pch == Pch::CougarPoint) {
        const uint32_t sel = io.read(reg::kPchDpllSel);
        selected = (sel & (1u << (4 * t + 3))) != 0;
        pll = (sel & (1u << (4 * t))) ? 1 : 0;
      }
      if (selected && pll < 2) {
        const uint32_t dpll = io.read(reg::kPchDpll, pll);
        if (dpll & reg::kDpllVcoEnable) {
          clock.source = ClockSource::PchDpll;
          clock.pll = pll;
          read_dpll(chip, io.read(reg::kPchFp0, pll), dpll, scan.lvds, scan.lvds_dual, clocks, &clock);
          clock.pixel_multiplier = ((dpll & kDpllMultiplierPch) >> 9) + 1;
        }
      }
    }
  } else {
    const uint32_t dpll = io.read(reg::kDpll, pipe);
    if (dpll & reg::kDpllVcoEnable) {
      clock.source = ClockSource::GmchDpll;
      read_dpll(chip, io.read(reg::kFp0, pipe), dpll, scan.lvds, scan.lvds_dual, clocks, &clock);
      if (is_gen4(p)) clock.pixel_multiplier = reg::kDpllMdUdiMultiplierMask.take(io.read(reg::kDpllMd, pipe)) + 1;
      else if (p == Platform::I945G || p == Platform::I945GM || p == Platform::G33 || p == Platform::Pineview)
        clock.pixel_multiplier = ((dpll & kDpllMultiplier945) >> 4) + 1;
      else if (scan.sdvo_multiplier != 0) clock.pixel_multiplier = scan.sdvo_multiplier;
    }
  }

  // M/N: G4x DP; Ironlake and later the CPU transcoder (DP, or the FDI link to the PCH).
  const bool pch_output = is_pch_split(p) && !is_ddi(p) && !scan.cpu_edp && scan.outputs != 0;
  const bool fdi_crt = is_ddi(p) && scan.ddi_port == 4;
  if (is_g4x(p) && scan.dp) {
    r.has_mn = true;
    const uint32_t data_m = io.read(reg::kPipeDataMG4x, pipe);
    r.mn = {((data_m >> 25) & 0x3F) + 1, data_m & 0xFFFFFF, io.read(reg::kPipeDataNG4x, pipe) & 0xFFFFFF,
            io.read(reg::kPipeLinkMG4x, pipe) & 0xFFFFFF, io.read(reg::kPipeLinkNG4x, pipe) & 0xFFFFFF};
  } else if (display_generation(p) >= 5 && (scan.dp || pch_output || fdi_crt)) {
    r.has_mn = true;
    const uint32_t data_m = io.read(reg::kPipeDataM1, t);
    r.mn = {((data_m >> 25) & 0x3F) + 1, data_m & 0xFFFFFF, io.read(reg::kPipeDataN1, t) & 0xFFFFFF, io.read(reg::kPipeLinkM1, t) & 0xFFFFFF,
            io.read(reg::kPipeLinkN1, t) & 0xFFFFFF};
  }
  // The pixel clock: DP from the link M/N and the link clock (a PCH DisplayPort port of Ironlake to Ivy Bridge from the PCH
  // transcoder's M/N against the PCH PLL's link rate: the CPU M/N there are the FDI link's); the Haswell/Broadwell VGA output from the
  // FDI M/N against the FDI link clock of the SPLL; the others from the dot clock and the multiplier.
  if (scan.dp && pch_output && clock.port_clock_khz != 0) {
    const uint32_t link_m = io.read(reg::kPchTransLinkM1, pipe) & 0xFFFFFF;
    const uint32_t link_n = io.read(reg::kPchTransLinkN1, pipe) & 0xFFFFFF;
    if (link_n != 0) r.mode.clock_khz = static_cast<uint32_t>(static_cast<uint64_t>(clock.port_clock_khz) * link_m / link_n);
  } else if ((scan.dp || fdi_crt) && r.has_mn && r.mn.link_n != 0 && clock.port_clock_khz != 0) {
    r.mode.clock_khz = static_cast<uint32_t>(static_cast<uint64_t>(clock.port_clock_khz) * r.mn.link_m / r.mn.link_n);
  } else if (!scan.dp && clock.port_clock_khz != 0 && clock.pixel_multiplier != 0) {
    r.mode.clock_khz = clock.port_clock_khz / clock.pixel_multiplier;
    // HDMI deep colour on a DDI port: the TMDS clock is 1.5 times the pixel clock at 12 bpc.
    if (is_ddi(p) && scan.ddi_port >= 0 && r.bpc == 12) r.mode.clock_khz = static_cast<uint32_t>(uint64_t{r.mode.clock_khz} * 2 / 3);
  }

  // Primary plane: plane `pipe`, except on Gen2/Gen3 where either plane may feed either pipe (DISP_PIPE_SEL).
  // (i845G/i865G have one pipe and one plane.)
  const uint8_t planes = (is_gen2(p) || is_gen3(p)) && io.map().pipes() > 1 ? 2 : 1;
  for (uint8_t i = 0; i < planes; ++i) {
    const uint8_t plane = planes == 1 ? pipe : i;
    const uint32_t control = io.read(reg::kDspcntr, plane);
    if (planes == 2 && reg::kDispPipeSelMask.take(control) != pipe) continue;
    PlaneReadout& pr = r.plane;
    pr.plane = plane;
    pr.control = control;
    pr.enabled = (control & reg::kDispEnable) != 0;
    pr.stride = io.read(reg::kDspstride, plane);
    if (display_generation(p) >= 4) {
      pr.surface = io.read(reg::kDspsurf, plane);
      pr.offset = io.read((control & reg::kDispTiled) ? reg::kDsptileoff : reg::kDsplinoff, plane);
    } else {
      pr.surface = io.read(reg::kDspaddr, plane);
    }
    if (pr.enabled || planes == 1) break;
  }
  *out = r;
  return status;
}

bool fuzzy_clock_match(uint32_t a_khz, uint32_t b_khz) {
  if (a_khz == b_khz) return true;
  if (a_khz == 0 || b_khz == 0) return false;
  const uint64_t sum = static_cast<uint64_t>(a_khz) + b_khz;
  const uint64_t diff = a_khz > b_khz ? a_khz - b_khz : b_khz - a_khz;
  return (diff + sum) * 100 / sum < 105;
}

namespace {

// a_m / a_n against b_m / b_n within the fuzzy check (cross products in 64 bits: the values are 24-bit).
[[nodiscard]] bool ratio_match(uint32_t a_m, uint32_t a_n, uint32_t b_m, uint32_t b_n) {
  if (a_n == 0 || b_n == 0) return a_n == b_n && a_m == b_m;
  const uint64_t left = static_cast<uint64_t>(a_m) * b_n, right = static_cast<uint64_t>(b_m) * a_n;
  if (left == right) return true;
  if (left == 0 || right == 0) return false;
  const uint64_t sum = left + right, diff = left > right ? left - right : right - left;
  // (diff + sum) * 100 / sum < 105 without overflow: diff * 100 < 5 * sum.
  return diff * 20 < sum;
}

}  // namespace

uint32_t compare_readout(Platform platform, const PipeReadout& firmware, const PipeReadout& computed) {
  uint32_t mismatch = 0;
  if (firmware.active != computed.active) mismatch |= kMismatchActive;
  // TRANSCONF: everything but the read-only state bit (Gen4 and later reuse bit 30 for it).
  const uint32_t ignore = display_generation(platform) >= 4 ? reg::kTransconfStateEnable : 0u;
  if ((firmware.transconf & ~ignore) != (computed.transconf & ~ignore) || firmware.bpc != computed.bpc ||
      firmware.interlace != computed.interlace || firmware.double_wide != computed.double_wide) {
    mismatch |= kMismatchTransconf;
  }
  const TimingRegisters& a = firmware.timings;
  const TimingRegisters& b = computed.timings;
  if (a.htotal != b.htotal || a.hblank != b.hblank || a.hsync != b.hsync || a.vtotal != b.vtotal || a.vblank != b.vblank ||
      a.vsync != b.vsync || (a.has_vsyncshift && b.has_vsyncshift && a.vsyncshift != b.vsyncshift)) {
    mismatch |= kMismatchTimings;
  }
  if (a.pipesrc != b.pipesrc) mismatch |= kMismatchSource;
  const PanelFitterReadout& fa = firmware.fitter;
  const PanelFitterReadout& fb = computed.fitter;
  if (fa.enabled != fb.enabled || (fa.enabled && (fa.control != fb.control || fa.ratios != fb.ratios || fa.size != fb.size))) {
    mismatch |= kMismatchFitter;
  }
  // The clock: the same source and an output within the fuzzy check (the firmware may have picked other dividers for the same clock);
  // the pixel multiplier and the pixel clock as well.
  const ClockReadout& ca = firmware.clock;
  const ClockReadout& cb = computed.clock;
  if (ca.source != cb.source || !fuzzy_clock_match(ca.port_clock_khz, cb.port_clock_khz) || ca.pixel_multiplier != cb.pixel_multiplier ||
      !fuzzy_clock_match(firmware.mode.clock_khz, computed.mode.clock_khz) ||
      ((ca.source == ClockSource::Wrpll || ca.source == ClockSource::PchDpll) && ca.pll != cb.pll)) {
    mismatch |= kMismatchClock;
  }
  if (firmware.has_mn != computed.has_mn ||
      (firmware.has_mn && (firmware.mn.tu != computed.mn.tu || !ratio_match(firmware.mn.data_m, firmware.mn.data_n, computed.mn.data_m, computed.mn.data_n) ||
                           !ratio_match(firmware.mn.link_m, firmware.mn.link_n, computed.mn.link_m, computed.mn.link_n)))) {
    mismatch |= kMismatchLinkMN;
  }
  if (firmware.outputs != computed.outputs) mismatch |= kMismatchOutputs;
  // The plane: enable, pixel format and tiling, and the stride (the surface address is the firmware's framebuffer).
  const uint32_t plane_bits = reg::kDispEnable | reg::kDispFormatMask.mask() | reg::kDispTiled;
  if (firmware.plane.enabled != computed.plane.enabled || (firmware.plane.control & plane_bits) != (computed.plane.control & plane_bits) ||
      (firmware.plane.enabled && firmware.plane.stride != computed.plane.stride)) {
    mismatch |= kMismatchPlane;
  }
  return mismatch;
}

}  // namespace hardware::intel_display_legacy
