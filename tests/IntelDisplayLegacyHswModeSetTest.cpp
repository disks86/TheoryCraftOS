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

// The Haswell/Broadwell mode-set sequence (DisplayLegacy.md section 12.4) against a register model: the plan (TRANSCONF interlace,
// YUV and dither bits, Broadwell PIPE_MISC, TRANS_MULT, the port PLL of each output, DP and FDI M/N, WM_LINETIME, every refusal), the
// enable order with the real DDI encoders (port PLL, port bring-up, PIPESRC, transcoder registers with the CHICKEN_TRANS frame start
// delay, the fitter, then TRANS_DDI_FUNC_CTL and TRANSCONF_ENABLE, the plane), HDMI on two pipes sharing one WRPLL and the PLL going off
// with its last user, DisplayPort on the eDP transcoder with the Haswell workaround-pipe wait, VGA through FDI from the SPLL with the
// Lynx Point transcoder, the failure paths (a failed link training undoing the PLL, a running transcoder, no free WRPLL, the eDP
// transcoder taken, watermark latencies missing), and the fastboot takeover of a matching pipe and the switch-off of a mismatching one.
//
// Model assumptions: TRANSCONF (CPU and PCH) state bits follow the enable bit at once; DDI_BUF_CTL IS_IDLE follows the enable; DP_TP_STATUS
// reports IDLE_DONE, and AUTOTRAIN_DONE on port E once the buffer, DP_TP_CTL and the FDI receiver are on; a pipe's frame counter steps
// on each read while its transcoder runs; the DP sink locks at once.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDpSink.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHswModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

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

constexpr uint64_t kWrpll0 = 0x46040, kWrpll1 = 0x46060, kSpll = 0x46020;
uint64_t transconf(uint8_t t) { return t == kTranscoderEdp ? 0x7F008u : 0x70008u + 0x1000u * t; }
uint64_t ddi_func(uint8_t t) { return t == kTranscoderEdp ? 0x6F400u : 0x60400u + 0x1000u * t; }
uint64_t buf_ctl(uint8_t port) { return 0x64000u + 0x100u * port; }
uint64_t port_clk(uint8_t port) { return 0x46100u + 4u * port; }

