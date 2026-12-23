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

// The Ironlake/Sandy Bridge/Ivy Bridge mode-set sequence (DisplayLegacy.md section 12.3) against the register model: the plan
// (TRANSCONF fields, FDI lanes and M/N, PCH DP M/N and TRANS_DP_CTL, CPU eDP, every refusal), the enable order (CPU transcoder before
// the encoder, FDI PLLs, fitter, palette and watermarks before TRANSCONF_ENABLE, then FDI training, PCH PLL select and enable, PCH
// timings, FDI normal, PCH transcoder, plane, encoder), the disable order, the Cougar Point PLL sharing, the Ivy Bridge FDI
// bifurcation, failures (FDI that never locks, a PCH transcoder that never starts, no free PLL, a running pipe), the takeover of a
// matching firmware pipe and the switch-off of a mismatching one, and CPU/PCH underrun reporting masked during the sequence.
//
// Model: TRANSCONF and PCH_TRANSCONF state bits follow the enable bits (unless told to stick); PIPEDSL and PIPE_FRMCOUNT move while
// TRANSCONF is enabled; FDI_RX_IIR reports bit lock while both sides send pattern 1 and symbol lock with pattern 2 (unless the link is
// "dead"), write-one-to-clear.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPchModeSet.hpp"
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

uint64_t transconf(uint8_t pipe) { return 0x70008u + 0x1000u * pipe; }
uint64_t pipedsl(uint8_t pipe) { return 0x70000u + 0x1000u * pipe; }
uint64_t htotal(uint8_t pipe) { return 0x60000u + 0x1000u * pipe; }
uint64_t data_m1(uint8_t pipe) { return 0x60030u + 0x1000u * pipe; }
uint64_t tx_ctl(uint8_t pipe) { return 0x60100u + 0x1000u * pipe; }
uint64_t rx_ctl(uint8_t pipe) { return 0xF000Cu + 0x1000u * pipe; }
uint64_t rx_iir(uint8_t pipe) { return 0xF0014u + 0x1000u * pipe; }
uint64_t pch_transconf(uint8_t t) { return 0xF0008u + 0x1000u * t; }
uint64_t pch_htotal(uint8_t t) { return 0xE0000u + 0x1000u * t; }
uint64_t pch_data_m1(uint8_t t) { return 0xE0030u + 0x1000u * t; }
uint64_t pch_dpll(uint8_t pll) { return 0xC6014u + 4u * pll; }
uint64_t trans_dp_ctl(uint8_t t) { return 0xE0300u + 0x1000u * t; }
uint64_t dspcntr(uint8_t pipe) { return 0x70180u + 0x1000u * pipe; }
uint64_t pf_ctl(uint8_t i) { return 0x68080u + 0x800u * i; }
constexpr uint64_t kPchDpllSel = 0xC7000;
constexpr uint64_t kSouthChicken1 = 0xC2000;
constexpr uint64_t kPchHdmic = 0xE1150;

class FakeEncoder final : public IModeSetEncoder {
 public:
  explicit FakeEncoder(RegisterModel& mmio) : mmio_(mmio) {}
  uint32_t outputs() const override { return bits; }
  PllOutput pll_output() const override { return output; }
  Optional<DpLinkConfig> dp_link() const override {
    if (!dp) return {};
    return link;
  }
  Optional<uint8_t> dp_port() const override {
    if (!dp) return {};
    return port;
  }
  bool dp_enhanced_framing() const override { return true; }
  DisplayStatus pre_enable(const EncoderContext& c) override { return step("pre_enable", c, fail_pre_enable); }
  DisplayStatus enable(const EncoderContext& c) override { return step("enable", c, DisplayStatus::Ok); }
  DisplayStatus disable(const EncoderContext& c) override { return step("disable", c, DisplayStatus::Ok); }
  DisplayStatus post_disable(const EncoderContext& c) override { return step("post_disable", c, DisplayStatus::Ok); }

  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& c : calls) out.push_back(c.first);
    return out;
  }
  size_t at(const char* name) const {
    for (const auto& c : calls)
      if (c.first == name) return c.second;
    return ~size_t{0};
  }

  uint32_t bits = kOutputHdmiC;
  PllOutput output = PllOutput::Hdmi;
  bool dp = false;
  uint8_t port = 2;
  DpLinkConfig link;
  DisplayStatus fail_pre_enable = DisplayStatus::Ok;
  std::vector<std::pair<std::string, size_t>> calls;

 private:
  DisplayStatus step(const char* name, const EncoderContext&, DisplayStatus result) {
    calls.push_back({name, mmio_.write_count()});
    return result;
  }
  RegisterModel& mmio_;
};

struct Model {
  bool fdi_dead = false;
  bool pch_stuck = false;
};

