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

// The Valleyview/Cherryview mode-set sequence (DisplayLegacy.md section 12.2) against the register and sideband models: the plan
// (TRANSCONF bits, the DPIO dividers, DPLL and DPLL_MD, the DisplayPort M/N, every refusal), the enable order with the real HDMI and
// DisplayPort encoders (TRANSCONF and MSA misc first, the PHY steps before the PLL, the PLL, the PHY lane programming and the HDMI port
// before the transcoder, the transcoder, the plane, DP training after it), Cherryview pipe B blending and the common lane 2 override
// taken and given back, the disable order (port, transcoder state, PLL to the reference-only value, PHY clocks), every failure path (a
// PLL that does not lock, a failed training, a pipe the firmware still runs, a missing PHY copy, watermarks that do not fit), and the
// fastboot takeover of a matching pipe and the switch-off of a mismatching one.
//
// Model assumptions: TRANSCONF bit 30 follows the enable bit at once; DPLL_LOCK_VLV follows DPLL_VCO_ENABLE; the frame counter steps once
// per read while the transcoder runs; the PHY lanes report ready at once; the Punit DDR DVFS ACK clears at once.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDpSink.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvModeSet.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

// Wraps a real encoder and records each step with the number of register writes made before it.
class Recorder final : public IModeSetEncoder {
 public:
  Recorder(RegisterModel& mmio, IModeSetEncoder& inner) : mmio_(mmio), inner_(inner) {}
  uint32_t outputs() const override { return inner_.outputs(); }
  PllOutput pll_output() const override { return inner_.pll_output(); }
  Optional<DpLinkConfig> dp_link() const override { return inner_.dp_link(); }
  Optional<uint8_t> dp_port() const override { return inner_.dp_port(); }
  DisplayStatus pre_pll_enable(const EncoderContext& c) override { return mark("pre_pll_enable", c), inner_.pre_pll_enable(c); }
  DisplayStatus pre_enable(const EncoderContext& c) override { return mark("pre_enable", c), inner_.pre_enable(c); }
  DisplayStatus enable(const EncoderContext& c) override { return mark("enable", c), inner_.enable(c); }
  DisplayStatus disable(const EncoderContext& c) override { return mark("disable", c), inner_.disable(c); }
  DisplayStatus post_disable(const EncoderContext& c) override { return mark("post_disable", c), inner_.post_disable(c); }
  DisplayStatus post_pll_disable(const EncoderContext& c) override { return mark("post_pll_disable", c), inner_.post_pll_disable(c); }

  // The write count before the n-th call of `name` (its writes follow).
  size_t at(const char* name, int nth = 0) const {
    for (const auto& c : calls)
      if (c.name == name && nth-- == 0) return c.writes_before;
    return ~size_t{0};
  }
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& c : calls) out.push_back(c.name);
    return out;
  }
  struct Call {
    std::string name;
    size_t writes_before;
  };
  std::vector<Call> calls;
  EncoderContext last;

 private:
  void mark(const char* name, const EncoderContext& c) {
    calls.push_back({name, mmio_.write_count()});
    last = c;
  }
  RegisterModel& mmio_;
  IModeSetEncoder& inner_;
};

// TRANSCONF state follows the enable bit, the frame counter moves while the transcoder runs, the DPLL locks when its VCO is enabled
// (unless `nolock`), the Cherryview DDR ACK clears at once.
void model(Rig& rig, uint8_t pipes, const bool* nolock = nullptr) {
  for (uint8_t pipe = 0; pipe < pipes; ++pipe) {
    const uint32_t conf = rig.io.address(reg::kTransconf, pipe);
    rig.mmio.define(conf).read_only(0x40000000u);
    rig.mmio.define(conf).on_write([&rig, conf](uint64_t v) {
      const uint64_t state = (v & 0x80000000u) ? 0x40000000u : 0u;
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | state);
    });
    const uint32_t frame = rig.io.address(reg::kPipeFrmcountG4x, pipe);
    rig.mmio.define(frame).on_read([&rig, conf](uint64_t v) -> uint64_t { return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v; });
    const uint32_t dpll = rig.io.address(reg::kDpll, pipe);
    rig.mmio.define(dpll).on_write([&rig, dpll, nolock](uint64_t v) {
      const bool lock = (v & reg::kDpllVcoEnable) && !(nolock && *nolock);
      rig.mmio.poke(dpll, lock ? (v | reg::kDpllLockVlv) : (v & ~uint64_t{reg::kDpllLockVlv}));
    });
  }
  rig.boxes.on_iosf_write([&rig](uint8_t port, uint32_t address, uint32_t value) {
    if (port == 0x04 && address == 0x139) rig.boxes.set_iosf(0x04, 0x139, value & ~0x100u);
  });
}