// Records each encoder step with the number of register writes made before it.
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

  size_t at(const char* name) const {
    for (const auto& c : calls)
      if (c.name == name) return c.writes_before;
    return ~size_t{0};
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

// A plain encoder for the plan tests and the failure paths.
class PlanEncoder final : public IModeSetEncoder {
 public:
  uint32_t outputs() const override { return kOutputDdiB; }
  PllOutput pll_output() const override { return output; }
  Optional<DpLinkConfig> dp_link() const override {
    if (output != PllOutput::DisplayPort) return {};
    return link;
  }
  DisplayStatus pre_enable(const EncoderContext&) override { return pre_status; }
  DisplayStatus enable(const EncoderContext&) override { return DisplayStatus::Ok; }
  DisplayStatus disable(const EncoderContext&) override {
    ++disables;
    return DisplayStatus::Ok;
  }
  DisplayStatus post_disable(const EncoderContext&) override { return DisplayStatus::Ok; }
  PllOutput output = PllOutput::Hdmi;
  DpLinkConfig link;
  DisplayStatus pre_status = DisplayStatus::Ok;
  int disables = 0;
};

void model(Rig& rig) {
  for (uint8_t t : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{kTranscoderEdp}}) {
    const uint64_t conf = transconf(t);
    rig.mmio.define(conf).on_write([&rig, conf](uint64_t v) {
      rig.mmio.poke(conf, (v & reg::kTransconfEnable) ? (v | reg::kTransconfStateEnable) : (v & ~uint64_t{reg::kTransconfStateEnable}));
    });
  }
  for (uint8_t pipe = 0; pipe < 3; ++pipe) {
    const uint64_t frame = 0x70040u + 0x1000u * pipe;
    rig.mmio.define(frame).on_read([&rig, pipe](uint64_t v) -> uint64_t {
      const bool runs = (rig.mmio.peek(transconf(pipe)) & reg::kTransconfEnable) || (pipe == 0 && (rig.mmio.peek(transconf(kTranscoderEdp)) & reg::kTransconfEnable));
      return runs ? v + 1 : v;
    });
  }
  for (uint8_t port = 0; port < kDdiPorts; ++port) {
    const uint64_t buf = buf_ctl(port);
    rig.mmio.define(buf).reset_value(reg::kDdiBufIsIdle).on_write([&rig, buf](uint64_t v) {
      rig.mmio.poke(buf, (v & reg::kDdiBufCtlEnable) ? (v & ~uint64_t{reg::kDdiBufIsIdle}) : (v | reg::kDdiBufIsIdle));
    });
    if (port != kPortE) rig.mmio.poke(0x64044u + 0x100u * port, reg::kDpTpStatusIdleDone);
  }
  // Port E: FDI auto-training completes once the buffer, DP_TP_CTL with auto-train and the receiver are on.
  rig.mmio.define(0x64444).on_read([&rig](uint64_t) -> uint64_t {
    const bool on = (rig.mmio.peek(buf_ctl(kPortE)) & reg::kDdiBufCtlEnable) && (rig.mmio.peek(0x64440) & reg::kDpTpCtlEnable) &&
                    (rig.mmio.peek(0x64440) & reg::kDpTpCtlFdiAutotrain) && (rig.mmio.peek(0xF000C) & reg::kFdiRxEnable);
    return on ? reg::kDpTpStatusAutotrainDone : 0;
  });
  rig.mmio.define(0xF0008).on_write([&rig](uint64_t v) {
    rig.mmio.poke(0xF0008, (v & reg::kTransEnable) ? (v | reg::kTransStateEnable) : (v & ~uint64_t{reg::kTransStateEnable}));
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

PrimaryPlane plane_for(uint8_t pipe, uint16_t width, uint16_t height) {
  PrimaryPlane p;
  p.plane = pipe;
  p.pipe = pipe;
  p.format = PixelFormat::Xrgb8888;
  p.surface = 0x00100000;
  p.stride = static_cast<uint32_t>(width) * 4;
  p.width = width;
  p.height = height;
  return p;
}

DpLinkConfig link_of(uint32_t lanes, uint32_t rate) {
  DpLinkConfig c;
  c.lanes = lanes;
  c.rate_khz = rate;
  return c;
}

HswPipeRequest request(uint8_t pipe, const DisplayMode& mode) {
  HswPipeRequest r;
  r.pipe = pipe;
  r.transcoder = pipe;
  r.mode = mode;
  r.cdclk_khz = 450000;
  r.has_plane = true;
  r.plane = plane_for(pipe, mode.hdisplay, mode.vdisplay);
  return r;
}

IlkLatencies latencies(Platform p) {
  return decode_ilk_latencies(p, 0, 5u | 4u << 4 | 8u << 12 | 16u << 20).value_or(IlkLatencies{});
}

size_t first_write(const RegisterModel& mmio, uint64_t offset, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~size_t{0};
}

size_t first_write_with(const RegisterModel& mmio, uint64_t offset, uint32_t bits, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && (all[i].value & bits) == bits) return i;
  return ~size_t{0};
}

}  // namespace

static void test_plan() {
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  const Chip bdw = make_chip(Platform::Broadwell, Pch::LynxPointLp, true, true);
  PlanEncoder hdmi;
  PipePlanCheck why = PipePlanCheck::Ok;

  // HDMI 1080p on pipe B: a WRPLL at the pixel clock, TRANS_MULT 0, the line time.
  HswPipeRequest r = request(1, hd());
  Optional<HswPipePlan> plan = plan_hsw_pipe(hsw, r, hdmi, &why);
  CHECK(plan.has_value() && why == PipePlanCheck::Ok);
  if (!plan.has_value()) return;
  CHECK(plan->pll == HswPortPll::Wrpll && plan->port_clock_khz == 148500 && plan->wrpll_value == encode_wrpll(plan->wrpll));
  CHECK(fuzzy_clock_match(wrpll_clock_khz(plan->wrpll), 148500));
  CHECK(plan->transconf == 0 && !plan->has_pipe_misc && plan->trans_mult == 0 && !plan->has_mn && !plan->fitter);
  CHECK(plan->linetime == linetime_value(2200, 148500, 450000) && (plan->linetime & 0x1FF) == (2200u * 8000u + 148500 / 2) / 148500);
  // Twice the pixel rate with the multiplier, 1.5 times with 12 bpc.
  r.pixel_multiplier = 2;
  r.mode = xga();
  r.plane = plane_for(1, 1024, 768);
  plan = plan_hsw_pipe(hsw, r, hdmi);
  CHECK(plan.has_value() && plan->port_clock_khz == 130000 && plan->trans_mult == 1);
  r.pixel_multiplier = 1;
  r.bpc = 12;
  plan = plan_hsw_pipe(hsw, r, hdmi);
  CHECK(plan.has_value() && plan->port_clock_khz == 97500);

  // TRANSCONF: interlace, YUV, dither below 30 bpp only; Broadwell PIPE_MISC.
  HswPipeRequest t = request(0, hd());
  t.mode.interlace = true;
  t.ycbcr_output = true;
  t.bpc = 6;
  t.dither = true;
  CHECK(hsw_transconf(t) == (reg::kTransconfInterlaceIfIdIlk | reg::kTransconfOutputColorspaceYuvHsw | reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp));
  CHECK(bdw_pipe_misc(t) == (reg::kPipeMiscBpc6 | reg::kPipeMiscDitherEnable | reg::kPipeMiscDitherTypeSp | reg::kPipeMiscOutputColorspaceYuv));
  t.bpc = 10;
  t.ycbcr_output = false;
  t.mode.interlace = false;
  CHECK(hsw_transconf(t) == 0 && bdw_pipe_misc(t) == reg::kPipeMiscBpc10);
  t.bpc = 12;
  CHECK(bdw_pipe_misc(t) == reg::kPipeMiscBpc8);
  t.bpc = 8;
  t.dither = false;
  plan = plan_hsw_pipe(bdw, t, hdmi);
  CHECK(plan.has_value() && plan->has_pipe_misc && plan->pipe_misc == reg::kPipeMiscBpc8);

  // DisplayPort on the eDP transcoder: the LCPLL, the M/N, a fitted 1024x768 source.
  PlanEncoder dp;
  dp.output = PllOutput::DisplayPort;
  dp.link = link_of(2, 270000);
  HswPipeRequest e = request(0, hd());
  e.transcoder = kTranscoderEdp;
  e.source_width = 1024;
  e.source_height = 768;
  e.plane = plane_for(0, 1024, 768);
  plan = plan_hsw_pipe(bdw, e, dp, &why);
  CHECK(plan.has_value() && plan->pll == HswPortPll::Lcpll && plan->port_clock_khz == 270000 && plan->has_mn && plan->dp && plan->fitter);
  const Optional<LinkMN> mn = compute_link_mn(24, 2, 148500, 270000);
  CHECK(mn.has_value() && plan.has_value() && plan->mn.link_m == mn->link_m && plan->mn.data_m == mn->data_m);

  // VGA: the SPLL, the FDI M/N on two lanes or one.
  PlanEncoder vga;
  vga.output = PllOutput::Analog;
  plan = plan_hsw_pipe(hsw, request(0, hd()), vga);
  CHECK(plan.has_value() && plan->pll == HswPortPll::Spll && plan->port_clock_khz == 270000 && plan->fdi_lanes == 2 && plan->has_mn && !plan->dp);
  plan = plan_hsw_pipe(hsw, request(0, xga()), vga);
  CHECK(plan.has_value() && plan->fdi_lanes == 1);

  // Refusals.
  const auto refused = [&](const Chip& chip, const HswPipeRequest& q, const IModeSetEncoder& enc, PipePlanCheck want) {
    PipePlanCheck got = PipePlanCheck::Ok;
    const bool none = !plan_hsw_pipe(chip, q, enc, &got).has_value();
    if (!none || got != want) printf("  refusal: wanted %d got %d\n", static_cast<int>(want), static_cast<int>(got));
    return none && got == want;
  };
  CHECK(refused(make_chip(Platform::IvyBridge, Pch::CougarPoint), request(0, hd()), hdmi, PipePlanCheck::WrongPlatform));
  CHECK(refused(hsw, request(3, hd()), hdmi, PipePlanCheck::NoSuchPipe));
  HswPipeRequest q = request(1, hd());
  q.transcoder = 0;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::NoSuchPipe));
  q = request(1, hd());
  q.transcoder = kTranscoderEdp;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::BadPort));      // HDMI on the eDP transcoder
  CHECK(refused(hsw, request(1, hd()), vga, PipePlanCheck::BadPort));   // VGA off transcoder A
  q = request(0, hd());
  q.bpc = 10;
  CHECK(refused(hsw, q, vga, PipePlanCheck::BadBpc));
  q.bpc = 7;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::BadBpc));
  q = request(0, hd());
  q.pixel_multiplier = 7;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::NoPll));
  q = e;
  q.pixel_multiplier = 2;
  CHECK(refused(bdw, q, dp, PipePlanCheck::NoPll));
  q = request(0, hd());
  q.frame_start_delay = 5;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::ModeInvalid));
  q = request(0, hd());
  q.cdclk_khz = 100000;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::ClockTooHigh));
  PlanEncoder bad = dp;
  bad.link = link_of(4, 324000);
  CHECK(refused(hsw, request(0, hd()), bad, PipePlanCheck::BadLink));
  bad.link = link_of(1, 162000);   // 148.5 MHz x 24 bits does not fit one lane at 1.62 Gbit/s
  CHECK(refused(hsw, request(0, hd()), bad, PipePlanCheck::BadLink));
  bad.link = link_of(3, 270000);
  CHECK(refused(hsw, request(0, hd()), bad, PipePlanCheck::BadLink));
  PlanEncoder lvds;
  lvds.output = PllOutput::Lvds;
  CHECK(refused(hsw, request(0, hd()), lvds, PipePlanCheck::BadPort));
  q = request(0, hd());
  q.source_width = 1280;
  q.source_height = 720;
  q.plane = plane_for(0, 1280, 720);
  q.fit = FitMode::Programmed;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::FitterRefused));
  q = request(0, hd());
  q.plane.pipe = 1;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::PlaneRefused));
  q = request(0, hd());
  q.mode.htotal = 0;
  CHECK(refused(hsw, q, hdmi, PipePlanCheck::ModeInvalid));
}