void model(Rig& rig, Model& m) {
  const bool ivb = rig.chip.platform == Platform::IvyBridge;
  const bool cpt = rig.chip.pch == Pch::CougarPoint;
  for (uint8_t pipe = 0; pipe < 3; ++pipe) {
    const uint64_t conf = transconf(pipe);
    rig.mmio.define(conf).read_only(0x40000000u).on_write([&rig, conf](uint64_t v) {
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
    });
    rig.mmio.define(pipedsl(pipe)).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 800 : v;
    });
    rig.mmio.define(0x70040u + 0x1000u * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v;
    });
    const uint64_t pconf = pch_transconf(pipe);
    rig.mmio.define(pconf).read_only(0x40000000u).on_write([&rig, &m, pconf](uint64_t v) {
      if (m.pch_stuck) return;
      rig.mmio.poke(pconf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
    });
    rig.mmio.define(rx_iir(pipe)).write_one_to_clear(0x7FF).on_read([&rig, &m, pipe, ivb, cpt](uint64_t value) -> uint64_t {
      const uint32_t tx = static_cast<uint32_t>(rig.mmio.peek(tx_ctl(pipe)));
      const uint32_t rx = static_cast<uint32_t>(rig.mmio.peek(rx_ctl(pipe)));
      if (m.fdi_dead || !(tx & reg::kFdiTxEnable) || !(rx & reg::kFdiRxEnable)) return value;
      const uint32_t tp = ivb ? (tx >> 8) & 3 : (tx >> 28) & 3;
      const uint32_t rp = cpt ? (rx >> 8) & 3 : (rx >> 28) & 3;
      if (tp != rp) return value;
      if (tp == 0) value |= reg::kFdiRxBitLock;
      if (tp == 1) value |= reg::kFdiRxSymbolLock;
      return value;
    });
  }
}

DisplayMode mode_1080p() {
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

DisplayMode mode_720p() {
  DisplayMode m;
  m.clock_khz = 74250;
  m.hdisplay = 1280;
  m.hsync_start = 1390;
  m.hsync_end = 1430;
  m.htotal = 1650;
  m.vdisplay = 720;
  m.vsync_start = 725;
  m.vsync_end = 730;
  m.vtotal = 750;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

PrimaryPlane plane_for(uint8_t pipe, uint16_t w, uint16_t h) {
  PrimaryPlane p;
  p.plane = pipe;
  p.pipe = pipe;
  p.format = PixelFormat::Xrgb8888;
  p.surface = 0x00200000;
  p.stride = static_cast<uint32_t>(w) * 4;
  p.width = w;
  p.height = h;
  return p;
}

size_t first_write(const RegisterModel& mmio, uint64_t offset, uint32_t mask, uint32_t value, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && (all[i].value & mask) == value) return i;
  return ~size_t{0};
}

IlkLatencies latencies(Platform p) {
  const Optional<IlkLatencies> l = decode_ilk_latencies(p, p == Platform::Ironlake ? (4u | 8u << 8) : 0, 12u | 4u << 8 | 8u << 16 | 10u << 24);
  return l.value_or(IlkLatencies{});
}

}  // namespace