DisplayMode hd() {
  DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

DisplayMode xga() {
  DisplayMode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024;
  m.hsync_start = 1048;
  m.hsync_end = 1184;
  m.htotal = 1344;
  m.vdisplay = 768;
  m.vsync_start = 771;
  m.vsync_end = 777;
  m.vtotal = 806;
  return m;
}

PrimaryPlane plane_for(uint8_t pipe, const DisplayMode& mode) {
  PrimaryPlane p;
  p.plane = pipe;
  p.pipe = pipe;
  p.format = PixelFormat::Xrgb8888;
  p.surface = 0x00100000;
  p.stride = static_cast<uint32_t>(mode.hdisplay) * 4;
  p.width = mode.hdisplay;
  p.height = mode.vdisplay;
  return p;
}

DpLinkConfig link_of(uint32_t lanes, uint32_t rate) {
  DpLinkConfig c;
  c.lanes = lanes;
  c.rate_khz = rate;
  return c;
}

size_t first_write(const RegisterModel& mmio, uint64_t offset, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~size_t{0};
}

size_t last_write(const RegisterModel& mmio, uint64_t offset) {
  const auto all = mmio.writes();
  size_t found = ~size_t{0};
  for (size_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset) found = i;
  return found;
}

size_t first_write_with(const RegisterModel& mmio, uint64_t offset, uint32_t bits, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && (all[i].value & bits) == bits) return i;
  return ~size_t{0};
}

// A minimal encoder for the plan tests.
class PlanEncoder final : public IModeSetEncoder {
 public:
  uint32_t outputs() const override { return kOutputHdmiB; }
  PllOutput pll_output() const override { return output; }
  Optional<DpLinkConfig> dp_link() const override {
    if (!dp) return {};
    return link;
  }
  DisplayStatus pre_enable(const EncoderContext&) override { return DisplayStatus::Ok; }
  DisplayStatus enable(const EncoderContext&) override { return DisplayStatus::Ok; }
  DisplayStatus disable(const EncoderContext&) override { return DisplayStatus::Ok; }
  DisplayStatus post_disable(const EncoderContext&) override { return DisplayStatus::Ok; }
  PllOutput output = PllOutput::Hdmi;
  bool dp = false;
  DpLinkConfig link;
};

}  // namespace

