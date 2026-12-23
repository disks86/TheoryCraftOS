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

// The GMCH mode-set sequence (DisplayLegacy.md section 12.1) against the register model: the plan (TRANSCONF bits of every platform
// group, double wide, the PLL for analog and DisplayPort outputs, the M/N, the fitter and plane checks, every refusal), the enable
// order (timings and TRANSCONF before the encoder's pre-enable, the PLL, the palette, the watermarks, the transcoder, vblank events,
// the plane, the encoder's enable), the disable order and its waits (TRANSCONF state on Gen4, the scan line on Gen2/Gen3), every
// failure path (a refused pre-enable or enable, a transcoder that does not stop, a pipe the firmware still runs), the i830 rule
// (dummy 640x480 pipes, TRANSCONF never cleared, the PLL never switched off), the fastboot takeover of a matching firmware pipe and the
// switch-off of a mismatching one, the temporary pipe for CRT load detection, CxSR with two pipes.
//
// Register model assumptions: TRANSCONF bit 30 (state, Gen4) follows the enable bit at once; PIPEDSL steps 7 lines per read up to 800
// while the transcoder is enabled and stands still otherwise; PIPE_FRMCOUNT_G4X steps once per read while enabled.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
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

constexpr uint32_t kTransconfA = 0x70008, kTransconfB = 0x71008;
constexpr uint32_t kPipedslA = 0x70000, kPipedslB = 0x71000;
constexpr uint32_t kDpllA = 0x6014, kFp0A = 0x6040;
constexpr uint32_t kDspcntrA = 0x70180;
constexpr uint32_t kAdpa = 0x61100;
constexpr uint32_t kFwBlcSelf = 0x20E0;

// An encoder that records its steps with the number of register writes made before each, and fails on request.
class FakeEncoder final : public IModeSetEncoder {
 public:
  explicit FakeEncoder(RegisterModel& mmio) : mmio_(mmio) {}
  uint32_t outputs() const override { return bits; }
  PllOutput pll_output() const override { return output; }
  bool sdvo_timing() const override { return sdvo; }
  Optional<DpLinkConfig> dp_link() const override {
    if (!dp) return {};
    return link;
  }
  DisplayStatus pre_enable(const EncoderContext& c) override { return step("pre_enable", c, fail_pre_enable); }
  DisplayStatus enable(const EncoderContext& c) override { return step("enable", c, fail_enable); }
  DisplayStatus disable(const EncoderContext& c) override { return step("disable", c, DisplayStatus::Ok); }
  DisplayStatus post_disable(const EncoderContext& c) override { return step("post_disable", c, DisplayStatus::Ok); }
  DisplayStatus post_pll_disable(const EncoderContext& c) override { return step("post_pll_disable", c, DisplayStatus::Ok); }

  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& c : calls) out.push_back(c.first);
    return out;
  }
  // The write index at which `name` was called (the n-th call of it).
  size_t at(const char* name, int nth = 0) const {
    for (const auto& c : calls)
      if (c.first == name && nth-- == 0) return c.second;
    return ~size_t{0};
  }

  uint32_t bits = kOutputVga;
  PllOutput output = PllOutput::Analog;
  bool sdvo = false;
  bool dp = false;
  DpLinkConfig link;
  DisplayStatus fail_pre_enable = DisplayStatus::Ok;
  DisplayStatus fail_enable = DisplayStatus::Ok;
  EncoderContext last;
  std::vector<std::pair<std::string, size_t>> calls;

 private:
  DisplayStatus step(const char* name, const EncoderContext& c, DisplayStatus result) {
    calls.push_back({name, mmio_.write_count()});
    last = c;
    return result;
  }
  RegisterModel& mmio_;
};

class FakeVgaPorts final : public IVgaPorts {
 public:
  bool decoding_enabled() override { return true; }
  bool acquire() override { return true; }
  void release() override {}
  uint8_t in8(uint16_t port) override { return port == 0x3C2 ? (monitor ? 0x10 : 0x00) : 0; }
  void out8(uint16_t, uint8_t) override {}
  bool monitor = true;
};