static void test_plan() {
  const Chip snb = make_chip(Platform::SandyBridge, Pch::CougarPoint);
  RegisterModel scratch("scratch", 0x200000);
  FakeEncoder hdmi(scratch);
  PchPipeRequest r;
  r.pipe = 1;
  r.mode = mode_1080p();
  PipePlanCheck why = PipePlanCheck::NoPll;
  Optional<PchPipePlan> plan = plan_pch_pipe(snb, r, hdmi, &why);
  CHECK(plan.has_value() && why == PipePlanCheck::Ok);
  if (plan.has_value()) {
    CHECK(plan->pch && !plan->cpu_edp && plan->fdi_lanes == 2 && plan->has_cpu_mn && !plan->has_pch_mn && !plan->has_trans_dp_ctl);
    const Optional<LinkMN> mn = compute_link_mn(24, 2, 148500, 270000);
    CHECK(mn.has_value() && plan->cpu_mn.data_m == mn->data_m && plan->cpu_mn.link_n == mn->link_n);
    CHECK(plan->transconf == (reg::kTransconfBpc8 | reg::kTransconfInterlacePfPdIlk));
    CHECK(plan->pch_settings.hdmi && !plan->pch_settings.sdvo);
    CHECK(plan->dividers.dot > 147000 && plan->dividers.dot < 150000 && (plan->dpll.dpll & reg::kDpllVcoEnable));
  }
  // TRANSCONF fields.
  PchPipeRequest t = r;
  t.bpc = 12;
  t.limited_range = true;
  t.ycbcr_output = true;
  t.msa_timing_delay = 2;
  t.gamma = GammaMode::Precision10;
  t.mode.interlace = true;
  CHECK(pch_transconf(t, false) == (reg::kTransconfBpc12 | reg::kTransconfInterlaceIfIdIlk | reg::kTransconfColorRangeSelect |
                                    reg::kTransconfOutputColorspaceYuv709 | reg::kTransconfGammaModeMaskIlk.place(1) |
                                    reg::kTransconfMsaTimingDelayMask.place(2)));
  CHECK((pch_transconf(t, true) & reg::kTransconfColorRangeSelect) == 0);   // SDVO sets the range in the device
  t = r;
  t.bpc = 6;
  t.dither = true;
  CHECK(pch_transconf(t, false) == (reg::kTransconfBpc6 | reg::kTransconfDitherEn));

  // Refusals.
  CHECK(!plan_pch_pipe(make_chip(Platform::G45), r, hdmi, &why) && why == PipePlanCheck::WrongPlatform);
  CHECK(!plan_pch_pipe(make_chip(Platform::Haswell, Pch::LynxPointH), r, hdmi, &why) && why == PipePlanCheck::WrongPlatform);
  PchPipeRequest bad = r;
  bad.pipe = 2;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::NoSuchPipe);
  bad = r;
  bad.bpc = 7;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::BadBpc);
  bad = r;
  bad.gamma = GammaMode::Legacy10;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::GammaUnsupported);
  bad.gamma = GammaMode::Split;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::GammaUnsupported);
  CHECK(plan_pch_pipe(make_chip(Platform::IvyBridge, Pch::CougarPoint), bad, hdmi, &why).has_value());
  bad = r;
  bad.mode.clock_khz = 0;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::ModeInvalid);
  // Ironlake needs the FDI link clock (FDI_PLL_BIOS_0).
  const Chip ilk = make_chip(Platform::Ironlake, Pch::IbexPeak);
  CHECK(!plan_pch_pipe(ilk, r, hdmi, &why) && why == PipePlanCheck::FdiLanes);
  bad = r;
  bad.fdi_link_khz = 270000;
  CHECK(plan_pch_pipe(ilk, bad, hdmi, &why).has_value());
  // Ivy Bridge: pipe C takes at most 2 lanes and only with pipe B at 2 or fewer; a 4-lane pipe B excludes pipe C.
  const Chip ivb = make_chip(Platform::IvyBridge, Pch::CougarPoint);
  DisplayMode big = mode_1080p();
  big.clock_khz = 297000;   // 4 lanes at 24 bpp (with the 5% margin)
  big.htotal = 4400 / 2 + 1000;
  bad = r;
  bad.pipe = 2;
  bad.mode = big;
  CHECK(!plan_pch_pipe(ivb, bad, hdmi, &why) && why == PipePlanCheck::FdiLanes);
  bad.pipe = 1;
  bad.fdi_lanes_c = 2;
  CHECK(!plan_pch_pipe(ivb, bad, hdmi, &why) && why == PipePlanCheck::FdiLanes);
  bad.fdi_lanes_c = 0;
  const Optional<PchPipePlan> wide = plan_pch_pipe(ivb, bad, hdmi, &why);
  CHECK(wide.has_value() && wide->fdi_lanes == 4);
  // Beyond four lanes.
  bad = r;
  bad.bpc = 12;
  bad.mode.clock_khz = 340000;
  bad.mode.htotal = 2200;
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::FdiLanes);
  // The fitter and the plane.
  bad = r;
  bad.source_width = 1280;
  bad.source_height = 720;
  const Optional<PchPipePlan> fitted = plan_pch_pipe(snb, bad, hdmi, &why);
  CHECK(fitted.has_value() && fitted->fitter && fitted->fit_registers.pf_win_sz == ((1920u << 16) | 1080u));
  bad.has_plane = true;
  bad.plane = plane_for(0, 1280, 720);
  CHECK(!plan_pch_pipe(snb, bad, hdmi, &why) && why == PipePlanCheck::PlaneRefused);

  // PCH DisplayPort C on Cougar Point: PCH M/N, TRANS_DP_CTL, the fixed DP dividers.
  FakeEncoder dp(scratch);
  dp.dp = true;
  dp.port = 2;
  dp.bits = kOutputDpC;
  dp.output = PllOutput::DisplayPort;
  dp.link.lanes = 4;
  dp.link.rate_khz = 270000;
  plan = plan_pch_pipe(snb, r, dp, &why);
  CHECK(plan.has_value() && plan->pch && plan->has_pch_mn && plan->has_trans_dp_ctl && plan->port_clock_khz == 270000);
  if (plan.has_value()) {
    CHECK(plan->trans_dp_ctl == cpt_trans_dp_ctl(2, 8, true, true, true).value_or(0));
    const Optional<LinkMN> mn = compute_link_mn(24, 4, 148500, 270000);
    CHECK(mn.has_value() && plan->pch_mn.data_m == mn->data_m);
  }
  // ... on Ibex Peak there is no TRANS_DP_CTL.
  PchPipeRequest ir = r;
  ir.fdi_link_khz = 270000;
  plan = plan_pch_pipe(ilk, ir, dp, &why);
  CHECK(plan.has_value() && plan->has_pch_mn && !plan->has_trans_dp_ctl);
  dp.link.lanes = 1;
  CHECK(!plan_pch_pipe(snb, r, dp, &why) && why == PipePlanCheck::BadLink);
  // CPU eDP (port A): no FDI and no PCH PLL; the DP M/N in the CPU transcoder.
  FakeEncoder edp(scratch);
  edp.dp = true;
  edp.port = 0;
  edp.bits = kOutputDpA;
  edp.output = PllOutput::DisplayPort;
  edp.link.lanes = 2;
  edp.link.rate_khz = 270000;
  PchPipeRequest er;
  er.mode = mode_720p();
  er.msa_timing_delay = 1;
  plan = plan_pch_pipe(snb, er, edp, &why);
  CHECK(plan.has_value() && plan->cpu_edp && !plan->pch && plan->has_cpu_mn && plan->fdi_lanes == 0 && plan->port_clock_khz == 270000);
  if (plan.has_value()) {
    const Optional<LinkMN> mn = compute_link_mn(24, 2, 74250, 270000);
    CHECK(mn.has_value() && plan->cpu_mn.link_m == mn->link_m && plan->cpu_mn.link_n == mn->link_n);
  }
}

