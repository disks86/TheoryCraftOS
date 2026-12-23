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

// Pixel clock sources and DCCG clock routing (DisplayCore.md 12.7, 15.2; Sequences.md 8; Tables.md 5; Dcn60.md 6): the PLL target, the
// divider search and spread spectrum arithmetic worked by hand, the video-rate table, the DP DTO (DCE 11.2, DCN 2.0, 3.1.4), the two
// DTBCLK DTO rule sets (DCN 3.1.2; 3.1.4, 3.2, 3.5), the DCN 4.0.1 integer DTO, the per-signal source choice, the pixel-rate dividers, the
// deep-colour resync, clock gating and the symbol clocks, against register models; every refusal.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using Sig = AmdDisplayClockSignal;
using E = AmdPixelEncoding;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity polaris() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 80, 0x67DF); }
AmdDisplayIdentity tonga() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 20, 0x6920); }

struct Rig {
  RegisterModel mmio{"dc", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayPixelClock clocks;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), clocks(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t reg(R r, uint32_t instance = 0) const { return uint32_t(mmio.peek(at(r, instance))); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(reg(kAmdDisplayFieldRegister[uint32_t(f)], instance)); }
  // DTBCLKDTO_ENABLE_STATUS follows DTBCLK_DTO_ENABLE (the hardware switching at once).
  void dtbclk_status_follows(uint32_t otg) {
    const uint64_t offset = at(R::OtgPixelRateCntl, otg);
    const driver::RegisterField enable = map.field(Fd::OtgPixelRateCntl_DtbclkDto0Enable), status = map.field(Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus);
    mmio.define(offset).on_write([this, offset, enable, status](uint64_t v) {
      mmio.poke_bits(offset, status.place(enable.take(uint32_t(v))), status.mask());
    });
  }
};

void test_requested_clock() {
  uint32_t out = 0;
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 10, E::Rgb, 0, &out) && out == 1'856'250);
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 12, E::Rgb, 0, &out) && out == 2'227'500);
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 16, E::YCbCr444, 0, &out) && out == 2'970'000);
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 12, E::YCbCr422, 0, &out) && out == 1'485'000);   // 4:2:2 not multiplied
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 5'940'000, 12, E::YCbCr420, 0, &out) && out == 4'455'000);   // halved, then x 6/4
  CHECK(amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 8, E::Rgb, 0, &out) && out == 1'485'000);
  CHECK(amd_display_pll_requested_clock(Sig::Dvi, 1'485'000, 10, E::Rgb, 0, &out) && out == 1'485'000);             // deep colour is HDMI's
  CHECK(amd_display_pll_requested_clock(Sig::DisplayPort, 1'485'000, 10, E::Rgb, 0x14, &out) && out == 5'400'000);   // 5.4 Gb/s: 540 MHz
  CHECK(amd_display_pll_requested_clock(Sig::Edp, 1'485'000, 8, E::Rgb, 0x06, &out) && out == 1'620'000);
  CHECK(!amd_display_pll_requested_clock(Sig::DisplayPort, 1'485'000, 8, E::Rgb, 0, &out));
  CHECK(!amd_display_pll_requested_clock(Sig::HdmiTmds, 1'485'000, 7, E::Rgb, 0, &out));
  CHECK(!amd_display_pll_requested_clock(Sig::HdmiTmds, 0xFFFFFFFF, 16, E::Rgb, 0, &out));   // x 2 does not fit
}

AmdPllLimits limits() {
  AmdPllLimits l;
  l.crystal_khz = 27'000;
  l.vco_min_khz = 400'000;
  l.vco_max_khz = 1'200'000;
  l.input_min_khz = 1'000;
  l.input_max_khz = 27'000;
  l.post_div_max = 127;
  l.ref_div_max = 1023;
  return l;
}