// TRANSCONF state follows the enable bit (Gen4) unless `stuck`; PIPEDSL and the frame counter move while the transcoder runs.
void model_pipes(Rig& rig, bool gen4, const bool* stuck = nullptr, const bool* scanline_frozen_off = nullptr) {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint32_t conf = kTransconfA + 0x1000 * pipe;
    const uint32_t dsl = kPipedslA + 0x1000 * pipe;
    if (gen4) rig.mmio.define(conf).read_only(0x40000000u);
    rig.mmio.define(conf).on_write([&rig, conf, gen4, stuck](uint64_t v) {
      if (!gen4) return;
      if (stuck && *stuck) return;
      const uint64_t state = (v & 0x80000000u) ? 0x40000000u : 0u;
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | state);
    });
    rig.mmio.define(dsl).on_read([&rig, conf, scanline_frozen_off](uint64_t v) -> uint64_t {
      const bool running = (rig.mmio.peek(conf) & 0x80000000u) != 0;
      const bool keeps_moving = scanline_frozen_off && !*scanline_frozen_off;
      return (running || keeps_moving) ? (v + 7) % 800 : v;
    });
    rig.mmio.define(0x70040 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v;
    });
  }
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

DisplayMode svga() {
  DisplayMode m;
  m.clock_khz = 40000;
  m.hdisplay = 800;
  m.hsync_start = 840;
  m.hsync_end = 968;
  m.htotal = 1056;
  m.vdisplay = 600;
  m.vsync_start = 601;
  m.vsync_end = 605;
  m.vtotal = 628;
  m.hsync_positive = m.vsync_positive = true;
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

bool any_write(const RegisterModel& mmio, uint64_t offset, uint32_t value, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return true;
  return false;
}

size_t index_of(const RegisterModel& mmio, uint64_t offset, uint32_t value, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~size_t{0};
}

}  // namespace