static void test_enable_disable_snb() {
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  InterruptConfig ic;
  DisplayInterrupts irq(rig.io, ic);
  irq.install();
  const IlkLatencies lat = latencies(Platform::SandyBridge);
  PchModeSetConfig config;
  config.interrupts = &irq;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  FakeEncoder enc(rig.mmio);
  PchPipeRequest r;
  r.pipe = 1;
  r.mode = mode_1080p();
  r.source_width = 1280;
  r.source_height = 720;
  r.has_plane = true;
  r.plane = plane_for(1, 1280, 720);
  const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable"}));
  CHECK(ms.pipe_in_use(1) && ms.pll_of(1).value_or(9) == 0);
  // Step order.
  const size_t mn = first_write(rig.mmio, data_m1(1), 0xFFFFFFFF, data_m_register(plan->cpu_mn));
  const size_t timings = first_write(rig.mmio, htotal(1), 0xFFFFFFFF, plan->timings.htotal);
  const size_t conf_off = first_write(rig.mmio, transconf(1), 0xFFFFFFFF, plan->transconf);
  const size_t fdi_pll = first_write(rig.mmio, rx_ctl(1), reg::kFdiRxPllEnable, reg::kFdiRxPllEnable);
  const size_t fitter = first_write(rig.mmio, pf_ctl(1), reg::kPfEnable, reg::kPfEnable);
  const size_t conf_on = first_write(rig.mmio, transconf(1), reg::kTransconfEnable, reg::kTransconfEnable);
  const size_t train = first_write(rig.mmio, tx_ctl(1), reg::kFdiTxEnable, reg::kFdiTxEnable);
  const size_t sel = first_write(rig.mmio, kPchDpllSel, 1u << 7, 1u << 7);
  const size_t pll = first_write(rig.mmio, pch_dpll(0), reg::kDpllVcoEnable, reg::kDpllVcoEnable);
  const size_t pch_timings = first_write(rig.mmio, pch_htotal(1), 0xFFFFFFFF, plan->timings.htotal);
  const size_t pch_on = first_write(rig.mmio, pch_transconf(1), reg::kTransEnable, reg::kTransEnable);
  const size_t plane = first_write(rig.mmio, dspcntr(1), reg::kDispEnable, reg::kDispEnable);
  CHECK(mn < timings && timings < conf_off && conf_off < enc.at("pre_enable") && enc.at("pre_enable") <= fdi_pll);
  CHECK(fdi_pll < fitter && fitter < conf_on && conf_on < train && train < sel && sel < pll && pll < pch_timings);
  CHECK(pch_timings < pch_on && pch_on < plane && plane < enc.at("enable") && enc.at("enable") != ~size_t{0});
  CHECK(rig.mmio.peek(trans_dp_ctl(1)) == 0);   // not a DP output
  CHECK(irq.underrun_reporting(1) && (irq.enabled_pipe_events(1) & kPipeVblank));
  CHECK(ms.fdi_lanes_in_use(1) == 2 && ms.fdi_lanes_in_use(0) == 0);
  CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::WrongState);

  // Disable order.
  const size_t mid = rig.mmio.write_count();
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  CHECK((enc.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable"}));
  const size_t plane_off = first_write(rig.mmio, dspcntr(1), reg::kDispEnable, 0, mid);
  const size_t cpu_off = first_write(rig.mmio, transconf(1), reg::kTransconfEnable, 0, mid);
  const size_t fit_off = first_write(rig.mmio, pf_ctl(1), 0xFFFFFFFF, 0, mid);
  const size_t fdi_off = first_write(rig.mmio, tx_ctl(1), reg::kFdiTxEnable, 0, mid);
  const size_t pch_off = first_write(rig.mmio, pch_transconf(1), reg::kTransEnable, 0, mid);
  const size_t sel_off = first_write(rig.mmio, kPchDpllSel, 1u << 7, 0, mid);
  const size_t fdi_pll_off = first_write(rig.mmio, rx_ctl(1), reg::kFdiRxPllEnable, 0, mid);
  const size_t pll_off = first_write(rig.mmio, pch_dpll(0), 0xFFFFFFFF, 0, mid);
  CHECK(enc.at("disable") <= plane_off && plane_off < cpu_off && cpu_off < fit_off && fit_off < fdi_off && fdi_off <= enc.at("post_disable"));
  CHECK(enc.at("post_disable") <= pch_off && pch_off < sel_off && sel_off < fdi_pll_off && fdi_pll_off < pll_off && pll_off != ~size_t{0});
  CHECK(!ms.pipe_in_use(1) && !ms.pll_of(1).has_value() && !irq.underrun_reporting(1));
  CHECK(ms.disable_pipe(1) == DisplayStatus::WrongState);
  CHECK(rig.mmio.violations().empty());
}

static void test_dp_and_sharing_ivb() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  const IlkLatencies lat = latencies(Platform::IvyBridge);
  PchModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  // PCH DP C on pipe A: PCH M/N and TRANS_DP_CTL before the PCH transcoder.
  FakeEncoder dp(rig.mmio);
  dp.dp = true;
  dp.port = 2;
  dp.bits = kOutputDpC;
  dp.output = PllOutput::DisplayPort;
  dp.link.lanes = 4;
  dp.link.rate_khz = 270000;
  PchPipeRequest r;
  r.mode = mode_1080p();
  const Optional<PchPipePlan> a = plan_pch_pipe(rig.chip, r, dp);
  CHECK(a.has_value() && ms.enable_pipe(a.value(), dp) == DisplayStatus::Ok);
  if (!a.has_value()) return;
  CHECK(rig.mmio.peek(pch_data_m1(0)) == data_m_register(a->pch_mn));
  CHECK(rig.mmio.peek(trans_dp_ctl(0)) == a->trans_dp_ctl);
  CHECK(first_write(rig.mmio, trans_dp_ctl(0), 0xFFFFFFFF, a->trans_dp_ctl) < first_write(rig.mmio, pch_transconf(0), reg::kTransEnable, reg::kTransEnable));
  // Two HDMI pipes with the same clock share PLL B; the PLL is programmed once and stops with its last user.
  FakeEncoder h1(rig.mmio), h2(rig.mmio);
  PchPipeRequest rb;
  rb.pipe = 1;
  rb.mode = mode_720p();
  const Optional<PchPipePlan> b = plan_pch_pipe(rig.chip, rb, h1);
  CHECK(b.has_value() && b->fdi_lanes == 1);
  if (!b.has_value()) return;
  CHECK(ms.enable_pipe(b.value(), h1) == DisplayStatus::Ok && ms.pll_of(1).value_or(9) == 1);
  // Pipe B with one lane: pipes B and C split the eight lanes (bifurcation on, set while both receivers were off).
  CHECK((rig.mmio.peek(kSouthChicken1) & reg::kFdiBcBifurcationSelect) != 0);
  rb.pipe = 2;
  rb.fdi_lanes_b = 1;
  const Optional<PchPipePlan> c = plan_pch_pipe(rig.chip, rb, h2);
  CHECK(c.has_value());
  if (!c.has_value()) return;
  const size_t pll_writes = rig.mmio.writes_to(pch_dpll(1)).size();
  CHECK(ms.enable_pipe(c.value(), h2) == DisplayStatus::Ok && ms.pll_of(2).value_or(9) == 1);
  CHECK(rig.mmio.writes_to(pch_dpll(1)).size() == pll_writes);
  CHECK((rig.mmio.peek(kPchDpllSel) & ((1u << 11) | (1u << 8))) == ((1u << 11) | (1u << 8)));   // transcoder C enabled, PLL B
  // A third clock finds no PLL: refused before anything is written.
  FakeEncoder h3(rig.mmio);
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(pch_dpll(1)) & reg::kDpllVcoEnable) != 0);   // pipe C still uses it
  CHECK(ms.disable_pipe(2) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(pch_dpll(1)) & reg::kDpllVcoEnable) == 0);
  CHECK(rig.mmio.violations().empty());
}