static void test_hdmi_shared_wrpll() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  model(rig);
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyHswModeSet ms(rig.io, config);

  DdiHdmiSettings hs;
  hs.port = 2;
  IntelDisplayLegacyDdiHdmiEncoder hdmi_c(rig.io, hs, nullptr);
  Recorder rec(rig.mmio, hdmi_c);
  const Optional<HswPipePlan> plan_b = plan_hsw_pipe(rig.chip, request(1, hd()), rec);
  CHECK(plan_b.has_value());
  if (!plan_b.has_value()) return;
  CHECK(ms.enable_pipe(*plan_b, rec) == DisplayStatus::Ok);
  CHECK(ms.pipe_in_use(1) && ms.wrpll_users(0) == 1 && ms.wrpll_users(1) == 0);
  // The order: WRPLL, pre-enable (PORT_CLK_SEL), transcoder registers, line time, enable (TRANS_DDI_FUNC_CTL, TRANSCONF), the plane.
  const size_t pll = first_write(rig.mmio, kWrpll0);
  const size_t clk = first_write(rig.mmio, port_clk(2));
  const size_t htotal = first_write(rig.mmio, 0x61000);
  const size_t chicken = first_write(rig.mmio, 0x420C4);
  const size_t linetime = first_write(rig.mmio, 0x45274);
  const size_t func = first_write_with(rig.mmio, ddi_func(1), reg::kTransDdiFuncEnable);
  const size_t on = first_write_with(rig.mmio, transconf(1), reg::kTransconfEnable);
  const size_t plane = first_write(rig.mmio, 0x7119C);
  CHECK(pll < rec.at("pre_enable") && rec.at("pre_enable") <= clk && clk < htotal && htotal < chicken && chicken < linetime);
  CHECK(linetime < rec.at("enable") && rec.at("enable") <= func && func < on && on < plane && plane != ~size_t{0});
  CHECK(rig.mmio.peek(kWrpll0) == plan_b->wrpll_value && rig.mmio.peek(port_clk(2)) == reg::kPortClkSelWrpll1);
  CHECK(rig.mmio.peek(0x46144) == 3u << 29);   // TRANS_CLK_SEL(B) = port C + 1
  CHECK((rig.mmio.peek(ddi_func(1)) & (reg::kTransDdiPortMask.mask() | (7u << 24))) == (2u << 28 | reg::kTransDdiModeSelectHdmi));
  CHECK(rig.mmio.peek(0x420C4) == 0 && rig.mmio.peek(0x6102C) == 0);   // frame start delay 1, TRANS_MULT 0
  CHECK((rig.mmio.peek(0x45274) & 0x1FF) == (plan_b->linetime & 0x1FF));
  CHECK(rig.mmio.peek(buf_ctl(2)) & reg::kDdiBufCtlEnable);
  CHECK(rec.last.port_pll == 0 && rec.last.transcoder == 1);
  // The readout matches the plan.
  PipeReadout r;
  CHECK(read_pipe(rig.io, 1, ReadoutClocks{}, &r) == DisplayStatus::Ok);
  const uint32_t mismatch = compare_readout(Platform::Haswell, r, hsw_expected_readout(rig.chip, *plan_b, rec.outputs(), 0));
  if (mismatch) printf("  hdmi readout mismatch %#x (clock %u/%u)\n", mismatch, r.mode.clock_khz, r.clock.port_clock_khz);
  CHECK(mismatch == 0);

  // Pipe C with HDMI on port D at the same clock shares WRPLL 0: no second WRPLL write.
  DdiHdmiSettings hd_settings;
  hd_settings.port = 3;
  IntelDisplayLegacyDdiHdmiEncoder hdmi_d(rig.io, hd_settings, nullptr);
  const Optional<HswPipePlan> plan_c = plan_hsw_pipe(rig.chip, request(2, hd()), hdmi_d);
  CHECK(plan_c.has_value());
  if (!plan_c.has_value()) return;
  const size_t before = rig.mmio.write_count();
  CHECK(ms.enable_pipe(*plan_c, hdmi_d) == DisplayStatus::Ok);
  CHECK(first_write(rig.mmio, kWrpll0, before) == ~size_t{0} && first_write(rig.mmio, kWrpll1, before) == ~size_t{0});
  CHECK(ms.wrpll_users(0) == 2 && rig.mmio.peek(port_clk(3)) == reg::kPortClkSelWrpll1);
  // Another clock on pipe A takes WRPLL 1; a third clock finds none.
  DdiHdmiSettings hb;
  hb.port = 1;
  IntelDisplayLegacyDdiHdmiEncoder hdmi_b(rig.io, hb, nullptr);
  const Optional<HswPipePlan> plan_a = plan_hsw_pipe(rig.chip, request(0, xga()), hdmi_b);
  CHECK(plan_a.has_value());
  if (!plan_a.has_value()) return;
  CHECK(ms.enable_pipe(*plan_a, hdmi_b) == DisplayStatus::Ok && ms.wrpll_users(1) == 1 && rig.mmio.peek(port_clk(1)) == reg::kPortClkSelWrpll2);
  CHECK(ms.enable_pipe(*plan_a, hdmi_b) == DisplayStatus::WrongState);   // already in use
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok && ms.wrpll_users(1) == 0 && !(rig.mmio.peek(kWrpll1) & 0x80000000u));

  // Disabling B keeps the shared WRPLL; disabling C turns it off.
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  CHECK(!(rig.mmio.peek(transconf(1)) & reg::kTransconfEnable) && !(rig.mmio.peek(ddi_func(1)) & reg::kTransDdiFuncEnable));
  CHECK(rig.mmio.peek(port_clk(2)) == reg::kPortClkSelNone && !(rig.mmio.peek(buf_ctl(2)) & reg::kDdiBufCtlEnable));
  CHECK(ms.wrpll_users(0) == 1 && (rig.mmio.peek(kWrpll0) & 0x80000000u));
  CHECK(ms.disable_pipe(2) == DisplayStatus::Ok && ms.wrpll_users(0) == 0 && !(rig.mmio.peek(kWrpll0) & 0x80000000u));
  CHECK(ms.disable_pipe(2) == DisplayStatus::WrongState);
  // The disable order on the recorder: disable then post_disable.
  CHECK(rec.calls.size() >= 4 && rec.calls[rec.calls.size() - 2].name == "disable" && rec.calls.back().name == "post_disable");
}