static void test_plan() {
  const Chip g45 = make_chip(Platform::G45);
  RegisterModel scratch("scratch", 0x200000);
  FakeEncoder vga(scratch);
  GmchPipeRequest r;
  r.mode = xga();
  PipePlanCheck why = PipePlanCheck::NoPll;
  Optional<GmchPipePlan> plan = plan_gmch_pipe(g45, r, vga, &why);
  CHECK(plan.has_value() && why == PipePlanCheck::Ok);
  if (plan.has_value()) {
    const GmchPipePlan& p = plan.value();
    CHECK(p.transconf == reg::kTransconfBpc8);   // 8 bpc, progressive, legacy palette, no dithering
    CHECK(p.dividers.dot > 64675 && p.dividers.dot < 65325);
    CHECK(p.port_clock_khz == p.dividers.dot && !p.has_mn && !p.fitter && !p.double_wide);
    CHECK((p.dpll.dpll & reg::kDpllVcoEnable) && p.dpll.has_dpll_md);
    CHECK(p.timings.htotal == ((1343u << 16) | 1023u) && p.timings.pipesrc == ((1023u << 16) | 767u));
    CHECK(p.watermark.active && p.watermark.pixel_rate_khz == 65000 && !p.watermark.primary.enabled);
  }
  // G4x bpc and dithering; interlace with and without the SDVO rule; the 10-bit palette.
  r.bpc = 6;
  r.dither = true;
  CHECK(gmch_transconf(Platform::G45, r, false, false) == (reg::kTransconfBpc6 | reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp));
  r.bpc = 10;
  CHECK(gmch_transconf(Platform::G45, r, false, false) == reg::kTransconfBpc10);
  r.bpc = 8;
  r.dither = false;
  r.mode.interlace = true;
  CHECK(gmch_transconf(Platform::G45, r, false, false) == reg::kTransconfInterlaceWSyncShift);
  CHECK(gmch_transconf(Platform::G45, r, false, true) == reg::kTransconfInterlaceWFieldIndication);
  CHECK(gmch_transconf(Platform::I945G, r, false, false) == reg::kTransconfInterlaceWFieldIndication);
  r.mode.interlace = false;
  r.gamma = GammaMode::Legacy10;
  CHECK(gmch_transconf(Platform::I965G, r, true, false) == (reg::kTransconfGammaModeMaskI9xx | reg::kTransconfDoubleWide));
  CHECK(gmch_transconf(Platform::I945G, r, false, false) == reg::kTransconfGammaModeMaskI9xx);   // no bpc field before G4x
  r.gamma = GammaMode::Legacy8;

  // i945G: above 90% of the CDCLK pipe A goes double wide; above twice that it is refused.
  {
    GmchPipeRequest big;
    big.mode.clock_khz = 380000;
    big.mode.hdisplay = 2560;
    big.mode.hsync_start = 2608;
    big.mode.hsync_end = 2640;
    big.mode.htotal = 2720;
    big.mode.vdisplay = 1600;
    big.mode.vsync_start = 1603;
    big.mode.vsync_end = 1609;
    big.mode.vtotal = 1646;
    big.cdclk_khz = 400000;
    const Optional<GmchPipePlan> wide = plan_gmch_pipe(make_chip(Platform::I945G), big, vga, &why);
    CHECK(wide.has_value() && wide->double_wide && (wide->transconf & reg::kTransconfDoubleWide));
    big.cdclk_khz = 200000;
    CHECK(!plan_gmch_pipe(make_chip(Platform::I945G), big, vga, &why) && why == PipePlanCheck::ClockTooHigh);
  }
  // Refusals.
  CHECK(!plan_gmch_pipe(make_chip(Platform::Ironlake, Pch::IbexPeak), r, vga, &why) && why == PipePlanCheck::WrongPlatform);
  CHECK(!plan_gmch_pipe(make_chip(Platform::Valleyview), r, vga, &why) && why == PipePlanCheck::WrongPlatform);
  GmchPipeRequest bad = r;
  bad.pipe = 2;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::NoSuchPipe);
  bad = r;
  bad.pipe = 1;
  CHECK(!plan_gmch_pipe(make_chip(Platform::I845G), bad, vga, &why) && why == PipePlanCheck::NoSuchPipe);
  bad = r;
  bad.mode.clock_khz = 0;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::ModeInvalid);
  bad = r;
  bad.bpc = 10;
  CHECK(!plan_gmch_pipe(make_chip(Platform::I945G), bad, vga, &why) && why == PipePlanCheck::BadBpc);
  bad.bpc = 12;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::BadBpc);
  bad = r;
  bad.gamma = GammaMode::Precision10;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::GammaUnsupported);
  bad.gamma = GammaMode::Legacy10;
  CHECK(!plan_gmch_pipe(make_chip(Platform::I945G), bad, vga, &why) && why == PipePlanCheck::GammaUnsupported);
  bad = r;
  bad.pixel_multiplier = 7;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::NoPll);
  bad = r;
  bad.mode.clock_khz = 600000;   // beyond every PLL table
  bad.mode.hdisplay = 1024;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why));
  // A source that differs from the mode needs the fitter, which a desktop G45 does not have.
  bad = r;
  bad.source_width = 800;
  bad.source_height = 600;
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::FitterRefused);
  // ... a mobile GM45 LVDS has one.
  {
    FakeEncoder lvds(scratch);
    lvds.output = PllOutput::Lvds;
    lvds.bits = kOutputLvds;
    GmchPipeRequest fit = r;
    fit.pipe = 1;
    fit.source_width = 800;
    fit.source_height = 600;
    fit.reference_khz = 100000;
    fit.reference = PllReference::LvdsSsc;
    const Optional<GmchPipePlan> fitted = plan_gmch_pipe(make_chip(Platform::GM45, Pch::None, true), fit, lvds, &why);
    CHECK(fitted.has_value() && fitted->fitter && (fitted->fit_registers.pfit_control & reg::kPfitEnable));
    CHECK(fitted.has_value() && fitted->timings.pipesrc == ((799u << 16) | 599u));
  }
  // The plane must feed the pipe being set.
  bad = r;
  bad.has_plane = true;
  bad.plane = plane_for(1, r.mode);
  CHECK(!plan_gmch_pipe(g45, bad, vga, &why) && why == PipePlanCheck::PlaneRefused);
  bad.plane = plane_for(0, r.mode);
  bad.plane.stride = 100;
  Optional<GmchPipePlan> refused = plan_gmch_pipe(g45, bad, vga, &why);
  CHECK(!refused && why == PipePlanCheck::PlaneRefused);

  // DisplayPort on G45: the fixed 270000 dividers and the M/N of the link.
  FakeEncoder dp(scratch);
  dp.dp = true;
  dp.output = PllOutput::DisplayPort;
  dp.bits = kOutputDpB;
  dp.link.lanes = 4;
  dp.link.rate_khz = 270000;
  GmchPipeRequest d;
  d.mode = xga();
  plan = plan_gmch_pipe(g45, d, dp, &why);
  CHECK(plan.has_value() && plan->has_mn && plan->port_clock_khz == 270000);
  if (plan.has_value()) {
    const Optional<LinkMN> mn = compute_link_mn(24, 4, 65000, 270000);
    CHECK(mn.has_value() && plan->mn.data_m == mn->data_m && plan->mn.link_n == mn->link_n);
  }
  dp.link.lanes = 1;
  dp.link.rate_khz = 162000;
  d.mode.clock_khz = 65000;   // 1.56 Gbit/s of pixels on a 1.296 Gbit/s link
  CHECK(!plan_gmch_pipe(g45, d, dp, &why) && why == PipePlanCheck::BadLink);
  dp.link.lanes = 3;
  dp.link.rate_khz = 270000;
  CHECK(!plan_gmch_pipe(g45, d, dp, &why) && why == PipePlanCheck::BadLink);
  dp.link.lanes = 4;
  CHECK(!plan_gmch_pipe(make_chip(Platform::I965G), d, dp, &why) && why == PipePlanCheck::BadLink);
  CHECK(std::string(pipe_plan_check_name(PipePlanCheck::BadLink)) == "bad link");
}