static void test_no_pll_and_running_pipe() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  const IlkLatencies lat = latencies(Platform::IvyBridge);
  PchModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  FakeEncoder e0(rig.mmio), e1(rig.mmio), e2(rig.mmio);
  PchPipeRequest r;
  r.mode = mode_1080p();
  const Optional<PchPipePlan> a = plan_pch_pipe(rig.chip, r, e0);
  r.pipe = 1;
  r.mode = mode_720p();
  const Optional<PchPipePlan> b = plan_pch_pipe(rig.chip, r, e1);
  CHECK(a.has_value() && b.has_value());
  if (!a.has_value() || !b.has_value()) return;
  CHECK(ms.enable_pipe(a.value(), e0) == DisplayStatus::Ok && ms.enable_pipe(b.value(), e1) == DisplayStatus::Ok);
  r.pipe = 2;
  r.fdi_lanes_b = 1;
  r.mode.clock_khz = 65000;   // a third clock
  r.mode.htotal = 1344;
  r.mode.hdisplay = 1024;
  r.mode.hsync_start = 1048;
  r.mode.hsync_end = 1184;
  r.mode.vdisplay = 768;
  r.mode.vsync_start = 771;
  r.mode.vsync_end = 777;
  r.mode.vtotal = 806;
  const Optional<PchPipePlan> c = plan_pch_pipe(rig.chip, r, e2);
  CHECK(c.has_value());
  if (!c.has_value()) return;
  const size_t before = rig.mmio.write_count();
  CHECK(ms.enable_pipe(c.value(), e2) == DisplayStatus::WrongState && rig.mmio.write_count() == before && e2.calls.empty());
  // A pipe the firmware runs is refused.
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  rig.mmio.poke(transconf(1), reg::kTransconfEnable);
  CHECK(ms.enable_pipe(b.value(), e1) == DisplayStatus::WrongState);
  rig.mmio.poke(transconf(1), 0);
  // Pipe B at three lanes while pipe C uses FDI: refused by the lane check.
  CHECK(ms.enable_pipe(c.value(), e2) == DisplayStatus::Ok);
  PchPipeRequest wide;
  wide.pipe = 1;
  wide.mode = mode_1080p();
  wide.mode.clock_khz = 297000;
  wide.mode.htotal = 3200;
  const Optional<PchPipePlan> w = plan_pch_pipe(rig.chip, wide, e1);
  CHECK(w.has_value() && w->fdi_lanes == 4);
  if (w.has_value()) CHECK(ms.enable_pipe(w.value(), e1) == DisplayStatus::WrongState);
}