static void test_plan() {
  const Chip vlv = make_chip(Platform::Valleyview, Pch::None, true);
  const Chip chv = make_chip(Platform::Cherryview, Pch::None, true);
  PlanEncoder hdmi;
  VlvPipeRequest r;
  r.mode = hd();
  r.bpc = 8;
  PipePlanCheck why = PipePlanCheck::Ok;
  Optional<VlvPipePlan> plan = plan_vlv_pipe(vlv, r, hdmi, &why);
  CHECK(plan.has_value() && why == PipePlanCheck::Ok);
  if (plan.has_value()) {
    // The DPIO PLL reaches the TMDS clock (within the search's tolerance), DPLL is the reference-and-VCO value of the pipe.
    CHECK(plan->dividers.dot >= 148000 && plan->dividers.dot <= 149000 && plan->port_clock_khz == plan->dividers.dot);
    CHECK(plan->dpll.dpll == vlv_chv_dpll(Platform::Valleyview, 0, false) && plan->dpll.dpll_md == 0);
    CHECK(plan->transconf == reg::kTransconfBpc8 && !plan->has_mn && plan->lanes == 4 && !plan->fitter);
    CHECK(plan->watermark.active && plan->watermark.pixel_rate_khz == 148500 && plan->watermark.htotal == 2200 && !plan->watermark.primary.enabled);
  }
  // TRANSCONF: 6 bpc with dithering, interlace with sync shift, 10-bit gamma, limited range.
  VlvPipeRequest t = r;
  t.bpc = 6;
  t.dither = true;
  t.limited_range = true;
  t.gamma = GammaMode::Legacy10;
  t.mode.interlace = true;
  CHECK(vlv_transconf(t) == (reg::kTransconfBpc6 | reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp | reg::kTransconfInterlaceWSyncShift |
                             reg::kTransconfGammaModeMaskI9xx | reg::kTransconfColorRangeSelect));
  t.bpc = 10;
  CHECK((vlv_transconf(t) & reg::kTransconfDitherEn) == 0 && (vlv_transconf(t) & reg::kTransconfBpc10) == reg::kTransconfBpc10);
  // The pixel multiplier goes into DPLL_MD.
  VlvPipeRequest low = r;
  low.mode = xga();
  low.mode.clock_khz = 25000;
  low.pixel_multiplier = 2;
  plan = plan_vlv_pipe(vlv, low, hdmi);
  CHECK(plan.has_value() && plan->dpll.dpll_md == (1u << 8) && plan->dividers.dot >= 49500 && plan->dividers.dot <= 50500);
  // DisplayPort: the fixed dividers at the link rate, the M/N, the lanes.
  PlanEncoder dp;
  dp.output = PllOutput::DisplayPort;
  dp.dp = true;
  dp.link = link_of(2, 270000);
  plan = plan_vlv_pipe(vlv, r, dp, &why);
  CHECK(plan.has_value() && plan->has_mn && plan->lanes == 2 && plan->port_clock_khz == 270000);
  if (plan.has_value()) {
    const Optional<PllDividers> fixed = dp_fixed_pll(Platform::Valleyview, 270000, 100000);
    CHECK(fixed.has_value() && plan->dividers.m2 == fixed->m2 && plan->dividers.n == fixed->n && plan->dividers.dot == 270000);
    const Optional<LinkMN> mn = compute_link_mn(24, 2, 148500, 270000);
    CHECK(mn.has_value() && plan->mn.data_m == mn->data_m && plan->mn.link_n == mn->link_n);
  }
  // Cherryview pipe C, DisplayPort at 1.62 GHz with the fractional M2.
  r.pipe = 2;
  dp.link = link_of(4, 162000);
  plan = plan_vlv_pipe(chv, r, dp);
  CHECK(plan.has_value() && plan->dividers.m2 == 0x819999Au && plan->dpll.dpll == vlv_chv_dpll(Platform::Cherryview, 2, false));
  // A plane on the pipe, and the watermarks see it.
  r.pipe = 1;
  r.has_plane = true;
  r.plane = plane_for(1, r.mode);
  plan = plan_vlv_pipe(chv, r, hdmi);
  CHECK(plan.has_value() && plan->watermark.primary.enabled && plan->watermark.primary.width == 1920 && plan->watermark.primary.cpp == 4);

  // Refusals.
  r = VlvPipeRequest{};
  r.mode = hd();
  CHECK(!plan_vlv_pipe(make_chip(Platform::G45), r, hdmi, &why) && why == PipePlanCheck::WrongPlatform);
  r.pipe = 2;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::NoSuchPipe);
  r.pipe = 0;
  r.bpc = 12;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::BadBpc);
  r.bpc = 8;
  r.gamma = GammaMode::Precision10;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::GammaUnsupported);
  r.gamma = GammaMode::Legacy8;
  r.pixel_multiplier = 7;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::NoPll);
  r.pixel_multiplier = 1;
  for (PllOutput o : {PllOutput::Lvds, PllOutput::Sdvo, PllOutput::Dvo, PllOutput::Tv}) {
    PlanEncoder other;
    other.output = o;
    CHECK(!plan_vlv_pipe(vlv, r, other, &why) && why == PipePlanCheck::BadPort);
  }
  {
    // A DSI output gets no DPLL (its pipe runs from the DSI PLL of section 12.22) and takes no pixel multiplier.
    PlanEncoder dsi;
    dsi.output = PllOutput::Dsi;
    const Optional<VlvPipePlan> dsi_plan = plan_vlv_pipe(vlv, r, dsi, &why);
    CHECK(dsi_plan.has_value() && why == PipePlanCheck::Ok);
    if (dsi_plan.has_value()) CHECK(dsi_plan->dpll.dpll == 0 && dsi_plan->port_clock_khz == r.mode.clock_khz && dsi_plan->output == PllOutput::Dsi);
    r.pixel_multiplier = 2;
    CHECK(!plan_vlv_pipe(vlv, r, dsi, &why) && why == PipePlanCheck::NoPll);
    r.pixel_multiplier = 1;
  }
  dp.link = link_of(3, 270000);
  CHECK(!plan_vlv_pipe(vlv, r, dp, &why) && why == PipePlanCheck::BadLink);
  dp.link = link_of(1, 162000);   // 148.5 MHz * 24 bpp does not fit one lane at 1.62 GHz
  CHECK(!plan_vlv_pipe(vlv, r, dp, &why) && why == PipePlanCheck::BadLink);
  dp.link = link_of(4, 540000);
  CHECK(!plan_vlv_pipe(vlv, r, dp, &why) && why == PipePlanCheck::BadLink);
  r.cdclk_khz = 100000;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::ClockTooHigh);
  r.cdclk_khz = 0;
  r.has_plane = true;
  r.plane = plane_for(1, r.mode);   // plane B on pipe A
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::PlaneRefused);
  r.has_plane = false;
  r.mode.hdisplay = 0;
  CHECK(!plan_vlv_pipe(vlv, r, hdmi, &why) && why == PipePlanCheck::ModeInvalid);
}