void test_dividers() {
  AmdPllDividers d;
  // 148.5 MHz: post 8 is the highest that keeps the VCO under 1.2 GHz; reference 1; 27 MHz x 44 / 8.
  CHECK(amd_display_pll_dividers(limits(), 1'485'000, 0xFFFFFFFF, &d));
  CHECK(d.ref_div == 1 && d.post_div == 8 && d.feedback == 44 && d.fraction == 0 && d.actual_100hz == 1'485'000 && d.vco_100hz == 11'880'000);
  // 100 MHz: post 12, feedback 44.444444 (rounded to 10^-6), the actual clock one 100 Hz below.
  CHECK(amd_display_pll_dividers(limits(), 1'000'000, 0xFFFFFFFF, &d));
  CHECK(d.ref_div == 1 && d.post_div == 12 && d.feedback == 44 && d.fraction == 444'444 && d.actual_100hz == 999'999 && d.vco_100hz == 11'999'988);
  // The smallest error still accepts it (the tolerance is at least 1).
  CHECK(amd_display_pll_dividers(limits(), 1'000'000, 0, &d) && d.post_div == 12);
  // Fixed dividers from AdjustDisplayPll.
  AmdPllLimits fixed = limits();
  fixed.fixed_ref_div = 2;
  fixed.fixed_post_div = 6;
  CHECK(amd_display_pll_dividers(fixed, 1'485'000, 0xFFFFFFFF, &d) && d.ref_div == 2 && d.post_div == 6 && d.feedback == 66 && d.fraction == 0);
  // The HDMI set: input 13.5..27 MHz, so the reference divider is 1 or 2.
  const AmdPllLimits hdmi = amd_display_pll_hdmi_limits(limits());
  CHECK(hdmi.input_min_khz == 13'500 && hdmi.input_max_khz == 27'000 && hdmi.vco_max_khz == 1'200'000);
  // Impossible: a 1 kHz clock needs a post divider far above the maximum; inconsistent limits.
  CHECK(!amd_display_pll_dividers(limits(), 10, 0xFFFFFFFF, &d));
  CHECK(!amd_display_pll_dividers(limits(), 0, 0xFFFFFFFF, &d));
  AmdPllLimits bad = limits();
  bad.crystal_khz = 0;
  CHECK(!amd_display_pll_dividers(bad, 1'485'000, 0xFFFFFFFF, &d));
  bad = limits();
  bad.vco_max_khz = 100;
  CHECK(!amd_display_pll_dividers(bad, 1'485'000, 0xFFFFFFFF, &d));
  bad = limits();
  bad.post_div_max = 0x10000;
  CHECK(!amd_display_pll_dividers(bad, 1'485'000, 0xFFFFFFFF, &d));
}