static void test_failures() {
  {  // FDI never locks: LinkFailed, the whole pipe taken down again, nothing reserved.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    Model m;
    m.fdi_dead = true;
    model(rig, m);
    const IlkLatencies lat = latencies(Platform::SandyBridge);
    PchModeSetConfig config;
    config.latencies = &lat;
    IntelDisplayLegacyPchModeSet ms(rig.io, config);
    FakeEncoder enc(rig.mmio);
    PchPipeRequest r;
    r.mode = mode_1080p();
    const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, enc);
    CHECK(plan.has_value() && ms.enable_pipe(plan.value(), enc) == DisplayStatus::LinkFailed);
    CHECK(!ms.pipe_in_use(0) && !ms.pll_of(0).has_value());
    CHECK((rig.mmio.peek(transconf(0)) & reg::kTransconfEnable) == 0 && (rig.mmio.peek(rx_ctl(0)) & reg::kFdiRxPllEnable) == 0);
    CHECK((rig.mmio.peek(tx_ctl(0)) & reg::kFdiTxEnable) == 0);
    CHECK((enc.names() == std::vector<std::string>{"pre_enable", "disable", "post_disable"}));
    CHECK(rig.mmio.writes_to(pch_dpll(0)).empty());
    // The link recovers: the next attempt works.
    m.fdi_dead = false;
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  }
  {  // The PCH transcoder never starts: Timeout, and the PLL it took is stopped again.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    Model m;
    m.pch_stuck = true;
    model(rig, m);
    const IlkLatencies lat = latencies(Platform::SandyBridge);
    PchModeSetConfig config;
    config.latencies = &lat;
    IntelDisplayLegacyPchModeSet ms(rig.io, config);
    FakeEncoder enc(rig.mmio);
    PchPipeRequest r;
    r.mode = mode_1080p();
    const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, enc);
    CHECK(plan.has_value() && ms.enable_pipe(plan.value(), enc) == DisplayStatus::Timeout);
    CHECK(!ms.pipe_in_use(0) && !ms.pll_of(0).has_value() && rig.mmio.peek(pch_dpll(0)) == 0);
    CHECK((rig.mmio.peek(kPchDpllSel) & 0xF) == 0);
  }
  {  // Pre-enable refused: only its post-disable runs; no FDI write.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    Model m;
    model(rig, m);
    rig.mmio.poke(0x46000, 25);   // FDI_PLL_BIOS_0: 270 MHz
    const IlkLatencies lat = latencies(Platform::Ironlake);
    PchModeSetConfig config;
    config.latencies = &lat;
    IntelDisplayLegacyPchModeSet ms(rig.io, config);
    CHECK(ms.fdi_link_khz() == 270000);
    FakeEncoder enc(rig.mmio);
    enc.fail_pre_enable = DisplayStatus::InvalidArgument;
    PchPipeRequest r;
    r.mode = mode_1080p();
    r.fdi_link_khz = ms.fdi_link_khz();
    const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, enc);
    CHECK(plan.has_value() && ms.enable_pipe(plan.value(), enc) == DisplayStatus::InvalidArgument);
    CHECK((enc.names() == std::vector<std::string>{"pre_enable", "post_disable"}));
    CHECK(rig.mmio.writes_to(rx_ctl(0)).empty() && !ms.pipe_in_use(0));
    // Ironlake works end to end (Ibex Peak: PLL A for transcoder A, no PCH_DPLL_SEL write).
    enc.fail_pre_enable = DisplayStatus::Ok;
    CHECK(ms.enable_pipe(plan.value(), enc) == DisplayStatus::Ok && ms.pll_of(0).value_or(9) == 0);
    CHECK(rig.mmio.writes_to(kPchDpllSel).empty());
    CHECK(ms.disable_pipe(0) == DisplayStatus::Ok && rig.mmio.peek(pch_dpll(0)) == 0);
    Rig other(Platform::G45);
    IntelDisplayLegacyPchModeSet wrong(other.io, config);
    CHECK(wrong.enable_pipe(plan.value(), enc) == DisplayStatus::WrongPlatform && wrong.disable_pipe(0) == DisplayStatus::WrongPlatform);
  }
}