// Valleyview HDMI on port B, pipe A: the whole enable and disable order.
static void test_vlv_hdmi() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  model(rig, 2);
  IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
  HdmiPortSettings settings;
  IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, settings, nullptr, nullptr);
  Recorder enc(rig.mmio, hdmi);
  VlvPipeRequest r;
  r.mode = hd();
  r.has_plane = true;
  r.plane = plane_for(0, r.mode);
  const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok && modeset.pipe_in_use(0) && modeset.plan(0) != nullptr);
  CHECK((enc.names() == std::vector<std::string>{"pre_pll_enable", "pre_enable", "enable"}));
  const uint32_t transconf = rig.io.address(reg::kTransconf, 0);
  const uint32_t dpll = rig.io.address(reg::kDpll, 0);
  const uint32_t hdmi_reg = rig.io.address(*hdmi_port_register(rig.chip, kPortB));
  const uint32_t dspcntr = rig.io.address(reg::kDspcntr, 0);
  const uint32_t msa = rig.io.address(reg::kVlvPipeMsaMisc, 0);
  const auto writes = rig.mmio.writes();
  // Step 1: TRANSCONF (without enable) and MSA misc = 0 before the PHY; step 2 before the PLL; step 3; step 4 (the port on) before
  // the transcoder is enabled; the plane after it.
  const size_t conf_first = first_write(rig.mmio, transconf);
  CHECK(conf_first != ~size_t{0} && (writes[conf_first].value & reg::kTransconfEnable) == 0 && writes[conf_first].value == plan->transconf);
  const size_t msa_write = first_write(rig.mmio, msa);
  CHECK(msa_write != ~size_t{0} && writes[msa_write].value == 0);
  const size_t pll_on = first_write_with(rig.mmio, dpll, reg::kDpllVcoEnable);
  const size_t port_on = first_write_with(rig.mmio, hdmi_reg, reg::kSdvoEnable);
  const size_t conf_on = first_write_with(rig.mmio, transconf, reg::kTransconfEnable);
  const size_t plane_on = first_write(rig.mmio, dspcntr);
  CHECK(msa_write < enc.at("pre_pll_enable") && enc.at("pre_pll_enable") <= pll_on);
  CHECK(pll_on < enc.at("pre_enable") && enc.at("pre_enable") <= port_on && port_on < conf_on && conf_on < plane_on);
  CHECK(plane_on < enc.at("enable"));
  // The PHY saw the pre-PLL lane reset of channel 0 and the HDMI levels.
  CHECK(rig.boxes.iosf(0x12, 0x8290) == kVlvHdmiSignalLevel.tx_dw4);
  CHECK((rig.mmio.peek(hdmi_reg) & reg::kSdvoEnable) != 0 && (rig.mmio.peek(transconf) & reg::kTransconfEnable) != 0);
  CHECK((rig.mmio.peek(dspcntr) & 0x80000000u) != 0);
  // Read back exactly as planned (section 7.8).
  PipeReadout readout;
  CHECK(read_pipe(rig.io, 0, ReadoutClocks{100000, 0, 0}, &readout) == DisplayStatus::Ok);
  CHECK(compare_readout(Platform::Valleyview, readout, vlv_expected_readout(rig.chip, *plan, enc.outputs())) == 0);
  // A second enable of the pipe is refused.
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::WrongState);

  // Disable: the port off before the transcoder stops, the PLL back to its reference-only value after.
  rig.mmio.clear_log();
  enc.calls.clear();
  CHECK(modeset.disable_pipe(0) == DisplayStatus::Ok && !modeset.pipe_in_use(0));
  CHECK((enc.names() == std::vector<std::string>{"disable", "post_disable", "post_pll_disable"}));
  const size_t port_off = first_write(rig.mmio, hdmi_reg);
  const size_t conf_off = first_write(rig.mmio, transconf);
  const size_t pll_off = last_write(rig.mmio, dpll);
  CHECK(port_off < conf_off && conf_off < pll_off);
  CHECK((rig.mmio.peek(transconf) & (reg::kTransconfEnable | reg::kTransconfStateEnable)) == 0);
  CHECK(rig.mmio.peek(dpll) == (reg::kDpllIntegratedRefClkVlv | reg::kDpllRefClkEnableVlv | reg::kDpllVgaModeDis));
  CHECK((rig.mmio.peek(dspcntr) & 0x80000000u) == 0);
  // The PHY lanes back in reset (PCS_DW1 = 0x00E00060).
  CHECK(rig.boxes.iosf(0x12, 0x8204) == 0x00E00060u);
  CHECK(modeset.disable_pipe(0) == DisplayStatus::WrongState);
}