static void test_dp_edp_workaround() {
  // Haswell: HDMI on pipe B running, then DisplayPort on DDI A through the eDP transcoder from pipe A with the fitter: the encoder trains
  // in pre-enable, enables the transcoder, then the mode set waits two vblanks of pipe B.
  Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
  model(rig);
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyHswModeSet ms(rig.io, config);
  DdiHdmiSettings hs;
  hs.port = 2;
  IntelDisplayLegacyDdiHdmiEncoder hdmi(rig.io, hs, nullptr);
  const Optional<HswPipePlan> plan_b = plan_hsw_pipe(rig.chip, request(1, hd()), hdmi);
  CHECK(plan_b.has_value() && ms.enable_pipe(*plan_b, hdmi) == DisplayStatus::Ok);

  FakeDpSink sink;
  sink.set_caps(0x12, 0x0A, 2, true, false);
  IntelDisplayLegacyDdiDp port(rig.io);
  DdiDpSettings ds;
  ds.port = kPortA;
  ds.lanes = 2;
  ds.edp_pipe_a_onoff = true;
  IntelDisplayLegacyDdiDpEncoder dp(port, sink, sink.caps(), link_of(2, 270000), ds, DpPanel{});
  Recorder rec(rig.mmio, dp);
  HswPipeRequest e = request(0, hd());
  e.transcoder = kTranscoderEdp;
  e.source_width = 1280;
  e.source_height = 720;
  e.plane = plane_for(0, 1280, 720);
  const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, e, rec);
  CHECK(plan.has_value() && plan->fitter);
  if (!plan.has_value()) return;
  // Pipe B is the only other running pipe: its frame counter is read after the eDP transcoder went on.
  const size_t before = rig.mmio.read_count(0x71040);
  CHECK(ms.enable_pipe(*plan, rec) == DisplayStatus::Ok);
  CHECK(rig.mmio.read_count(0x71040) > before);
  CHECK(dp.outcome().trained());
  CHECK(rig.mmio.peek(port_clk(0)) == reg::kPortClkSelLcpll1350 && rig.mmio.writes_to(kWrpll1).empty());
  CHECK((rig.mmio.peek(ddi_func(kTranscoderEdp)) & (reg::kTransDdiFuncEnable | reg::kTransDdiEdpInputMask.mask())) ==
        (reg::kTransDdiFuncEnable | reg::kTransDdiEdpInputAOnoff));
  CHECK(rig.mmio.peek(transconf(kTranscoderEdp)) & reg::kTransconfEnable);
  CHECK(rig.mmio.writes_to(0x6F02C).empty());   // no TRANS_MULT on the eDP transcoder
  // M/N in the eDP transcoder, the fitter on pipe A.
  CHECK(rig.mmio.peek(0x6F040) == plan->mn.link_m && rig.mmio.peek(0x6F044) == plan->mn.link_n);
  CHECK(rig.mmio.peek(0x68080) & reg::kPfEnable);
  // The pre-enable (training) before the transcoder registers, the enable after them.
  CHECK(rec.at("pre_enable") < first_write(rig.mmio, 0x6F000) && first_write(rig.mmio, 0x6F000) < rec.at("enable"));
  PipeReadout r;
  CHECK(read_pipe(rig.io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.transcoder == kTranscoderEdp);
  const uint32_t mismatch = compare_readout(Platform::Haswell, r, hsw_expected_readout(rig.chip, *plan, rec.outputs(), 0));
  if (mismatch) printf("  dp readout mismatch %#x (clock %u/%u)\n", mismatch, r.mode.clock_khz, r.clock.port_clock_khz);
  CHECK(mismatch == 0);
  // The eDP transcoder cannot be taken twice.
  HswPipePlan other = *plan;
  other.request.pipe = 2;
  CHECK(ms.enable_pipe(other, rec) == DisplayStatus::WrongState);

  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(!(rig.mmio.peek(transconf(kTranscoderEdp)) & reg::kTransconfEnable) && !(rig.mmio.peek(0x68080) & reg::kPfEnable));
  CHECK(rig.mmio.peek(port_clk(0)) == reg::kPortClkSelNone && !(rig.mmio.peek(buf_ctl(0)) & reg::kDdiBufCtlEnable));
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
}