static void test_cpu_edp() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  const IlkLatencies lat = latencies(Platform::IvyBridge);
  PchModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  FakeEncoder edp(rig.mmio);
  edp.dp = true;
  edp.port = 0;
  edp.bits = kOutputDpA;
  edp.output = PllOutput::DisplayPort;
  edp.link.lanes = 2;
  edp.link.rate_khz = 270000;
  PchPipeRequest r;
  r.mode = mode_720p();
  const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, edp);
  CHECK(plan.has_value() && ms.enable_pipe(plan.value(), edp) == DisplayStatus::Ok);
  if (!plan.has_value()) return;
  CHECK(rig.mmio.peek(data_m1(0)) == data_m_register(plan->cpu_mn));
  CHECK(rig.mmio.writes_to(rx_ctl(0)).empty() && rig.mmio.writes_to(tx_ctl(0)).empty() && rig.mmio.writes_to(pch_dpll(0)).empty());
  CHECK(rig.mmio.writes_to(pch_transconf(0)).empty() && !ms.pll_of(0).has_value());
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
  CHECK((edp.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable"}));
}

static void test_takeover() {
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  const IlkLatencies lat = latencies(Platform::SandyBridge);
  PchModeSetConfig config;
  config.latencies = &lat;
  // The firmware lights HDMI C on pipe B with the unit's own port register (so the readout finds the port).
  FakeEncoder enc(rig.mmio);
  PchPipeRequest r;
  r.pipe = 1;
  r.mode = mode_1080p();
  const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, enc);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  {
    IntelDisplayLegacyPchModeSet firmware(rig.io, config);
    CHECK(firmware.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  }
  rig.mmio.poke(kPchHdmic, reg::kSdvoEnable | (1u << 29));   // HDMI C on, transcoder B (Cougar Point port select)
  ReadoutClocks clocks{120000, 0, 0};
  {
    IntelDisplayLegacyPchModeSet ms(rig.io, config);
    const size_t transconf_writes = rig.mmio.writes_to(transconf(1)).size();
    TakeoverResult result;
    CHECK(ms.take_over(plan.value(), enc, clocks, &result) == DisplayStatus::Ok);
    CHECK(result.adopted && result.mismatch == 0 && result.firmware_active && ms.pipe_in_use(1) && ms.pll_of(1).value_or(9) == 0);
    CHECK(rig.mmio.writes_to(transconf(1)).size() == transconf_writes);
    CHECK(ms.take_over(plan.value(), enc, clocks, &result) == DisplayStatus::WrongState);
    // The adopted pipe is disabled through the ordinary sequence.
    CHECK(ms.disable_pipe(1) == DisplayStatus::Ok && rig.mmio.peek(pch_dpll(0)) == 0);
  }
  // Another mode: the firmware's port, transcoders, FDI and PLL go off first, then the new mode.
  {
    IntelDisplayLegacyPchModeSet firmware(rig.io, config);
    CHECK(firmware.enable_pipe(plan.value(), enc) == DisplayStatus::Ok);
  }
  rig.mmio.poke(kPchHdmic, reg::kSdvoEnable | (1u << 29));
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  PchPipeRequest other = r;
  other.mode = mode_720p();
  const Optional<PchPipePlan> next = plan_pch_pipe(rig.chip, other, enc);
  CHECK(next.has_value());
  if (!next.has_value()) return;
  const size_t before = rig.mmio.write_count();
  TakeoverResult result;
  CHECK(ms.take_over(next.value(), enc, clocks, &result) == DisplayStatus::Ok);
  CHECK(!result.adopted && result.firmware_active && (result.mismatch & kMismatchTimings));
  const size_t port_off = first_write(rig.mmio, kPchHdmic, reg::kSdvoEnable, 0, before);
  const size_t pch_off = first_write(rig.mmio, pch_transconf(1), reg::kTransEnable, 0, before);
  const size_t pll_off = first_write(rig.mmio, pch_dpll(0), 0xFFFFFFFF, 0, before);
  const size_t new_timings = first_write(rig.mmio, htotal(1), 0xFFFFFFFF, next->timings.htotal, before);
  CHECK(port_off < pch_off && pch_off < pll_off && pll_off < new_timings && new_timings != ~size_t{0});
  CHECK(ms.pipe_in_use(1) && (rig.mmio.peek(pch_transconf(1)) & reg::kTransEnable));
}

static void test_underruns_masked() {
  // CPU and PCH underrun reporting are off from the start of the sequence and on again only at its end.
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  InterruptConfig ic;
  DisplayInterrupts irq(rig.io, ic);
  irq.install();
  const IlkLatencies lat = latencies(Platform::SandyBridge);
  PchModeSetConfig config;
  config.interrupts = &irq;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  FakeEncoder enc(rig.mmio);
  bool reporting_during_enable = true;
  struct Probe final : public IModeSetEncoder {
    Probe(DisplayInterrupts& i, bool& flag) : irq(i), seen(flag) {}
    uint32_t outputs() const override { return kOutputHdmiC; }
    PllOutput pll_output() const override { return PllOutput::Hdmi; }
    DisplayStatus pre_enable(const EncoderContext&) override { return DisplayStatus::Ok; }
    DisplayStatus enable(const EncoderContext& c) override {
      seen = irq.underrun_reporting(c.pipe);
      return DisplayStatus::Ok;
    }
    DisplayStatus disable(const EncoderContext&) override { return DisplayStatus::Ok; }
    DisplayStatus post_disable(const EncoderContext&) override { return DisplayStatus::Ok; }
    DisplayInterrupts& irq;
    bool& seen;
  } probe(irq, reporting_during_enable);
  (void)enc;
  CHECK(irq.set_underrun_reporting(0, true) == DisplayStatus::Ok);
  PchPipeRequest r;
  r.mode = mode_1080p();
  const Optional<PchPipePlan> plan = plan_pch_pipe(rig.chip, r, probe);
  CHECK(plan.has_value() && ms.enable_pipe(plan.value(), probe) == DisplayStatus::Ok);
  CHECK(!reporting_during_enable && irq.underrun_reporting(0));
}

// The pipe lifecycle across a loss of display state (sections 15.6, 15.7): suspend disables and keeps both pipes and their shared PLL
// goes off; resume sets them again in pipe order sharing the PLL again; forget (after a reset) runs only the encoder steps, writes no
// PLL or transcoder register and gives the PLL up; the platform rule.
static void test_lifecycle_ivb() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  Model m;
  model(rig, m);
  const IlkLatencies lat = latencies(Platform::IvyBridge);
  PchModeSetConfig config;
  config.latencies = &lat;
  IntelDisplayLegacyPchModeSet ms(rig.io, config);
  FakeEncoder e0(rig.mmio), e1(rig.mmio);
  PchPipeRequest r;
  r.mode = mode_720p();
  const Optional<PchPipePlan> a = plan_pch_pipe(rig.chip, r, e0);
  r.pipe = 1;
  const Optional<PchPipePlan> b = plan_pch_pipe(rig.chip, r, e1);
  CHECK(a.has_value() && b.has_value());
  if (!a.has_value() || !b.has_value()) return;
  CHECK(ms.enable_pipe(*a, e0) == DisplayStatus::Ok && ms.enable_pipe(*b, e1) == DisplayStatus::Ok);
  const uint8_t pll = ms.pll_of(0).value_or(9);
  CHECK(pll < 2 && ms.pll_of(1).value_or(9) == pll && ms.kept_pipes() == 0);

  CHECK(ms.suspend_pipes() == DisplayStatus::Ok);
  CHECK(!ms.pipe_in_use(0) && !ms.pipe_in_use(1) && ms.kept_pipes() == 3 && !ms.pll_of(0).has_value());
  CHECK((rig.mmio.peek(pch_dpll(pll)) & reg::kDpllVcoEnable) == 0);
  CHECK(e1.at("disable") < e0.at("disable"));   // the higher pipe first
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.kept_pipes() == 0);
  CHECK(ms.pipe_in_use(0) && ms.pipe_in_use(1) && ms.pll_of(0).value_or(9) == ms.pll_of(1).value_or(8));
  CHECK(e0.names().back() == "enable" && e0.calls.back().second < e1.calls.back().second);   // pipe A first
  CHECK((rig.mmio.peek(pch_transconf(0)) & reg::kTransEnable) != 0 && (rig.mmio.peek(pch_transconf(1)) & reg::kTransEnable) != 0);

  // A reset: forget without PLL or transcoder writes, then everything again from the reset state.
  const size_t dpll_writes = rig.mmio.writes_to(pch_dpll(0)).size() + rig.mmio.writes_to(pch_dpll(1)).size();
  const size_t conf_writes = rig.mmio.writes_to(pch_transconf(0)).size() + rig.mmio.writes_to(0x70008).size();
  CHECK(ms.forget_pipes() == DisplayStatus::Ok && ms.kept_pipes() == 3 && !ms.pipe_in_use(0) && !ms.pll_of(0).has_value());
  CHECK(rig.mmio.writes_to(pch_dpll(0)).size() + rig.mmio.writes_to(pch_dpll(1)).size() == dpll_writes);
  CHECK(rig.mmio.writes_to(pch_transconf(0)).size() + rig.mmio.writes_to(0x70008).size() == conf_writes);
  CHECK(e0.names().back() == "post_disable" && e1.names().back() == "post_disable");   // the encoder steps ran
  rig.mmio.reset();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && ms.pipe_in_use(0) && ms.pipe_in_use(1));
  CHECK((rig.mmio.peek(pch_dpll(ms.pll_of(0).value_or(0))) & reg::kDpllVcoEnable) != 0);
  // Nothing kept: nothing done.
  const size_t before = rig.mmio.write_count();
  CHECK(ms.resume_pipes({}) == DisplayStatus::Ok && rig.mmio.write_count() == before);

  Rig g45(Platform::G45);
  IntelDisplayLegacyPchModeSet wrong(g45.io, PchModeSetConfig{});
  CHECK(wrong.suspend_pipes() == DisplayStatus::WrongPlatform && wrong.forget_pipes() == DisplayStatus::WrongPlatform &&
        wrong.resume_pipes({}) == DisplayStatus::WrongPlatform);
}

int main() {
  test_plan();
  test_enable_disable_snb();
  test_dp_and_sharing_ivb();
  test_no_pll_and_running_pipe();
  test_failures();
  test_cpu_edp();
  test_takeover();
  test_underruns_masked();
  test_lifecycle_ivb();
  if (g_failed) {
    printf("IntelDisplayLegacyPchModeSetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPchModeSetTest: all passed\n");
  return 0;
}