// Cherryview DisplayPort port B on pipe B: blending, M/N in the transcoder, common lane 2 override, training after the transcoder.
static void test_chv_dp() {
  Rig rig(Platform::Cherryview, Pch::None, true);
  model(rig, 3);
  FakeDpSink sink;
  sink.set_caps(0x12, 0x0A, 4, true, false);
  IntelDisplayLegacyDpPort port(rig.io, kPortB);
  DpPortSettings settings;
  settings.enhanced_framing = true;
  IntelDisplayLegacyDpEncoder dp(rig.io, port, kPortB, sink, sink.caps(), link_of(4, 270000), DpPanel{}, settings);
  Recorder enc(rig.mmio, dp);
  VlvPipeRequest r;
  r.pipe = kPipeB;
  r.mode = hd();
  const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  ChvPhyControl control;
  ChvDpllMdShadow shadow;
  // Without the PHY copies: refused before anything is written.
  {
    IntelDisplayLegacyVlvModeSet bare(rig.io, VlvModeSetConfig{});
    const size_t before = rig.mmio.write_count();
    CHECK(bare.enable_pipe(*plan, enc) == DisplayStatus::InvalidArgument && rig.mmio.write_count() == before);
  }
  VlvModeSetConfig config;
  config.chv_phy = &control;
  config.chv_dpll_md = &shadow;
  IntelDisplayLegacyVlvModeSet modeset(rig.io, config);
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  CHECK(dp.outcome().trained());
  // Pipe B blending legacy, canvas 0; M/N in PIPE_DATA_M1 of transcoder B.
  CHECK(first_write(rig.mmio, rig.io.address(reg::kChvBlend, kPipeB)) != ~size_t{0} && rig.mmio.peek(rig.io.address(reg::kChvBlend, kPipeB)) == 0);
  CHECK(first_write(rig.mmio, rig.io.address(reg::kChvCanvas, kPipeB)) != ~size_t{0});
  CHECK(rig.mmio.peek(rig.io.address(reg::kPipeDataM1, kPipeB)) == data_m_register(plan->mn));
  CHECK(rig.mmio.peek(rig.io.address(reg::kPipeLinkN1, kPipeB)) == plan->mn.link_n);
  // The DP port comes on only after the transcoder (training in the encoder's enable, section 12.6).
  const uint32_t dp_reg = rig.io.address(*dp_port_register(rig.chip, kPortB));
  const size_t conf_on = first_write_with(rig.mmio, rig.io.address(reg::kTransconf, kPipeB), reg::kTransconfEnable);
  const size_t port_on = first_write_with(rig.mmio, dp_reg, reg::kDpPortEn);
  CHECK(conf_on < port_on && (rig.mmio.peek(dp_reg) & reg::kDpPortEn) != 0);
  // Pipe B on channel 0 took the common lane 2 override; the DPLL_MD copy holds the value written.
  CHECK(control.value() != 0 && shadow.value(kPipeB) == plan->dpll.dpll_md);
  const uint32_t taken = control.value();

  CHECK(modeset.disable_pipe(kPipeB) == DisplayStatus::Ok);
  // The override went back; the PLL is at its reference-only value; the port is off.
  CHECK(control.value() != taken);
  CHECK(rig.mmio.peek(rig.io.address(reg::kDpll, kPipeB)) ==
        (reg::kDpllSscRefClkChv | reg::kDpllRefClkEnableVlv | reg::kDpllVgaModeDis | reg::kDpllIntegratedCriClkVlv));
  CHECK((rig.mmio.peek(dp_reg) & reg::kDpPortEn) == 0);
}