static void test_enable_disable_g45() {
  Rig rig(Platform::G45);
  model_pipes(rig, true);
  InterruptConfig ic;
  DisplayInterrupts irq(rig.io, ic);
  irq.install();
  GmchModeSetConfig config;
  config.interrupts = &irq;
  IntelDisplayLegacyGmchModeSet ms(rig.io, config);
  FakeEncoder enc(rig.mmio);
  GmchPipeRequest r;
  r.mode = xga();
  r.has_plane = true;
  r.plane = plane_for(0, r.mode);
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  const size_t before = rig.mmio.write_count();
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  CHECK(ms.pipe_in_use(0) && !ms.pipe_in_use(1) && ms.plan(0) != nullptr);
  CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable"}));
  CHECK(enc.last.pipe == 0 && enc.last.bpc == 8 && enc.last.port_clock_khz == plan->port_clock_khz && enc.last.mode.hdisplay == 1024);
  // Step order: timings, PIPESRC, TRANSCONF (off), [pre-enable], FP0, DPLL, [palette, watermarks], TRANSCONF on, plane, [enable].
  const size_t htotal = index_of(rig.mmio, 0x60000, plan->timings.htotal, before);
  const size_t src = index_of(rig.mmio, 0x6001C, plan->timings.pipesrc, before);
  const size_t conf_off = index_of(rig.mmio, kTransconfA, plan->transconf, before);
  const size_t fp0 = index_of(rig.mmio, kFp0A, plan->dpll.fp0, before);
  const size_t dpll = index_of(rig.mmio, kDpllA, plan->dpll.dpll, before);
  const size_t conf_on = index_of(rig.mmio, kTransconfA, plan->transconf | reg::kTransconfEnable, before);
  const size_t dspcntr = index_of(rig.mmio, kDspcntrA, plan->plane_registers.dspcntr, before);
  CHECK(htotal < src && src < conf_off && conf_off < enc.at("pre_enable") && enc.at("pre_enable") <= fp0 && fp0 < dpll);
  CHECK(dpll < conf_on && conf_on < dspcntr && dspcntr < enc.at("enable"));
  CHECK(conf_on != ~size_t{0} && dspcntr != ~size_t{0});
  // The palette (256 entries) and the watermarks were written between the PLL and the transcoder.
  const size_t palette = index_of(rig.mmio, 0xA000 + 255 * 4, 0xFFFFFF, before);
  CHECK(palette > dpll && palette < conf_on);
  CHECK((irq.enabled_pipe_events(0) & kPipeVblank) != 0);
  CHECK(irq.underrun_reporting(0));
  // CxSR follows the plan (one pipe: allowed when the values fit); the register agrees with the object.
  const auto self = rig.mmio.writes_to(kFwBlcSelf);
  CHECK(!self.empty() && ((self.back() & reg::kFwBlcSelfEn) != 0) == ms.cxsr_enabled());
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::WrongState);   // in use

  // Disable: encoder disable, plane off, transcoder off (state bit), encoder post-disable, PLL off.
  const size_t mid = rig.mmio.write_count();
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable", "post_pll_disable"}));
  size_t plane_off = ~size_t{0};
  {
    const auto all = rig.mmio.writes();
    for (size_t i = mid; i < all.size() && plane_off == ~size_t{0}; ++i)
      if (all[i].offset == kDspcntrA && (all[i].value & reg::kDispEnable) == 0) plane_off = i;
  }
  size_t conf_off2 = ~size_t{0};
  {
    const auto all = rig.mmio.writes();
    for (size_t i = mid; i < all.size() && conf_off2 == ~size_t{0}; ++i)
      if (all[i].offset == kTransconfA && (all[i].value & ~uint64_t{reg::kTransconfStateEnable}) == plan->transconf) conf_off2 = i;
  }
  const size_t pll_off = index_of(rig.mmio, kDpllA, reg::kDpllVgaModeDis, mid);
  CHECK(enc.at("disable") <= plane_off && plane_off < conf_off2 && conf_off2 < enc.at("post_disable") && enc.at("post_disable") <= pll_off);
  CHECK(pll_off != ~size_t{0});
  CHECK((rig.mmio.peek(kTransconfA) & (reg::kTransconfEnable | reg::kTransconfStateEnable)) == 0);
  CHECK(!ms.pipe_in_use(0) && (irq.enabled_pipe_events(0) & kPipeVblank) == 0);
  CHECK(ms.disable_pipe(0) == DisplayStatus::WrongState);
  CHECK(rig.mmio.violations().empty());
}

