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

// Host test of AmdAtomPixelClock (docs/Hardware/AMD/AtomBios.md 12.11, 12.17): the spread-spectrum request of each signal, the PLL input
// clock, AdjustDisplayPll crev 1-3 (inputs as the table sees them, outputs as the table leaves them), SetPixelClock crev 1, 2, 3, 5, 6, 7
// with the HDMI deep-colour flags (the swapped V5 names of section 16), the display engine clock, SetDCEClock 2.1, the order of the whole
// sequence (adjust, dividers, SS off, SetPixelClock, SS on) and its failure paths.
#include <stdio.h>
#include <memory>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPixelClock.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEcho = 0x100;
constexpr uint32_t kMarker = 0x300;
using Out = AtomParams<16>;
const std::vector<uint8_t> kFailing = {0xFF};

// Writes its index to the marker register, copies PS[0..4) to REG[0x100 + i], then stores the non-zero dwords of `out` in the PS.
std::vector<uint8_t> table_code(uint8_t index, const Out& out = Out()) {
  std::vector<uint8_t> code = {kMove + kDReg, attr(kSImm), lo(kMarker), hi(kMarker), index, 0, 0, 0};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  for (uint32_t i = 0; i < Out::kWords; ++i) {
    const uint32_t v = out.word(i);
    if (v == 0) continue;
    code.insert(code.end(), {kMove + kDPs, attr(kSImm), static_cast<uint8_t>(i), lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  }
  code.push_back(kEot);
  return code;
}

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  void table(uint8_t index, uint8_t frev, uint8_t crev, const Out& out = Out()) {
    (void)builder.command(index, table_code(index, out), 0, 32, frev, crev);
  }
  void failing(uint8_t index, uint8_t frev, uint8_t crev) { (void)builder.command(index, kFailing, 0, 32, frev, crev); }
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
  uint32_t in(uint32_t dword) { return host.regs.count(kEcho + dword) ? host.regs[kEcho + dword] : 0xDEADBEEF; }
  // The tables run, in order.
  std::vector<uint32_t> ran() const {
    std::vector<uint32_t> out;
    for (const auto& a : host.log) {
      if (a.kind == 'w' && a.index == kMarker) out.push_back(a.value);
    }
    return out;
  }
};

void test_requests() {
  uint8_t id = 0;
  uint32_t clock = 0;
  CHECK(display_ss_request(legacy::ATOM_ENCODER_MODE_DP, 148500, 270000, 9, &id, &clock) && id == 7 && clock == 27000);
  CHECK(display_ss_request(legacy::ATOM_ENCODER_MODE_DP_MST, 148500, 540000, 9, &id, &clock) && id == 7 && clock == 54000);
  CHECK(display_ss_request(legacy::ATOM_ENCODER_MODE_LVDS, 71000, 0, 9, &id, &clock) && id == 9 && clock == 7100);
  CHECK(display_ss_request(legacy::ATOM_ENCODER_MODE_DVI, 148500, 0, 9, &id, &clock) && id == 4 && clock == 14850);
  CHECK(display_ss_request(legacy::ATOM_ENCODER_MODE_HDMI, 297000, 0, 9, &id, &clock) && id == 5 && clock == 29700);
  CHECK(!display_ss_request(legacy::ATOM_ENCODER_MODE_CRT, 148500, 0, 9, &id, &clock));
  CHECK(!display_ss_request(legacy::ATOM_ENCODER_MODE_TV, 148500, 0, 9, &id, &clock));

  CHECK(pll_input_clock_khz(148500, legacy::ATOM_ENCODER_MODE_HDMI, 8, false) == 148500);
  CHECK(pll_input_clock_khz(148500, legacy::ATOM_ENCODER_MODE_HDMI, 10, false) == 185625);
  CHECK(pll_input_clock_khz(148500, legacy::ATOM_ENCODER_MODE_HDMI, 12, false) == 222750);
  CHECK(pll_input_clock_khz(148500, legacy::ATOM_ENCODER_MODE_HDMI, 16, false) == 297000);
  CHECK(pll_input_clock_khz(148500, legacy::ATOM_ENCODER_MODE_DVI, 12, false) == 148500);   // deep colour is HDMI only
  CHECK(pll_input_clock_khz(65000, legacy::ATOM_ENCODER_MODE_DVO, 8, true) == 130000);
}

AtomAdjustPllArgs adjust_args() {
  AtomAdjustPllArgs a;
  a.clock_khz = 148500;
  a.dp_link_rate_khz = 270000;
  a.encoder_object_id = 0x1E;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DVI;
  a.spread_spectrum = true;
  a.coherent = true;
  a.dual_link = true;
  a.external_encoder_id = 0x21;
  return a;
}

void test_adjust() {
  for (uint8_t crev : {1, 2}) {
    Out out;
    out.set(legacy::ADJUST_DISPLAY_PLL_PARAMETERS::usPixelClock, 14900);
    Rig rig;
    rig.table(command::kAdjustDisplayPll, 1, crev, out);
    CHECK(rig.open());
    AtomAdjustedPll adjusted;
    CHECK(adjust_display_pll(*rig.interp, rig.image, adjust_args(), &adjusted) == AtomError::None);
    CHECK(rig.in(0) == (14850u | (0x1Eu << 16) | (2u << 24)) && rig.in(1) == 0x10u);
    CHECK(adjusted.clock_khz == 149000 && adjusted.ref_div == 0 && adjusted.post_div == 0);
    AtomAdjustPllArgs a = adjust_args();
    a.spread_spectrum = false;
    a.clock_khz = 700000;
    CHECK(adjust_display_pll(*rig.interp, rig.image, a, &adjusted) == AtomError::BadArgument);
  }
  {
    Out out;
    out.set(legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3::ulDispPllFreq, 81000);
    out.set(legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3::ucRefDiv, 3);
    out.set(legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3::ucPostDiv, 7);
    Rig rig;
    rig.table(command::kAdjustDisplayPll, 1, 3, out);
    CHECK(rig.open());
    AtomAdjustedPll adjusted;
    CHECK(adjust_display_pll(*rig.interp, rig.image, adjust_args(), &adjusted) == AtomError::None);
    // DVI: the pixel clock; config SS (0x10) | coherent (0x20) | dual link (0x40); external id.
    CHECK(rig.in(0) == (14850u | (0x1Eu << 16) | (2u << 24)) && rig.in(1) == (0x70u | (0x21u << 8)));
    CHECK(adjusted.clock_khz == 810000 && adjusted.ref_div == 3 && adjusted.post_div == 7);
    // DP: the link rate, always coherent.
    AtomAdjustPllArgs a = adjust_args();
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
    a.coherent = a.dual_link = a.spread_spectrum = false;
    CHECK(adjust_display_pll(*rig.interp, rig.image, a, &adjusted) == AtomError::None && rig.in(0) == (27000u | (0x1Eu << 16)) &&
          rig.in(1) == (0x20u | (0x21u << 8)));
  }
  for (uint8_t crev : {0, 4}) {
    Rig rig;
    rig.table(command::kAdjustDisplayPll, 1, crev);
    CHECK(rig.open());
    AtomAdjustedPll adjusted;
    CHECK(adjust_display_pll(*rig.interp, rig.image, adjust_args(), &adjusted) == AtomError::BadRevision);
  }
  Rig rig;
  rig.failing(command::kAdjustDisplayPll, 1, 3);
  CHECK(rig.open());
  AtomAdjustedPll adjusted;
  adjusted.clock_khz = 1;
  CHECK(adjust_display_pll(*rig.interp, rig.image, adjust_args(), &adjusted) == AtomError::InvalidOpcode && adjusted.clock_khz == 0);
}

AtomPixelClockArgs pixel_args() {
  AtomPixelClockArgs a;
  a.crtc = 1;
  a.pll = legacy::ATOM_PPLL2;
  a.pixel_clock_khz = 148500;
  a.adjusted_clock_khz = 185625;
  a.dividers = {2, 0x123, 5, 7};
  a.encoder_object_id = 0x1E;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DVI;
  a.bpc = 10;
  return a;
}

void test_set_pixel_clock() {
  for (uint8_t crev : {1, 2}) {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, crev);
    CHECK(rig.open());
    CHECK(set_pixel_clock(*rig.interp, rig.image, pixel_args()) == AtomError::None);
    CHECK(rig.in(0) == (14850u | (2u << 16)) && rig.in(1) == (0x123u | (7u << 16) | (5u << 24)) && rig.in(2) == (1u | (1u << 8) | (1u << 16)));
    // HDMI above 8 bpc: the deep-colour clock.
    AtomPixelClockArgs a = pixel_args();
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && (rig.in(0) & 0xFFFF) == 18562);
    a.bpc = 8;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && (rig.in(0) & 0xFFFF) == 14850);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 3);
    CHECK(rig.open());
    AtomPixelClockArgs a = pixel_args();
    a.external_ss = true;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None);
    // PLL, transmitter, mode, misc CRTC2 (0x4) | REF_DIV_SRC (0x10).
    CHECK(rig.in(2) == (1u | (0x1Eu << 8) | (2u << 16) | (0x14u << 24)));
    a.crtc = 0;
    a.external_ss = false;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && (rig.in(2) >> 24) == 0);
    a.crtc = 2;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 5);
    CHECK(rig.open());
    AtomPixelClockArgs a = pixel_args();
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
    a.external_ss = true;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None);
    // CRTC 1, frac byte 0, deep-colour clock 18562; fb, post, ref; PLL, transmitter, mode, misc = HDMI 10 bpc (V5 "32BPP" 0x8) | REF_DIV_SRC;
    // the fraction x 100000.
    CHECK(rig.in(0) == (1u | (18562u << 16)) && rig.in(1) == (0x123u | (7u << 16) | (2u << 24)));
    CHECK(rig.in(2) == (1u | (0x1Eu << 8) | (3u << 16) | (0x18u << 24)) && rig.in(3) == 500000u);
    a.bpc = 12;
    a.pll = legacy::ATOM_EXT_PLL1;   // external SS does not change the source of EXT_PLL1 and above
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && (rig.in(2) >> 24) == 0x4 && (rig.in(0) >> 16) == 18562);
    a.bpc = 16;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = pixel_args();
    a.dividers.ref_div = 256;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = pixel_args();
    a.dividers.frac_fb_div = 10;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 6);
    CHECK(rig.open());
    AtomPixelClockArgs a = pixel_args();
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None);
    CHECK(rig.in(0) == (18562u | (1u << 24)) && rig.in(2) == (1u | (0x1Eu << 8) | (3u << 16) | (0x4u << 24)));   // 30 bpp V6 = 0x4
    const uint8_t bpcs[3] = {12, 16, 8};
    const uint32_t flags[3] = {0x8, 0xC, 0x0};
    for (uint32_t i = 0; i < 3; ++i) {
      a.bpc = bpcs[i];
      CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && (rig.in(2) >> 24) == flags[i]);
    }
    a.bpc = 7;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 7);
    CHECK(rig.open());
    AtomPixelClockArgs a = pixel_args();
    a.pixel_clock_khz = 268500;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None);
    // 100 Hz units; PLL, transmitter, DVI, dual link (0x8); CRTC 1, no ratio (DVI).
    CHECK(rig.in(0) == 2685000u && rig.in(1) == (1u | (0x1Eu << 8) | (2u << 16) | (0x8u << 24)) && rig.in(2) == 1u);
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
    a.pixel_clock_khz = 297000;
    const uint8_t bpcs[4] = {8, 10, 12, 16};
    for (uint32_t i = 0; i < 4; ++i) {
      a.bpc = bpcs[i];
      CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == 2970000u && rig.in(2) == (1u | (i << 8)) &&
            (rig.in(1) >> 24) == 0);
    }
    a.bpc = 14;
    CHECK(set_pixel_clock(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  for (uint8_t crev : {4, 8}) {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, crev);
    CHECK(rig.open());
    CHECK(set_pixel_clock(*rig.interp, rig.image, pixel_args()) == AtomError::BadRevision && rig.ran().empty());
  }
  Rig rig;
  CHECK(rig.open());
  CHECK(set_pixel_clock(*rig.interp, rig.image, pixel_args()) == AtomError::TableMissing);
}