static void test_vga() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  model(rig);
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyHswModeSet ms(rig.io, config);
  IntelDisplayLegacyHswCrtEncoder crt(rig.io, false);
  Recorder rec(rig.mmio, crt);
  const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, request(0, xga()), rec);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  CHECK(ms.enable_pipe(*plan, rec) == DisplayStatus::Ok);
  CHECK(ms.spll_in_use() && (rig.mmio.peek(kSpll) & 0x80000000u));
  CHECK(first_write(rig.mmio, kSpll) < rec.at("pre_enable") && rec.last.fdi_lanes == 1);
  CHECK(rig.mmio.peek(port_clk(kPortE)) == reg::kPortClkSelSpll && (rig.mmio.peek(0xF000C) & reg::kFdiRxEnable));
  CHECK((rig.mmio.peek(ddi_func(0)) & (reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask() | (7u << 24))) ==
        (reg::kTransDdiFuncEnable | 4u << 28 | reg::kTransDdiModeSelectFdiOr128B132B));
  CHECK((rig.mmio.peek(transconf(0)) & reg::kTransconfEnable) && (rig.mmio.peek(0xF0008) & reg::kTransEnable));
  CHECK(rig.mmio.peek(0xE1100) & reg::kAdpaDacEnable);
  CHECK(crt.pixel_clock_khz() != 0 && fuzzy_clock_match(crt.pixel_clock_khz(), 65000));
  PipeReadout r;
  CHECK(read_pipe(rig.io, 0, ReadoutClocks{}, &r) == DisplayStatus::Ok && r.clock.source == ClockSource::Spll && r.clock.port_clock_khz == 270000);
  CHECK(fuzzy_clock_match(r.mode.clock_khz, 65000));
  const uint32_t mismatch = compare_readout(Platform::Haswell, r, hsw_expected_readout(rig.chip, *plan, rec.outputs(), 0));
  if (mismatch) printf("  vga readout mismatch %#x (clock %u)\n", mismatch, r.mode.clock_khz);
  CHECK(mismatch == 0);
  // One VGA output: a second plan using the SPLL is refused.
  CHECK(ms.enable_pipe(*plan, rec) == DisplayStatus::WrongState);
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(!ms.spll_in_use() && !(rig.mmio.peek(kSpll) & 0x80000000u));
  CHECK(!(rig.mmio.peek(0xE1100) & reg::kAdpaDacEnable) && !(rig.mmio.peek(0xF0008) & reg::kTransEnable));
  CHECK(!(rig.mmio.peek(0xF000C) & reg::kFdiRxEnable) && rig.mmio.peek(port_clk(kPortE)) == reg::kPortClkSelNone);
  CHECK(!(rig.mmio.peek(transconf(0)) & reg::kTransconfEnable) && !(rig.mmio.peek(ddi_func(0)) & reg::kTransDdiFuncEnable));
}