static void test_failures_g45() {
  {  // Pre-enable refused: the PLL is never touched, the port's post-disable runs, the pipe is free.
    Rig rig(Platform::G45);
    model_pipes(rig, true);
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    FakeEncoder enc(rig.mmio);
    enc.fail_pre_enable = DisplayStatus::InvalidArgument;
    GmchPipeRequest r;
    r.mode = xga();
    const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::InvalidArgument);
    CHECK(rig.mmio.writes_to(kFp0A).empty() && rig.mmio.writes_to(kDpllA).empty());
    CHECK((enc.names() == std::vector<std::string>{"pre_enable", "post_disable"}) && !ms.pipe_in_use(0));
  }
  {  // Enable refused (a link that does not train): everything is taken down again.
    Rig rig(Platform::G45);
    model_pipes(rig, true);
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    FakeEncoder enc(rig.mmio);
    enc.fail_enable = DisplayStatus::LinkFailed;
    GmchPipeRequest r;
    r.mode = xga();
    const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::LinkFailed);
    CHECK(!ms.pipe_in_use(0) && (rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) == 0);
    CHECK(rig.mmio.writes_to(kDpllA).back() == reg::kDpllVgaModeDis);
    CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable", "post_pll_disable"}));
    // A second try works.
    enc.fail_enable = DisplayStatus::Ok;
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  }
  {  // A pipe the firmware still runs is refused (take_over() is for that); a transcoder that never stops is a Timeout, the PLL still
     // goes off.
    Rig rig(Platform::G45);
    bool stuck = false;
    model_pipes(rig, true, &stuck);
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    FakeEncoder enc(rig.mmio);
    GmchPipeRequest r;
    r.mode = xga();
    const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
    rig.mmio.poke(kTransconfA, reg::kTransconfEnable | reg::kTransconfStateEnable);
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::WrongState && enc.calls.empty());
    rig.mmio.poke(kTransconfA, 0);
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
    stuck = true;
    const uint64_t t0 = rig.time.now_us();
    CHECK(ms.disable_pipe(0) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - t0 >= 100000);
    CHECK(rig.mmio.writes_to(kDpllA).back() == reg::kDpllVgaModeDis && !ms.pipe_in_use(0));
    // Platforms the sequence does not cover.
    Rig ilk(Platform::Ironlake, Pch::IbexPeak);
    IntelDisplayLegacyGmchModeSet other(ilk.io, {});
    CHECK(other.enable_pipe(plan.value(), enc) == DisplayStatus::WrongPlatform && other.disable_pipe(0) == DisplayStatus::WrongPlatform);
    CHECK(other.keep_pipes_running() == DisplayStatus::WrongPlatform);
  }
}

static void test_gen2_scanline() {
  // i85x: no frame counter; the transcoder start waits for the scan line to move, the end of the enable and the start of the disable
  // wait one vblank, the stop waits for the scan line to stand still.
  Rig rig(Platform::I85x, Pch::None, true);
  bool frozen = true;
  model_pipes(rig, false, nullptr, &frozen);
  IntelDisplayLegacyGmchModeSet ms(rig.io, {});
  FakeEncoder enc(rig.mmio);
  GmchPipeRequest r;
  r.mode = svga();
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  CHECK(!plan->timings.has_vsyncshift);
  const uint64_t reads_before = rig.mmio.read_count(kPipedslA);
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  CHECK(rig.mmio.read_count(kPipedslA) > reads_before + 2);
  const uint64_t after_enable = rig.mmio.read_count(kPipedslA);
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(rig.mmio.read_count(kPipedslA) > after_enable + 2);
  CHECK((rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) == 0);
  // A scan line that keeps moving after the transcoder was switched off: Timeout after 100 ms, the PLL still switched off.
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  frozen = false;
  CHECK(ms.disable_pipe(0) == DisplayStatus::Timeout);
  CHECK(rig.mmio.writes_to(kDpllA).back() == reg::kDpllVgaModeDis);
  // A transcoder whose scan line never moves: the enable fails at step 7 and is undone.
  frozen = true;
  rig.mmio.define(kPipedslA).on_read([](uint64_t v) -> uint64_t { return v; });
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Timeout);
  CHECK(!ms.pipe_in_use(0) && (rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) == 0);
}