void test_engine_clocks() {
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 5);
    CHECK(rig.open());
    CHECK(set_display_engine_clock(*rig.interp, rig.image, 600000, 0) == AtomError::None);
    CHECK(rig.in(0) == (0xFFu | (60000u << 16)) && (rig.in(2) & 0xFF) == legacy::ATOM_DCPLL);
    CHECK(set_display_engine_clock(*rig.interp, rig.image, 700000, 0) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 6);
    CHECK(rig.open());
    CHECK(set_display_engine_clock(*rig.interp, rig.image, 625000, dce6_display_clock_pll(true)) == AtomError::None);
    CHECK(rig.in(0) == 62500u && (rig.in(2) & 0xFF) == legacy::ATOM_PPLL0);
    CHECK(set_display_engine_clock(*rig.interp, rig.image, 625000, dce6_display_clock_pll(false)) == AtomError::None &&
          (rig.in(2) & 0xFF) == legacy::ATOM_EXT_PLL1);
  }
  {
    Rig rig;
    rig.table(command::kSetPixelClock, 1, 7);
    CHECK(rig.open());
    CHECK(set_display_engine_clock(*rig.interp, rig.image, 600000, 0) == AtomError::BadRevision);
  }
  {
    Out out;
    out.set(legacy::SET_DCE_CLOCK_PARAMETERS_V2_1::ulDCEClkFreq, 59999);
    Rig rig;
    rig.table(command::kSetDCEClock, 2, 1, out);
    CHECK(rig.open());
    AtomDceClockArgs a;
    a.clock_khz = 600000;
    a.type = legacy::DCE_CLOCK_TYPE_DPREFCLK;
    a.source = legacy::ATOM_GCK_DFS;
    a.flags = legacy::DCE_CLOCK_FLAG_PLL_REFCLK_SRC_XTALIN;
    a.crtc = 2;
    uint32_t actual = 0;
    CHECK(set_dce_clock(*rig.interp, rig.image, a, &actual) == AtomError::None && actual == 599990);
    CHECK(rig.in(0) == 60000u && rig.in(1) == (1u | (8u << 8) | (3u << 16) | (2u << 24)));
  }
  for (const auto& rev : {std::pair<uint8_t, uint8_t>{1, 1}, std::pair<uint8_t, uint8_t>{2, 2}}) {
    Rig rig;
    rig.table(command::kSetDCEClock, rev.first, rev.second);
    CHECK(rig.open());
    uint32_t actual = 7;
    CHECK(set_dce_clock(*rig.interp, rig.image, AtomDceClockArgs(), &actual) == AtomError::BadRevision && actual == 0);
  }
  Rig rig;
  rig.failing(command::kSetDCEClock, 2, 1);
  CHECK(rig.open());
  uint32_t actual = 7;
  CHECK(set_dce_clock(*rig.interp, rig.image, AtomDceClockArgs(), &actual) == AtomError::InvalidOpcode && actual == 0);
}