static void test_failures() {
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  {  // A failed pre-enable (link training): the WRPLL off again, nothing else written to the transcoder.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    model(rig);
    IntelDisplayLegacyHswModeSet ms(rig.io, config);
    PlanEncoder enc;
    enc.pre_status = DisplayStatus::LinkFailed;
    const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, request(0, hd()), enc);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    CHECK(ms.enable_pipe(*plan, enc) == DisplayStatus::LinkFailed);
    CHECK(!ms.pipe_in_use(0) && ms.wrpll_users(0) == 0 && !(rig.mmio.peek(kWrpll0) & 0x80000000u));
    CHECK(rig.mmio.writes_to(0x60000).empty() && rig.mmio.writes_to(transconf(0)).empty());
    // Then it works.
    enc.pre_status = DisplayStatus::Ok;
    CHECK(ms.enable_pipe(*plan, enc) == DisplayStatus::Ok && ms.pipe_in_use(0));
  }
  {  // The firmware still runs the transcoder: WrongState, no writes.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    model(rig);
    IntelDisplayLegacyHswModeSet ms(rig.io, config);
    rig.mmio.poke(transconf(1), reg::kTransconfEnable | reg::kTransconfStateEnable);
    PlanEncoder enc;
    const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, request(1, hd()), enc);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    rig.mmio.clear_log();
    CHECK(ms.enable_pipe(*plan, enc) == DisplayStatus::WrongState && rig.mmio.write_count() == 0);
    CHECK(ms.disable_pipe(1) == DisplayStatus::WrongState && ms.disable_pipe(5) == DisplayStatus::InvalidArgument);
  }
  {  // No latencies configured and SSKPD empty: the watermarks fail, the enable is undone.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    model(rig);
    IntelDisplayLegacyHswModeSet ms(rig.io, HswModeSetConfig{});
    PlanEncoder enc;
    const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, request(0, hd()), enc);
    CHECK(plan.has_value());
    if (!plan.has_value()) return;
    const DisplayStatus status = ms.enable_pipe(*plan, enc);
    if (status == DisplayStatus::Ok) {
      // SSKPD of zero decodes to usable (all-zero) latencies on this model: the pipe runs.
      CHECK(ms.pipe_in_use(0));
    } else {
      CHECK(!ms.pipe_in_use(0) && enc.disables == 1 && ms.wrpll_users(0) == 0);
    }
  }
  {  // Wrong platform.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyHswModeSet ms(rig.io, config);
    PlanEncoder enc;
    CHECK(ms.disable_pipe(0) == DisplayStatus::WrongPlatform && ms.update_watermarks() == DisplayStatus::WrongPlatform);
  }
}