static void test_i830() {
  Rig rig(Platform::I830);
  model_pipes(rig, false);
  IntelDisplayLegacyGmchModeSet ms(rig.io, {});
  // Both pipes are lit with the 640x480 dummy mode.
  CHECK(ms.keep_pipes_running() == DisplayStatus::Ok);
  CHECK(ms.dummy_running(0) && ms.dummy_running(1));
  CHECK((rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) && (rig.mmio.peek(kTransconfB) & reg::kTransconfEnable));
  CHECK((rig.mmio.peek(kDpllA) & reg::kDpllVcoEnable) && (rig.mmio.peek(0x6018) & reg::kDpllVcoEnable));
  CHECK(rig.mmio.peek(0x60000) == ((799u << 16) | 639u) && rig.mmio.peek(0x6001C) == ((639u << 16) | 479u));
  const size_t lit = rig.mmio.write_count();
  CHECK(ms.keep_pipes_running() == DisplayStatus::Ok && rig.mmio.write_count() == lit);   // already running: nothing written

  FakeEncoder enc(rig.mmio);
  GmchPipeRequest r;
  r.mode = svga();
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  const size_t before = rig.mmio.write_count();
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok && !ms.dummy_running(0));
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok && ms.dummy_running(0));
  // TRANSCONF was never written without the enable bit, and the PLL never switched off.
  for (uint32_t v : rig.mmio.writes_to(kTransconfA)) CHECK((v & reg::kTransconfEnable) != 0);
  CHECK(!any_write(rig.mmio, kDpllA, reg::kDpllVgaModeDis, before));
  CHECK(rig.mmio.peek(0x60000) == ((799u << 16) | 639u));   // back on the dummy mode

  // Across a loss (sections 15.6, 15.7): suspend keeps the pipe and leaves the dummy mode; after a reset forget knows the dummies are
  // gone; resume sets the kept pipe and lights the dummy mode again on the other pipe.
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  CHECK(ms.suspend_pipes() == DisplayStatus::Ok && ms.kept_pipes() == 1 && ms.dummy_running(0) && ms.dummy_running(1));
  rig.mmio.reset();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.pipe_in_use(0) && ms.dummy_running(1) && ms.kept_pipes() == 0);
  CHECK((rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) && (rig.mmio.peek(kTransconfB) & reg::kTransconfEnable));
  CHECK((rig.mmio.peek(0x6018) & reg::kDpllVcoEnable) != 0);
  const size_t calls = enc.calls.size();
  CHECK(ms.forget_pipes() == DisplayStatus::Ok && !ms.pipe_in_use(0) && !ms.dummy_running(0) && !ms.dummy_running(1));
  CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable", "post_pll_disable", "pre_enable",
                                                 "enable", "disable", "post_disable", "post_pll_disable", "pre_enable", "enable", "disable",
                                                 "post_disable", "post_pll_disable"}) && enc.calls.size() == calls + 3);
  rig.mmio.reset();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.pipe_in_use(0) && ms.dummy_running(1));
  CHECK((rig.mmio.peek(kTransconfB) & reg::kTransconfEnable) != 0);
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  IntelDisplayLegacyGmchModeSet wrong(ivb.io, {});
  CHECK(wrong.suspend_pipes() == DisplayStatus::WrongPlatform && wrong.forget_pipes() == DisplayStatus::WrongPlatform &&
        wrong.resume_pipes({}) == DisplayStatus::WrongPlatform);
}