// --- the sequence ------------------------------------------------------------------------------------------------------------------------

struct Dividers final : IAtomPllDividers {
  uint32_t asked_khz = 0;
  AtomAdjustedPll seen;
  AtomError result = AtomError::None;
  AtomError compute(uint32_t clock_khz, const AtomAdjustedPll& adjusted, AtomPllDividers* out) override {
    asked_khz = clock_khz;
    seen = adjusted;
    out->ref_div = adjusted.ref_div ? adjusted.ref_div : 4;
    out->fb_div = 100;
    out->frac_fb_div = 3;
    out->post_div = adjusted.post_div ? adjusted.post_div : 2;
    return result;
  }
};

AtomPixelClockPlan plan() {
  AtomPixelClockPlan p;
  p.clock = pixel_args();
  p.clock.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
  p.clock.bpc = 12;
  p.clock.pll = legacy::ATOM_PPLL1;
  p.adjust_args = adjust_args();
  p.adjust_args.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
  p.ss_found = true;
  p.ss.percentage = 50;
  p.ss.rate = 3000;
  p.ss_generation = AtomSsGeneration::Dce5;
  p.reference_clock_10khz = 10000;
  return p;
}

void test_sequence() {
  Out out;
  out.set(legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3::ulDispPllFreq, 22300);
  out.set(legacy::ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3::ucRefDiv, 5);
  Rig rig;
  rig.table(command::kAdjustDisplayPll, 1, 3, out);
  rig.table(command::kSetPixelClock, 1, 5);
  rig.table(command::kEnableSpreadSpectrumOnPPLL, 1, 3);
  CHECK(rig.open());
  Dividers div;
  AtomPixelClockResult result;
  CHECK(program_pixel_clock(*rig.interp, rig.host, rig.image, plan(), div, &result) == AtomError::None);
  CHECK(rig.ran() == (std::vector<uint32_t>{command::kAdjustDisplayPll, command::kEnableSpreadSpectrumOnPPLL, command::kSetPixelClock,
                                            command::kEnableSpreadSpectrumOnPPLL}));
  CHECK(div.asked_khz == 223000 && div.seen.ref_div == 5 && result.adjusted.clock_khz == 223000);
  CHECK(result.dividers.ref_div == 5 && result.dividers.fb_div == 100 && result.ss_disable == AtomSsAction::CallTable &&
        result.ss_enable == AtomSsAction::CallTable);
  // The last table run was the SS enable: enable byte set (ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3 byte 3).
  CHECK(((rig.in(0) >> 24) & 0xFF) == 1);

  // The adjust input was the deep-colour clock with SS enabled.
  rig.host.log.clear();
  AtomPixelClockPlan p = plan();
  p.pll_shared = true;
  p.ss.type = AtomSpreadSpectrum::kExternal;   // external: neither disabled (shared) nor enabled
  CHECK(program_pixel_clock(*rig.interp, rig.host, rig.image, p, div, &result) == AtomError::None);
  CHECK(rig.ran() == (std::vector<uint32_t>{command::kAdjustDisplayPll, command::kSetPixelClock}));
  CHECK(result.ss_disable == AtomSsAction::Nothing && result.ss_enable == AtomSsAction::Nothing);

  // No SS: disabled anyway, never enabled; no adjust (pre-DCE3): the dividers see the input clock.
  rig.host.log.clear();
  p = plan();
  p.ss_found = false;
  p.adjust = false;
  CHECK(program_pixel_clock(*rig.interp, rig.host, rig.image, p, div, &result) == AtomError::None);
  CHECK(rig.ran() == (std::vector<uint32_t>{command::kEnableSpreadSpectrumOnPPLL, command::kSetPixelClock}));
  CHECK(div.asked_khz == 222750 && result.adjusted.clock_khz == 222750);

  // The divider search fails: nothing after the adjust.
  rig.host.log.clear();
  div.result = AtomError::BadArgument;
  CHECK(program_pixel_clock(*rig.interp, rig.host, rig.image, plan(), div, &result) == AtomError::BadArgument);
  CHECK(rig.ran() == (std::vector<uint32_t>{command::kAdjustDisplayPll}));
  div.result = AtomError::None;

  // SetPixelClock fails: SS stays off.
  Rig bad;
  bad.table(command::kAdjustDisplayPll, 1, 3, out);
  bad.failing(command::kSetPixelClock, 1, 5);
  bad.table(command::kEnableSpreadSpectrumOnPPLL, 1, 3);
  CHECK(bad.open());
  CHECK(program_pixel_clock(*bad.interp, bad.host, bad.image, plan(), div, &result) == AtomError::InvalidOpcode);
  CHECK(bad.ran() == (std::vector<uint32_t>{command::kAdjustDisplayPll, command::kEnableSpreadSpectrumOnPPLL}));
  // The SS table is missing: the disable fails before SetPixelClock.
  Rig nossl;
  nossl.table(command::kAdjustDisplayPll, 1, 3, out);
  nossl.table(command::kSetPixelClock, 1, 5);
  CHECK(nossl.open());
  CHECK(program_pixel_clock(*nossl.interp, nossl.host, nossl.image, plan(), div, &result) == AtomError::TableMissing);
  CHECK(nossl.ran() == (std::vector<uint32_t>{command::kAdjustDisplayPll}));
}

}  // namespace

int main() {
  test_requests();
  test_adjust();
  test_set_pixel_clock();
  test_engine_clocks();
  test_sequence();
  if (g_failed) {
    printf("AmdAtomPixelClockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomPixelClockTest: all passed\n");
  return 0;
}