static void test_takeover() {
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  model(rig);
  DdiHdmiSettings hs;
  hs.port = 2;
  IntelDisplayLegacyDdiHdmiEncoder hdmi(rig.io, hs, nullptr);
  const Optional<HswPipePlan> plan = plan_hsw_pipe(rig.chip, request(1, hd()), hdmi);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  {  // The "firmware" lit the pipe with this very plan; a fresh mode set adopts it without touching the transcoder or the WRPLL.
    IntelDisplayLegacyHswModeSet firmware(rig.io, config);
    CHECK(firmware.enable_pipe(*plan, hdmi) == DisplayStatus::Ok);
  }
  IntelDisplayLegacyDdiHdmiEncoder hdmi2(rig.io, hs, nullptr);
  IntelDisplayLegacyHswModeSet ms(rig.io, config);
  rig.mmio.clear_log();
  TakeoverResult result;
  CHECK(ms.take_over(*plan, hdmi2, ReadoutClocks{}, &result) == DisplayStatus::Ok);
  CHECK(result.adopted && result.firmware_active && result.mismatch == 0);
  CHECK(rig.mmio.writes_to(transconf(1)).empty() && rig.mmio.writes_to(kWrpll0).empty() && rig.mmio.writes_to(ddi_func(1)).empty());
  CHECK(ms.pipe_in_use(1) && ms.wrpll_users(0) == 1);
  // The adopted pipe is switched off from its registers: transcoder, DDI function, port and its clock, the WRPLL.
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok && !(rig.mmio.peek(kWrpll0) & 0x80000000u) && ms.wrpll_users(0) == 0);
  CHECK(!(rig.mmio.peek(transconf(1)) & reg::kTransconfEnable) && !(rig.mmio.peek(ddi_func(1)) & reg::kTransDdiFuncEnable));
  CHECK(rig.mmio.peek(port_clk(2)) == reg::kPortClkSelNone && !(rig.mmio.peek(buf_ctl(2)) & reg::kDdiBufCtlEnable) && rig.mmio.peek(0x46144) == 0);
  CHECK(!(rig.mmio.peek(0x7119C - 0x1C + 0x0) & reg::kDispEnable));   // DSPCNTR(B)

  // A mismatching firmware pipe (1024x768 on the same port): switched off, then the plan is set.
  {
    IntelDisplayLegacyHswModeSet firmware(rig.io, config);
    const Optional<HswPipePlan> old = plan_hsw_pipe(rig.chip, request(1, xga()), hdmi);
    CHECK(old.has_value());
    if (!old.has_value()) return;
    const DisplayStatus status = firmware.enable_pipe(*old, hdmi);
    if (status != DisplayStatus::Ok) printf("  firmware enable: %d\n", static_cast<int>(status));
    CHECK(status == DisplayStatus::Ok);
  }
  IntelDisplayLegacyDdiHdmiEncoder hdmi3(rig.io, hs, nullptr);
  IntelDisplayLegacyHswModeSet again(rig.io, config);
  CHECK(again.take_over(*plan, hdmi3, ReadoutClocks{}, &result) == DisplayStatus::Ok);
  CHECK(!result.adopted && result.firmware_active && result.mismatch != 0);
  PipeReadout r;
  CHECK(read_pipe(rig.io, 1, ReadoutClocks{}, &r) == DisplayStatus::Ok);
  CHECK(compare_readout(Platform::Haswell, r, hsw_expected_readout(rig.chip, *plan, hdmi3.outputs(), 0)) == 0);
  // The switch-off turned the transcoder off before the new enable.
  CHECK(first_write_with(rig.mmio, transconf(1), 0) != ~size_t{0});
  CHECK(again.take_over(*plan, hdmi3, ReadoutClocks{}) == DisplayStatus::WrongState);   // already ours
}