// Failure paths.
static void test_failures() {
  {  // The PLL never locks: Timeout, the PHY post steps run, the transcoder never enabled, the pipe free.
    Rig rig(Platform::Valleyview, Pch::None, true);
    bool nolock = true;
    model(rig, 2, &nolock);
    IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
    IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
    Recorder enc(rig.mmio, hdmi);
    VlvPipeRequest r;
    r.mode = hd();
    const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
    CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Timeout && !modeset.pipe_in_use(0));
    CHECK((enc.names() == std::vector<std::string>{"pre_pll_enable", "post_disable", "post_pll_disable"}));
    CHECK(first_write_with(rig.mmio, rig.io.address(reg::kTransconf, 0), reg::kTransconfEnable) == ~size_t{0});
    CHECK((rig.mmio.peek(rig.io.address(reg::kDpll, 0)) & reg::kDpllVcoEnable) == 0);
    // It locks the next time: the same pipe can be lit.
    nolock = false;
    CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  }
  {  // Training fails: the whole disable runs and the pipe is free; the transcoder is off again.
    Rig rig(Platform::Valleyview, Pch::None, true);
    model(rig, 2);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x0A, 2, false, false);
    sink.never_lock = true;
    IntelDisplayLegacyDpPort port(rig.io, kPortC);
    IntelDisplayLegacyDpEncoder dp(rig.io, port, kPortC, sink, sink.caps(), link_of(2, 270000), DpPanel{}, DpPortSettings{});
    Recorder enc(rig.mmio, dp);
    VlvPipeRequest r;
    r.pipe = kPipeB;
    r.mode = hd();
    const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
    CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::LinkFailed && !modeset.pipe_in_use(kPipeB));
    CHECK((enc.names() == std::vector<std::string>{"pre_pll_enable", "pre_enable", "enable", "disable", "post_disable", "post_pll_disable"}));
    CHECK((rig.mmio.peek(rig.io.address(reg::kTransconf, kPipeB)) & reg::kTransconfEnable) == 0);
    CHECK((rig.mmio.peek(rig.io.address(reg::kDpll, kPipeB)) & reg::kDpllVcoEnable) == 0);
  }
  {  // A pipe the firmware still runs is refused without a write; a wrong platform; a bad pipe.
    Rig rig(Platform::Valleyview, Pch::None, true);
    model(rig, 2);
    rig.mmio.poke(rig.io.address(reg::kTransconf, 0), reg::kTransconfEnable);
    IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
    IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
    VlvPipeRequest r;
    r.mode = hd();
    const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, hdmi);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
    const size_t before = rig.mmio.write_count();
    CHECK(modeset.enable_pipe(*plan, hdmi) == DisplayStatus::WrongState && rig.mmio.write_count() == before);
    CHECK(modeset.disable_pipe(2) == DisplayStatus::InvalidArgument && modeset.disable_pipe(1) == DisplayStatus::WrongState);
    Rig g45(Platform::G45);
    IntelDisplayLegacyVlvModeSet wrong(g45.io, VlvModeSetConfig{});
    CHECK(wrong.enable_pipe(*plan, hdmi) == DisplayStatus::WrongPlatform && wrong.disable_pipe(0) == DisplayStatus::WrongPlatform);
    CHECK(wrong.update_watermarks() == DisplayStatus::WrongPlatform);
  }
  {  // Watermarks that do not fit (a plane far wider than the FIFO can feed at this clock): refused before any write.
    Rig rig(Platform::Valleyview, Pch::None, true);
    model(rig, 2);
    IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
    IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
    VlvPipeRequest r;
    r.mode = hd();
    Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, hdmi);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    VlvPipePlan big = *plan;
    big.watermark.pixel_rate_khz = 2000000;
    big.watermark.htotal = 2000;
    big.watermark.primary.enabled = true;
    big.watermark.primary.width = 8192;
    big.watermark.primary.cpp = 8;
    const Optional<VlvWatermarks> wm = compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(&big.watermark, 1));
    CHECK(wm.has_value() && wm->overflow);
    IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
    const size_t before = rig.mmio.write_count();
    CHECK(modeset.enable_pipe(big, hdmi) == DisplayStatus::InvalidArgument && rig.mmio.write_count() == before);
    // A normal pipe, then sprites that do not fit: refused and the old plane state kept.
    CHECK(modeset.enable_pipe(*plan, hdmi) == DisplayStatus::Ok);
    VlvPlane huge;
    huge.enabled = true;
    huge.width = 8192;
    huge.cpp = 8;
    VlvPlane none;
    VlvPipe with_sprites = plan->watermark;
    with_sprites.sprite0 = with_sprites.sprite1 = huge;
    const Optional<VlvWatermarks> sprites = compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(&with_sprites, 1));
    CHECK(sprites.has_value());
    const bool overflows = sprites.has_value() && sprites->overflow;
    const size_t writes_before = rig.mmio.write_count();
    const DisplayStatus sprite_status = modeset.set_plane_watermark_state(0, huge, huge, none);
    CHECK(sprite_status == (overflows ? DisplayStatus::InvalidArgument : DisplayStatus::Ok));
    if (overflows) CHECK(rig.mmio.write_count() == writes_before);
    VlvPlane cursor;
    cursor.enabled = true;
    cursor.width = 64;
    CHECK(modeset.set_plane_watermark_state(0, none, none, cursor) == DisplayStatus::Ok);
    CHECK(modeset.set_plane_watermark_state(3, none, none, cursor) == DisplayStatus::InvalidArgument);
    CHECK(modeset.update_watermarks() == DisplayStatus::Ok);
  }
}