void test_spread_spectrum() {
  AmdPllDividers d;
  d.ref_div = 1;
  d.feedback = 44;
  d.fraction = 0;
  AmdSpreadSpectrumEntry ss;
  ss.percentage = 50;            // 0.50 %
  ss.percentage_divider = 100;
  ss.modulation_hz = 30'000;
  ss.centre = true;
  AmdSpreadSpectrumValues v;
  // amount 0.22: feedback amount 0, nfrac 2, 0.02 x 10 x 65536 = 13107; modulation time 27e6 / 30000 / 4 = 225: 0.22 / 225 x 655360 = 640.
  CHECK(amd_display_pll_spread_spectrum(d, 27'000, ss, &v));
  CHECK(v.feedback_amount == 0 && v.nfrac == 2 && v.ds_frac_amount == 13107 && v.ds_frac_size == 640);
  ss.centre = false;   // down spread: modulation time 450
  CHECK(amd_display_pll_spread_spectrum(d, 27'000, ss, &v) && v.ds_frac_size == 320);
  // A spread with a whole part: 44.5 x 1000 / (100 x 100) = 4.45.
  d.fraction = 500'000;
  ss.percentage = 1000;
  CHECK(amd_display_pll_spread_spectrum(d, 27'000, ss, &v) && v.feedback_amount == 4 && v.nfrac == 4 && v.ds_frac_amount == 32768);
  ss.percentage_divider = 0;
  CHECK(!amd_display_pll_spread_spectrum(d, 27'000, ss, &v));
  ss.percentage_divider = 100;
  CHECK(!amd_display_pll_spread_spectrum(d, 0, ss, &v));
  d.fraction = 1'000'000;
  CHECK(!amd_display_pll_spread_spectrum(d, 27'000, ss, &v));
  d.fraction = 0;
  d.feedback = 0xFFFFFFFF;
  ss.percentage = 0xFFFFFFFF;   // fb x percentage overflows
  CHECK(!amd_display_pll_spread_spectrum(d, 27'000, ss, &v));
}

void test_video_rates() {
  CHECK(kAmdDisplayVideoRateCount == 28);
  const AmdDisplayVideoRate* row = amd_display_video_rate(148'351);
  CHECK(row != nullptr && row->target_khz == 148'500 && row->mult == 1000 && row->div == 1001);
  row = amd_display_video_rate(27'025);
  CHECK(row != nullptr && row->target_khz == 27'000 && row->mult == 1001 && row->div == 1000);
  CHECK(amd_display_video_rate(148'500) == nullptr && amd_display_video_rate(0) == nullptr);
  CHECK(amd_display_video_rate(1'186'820) != nullptr && amd_display_video_rate(1'186'821) == nullptr);
  CHECK(amd_display_dtbclk_rate({594'000, 600'000, 1, E::Rgb, false, false}).div == 8);
  const AmdDtbclkRate odm2 = amd_display_dtbclk_rate({594'000, 600'000, 2, E::Rgb, false, false});
  CHECK(odm2.rate_khz == 297'000 && odm2.div == 4);
  const AmdDtbclkRate odm4 = amd_display_dtbclk_rate({594'000, 600'000, 4, E::YCbCr420, false, false});
  CHECK(odm4.rate_khz == 148'500 && odm4.div == 2);
  CHECK(amd_display_dtbclk_rate({594'000, 600'000, 1, E::YCbCr420, false, false}).div == 4);
  CHECK(amd_display_dtbclk_rate({594'000, 600'000, 1, E::YCbCr422, true, false}).div == 4);
  CHECK(amd_display_dtbclk_rate({594'000, 600'000, 1, E::YCbCr422, false, false}).div == 8);
}

void test_dp_dto() {
  {
    Rig rig(ip(3, 1, 4));
    CHECK(rig.clocks.program_dp_dto(1, 1'485'000, 600'000) == S::Ok);
    CHECK(rig.reg(R::DpDtoPhase, 1) == 148'500'000 && rig.reg(R::DpDtoModulo, 1) == 600'000'000);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 1 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1) == 1);
    // 148.3516 MHz is the 1000/1001 rate of 148.5: programmed exactly.
    CHECK(rig.clocks.program_dp_dto(2, 1'483'516, 600'000) == S::Ok);
    CHECK(rig.reg(R::DpDtoPhase, 2) == 148'500'000 && rig.reg(R::DpDtoModulo, 2) == 600'600'000);
    // The phase must stay below the modulo.
    CHECK(rig.clocks.program_dp_dto(0, 7'000'000, 600'000) == S::BadArgument);
    CHECK(rig.clocks.program_dp_dto(0, 0, 600'000) == S::BadArgument);
    CHECK(rig.clocks.program_dp_dto(0, 1'485'000, 5'000'000) == S::BadArgument);   // modulo above 32 bits
    CHECK(rig.clocks.program_dp_dto(9, 1'485'000, 600'000) == S::MissingRegister);
    CHECK(rig.clocks.disable_dp_dto(1) == S::Ok && rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 0);
    CHECK(rig.clocks.reset_dp_dto_modulo(1, 600'000) == S::NotSupported);
  }
  {
    // DCN 2.0: no video rates, no source select; the vblank-synchronisation modulo reset.
    Rig rig(ip(2, 0, 0));
    CHECK(rig.clocks.program_dp_dto(0, 1'483'516, 600'000) == S::Ok);
    CHECK(rig.reg(R::DpDtoPhase, 0) == 148'351'600 && rig.reg(R::DpDtoModulo, 0) == 600'000'000 && rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 0) == 1);
    CHECK(rig.clocks.reset_dp_dto_modulo(0, 599'000) == S::Ok && rig.reg(R::DpDtoModulo, 0) == 599'000'000);
    CHECK(rig.clocks.reset_dp_dto_modulo(0, 0) == S::BadArgument);
  }
  {
    // DCE 11.2: CRTC<n>_PIXEL_RATE_CNTL.
    Rig rig(polaris());
    CHECK(rig.clocks.program_dp_dto(3, 2'700'000, 600'000) == S::Ok);
    CHECK(rig.reg(R::DpDtoPhase, 3) == 270'000'000 && rig.get(Fd::CrtcPixelRateCntl_DpDto0Enable, 3) == 1);
    CHECK(rig.at(R::DpDtoPhase, 3) == (0x0141u + 3 * 4) * 4);
  }
  CHECK(Rig(tonga()).clocks.program_dp_dto(0, 1'485'000, 600'000) == S::NotSupported);   // DCPLL before DCE 11.2
  CHECK(Rig(ip(4, 1, 0)).clocks.program_dp_dto(0, 1'485'000, 600'000) == S::NotSupported);   // the integer DTO there
}

void test_dtbclk_dto() {
  {
    // DCN 3.1.2: DIV, MODULO, PHASE, enable, status, then SRC_SEL 1.
    Rig rig(ip(3, 1, 2));
    rig.dtbclk_status_follows(1);
    AmdDtbclkDtoRequest r{594'000, 600'000, 2, E::Rgb, false, false};
    CHECK(rig.clocks.enable_dtbclk_dto(1, r) == S::Ok);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Div, 1) == 4 && rig.reg(R::DtbclkDtoModulo, 1) == 600'000'000 &&
          rig.reg(R::DtbclkDtoPhase, 1) == 297'000'000);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 1 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1) == 1);
    CHECK(rig.clocks.disable_dtbclk_dto(1, r) == S::Ok);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 0 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1) == 0 &&
          rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Div, 1) == 4 && rig.reg(R::DtbclkDtoModulo, 1) == 0 && rig.reg(R::DtbclkDtoPhase, 1) == 0);
    // The status never comes: 1 us x 100, and no source select.
    const uint64_t before = rig.time.now_us();
    CHECK(rig.clocks.enable_dtbclk_dto(2, r) == S::Timeout);
    CHECK(rig.time.now_us() - before >= 100 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 2) == 0);
    CHECK(rig.clocks.enable_dtbclk_dto(1, {594'000, 600'000, 3, E::Rgb, false, false}) == S::BadArgument);
    CHECK(rig.clocks.enable_dtbclk_dto(1, {0, 600'000, 1, E::Rgb, false, false}) == S::BadArgument);
    CHECK(rig.clocks.enable_dtbclk_dto(1, {700'000, 600'000, 1, E::Rgb, false, false}) == S::BadArgument);   // rate above the reference
  }
  {
    // DCN 3.2: pixel rate / 4, divider 1/1, SRC_SEL 2; disable to the reference clock for HDMI, the DP DTO otherwise.
    Rig rig(ip(3, 2, 0));
    rig.dtbclk_status_follows(3);
    rig.mmio.poke(rig.at(R::OtgPixelRateDiv), 0xFFFFFFFF);
    AmdDtbclkDtoRequest r{594'000, 600'000, 1, E::Rgb, false, true};
    CHECK(rig.clocks.enable_dtbclk_dto(3, r) == S::Ok);
    CHECK(rig.reg(R::DtbclkDtoPhase, 3) == 148'500'000 && rig.reg(R::DtbclkDtoModulo, 3) == 600'000'000);
    CHECK(rig.get(Fd::OtgPixelRateDiv_Otg3PixelRateDivk1) == 0 && rig.get(Fd::OtgPixelRateDiv_Otg3PixelRateDivk2) == 0);
    CHECK(rig.get(Fd::OtgPixelRateDiv_Otg2PixelRateDivk1) == 1);   // other OTGs untouched
    CHECK(rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 3) == 2);
    CHECK(rig.clocks.disable_dtbclk_dto(3, r) == S::Ok && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 3) == 0);
    r.hdmi = false;
    CHECK(rig.clocks.disable_dtbclk_dto(3, r) == S::Ok && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 3) == 1);
  }
  {
    Rig rig(ip(3, 1, 4));
    rig.dtbclk_status_follows(0);
    AmdDtbclkDtoRequest r{594'000, 600'000, 1, E::Rgb, false, true};
    CHECK(rig.clocks.enable_dtbclk_dto(0, r) == S::Ok && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0) == 2);
    CHECK(rig.clocks.disable_dtbclk_dto(0, r) == S::Ok && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0) == 1);   // always 1 on 3.1.4
  }
  {
    // DCN 3.5: DTBCLK_P<n> on DTBCLK0 first.
    Rig rig(ip(3, 5, 0));
    rig.dtbclk_status_follows(2);
    CHECK(rig.clocks.enable_dtbclk_dto(2, {594'000, 600'000, 1, E::Rgb, false, false}) == S::Ok);
    CHECK(rig.get(Fd::DtbclkPCntl_DtbclkP2En) == 1 && rig.get(Fd::DtbclkPCntl_DtbclkP2SrcSel) == 0);
    CHECK(rig.mmio.wrote_in_order({{rig.at(R::DtbclkPCntl), rig.reg(R::DtbclkPCntl)}, {rig.at(R::DtbclkDtoModulo, 2), 600'000'000}}));
  }
  CHECK(Rig(ip(3, 0, 0)).clocks.enable_dtbclk_dto(0, {594'000, 600'000, 1, E::Rgb, false, false}) == S::NotSupported);
  CHECK(Rig(ip(4, 1, 0)).clocks.disable_dtbclk_dto(0, {594'000, 600'000, 1, E::Rgb, false, false}) == S::NotSupported);
}

void test_dcn401_dto() {
  Rig rig(ip(4, 1, 0));
  // 594 MHz from a 100 MHz reference: integer 5, phase 94 MHz.
  CHECK(rig.clocks.program_dcn401_dto(2, Sig::DisplayPort128b132b, 5'940'000, 100'000) == S::Ok);
  CHECK(rig.reg(R::DpDtoPhase, 2) == 94'000'000 && rig.reg(R::DpDtoModulo, 2) == 100'000'000 && rig.get(Fd::OtgPixelRateDiv_Dpdto2Int) == 5);
  CHECK(rig.get(Fd::DccgGateDisableCntl5_DtbclkP2GateDisable) == 1 && rig.get(Fd::DccgGateDisableCntl3_Symclk32Se2GateDisable) == 1 &&
        rig.get(Fd::DccgGateDisableCntl3_Symclk32RootSe2GateDisable) == 1 && rig.get(Fd::DccgGateDisableCntl3_Symclk32Le2GateDisable) == 1 &&
        rig.get(Fd::DccgGateDisableCntl3_Symclk32RootLe2GateDisable) == 1);
  CHECK(rig.get(Fd::DtbclkPCntl_DtbclkP2En) == 1);
  CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 2) == 1 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 2) == 1);
  // The enable comes last.
  const std::vector<RegisterModel::Write> writes = rig.mmio.writes();
  CHECK(!writes.empty() && writes.back().offset == rig.at(R::OtgPixelRateCntl, 2));
  // TMDS: both 0.
  CHECK(rig.clocks.program_dcn401_dto(2, Sig::HdmiTmds, 5'940'000, 100'000) == S::Ok);
  CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 2) == 0 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 2) == 0);
  CHECK(rig.clocks.program_dcn401_dto(0, Sig::DisplayPort, 16'000'000, 100'000) == S::BadArgument);   // integer 16 does not fit 4 bits
  CHECK(rig.clocks.program_dcn401_dto(4, Sig::DisplayPort, 5'940'000, 100'000) == S::BadArgument);
  CHECK(rig.clocks.program_dcn401_dto(0, Sig::DisplayPort, 5'940'000, 0) == S::BadArgument);
  CHECK(Rig(ip(3, 2, 0)).clocks.program_dcn401_dto(0, Sig::DisplayPort, 5'940'000, 100'000) == S::NotSupported);
}

void test_select_source() {
  const AmdDtbclkDtoRequest dtb{594'000, 600'000, 1, E::Rgb, false, false};
  AmdPixelClockPlan plan;
  {
    Rig rig(polaris());
    CHECK(rig.clocks.select_source(0, Sig::HdmiTmds, 1'485'000, 10, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && plan.vbios_clock_100hz == 1'856'250 && rig.mmio.write_count() == 0);
    CHECK(rig.clocks.select_source(0, Sig::DisplayPort, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && plan.vbios_clock_100hz == 1'485'000 && rig.mmio.write_count() == 0);
    CHECK(rig.clocks.select_source(0, Sig::HdmiFrl, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::NotSupported);
    CHECK(rig.clocks.select_source(0, Sig::HdmiTmds, 1'485'000, 9, E::Rgb, 600'000, dtb, &plan) == S::BadArgument);
    // DCE 11.2 keeps spread spectrum on (section 16 names DCE <= 11.0 only).
    CHECK(rig.clocks.select_source(0, Sig::Dvi, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok && !plan.spread_spectrum_off_first);
  }
  {
    // DCE 10 (Tonga): spread spectrum off before a non-DP PLL is programmed, left alone for DP and eDP.
    Rig rig(tonga());
    CHECK(rig.clocks.select_source(0, Sig::HdmiTmds, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && plan.spread_spectrum_off_first);
    CHECK(rig.clocks.select_source(0, Sig::Dvi, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok && plan.spread_spectrum_off_first);
    CHECK(rig.clocks.select_source(0, Sig::DisplayPort, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok && !plan.spread_spectrum_off_first);
    CHECK(rig.clocks.select_source(0, Sig::Edp, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok && !plan.spread_spectrum_off_first);
    CHECK(amd_display_dce_up_to_110(AmdDisplayVersion::Dce60) && amd_display_dce_up_to_110(AmdDisplayVersion::Dce110));
    CHECK(!amd_display_dce_up_to_110(AmdDisplayVersion::Dce112) && !amd_display_dce_up_to_110(AmdDisplayVersion::Dcn10));
  }
  {
    Rig rig(ip(3, 0, 0));
    CHECK(rig.clocks.select_source(0, Sig::HdmiTmds, 1'485'000, 12, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && plan.vbios_clock_100hz == 2'227'500);
    CHECK(rig.clocks.select_source(1, Sig::HdmiFrl, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(!plan.vbios_pixel_clock && rig.reg(R::DpDtoPhase, 1) == 148'500'000 && rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 1);
    CHECK(rig.clocks.select_source(1, Sig::DisplayPort128b132b, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::NotSupported);
  }
  {
    Rig rig(ip(3, 1, 4));
    rig.dtbclk_status_follows(1);
    CHECK(rig.clocks.select_source(0, Sig::HdmiTmds, 1'485'000, 12, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && plan.vbios_clock_100hz == 1'485'000);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 0) == 0 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0) == 0);
    CHECK(rig.clocks.select_source(0, Sig::HdmiFrl, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(!plan.vbios_pixel_clock && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0) == 2 && rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 0) == 0);
    CHECK(rig.clocks.select_source(1, Sig::DisplayPort128b132b, 5'940'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 1 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1) == 2 &&
          rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 1 && rig.reg(R::DtbclkDtoPhase, 1) == 148'500'000);
    CHECK(rig.clocks.select_source(2, Sig::Edp, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 2) == 1);
  }
  {
    Rig rig(ip(3, 1, 2));
    CHECK(rig.clocks.select_source(0, Sig::HdmiFrl, 1'485'000, 8, E::Rgb, 600'000, dtb, &plan) == S::Ok);
    CHECK(rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 0) == 1);   // one-bit select on DCN 3.1.2
  }
  {
    Rig rig(ip(4, 1, 0));
    CHECK(rig.clocks.select_source(1, Sig::DisplayPort, 2'700'000, 8, E::Rgb, 100'000, dtb, &plan) == S::Ok);
    CHECK(!plan.vbios_pixel_clock && rig.get(Fd::OtgPixelRateDiv_Dpdto1Int) == 2 && rig.reg(R::DpDtoPhase, 1) == 70'000'000);
    CHECK(rig.clocks.select_source(1, Sig::Dvi, 2'700'000, 8, E::Rgb, 100'000, dtb, &plan) == S::Ok);
    CHECK(plan.vbios_pixel_clock && rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 0);
  }
}

void test_dividers_and_resync() {
  {
    Rig rig(ip(3, 2, 0));
    CHECK(rig.clocks.set_pixel_rate_divider(1, 2, 4) == S::Ok);
    CHECK(rig.get(Fd::OtgPixelRateDiv_Otg1PixelRateDivk1) == 1 && rig.get(Fd::OtgPixelRateDiv_Otg1PixelRateDivk2) == 3);
    CHECK(rig.clocks.set_pixel_rate_divider(1, 1, 2) == S::Ok && rig.get(Fd::OtgPixelRateDiv_Otg1PixelRateDivk2) == 1);
    CHECK(rig.clocks.set_pixel_rate_divider(1, 3, 1) == S::BadArgument && rig.clocks.set_pixel_rate_divider(1, 1, 3) == S::BadArgument);
    CHECK(rig.clocks.set_pixel_rate_divider(4, 1, 1) == S::BadArgument);
    CHECK(rig.clocks.set_tmds_pixel_rate_divider(0, 2) == S::NotSupported);
  }
  CHECK(Rig(ip(3, 1, 2)).clocks.set_pixel_rate_divider(0, 1, 1) == S::NotSupported);
  {
    Rig rig(ip(6, 0, 0));
    CHECK(rig.clocks.set_tmds_pixel_rate_divider(2, 4) == S::Ok && rig.get(Fd::OtgPixelRateDiv_Otg2TmdsPixelRateDiv) == 1);
    const uint64_t writes = rig.mmio.write_count();
    CHECK(rig.clocks.set_tmds_pixel_rate_divider(2, 4) == S::Ok && rig.mmio.write_count() == writes);   // unchanged: not written
    CHECK(rig.clocks.set_tmds_pixel_rate_divider(2, 2) == S::Ok && rig.get(Fd::OtgPixelRateDiv_Otg2TmdsPixelRateDiv) == 0);
    CHECK(rig.clocks.set_tmds_pixel_rate_divider(2, 3) == S::BadArgument);
  }
  {
    Rig rig(tonga());   // DCE 10: PIXCLK0..2
    CHECK(rig.clocks.set_deep_color_resync(1, 12, false) == S::Ok && rig.get(Fd::PixclkResyncCntl_DccgDeepColorCntl0, 1) == 2);
    CHECK(rig.clocks.set_deep_color_resync(1, 12, true) == S::NotSupported);
    CHECK(rig.clocks.set_deep_color_resync(1, 11, false) == S::BadArgument);
    Rig dce112(polaris());   // DCE 11.2 lists PIXCLK0 only
    CHECK(dce112.clocks.set_deep_color_resync(0, 16, false) == S::Ok && dce112.get(Fd::PixclkResyncCntl_DccgDeepColorCntl0, 0) == 3);
    CHECK(dce112.clocks.set_deep_color_resync(1, 16, false) == S::MissingRegister);
  }
  {
    CHECK(Rig(ip(3, 1, 4)).clocks.set_deep_color_resync(2, 16, true) == S::MissingRegister);   // no double-rate bit in the 3.1.4 companion
    Rig rig(ip(3, 1, 2));
    CHECK(rig.clocks.set_deep_color_resync(2, 16, true) == S::Ok);
    CHECK(rig.get(Fd::PhypllcPixclkResyncCntl_PhypllcDccgDeepColorCntl) == 3 && rig.get(Fd::PhypllcPixclkResyncCntl_PhypllcPixclkDoubleRateEnable) == 1);
    CHECK(rig.clocks.set_deep_color_resync(2, 10, false) == S::Ok && rig.get(Fd::PhypllcPixclkResyncCntl_PhypllcDccgDeepColorCntl) == 1 &&
          rig.get(Fd::PhypllcPixclkResyncCntl_PhypllcPixclkDoubleRateEnable) == 0);
    CHECK(rig.clocks.set_deep_color_resync(7, 10, false) == S::BadArgument);
  }
  {
    Rig rig(ip(1, 0, 0));   // DCN 1.0 PHYPLL has no double-rate bit
    CHECK(rig.clocks.set_deep_color_resync(0, 10, false) == S::Ok && rig.get(Fd::PhypllaPixclkResyncCntl_PhypllaDccgDeepColorCntl) == 1);
    CHECK(rig.clocks.set_deep_color_resync(0, 10, true) == S::MissingRegister);
  }
}

void test_gating_and_symbol_clocks() {
  {
    Rig rig(ip(3, 1, 4));
    CHECK(rig.clocks.set_clock_gating(false) == S::Ok);
    for (const R reg : {R::DccgGateDisableCntl, R::DccgGateDisableCntl2, R::DccgGateDisableCntl3, R::DccgGateDisableCntl4, R::DccgGateDisableCntl5,
                        R::DccgGateDisableCntl6})
      if (rig.map.has(reg)) CHECK(rig.reg(reg) == 0xFFFFFFFF);
    CHECK(rig.clocks.set_clock_gating(true) == S::Ok && rig.reg(R::DccgGateDisableCntl) == 0 && rig.reg(R::DccgGateDisableCntl2) == 0);
    CHECK(rig.clocks.set_memory_power_requests(true) == S::Ok && rig.get(Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis) == 1);
    CHECK(rig.clocks.set_phy_symclk(1, true, 2) == S::Ok);
    CHECK(rig.get(Fd::PhybSymclkClockCntl_PhybsymclkForceEn) == 1 && rig.get(Fd::PhybSymclkClockCntl_PhybsymclkForceSrcSel) == 2);
    CHECK(rig.clocks.set_phy_symclk(1, true, 4) == S::BadArgument);   // two bits
    CHECK(rig.clocks.set_phy_symclk(5, true, 0) == S::BadArgument);
    CHECK(rig.clocks.set_symclk32_se(2, true, 3) == S::Ok && rig.get(Fd::Symclk32SeCntl_Symclk32Se2En) == 1 && rig.get(Fd::Symclk32SeCntl_Symclk32Se2SrcSel) == 3);
    CHECK(rig.clocks.set_symclk32_le(1, true, 1) == S::Ok && rig.get(Fd::Symclk32LeCntl_Symclk32Le1En) == 1);
    CHECK(rig.clocks.set_symclk32_le(3, true, 1) == S::MissingRegister);   // LE0 and LE1 only on DCN 3.1.x
    CHECK(rig.clocks.set_symclk32_se(1, true, 8) == S::BadArgument);
    CHECK(rig.clocks.set_hdmistreamclk(true, 1) == S::Ok && rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 1 &&
          rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis) == 1);
    CHECK(rig.clocks.set_hdmistreamclk(true, 2) == S::BadArgument);
    CHECK(rig.clocks.set_hdmicharclk(0, true, 3) == S::Ok && rig.get(Fd::HdmicharclkClockCntl_HdmicharclkNEn, 0) == 1 &&
          rig.get(Fd::HdmicharclkClockCntl_HdmicharclkNSrcSel, 0) == 3);
    CHECK(rig.clocks.set_hdmicharclk(1, true, 0) == S::MissingRegister);
    CHECK(rig.clocks.set_dpstreamclk(3, true, 2) == S::Ok && rig.get(Fd::DpstreamclkCntl_Dpstreamclk3En) == 1 && rig.get(Fd::DpstreamclkCntl_Dpstreamclk3SrcSel) == 2);
  }
  {
    Rig rig(ip(3, 1, 2));
    CHECK(rig.clocks.set_dpstreamclk(1, true, 0) == S::Ok && rig.get(Fd::DpstreamclkCntl_DpstreamclkPipe1En) == 1);
    CHECK(rig.clocks.set_dpstreamclk(1, true, 1) == S::BadArgument);
    rig.mmio.poke(rig.at(R::Symclk32SeCntl), 0xFFFF);
    CHECK(rig.clocks.init_symclk32() == S::Ok && rig.reg(R::Symclk32SeCntl) == 0);
    CHECK(rig.clocks.set_dtbclk_p(0, true, 0) == S::MissingRegister);   // no DTBCLK_P_CNTL on DCN 3.1.2
  }
  {
    Rig rig(ip(4, 1, 0));
    CHECK(rig.clocks.set_phy_symclk(0, true, 1) == S::Ok);
    CHECK(rig.get(Fd::PhyaSymclkClockCntl_PhyasymclkEn) == 1 && rig.get(Fd::PhyaSymclkClockCntl_PhyasymclkSrcSel) == 1);
    CHECK(rig.clocks.set_hdmistreamclk(true, 1) == S::Ok && rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 1);
    CHECK(rig.clocks.set_dtbclk_p(1, true, 2) == S::Ok && rig.get(Fd::DtbclkPCntl_DtbclkP1En) == 1 && rig.get(Fd::DtbclkPCntl_DtbclkP1SrcSel) == 2);
    CHECK(rig.clocks.set_dtbclk_p(1, false, 2) == S::Ok && rig.get(Fd::DtbclkPCntl_DtbclkP1En) == 0 && rig.get(Fd::DtbclkPCntl_DtbclkP1SrcSel) == 0);
    CHECK(rig.clocks.set_dtbclk_p(4, true, 0) == S::BadArgument);
  }
  {
    Rig rig(ip(2, 0, 0));
    CHECK(rig.clocks.init_symclk32() == S::NotSupported);
    CHECK(rig.clocks.set_symclk32_se(0, true, 0) == S::MissingRegister);
    CHECK(rig.clocks.set_clock_gating(true) == S::Ok);
  }
  CHECK(Rig(polaris()).clocks.set_phy_symclk(0, true, 0) == S::MissingRegister);
}

}  // namespace

int main() {
  test_requested_clock();
  test_dividers();
  test_spread_spectrum();
  test_video_rates();
  test_dp_dto();
  test_dtbclk_dto();
  test_dcn401_dto();
  test_select_source();
  test_dividers_and_resync();
  test_gating_and_symbol_clocks();
  if (g_failed != 0) {
    printf("AmdDisplayPixelClockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayPixelClockTest: all passed\n");
  return 0;
}