static void test_takeover() {
  Rig rig(Platform::G45);
  model_pipes(rig, true);
  IntelDisplayLegacyCrtEncoder crt(rig.io);
  GmchPipeRequest r;
  r.mode = xga();
  r.has_plane = true;
  r.plane = plane_for(0, r.mode);
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, crt);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  {  // "The firmware": a mode set by an earlier owner.
    IntelDisplayLegacyGmchModeSet firmware(rig.io, {});
    CHECK(firmware.enable_pipe(plan.value(), crt) == DisplayStatus::Ok);
  }
  CHECK((rig.mmio.peek(kAdpa) & reg::kAdpaDacEnable) != 0);
  ReadoutClocks clocks;
  clocks.dref_khz = 96000;
  clocks.ssc_khz = 100000;
  // The same plan: adopted, the transcoder and the PLL untouched.
  {
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    const size_t transconf_writes = rig.mmio.writes_to(kTransconfA).size();
    const size_t dpll_writes = rig.mmio.writes_to(kDpllA).size();
    TakeoverResult result;
    CHECK(ms.take_over(plan.value(), crt, clocks, &result) == DisplayStatus::Ok);
    CHECK(result.adopted && result.mismatch == 0 && result.firmware_active && ms.pipe_in_use(0));
    CHECK(rig.mmio.writes_to(kTransconfA).size() == transconf_writes && rig.mmio.writes_to(kDpllA).size() == dpll_writes);
    CHECK(ms.take_over(plan.value(), crt, clocks, &result) == DisplayStatus::WrongState);
  }
  // Another mode: the firmware's pipe is switched off (DAC, plane, transcoder, PLL) and the new one is set.
  {
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    GmchPipeRequest other = r;
    other.mode = svga();
    other.plane = plane_for(0, other.mode);
    const Optional<GmchPipePlan> next = plan_gmch_pipe(rig.chip, other, crt);
    CHECK(next.has_value());
    if (!next.has_value()) return;
    const size_t before = rig.mmio.write_count();
    TakeoverResult result;
    CHECK(ms.take_over(next.value(), crt, clocks, &result) == DisplayStatus::Ok);
    CHECK(!result.adopted && result.firmware_active && (result.mismatch & kMismatchTimings) && (result.mismatch & kMismatchClock));
    const size_t dac_off = index_of(rig.mmio, kAdpa, reg::kAdpaHsyncCntlDisable | reg::kAdpaVsyncCntlDisable, before);
    const size_t pll_off = index_of(rig.mmio, kDpllA, reg::kDpllVgaModeDis, before);
    const size_t new_timings = index_of(rig.mmio, 0x60000, next->timings.htotal, before);
    CHECK(dac_off < pll_off && pll_off < new_timings && new_timings != ~size_t{0});
    CHECK(rig.mmio.peek(kTransconfA) == (next->transconf | reg::kTransconfEnable | reg::kTransconfStateEnable));
    CHECK((rig.mmio.peek(kAdpa) & reg::kAdpaDacEnable) != 0);
  }
  // A pipe the firmware left off: nothing to switch off, the plan is simply set.
  {
    Rig fresh(Platform::G45);
    model_pipes(fresh, true);
    IntelDisplayLegacyGmchModeSet ms(fresh.io, {});
    IntelDisplayLegacyCrtEncoder fresh_crt(fresh.io);
    TakeoverResult result;
    CHECK(ms.take_over(plan.value(), fresh_crt, clocks, &result) == DisplayStatus::Ok);
    CHECK(!result.adopted && !result.firmware_active && (result.mismatch & kMismatchActive) && ms.pipe_in_use(0));
  }
}