// Fastboot: a pipe that matches the plan is adopted without touching the transcoder or the PLL; one that does not is switched off
// (its port by the enable bit, the PHY lanes reset) and the plan is set.
static void test_takeover() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  model(rig, 2);
  IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
  IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
  VlvPipeRequest r;
  r.mode = hd();
  r.has_plane = true;
  r.plane = plane_for(0, r.mode);
  const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, hdmi);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  {  // "The firmware" lights the pipe with the same plan.
    IntelDisplayLegacyVlvModeSet firmware(rig.io, VlvModeSetConfig{});
    CHECK(firmware.enable_pipe(*plan, hdmi) == DisplayStatus::Ok);
  }
  const uint32_t transconf = rig.io.address(reg::kTransconf, 0);
  const uint32_t dpll = rig.io.address(reg::kDpll, 0);
  rig.mmio.clear_log();
  IntelDisplayLegacyHdmiPort port2(rig.io, kPortB);
  IntelDisplayLegacyHdmiEncoder hdmi2(rig.io, port2, kPortB, HdmiPortSettings{}, nullptr, nullptr);
  IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
  TakeoverResult result;
  CHECK(modeset.take_over(*plan, hdmi2, ReadoutClocks{100000, 0, 0}, &result) == DisplayStatus::Ok);
  CHECK(result.adopted && result.mismatch == 0 && result.firmware_active && modeset.pipe_in_use(0));
  CHECK(rig.mmio.writes_to(transconf).empty() && rig.mmio.writes_to(dpll).empty());
  CHECK(modeset.take_over(*plan, hdmi2, ReadoutClocks{100000, 0, 0}) == DisplayStatus::WrongState);

  // A second machine whose firmware runs another mode: switched off and set again.
  Rig other(Platform::Valleyview, Pch::None, true);
  model(other, 2);
  IntelDisplayLegacyHdmiPort fw_port(other.io, kPortB);
  IntelDisplayLegacyHdmiEncoder fw_hdmi(other.io, fw_port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
  VlvPipeRequest fw_request = r;
  fw_request.mode = xga();
  fw_request.plane = plane_for(0, fw_request.mode);
  const Optional<VlvPipePlan> fw_plan = plan_vlv_pipe(other.chip, fw_request, fw_hdmi);
  CHECK(fw_plan.has_value());
  if (!fw_plan.has_value()) return;
  {
    IntelDisplayLegacyVlvModeSet firmware(other.io, VlvModeSetConfig{});
    CHECK(firmware.enable_pipe(*fw_plan, fw_hdmi) == DisplayStatus::Ok);
  }
  other.mmio.clear_log();
  IntelDisplayLegacyHdmiPort new_port(other.io, kPortB);
  IntelDisplayLegacyHdmiEncoder new_hdmi(other.io, new_port, kPortB, HdmiPortSettings{}, nullptr, nullptr);
  IntelDisplayLegacyVlvModeSet modeset2(other.io, VlvModeSetConfig{});
  const uint32_t hdmi_reg = other.io.address(*hdmi_port_register(other.chip, kPortB));
  CHECK(modeset2.take_over(*plan, new_hdmi, ReadoutClocks{100000, 0, 0}, &result) == DisplayStatus::Ok);
  CHECK(!result.adopted && (result.mismatch & kMismatchTimings) != 0 && result.firmware_active);
  // The port went off before the transcoder stopped, the PLL was switched off, then everything came on with the new mode.
  const auto w = other.mmio.writes();
  const size_t port_off = first_write(other.mmio, hdmi_reg);
  const size_t conf_off = first_write(other.mmio, other.io.address(reg::kTransconf, 0));
  CHECK(port_off != ~size_t{0} && (w[port_off].value & reg::kSdvoEnable) == 0 && port_off < conf_off);
  CHECK((w[conf_off].value & reg::kTransconfEnable) == 0);
  PipeReadout readout;
  CHECK(read_pipe(other.io, 0, ReadoutClocks{100000, 0, 0}, &readout) == DisplayStatus::Ok);
  CHECK(compare_readout(Platform::Valleyview, readout, vlv_expected_readout(other.chip, *plan, new_hdmi.outputs())) == 0);
}