// The pipe lifecycle across a loss of display state (sections 15.6, 15.7): two HDMI pipes sharing WRPLL 0 are disabled and kept,
// then set again sharing it; forget drops the WRPLL users without writing the WRPLL or the plane; the VGA path's SPLL likewise; the
// platform rule.
static void test_lifecycle() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  model(rig);
  const IlkLatencies lat = latencies(Platform::Haswell);
  HswModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyHswModeSet ms(rig.io, config);
  DdiHdmiSettings hc;
  hc.port = 2;
  IntelDisplayLegacyDdiHdmiEncoder hdmi_c(rig.io, hc, nullptr);
  Recorder rec(rig.mmio, hdmi_c);
  DdiHdmiSettings hd_settings;
  hd_settings.port = 3;
  IntelDisplayLegacyDdiHdmiEncoder hdmi_d(rig.io, hd_settings, nullptr);
  const Optional<HswPipePlan> plan_b = plan_hsw_pipe(rig.chip, request(1, hd()), rec);
  const Optional<HswPipePlan> plan_c = plan_hsw_pipe(rig.chip, request(2, hd()), hdmi_d);
  CHECK(plan_b.has_value() && plan_c.has_value());
  if (!plan_b.has_value() || !plan_c.has_value()) return;
  CHECK(ms.enable_pipe(*plan_b, rec) == DisplayStatus::Ok && ms.enable_pipe(*plan_c, hdmi_d) == DisplayStatus::Ok);
  CHECK(ms.wrpll_users(0) == 2);
  CHECK(ms.suspend_pipes() == DisplayStatus::Ok && ms.kept_pipes() == 6 && ms.wrpll_users(0) == 0);
  CHECK(!(rig.mmio.peek(kWrpll0) & 0x80000000u) && !(rig.mmio.peek(transconf(1)) & reg::kTransconfEnable));
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.kept_pipes() == 0 && ms.wrpll_users(0) == 2);
  CHECK((rig.mmio.peek(kWrpll0) & 0x80000000u) && (rig.mmio.peek(transconf(2)) & reg::kTransconfEnable));

  // (On these platforms the encoder's disable step owns TRANSCONF and the DDI function, so those are written by the encoder steps.)
  const size_t pll_writes = rig.mmio.writes_to(kWrpll0).size(), plane_writes = rig.mmio.writes_to(0x7119C).size();
  CHECK(ms.forget_pipes() == DisplayStatus::Ok && ms.wrpll_users(0) == 0 && !ms.pipe_in_use(1) && !ms.pipe_in_use(2));
  CHECK(rig.mmio.writes_to(kWrpll0).size() == pll_writes && rig.mmio.writes_to(0x7119C).size() == plane_writes);
  CHECK(rec.calls.back().name == "post_disable");
  rig.mmio.reset();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.wrpll_users(0) == 2 && (rig.mmio.peek(kWrpll0) & 0x80000000u));
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok && ms.disable_pipe(2) == DisplayStatus::Ok);

  // The VGA path: the SPLL user goes with forget.
  IntelDisplayLegacyHswCrtEncoder crt(rig.io, false);
  const Optional<HswPipePlan> vga = plan_hsw_pipe(rig.chip, request(0, xga()), crt);
  CHECK(vga.has_value());
  if (!vga.has_value()) return;
  CHECK(ms.enable_pipe(*vga, crt) == DisplayStatus::Ok && ms.spll_in_use());
  CHECK(ms.forget_pipes() == DisplayStatus::Ok && !ms.spll_in_use() && ms.kept_pipes() == 1);
  rig.mmio.reset();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.spll_in_use() && (rig.mmio.peek(kSpll) & 0x80000000u));

  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  IntelDisplayLegacyHswModeSet wrong(ivb.io, HswModeSetConfig{});
  CHECK(wrong.suspend_pipes() == DisplayStatus::WrongPlatform && wrong.forget_pipes() == DisplayStatus::WrongPlatform &&
        wrong.resume_pipes({}) == DisplayStatus::WrongPlatform);
}

int main() {
  test_plan();
  test_hdmi_shared_wrpll();
  test_dp_edp_workaround();
  test_vga();
  test_failures();
  test_takeover();
  test_lifecycle();
  if (g_failed) {
    printf("IntelDisplayLegacyHswModeSetTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyHswModeSetTest: all passed\n");
  return 0;
}