static void test_load_detect() {
  // i915G has no CRT hotplug: a free pipe runs 640x480 through the DAC for the detection and is switched off again.
  Rig rig(Platform::I915G);
  model_pipes(rig, false);
  IntelDisplayLegacyGmchModeSet ms(rig.io, {});
  IntelDisplayLegacyCrtEncoder crt(rig.io);
  IntelDisplayLegacyCrtDetect detect(rig.io);
  FakeVgaPorts ports;
  bool connected = false;
  CHECK(ms.detect_crt_load(detect, ports, crt, &connected) == DisplayStatus::Ok && connected);
  CHECK(!ms.pipe_in_use(0) && (rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) == 0);
  CHECK((rig.mmio.peek(kAdpa) & reg::kAdpaDacEnable) == 0);
  bool lit = false;
  for (uint32_t v : rig.mmio.writes_to(kAdpa)) lit |= (v & reg::kAdpaDacEnable) != 0;
  CHECK(lit);
  CHECK(rig.mmio.writes_to(kDpllA).back() == reg::kDpllVgaModeDis);
  ports.monitor = false;
  CHECK(ms.detect_crt_load(detect, ports, crt, &connected) == DisplayStatus::Ok && !connected);
  // A pipe already driving the CRT is used as it is.
  GmchPipeRequest r;
  r.mode = svga();
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, crt);
  CHECK(plan.has_value() && ms.enable_pipe(plan.value(), crt) == DisplayStatus::Ok);
  const size_t transconf_writes = rig.mmio.writes_to(kTransconfA).size();
  ports.monitor = true;
  CHECK(ms.detect_crt_load(detect, ports, crt, &connected) == DisplayStatus::Ok && connected && ms.pipe_in_use(0));
  // (only the force-border toggle of the detection itself touched TRANSCONF)
  CHECK(rig.mmio.writes_to(kTransconfA).size() == transconf_writes + 2);
  // Every pipe busy with other outputs: nothing free to light.
  FakeEncoder other(rig.mmio);
  GmchPipeRequest rb = r;
  rb.pipe = 1;
  const Optional<GmchPipePlan> plan_b = plan_gmch_pipe(rig.chip, rb, other);
  CHECK(plan_b.has_value() && ms.enable_pipe(plan_b.value(), other) == DisplayStatus::Ok);
  IntelDisplayLegacyCrtEncoder unused(rig.io);
  CHECK(ms.detect_crt_load(detect, ports, unused, &connected) == DisplayStatus::WrongState);
}

static void test_two_pipes_cxsr() {
  // i945G: CxSR is never left on with two pipes, and the FIFO values change only with it off.
  Rig rig(Platform::I945G);
  model_pipes(rig, false);
  IntelDisplayLegacyGmchModeSet ms(rig.io, {});
  FakeEncoder a(rig.mmio), b(rig.mmio);
  GmchPipeRequest r;
  r.mode = svga();
  r.has_plane = true;
  r.plane = plane_for(0, r.mode);
  const Optional<GmchPipePlan> pa = plan_gmch_pipe(rig.chip, r, a);
  r.pipe = 1;
  r.plane = plane_for(1, r.mode);
  const Optional<GmchPipePlan> pb = plan_gmch_pipe(rig.chip, r, b);
  CHECK(pa.has_value() && pb.has_value());
  if (!pa.has_value() || !pb.has_value()) return;
  CHECK(ms.enable_pipe(pa.value(), a) == DisplayStatus::Ok);
  CHECK(ms.enable_pipe(pb.value(), b) == DisplayStatus::Ok);
  CHECK(!ms.cxsr_enabled());
  CHECK((rig.mmio.writes_to(kFwBlcSelf).back() & reg::kFwBlcSelfEn) == 0);
  // The cursor joins the watermarks.
  WmPlane cursor;
  cursor.enabled = true;
  cursor.width = 64;
  CHECK(ms.set_plane_watermark_state(0, WmPlane{}, cursor) == DisplayStatus::Ok);
  CHECK(ms.set_plane_watermark_state(3, WmPlane{}, cursor) == DisplayStatus::InvalidArgument);
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok && ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(rig.mmio.violations().empty());
}

static void test_dp_mn_written() {
  Rig rig(Platform::G45);
  model_pipes(rig, true);
  IntelDisplayLegacyGmchModeSet ms(rig.io, {});
  FakeEncoder dp(rig.mmio);
  dp.dp = true;
  dp.output = PllOutput::DisplayPort;
  dp.bits = kOutputDpB;
  dp.link.lanes = 4;
  dp.link.rate_khz = 270000;
  GmchPipeRequest r;
  r.pipe = 1;
  r.mode = xga();
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(rig.chip, r, dp);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  CHECK(ms.enable_pipe(plan.value(), dp) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x71050) == data_m_register(plan->mn) && rig.mmio.peek(0x71054) == plan->mn.data_n);
  CHECK(rig.mmio.peek(0x71060) == plan->mn.link_m && rig.mmio.peek(0x71064) == plan->mn.link_n);
  CHECK(index_of(rig.mmio, 0x71050, data_m_register(plan->mn)) < index_of(rig.mmio, 0x61000, plan->timings.htotal));
  CHECK(dp.last.port_clock_khz == 270000);
}

int main() {
  test_plan();
  test_enable_disable_g45();
  test_failures_g45();
  test_gen2_scanline();
  test_i830();
  test_takeover();
  test_load_detect();
  test_two_pipes_cxsr();
  test_dp_mn_written();
  if (g_failed) {
    printf("IntelDisplayLegacyModeSetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyModeSetTest: all passed\n");
  return 0;
}