// The pipe lifecycle across a loss of display state (sections 15.6, 15.7) with the real Valleyview HDMI encoder: suspend runs the whole
// disable and keeps the pipe; resume reads the power state and runs the whole enable again; forget runs the encoder steps (the PHY
// lanes back in reset) without a TRANSCONF or DPLL write; the platform rule.
static void test_lifecycle() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  model(rig, 2);
  IntelDisplayLegacyHdmiPort port(rig.io, kPortB);
  HdmiPortSettings settings;
  IntelDisplayLegacyHdmiEncoder hdmi(rig.io, port, kPortB, settings, nullptr, nullptr);
  Recorder enc(rig.mmio, hdmi);
  VlvPipeRequest r;
  r.mode = hd();
  const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  const uint32_t transconf = rig.io.address(reg::kTransconf, 0);
  const uint32_t dpll = rig.io.address(reg::kDpll, 0);
  CHECK(modeset.suspend_pipes() == DisplayStatus::Ok && !modeset.pipe_in_use(0) && modeset.kept_pipes() == 1);
  CHECK((rig.mmio.peek(transconf) & reg::kTransconfEnable) == 0);
  CHECK((enc.names() == std::vector<std::string>{"pre_pll_enable", "pre_enable", "enable", "disable", "post_disable", "post_pll_disable"}));
  CHECK(modeset.resume_pipes({}) == DisplayStatus::Ok && modeset.pipe_in_use(0) && modeset.kept_pipes() == 0);
  CHECK((rig.mmio.peek(transconf) & reg::kTransconfEnable) != 0 && (rig.mmio.peek(dpll) & reg::kDpllVcoEnable) != 0);
  CHECK(enc.at("pre_pll_enable", 1) != ~size_t{0} && enc.at("enable", 1) != ~size_t{0});

  const size_t conf_writes = rig.mmio.writes_to(transconf).size(), dpll_writes = rig.mmio.writes_to(dpll).size();
  CHECK(modeset.forget_pipes() == DisplayStatus::Ok && !modeset.pipe_in_use(0) && modeset.kept_pipes() == 1);
  CHECK(rig.mmio.writes_to(transconf).size() == conf_writes && rig.mmio.writes_to(dpll).size() == dpll_writes);
  CHECK(enc.names().back() == "post_pll_disable");
  CHECK(rig.boxes.iosf(0x12, 0x8204) == 0x00E00060u);   // the encoder's PHY step put the lanes back in reset
  rig.mmio.reset();
  CHECK(modeset.resume_pipes({}) == DisplayStatus::Ok && modeset.pipe_in_use(0));
  CHECK((rig.mmio.peek(transconf) & reg::kTransconfEnable) != 0);

  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  IntelDisplayLegacyVlvModeSet wrong(ivb.io, VlvModeSetConfig{});
  CHECK(wrong.suspend_pipes() == DisplayStatus::WrongPlatform && wrong.forget_pipes() == DisplayStatus::WrongPlatform &&
        wrong.resume_pipes({}) == DisplayStatus::WrongPlatform);
}

int main() {
  test_plan();
  test_vlv_hdmi();
  test_chv_dp();
  test_failures();
  test_takeover();
  test_lifecycle();
  if (g_failed == 0) printf("IntelDisplayLegacyVlvModeSetTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
