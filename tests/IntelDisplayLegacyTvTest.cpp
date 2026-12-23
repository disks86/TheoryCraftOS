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

// The TV encoder (DisplayLegacy.md section 12.13.4) against values worked out by hand from the document and DisplayLegacy.Tv.md: the
// native pipe timing of the TV modes, the refresh rule, the scaling to a source with the default margins, the vertical filter bypass
// (margin split, the interlaced half-clock pipe), the refusals (Gen3 1080p@50/60, component-only modes on composite, too tall, bad
// margins); every pre-enable value of NTSC-M composite on i915GM and 720p component on GM45; the write order of pre-enable (filter
// control before the window size, the 206 filter dwords, TV_DAC then TV_CTL), enable after a vblank, disable; presence (fuse, VBT, the
// DAC bit); load detection with a DAC sense model for every connector (GM45 without the sense controls) and the TV hotplug pin taken out
// meanwhile; the encoder in the GMCH mode set (the PLL at the TV clock, the readout finds the TV) and the temporary detection pipe (never
// one a previous driver still runs).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTv.hpp"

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

constexpr uint64_t kTvCtl = 0x68000;
constexpr uint64_t kTvDac = 0x68004;

// A mode of the given active size at `hz` (blanking 160 x 45).
static DisplayMode mode_of(uint16_t w, uint16_t h, uint32_t hz) {
  DisplayMode m;
  m.hdisplay = w;
  m.hsync_start = static_cast<uint16_t>(w + 16);
  m.hsync_end = static_cast<uint16_t>(w + 112);
  m.htotal = static_cast<uint16_t>(w + 160);
  m.vdisplay = h;
  m.vsync_start = static_cast<uint16_t>(h + 10);
  m.vsync_end = static_cast<uint16_t>(h + 12);
  m.vtotal = static_cast<uint16_t>(h + 45);
  m.clock_khz = static_cast<uint32_t>(uint64_t{m.htotal} * m.vtotal * hz / 1000);
  return m;
}

// TRANSCONF state follows the enable bit (Gen4); PIPEDSL and the frame counter move while the transcoder runs.
static void model_pipes(Rig& rig, bool gen4) {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint64_t conf = 0x70008 + 0x1000 * pipe;
    if (gen4) rig.mmio.define(conf).read_only(0x40000000u);
    rig.mmio.define(conf).on_write([&rig, conf, gen4](uint64_t v) {
      if (gen4) rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
    });
    rig.mmio.define(0x70000 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 806 : v;
    });
    rig.mmio.define(0x70040 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v;
    });
  }
}

// The TV DAC: with the encoder in monitor-detect mode, the sense bits read the load of `*attached` (bits 30:28 for A, B, C); the
// state-change enable bit is held unless `stuck_dac`.
struct DacModel {
  uint32_t attached = 0;
  bool stuck_dac = false;
  std::vector<uint32_t> sensed_with;   // the TV_DAC values written while in detect mode
};

static void model_dac(Rig& rig, DacModel& model) {
  rig.mmio.define(kTvDac).on_write([&rig, &model](uint64_t v) {
    uint32_t value = static_cast<uint32_t>(v);
    if (model.stuck_dac) value &= ~tv::kTvdacStateChgEn;
    const bool detecting = (rig.mmio.peek(kTvCtl) & tv::kTestModeMask) == tv::kTestModeMonitorDetect && (value & tv::kDacCtlOverride) != 0;
    if (detecting) {
      model.sensed_with.push_back(value);
      value = (value & ~tv::kTvdacSenseMask) | model.attached;
    }
    rig.mmio.poke(kTvDac, value);
  });
}

static bool same_mode(const DisplayMode& a, const DisplayMode& b) {
  return a.clock_khz == b.clock_khz && a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end &&
         a.htotal == b.htotal && a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end &&
         a.vtotal == b.vtotal && a.interlace == b.interlace;
}

static void test_native_modes() {
  // NTSC-M (interlaced, 8x): 27 MHz, 712 x 482 of 858 x 525.
  const DisplayMode ntsc = tv_native_mode(tv_mode(TvStandard::NtscM));
  DisplayMode want;
  want.clock_khz = 27000;
  want.hdisplay = 712; want.hsync_start = 733; want.hsync_end = 797; want.htotal = 858;
  want.vdisplay = 482; want.vsync_start = 497; want.vsync_end = 509; want.vtotal = 525;
  CHECK(same_mode(ntsc, want));
  CHECK(mode_refresh_hz(ntsc) == 60 && tv_vdisplay(tv_mode(TvStandard::NtscM)) == 482);
  // 720p@60 (progressive, 2x): 74.25 MHz, 1280 x 720 of 1650 x 750.
  const DisplayMode hd = tv_native_mode(tv_mode(TvStandard::Progressive720At60));
  want.clock_khz = 74250;
  want.hdisplay = 1280; want.hsync_start = 1349; want.hsync_end = 1429; want.htotal = 1650;
  want.vdisplay = 720; want.vsync_start = 731; want.vsync_end = 741; want.vtotal = 750;
  CHECK(same_mode(hd, want) && mode_refresh_hz(hd) == 60);
  // 1080p@60 (oversample 1): 148.5 MHz.
  CHECK(tv_native_mode(tv_mode(TvStandard::Progressive1080At60)).clock_khz == 148500);
  CHECK(tv_native_mode(tv_mode(TvStandard::Pal)).vdisplay == 574 && tv_native_mode(tv_mode(TvStandard::Pal)).vtotal == 625);

  // The standards per platform: Gen3 lacks the oversample-1 modes; desktop parts have no encoder.
  CHECK(tv_standard_supported(Platform::GM45, TvStandard::Progressive1080At60));
  CHECK(tv_standard_supported(Platform::I965GM, TvStandard::Progressive1080At50));
  CHECK(!tv_standard_supported(Platform::I945GM, TvStandard::Progressive1080At60));
  CHECK(!tv_standard_supported(Platform::I915GM, TvStandard::Progressive1080At50));
  CHECK(tv_standard_supported(Platform::I915GM, TvStandard::Progressive1080At30));
  CHECK(!tv_standard_supported(Platform::G45, TvStandard::NtscM) && !tv_standard_supported(Platform::I945G, TvStandard::Pal));

  // The 1 Hz rule against the TV mode's 59.94 Hz.
  CHECK(tv_refresh_accepted(tv_mode(TvStandard::NtscM), mode_of(640, 480, 60)));
  CHECK(!tv_refresh_accepted(tv_mode(TvStandard::NtscM), mode_of(640, 480, 50)));
  CHECK(!tv_refresh_accepted(tv_mode(TvStandard::Pal), mode_of(640, 480, 60)));
  CHECK(tv_refresh_accepted(tv_mode(TvStandard::Pal), mode_of(720, 576, 50)));
  DisplayMode bad = mode_of(640, 480, 60);
  bad.htotal = 0;
  CHECK(mode_refresh_hz(bad) == 0 && !tv_refresh_accepted(tv_mode(TvStandard::NtscM), bad));
}

static void test_plans() {
  TvSettings s;
  TvCheck why = TvCheck::Ok;
  {  // 640x480 on NTSC-M with the default margins: scaled (worked out by hand from steps 1 to 4).
    const Optional<TvPlan> plan = plan_tv(Platform::I915GM, s, mode_of(640, 480, 60), &why);
    CHECK(plan.has_value() && why == TvCheck::Ok);
    if (plan) {
      DisplayMode want;
      want.clock_khz = 33119;
      want.hdisplay = 640; want.hsync_start = 710; want.hsync_end = 776; want.htotal = 897;
      want.vdisplay = 480; want.vsync_start = 541; want.vsync_end = 555; want.vtotal = 616;
      CHECK(same_mode(plan->pipe_mode, want));
      CHECK(!plan->vfilter_bypass && plan->port_clock_khz == 108000 && plan->margins.top == 36 && plan->margins.bottom == 37);
      CHECK(validate_mode(Platform::I915GM, plan->pipe_mode, false) == ModeStatus::Ok);
    }
  }
  {  // A source of exactly the TV area (482 - 36 - 37 = 409 lines): the vertical filter is bypassed, the interlaced mode runs the pipe
     // interlaced at half the clock, the spare lines keep the margins' ratio.
    const Optional<TvPlan> plan = plan_tv(Platform::GM45, s, mode_of(612, 409, 60), &why);
    CHECK(plan.has_value());
    if (plan) {
      CHECK(plan->vfilter_bypass && plan->pipe_mode.interlace && plan->margins.top == 36 && plan->margins.bottom == 37);
      CHECK(plan->pipe_mode.vtotal == 525 && plan->pipe_mode.htotal == 858 && plan->pipe_mode.clock_khz == 13500);
    }
  }
  {  // Gen3, a 1280-wide source on 720p component: bypassed (too wide), nothing to spare, progressive (no interlace).
    TvSettings c;
    c.standard = TvStandard::Progressive720At60;
    c.connector = TvConnector::Component;
    const Optional<TvPlan> plan = plan_tv(Platform::I945GM, c, mode_of(1280, 720, 60), &why);
    CHECK(plan.has_value());
    if (plan) {
      CHECK(plan->vfilter_bypass && !plan->pipe_mode.interlace && plan->margins.top == 0 && plan->margins.bottom == 0);
      CHECK(plan->pipe_mode.vtotal == 750 && plan->pipe_mode.htotal == 1650 * 1280 / 1180 && plan->port_clock_khz == 148500);
    }
    // The same on GM45 scales vertically (no bypass).
    const Optional<TvPlan> g = plan_tv(Platform::GM45, c, mode_of(1280, 720, 60), &why);
    CHECK(g.has_value() && !g->vfilter_bypass && g->pipe_mode.vtotal == 750 * 720 / 647);
    // A different ratio of margins: 10 spare lines split 1:3.
    c.margins = {0, 5, 0, 15};
    const Optional<TvPlan> r = plan_tv(Platform::GM45, c, mode_of(1000, 700, 60), &why);
    CHECK(r.has_value() && r->vfilter_bypass && r->margins.top == 5 && r->margins.bottom == 15);
    c.margins = {0, 0, 0, 0};
    const Optional<TvPlan> z = plan_tv(Platform::GM45, c, mode_of(1000, 720, 60), &why);
    CHECK(z.has_value() && z->vfilter_bypass && z->margins.top == 0 && z->margins.bottom == 0);
  }
  // Refusals.
  CHECK(!plan_tv(Platform::G45, s, mode_of(640, 480, 60), &why) && why == TvCheck::WrongPlatform);
  TvSettings hd;
  hd.standard = TvStandard::Progressive1080At60;
  hd.connector = TvConnector::Component;
  CHECK(!plan_tv(Platform::I945GM, hd, mode_of(1920, 1080, 60), &why) && why == TvCheck::StandardUnsupported);
  hd.connector = TvConnector::Composite;
  CHECK(!plan_tv(Platform::GM45, hd, mode_of(1920, 1080, 60), &why) && why == TvCheck::ConnectorMismatch);
  CHECK(!plan_tv(Platform::GM45, s, mode_of(640, 480, 50), &why) && why == TvCheck::RefreshMismatch);
  CHECK(!plan_tv(Platform::GM45, s, mode_of(0, 480, 60), &why) && why == TvCheck::BadSize);
  CHECK(!plan_tv(Platform::I945GM, s, mode_of(1280, 500, 60), &why) && why == TvCheck::SourceTooTall);   // Gen3, too wide: bypass
  TvSettings wide = s;
  wide.margins = {400, 0, 400, 0};
  CHECK(!plan_tv(Platform::GM45, wide, mode_of(640, 480, 60), &why) && why == TvCheck::BadMargins);
  wide.margins = {0, 300, 0, 200};
  CHECK(!plan_tv(Platform::GM45, wide, mode_of(640, 480, 60), &why) && why == TvCheck::BadMargins);
  CHECK(tv_check_name(TvCheck::SourceTooTall)[0] == 's');
}

static void test_registers() {
  TvSettings s;
  const Optional<TvPlan> plan = plan_tv(Platform::I915GM, s, mode_of(640, 480, 60));
  CHECK(plan.has_value());
  if (!plan) return;
  // NTSC-M composite on pipe B of i915GM, with firmware bits in TV_CTL (only the TV_CTL_SAVE ones survive).
  const Optional<TvRegisters> r = tv_registers(Platform::I915GM, 1, *plan, 0x8000F0F3u);
  CHECK(r.has_value());
  if (r) {
    CHECK(r->ctl == (0x40000000u | 0x000C0000u | 0x00000C00u | (0x8000F0F3u & 0xFCFu)));
    CHECK(r->h_ctl[0] == 0x00400359u && r->h_ctl[1] == 0x80480022u && r->h_ctl[2] == 0x007C0344u);
    CHECK(r->v_ctl[0] == 0x00F01415u && r->v_ctl[1] == 0x00060607u && r->v_ctl[2] == 0x80120001u);
    CHECK(r->v_ctl[3] == 0x000900F0u && r->v_ctl[4] == 0x000A00F0u && r->v_ctl[5] == 0x000900F0u && r->v_ctl[6] == 0x000A00F0u);
    CHECK(r->sc_ctl[0] == 0xC1710087u && r->sc_ctl[1] == 0x6B405140u && r->sc_ctl[2] == 0);
    CHECK(r->csc[0] == 0x0332012Du && r->csc[1] == 0x07D30104u && r->csc[2] == 0x0733052Du && r->csc[3] == 0x05C70200u);
    CHECK(r->csc[4] == 0x0340030Cu && r->csc[5] == 0x06D00200u);
    CHECK(r->clr_knobs == 0x00606000u && r->clr_level == 0x010B00E1u);
    CHECK(r->filter_ctl_1 == 0x80000000u && r->win_pos == 0x00360024u && r->win_size == 0x02640199u);
  }
  // S-video on the same mode: its own levels and colour table, the burst still on.
  TvPlan sv = *plan;
  sv.settings.connector = TvConnector::SVideo;
  const Optional<TvRegisters> v = tv_registers(Platform::I945GM, 0, sv, 0);
  CHECK(v.has_value() && v->ctl == (0x10000000u | 0x000C0000u) && v->clr_level == ((316u << 16) | 266u) && (v->h_ctl[1] & 0x80000000u));
  CHECK(v && v->csc[1] == ((0x07D3u << 16) | 0x0133u) && (v->sc_ctl[0] & 0x00FF0000u) == (133u << 16));
  // Component on NTSC (burst-enabled mode): SDTV YPrPb colour, component levels, the burst off.
  TvPlan comp = *plan;
  comp.settings.connector = TvConnector::Component;
  const Optional<TvRegisters> c = tv_registers(Platform::GM45, 0, comp, 0);
  CHECK(c.has_value() && c->ctl == (0x20000000u | 0x000C0000u) && (c->h_ctl[1] & 0x80000000u) == 0);
  CHECK(c && c->csc[2] == ((0x0559u << 16) | 0x0353u) && c->clr_level == 0x01170117u && (c->sc_ctl[0] & 0x00FF0000u) == 0);
  CHECK(c && c->clr_knobs == 0x00404000u);
  // 720p@60 component on GM45: HDTV colour, 2x, progressive, tri-level, no subcarrier.
  TvSettings hs;
  hs.standard = TvStandard::Progressive720At60;
  hs.connector = TvConnector::Component;
  const Optional<TvPlan> hp = plan_tv(Platform::GM45, hs, mode_of(1024, 576, 60));
  CHECK(hp.has_value());
  if (hp) {
    const Optional<TvRegisters> h = tv_registers(Platform::GM45, 1, *hp, 0);
    CHECK(h.has_value() && h->ctl == (0x40000000u | 0x20000000u | 0x00200000u | 0x00040000u | 0x00020000u));
    CHECK(h && h->csc[0] == ((0x05B3u << 16) | 0x016Eu) && h->sc_ctl[0] == 0 && h->sc_ctl[1] == 0 && h->v_ctl[2] == 0);
    CHECK(h && h->h_ctl[0] == ((80u << 16) | 1649u) && h->v_ctl[0] == ((719u << 16) | (29u << 8) | 29u));
  }
  // PAL-N: DDA3 enabled, reset every 8, PAL burst.
  TvSettings pn;
  pn.standard = TvStandard::PalN;
  const Optional<TvPlan> pp = plan_tv(Platform::GM45, pn, mode_of(720, 576, 50));
  CHECK(pp.has_value());
  if (pp) {
    const Optional<TvRegisters> p = tv_registers(Platform::GM45, 0, *pp, 0);
    CHECK(p.has_value() && (p->ctl & tv::kPalBurst) && p->sc_ctl[0] == (0xE0000000u | (2u << 24) | (118u << 16) | 135u));
    CHECK(p && p->sc_ctl[2] == ((625u << 16) | 134u) && p->sc_ctl[1] == ((27648u << 16) | 23578u));
    // The 625-line burst ends (285, 286) are written whole, past the 8-bit mask of the companion table.
    CHECK(p && p->v_ctl[3] == ((8u << 16) | 285u) && p->v_ctl[4] == ((8u << 16) | 286u) && p->v_ctl[0] == ((286u << 16) | (24u << 8) | 25u));
  }
  // Refusals: pipe C, a desktop part, a component-only mode on composite, margins that leave nothing.
  CHECK(!tv_registers(Platform::I915GM, 2, *plan, 0));
  CHECK(!tv_registers(Platform::G45, 0, *plan, 0));
  if (hp) {
    TvPlan wrong = *hp;
    wrong.settings.connector = TvConnector::Composite;
    CHECK(!tv_registers(Platform::GM45, 0, wrong, 0));
  }
  TvPlan margins = *plan;
  margins.margins.left = 700;
  CHECK(!tv_registers(Platform::GM45, 0, margins, 0));
  margins = *plan;
  margins.margins.top = 4096;   // does not fit the 12-bit Y position
  margins.margins.bottom = 0;
  CHECK(!tv_registers(Platform::GM45, 0, margins, 0));
}

static void test_presence() {
  Rig rig(Platform::I945GM, Pch::None, true);
  IntelDisplayLegacyTv tv(rig.io);
  DacModel dac;
  model_dac(rig, dac);
  rig.mmio.poke(kTvDac, 0x00123400u);
  bool present = false;
  CHECK(tv.exists() && tv.probe(true, &present) == DisplayStatus::Ok && present);
  CHECK(rig.mmio.peek(kTvDac) == 0x00123400u);   // restored
  CHECK(rig.mmio.writes_to(kTvDac) == std::vector<uint64_t>({0x08123400u, 0x00123400u, 0x00123400u}));
  CHECK(tv.probe(false, &present) == DisplayStatus::Ok && !present);   // the VBT says no TV
  dac.stuck_dac = true;
  CHECK(tv.probe(true, &present) == DisplayStatus::Ok && !present);    // the DAC bit does not hold
  dac.stuck_dac = false;
  rig.mmio.poke(kTvCtl, tv::kFuseStateDisabled);
  rig.mmio.clear_log();
  CHECK(tv.probe(true, &present) == DisplayStatus::Ok && !present && rig.mmio.writes_to(kTvDac).empty());
  rig.mmio.poke(kTvCtl, tv::kFuseStateNoMacrovision);
  CHECK(tv.probe(true, &present) == DisplayStatus::Ok && present);
  CHECK(tv.probe(true, nullptr) == DisplayStatus::InvalidArgument);
  Rig desktop(Platform::I945G);
  IntelDisplayLegacyTv none(desktop.io);
  CHECK(!none.exists() && none.probe(true, &present) == DisplayStatus::WrongPlatform && !present);
  CHECK(none.disable() == DisplayStatus::WrongPlatform);

  // The VBT side.
  VbtInfo vbt = vbt_defaults(Platform::I945GM);
  CHECK(vbt_tv_present(vbt));
  vbt.int_tv_support = false;
  CHECK(!vbt_tv_present(vbt));
  vbt.int_tv_support = true;
  vbt.child_count = 1;
  vbt.children[0].device_type = static_cast<uint16_t>(vbt::kDeviceTypeAnalogOutput);
  CHECK(!vbt_tv_present(vbt));
  vbt.children[0].device_type = static_cast<uint16_t>(vbt::kDeviceTypeIntTv);
  CHECK(vbt_tv_present(vbt));
  vbt.children[0].device_type = static_cast<uint16_t>(vbt::kDeviceTypeTvSvideoComposite);
  CHECK(vbt_tv_present(vbt));
}

static void test_sequences() {
  Rig rig(Platform::I915GM, Pch::None, true);
  model_pipes(rig, false);
  IntelDisplayLegacyTv tv(rig.io);
  const Optional<TvPlan> plan = plan_tv(Platform::I915GM, TvSettings{}, mode_of(640, 480, 60));
  CHECK(plan.has_value());
  if (!plan) return;
  const TvRegisters r = *tv_registers(Platform::I915GM, 1, *plan, 0);
  CHECK(tv.enable(1, plan->pipe_mode) == DisplayStatus::WrongState);   // before pre-enable
  rig.mmio.poke(0x71008, 0x80000000u);                                  // pipe B running
  CHECK(tv.pre_enable(1, *plan) == DisplayStatus::WrongState && rig.mmio.writes_to(kTvCtl).empty());
  rig.mmio.poke(0x71008, 0);
  CHECK(tv.pre_enable(2, *plan) == DisplayStatus::InvalidArgument);
  rig.mmio.poke(kTvDac, 0xF7123456u);
  CHECK(tv.pre_enable(1, *plan) == DisplayStatus::Ok && tv.prepared());
  CHECK(rig.mmio.wrote_in_order({{0x68030, r.h_ctl[0]}, {0x6803C, r.v_ctl[0]}, {0x68054, r.v_ctl[6]}, {0x68060, r.sc_ctl[0]},
                                 {0x68010, r.csc[0]}, {0x68024, r.csc[5]}, {0x68028, 0x00606000u}, {0x6802C, r.clr_level},
                                 {0x68080, 0x80000000u}, {0x68070, r.win_pos}, {0x68074, r.win_size}, {0x68100, tv::kFilterTable[0]},
                                 {0x681EC, tv::kFilterTable[59]}, {0x68200, tv::kFilterTable[60]}, {0x68300, tv::kFilterTable[120]},
                                 {0x68400, tv::kFilterTable[163]}, {0x684A8, tv::kFilterTable[205]}, {kTvDac, 0x00123400u},
                                 {kTvCtl, r.ctl}}));
  CHECK((rig.mmio.peek(kTvCtl) & tv::kEncEnable) == 0);
  // Enable: needs a vblank of the running pipe; a stopped pipe times out and leaves the encoder off.
  CHECK(tv.enable(1, plan->pipe_mode) == DisplayStatus::Timeout && (rig.mmio.peek(kTvCtl) & tv::kEncEnable) == 0);
  rig.mmio.poke(0x71008, 0x80000000u);
  CHECK(tv.enable(1, plan->pipe_mode) == DisplayStatus::Ok && rig.mmio.peek(kTvCtl) == (r.ctl | tv::kEncEnable));
  CHECK(tv.disable() == DisplayStatus::Ok && rig.mmio.peek(kTvCtl) == r.ctl);
}

static void test_detection() {
  for (const Platform platform : {Platform::I945GM, Platform::GM45}) {
    const bool gm45 = platform == Platform::GM45;
    Rig rig(platform, Pch::None, true);
    model_pipes(rig, gm45);
    DacModel dac;
    model_dac(rig, dac);
    IntelDisplayLegacyTv tv(rig.io);
    const DisplayMode mode = mode_of(640, 480, 60);
    Optional<TvConnector> found;
    CHECK(tv.detect(0, mode, nullptr, &found) == DisplayStatus::WrongState);   // no running pipe
    rig.mmio.poke(0x70008, gm45 ? 0xC0000000u : 0x80000000u);
    rig.mmio.poke(kTvCtl, 0x80000F35u);   // enabled on pipe A with a test mode and saved bits
    rig.mmio.poke(kTvDac, 0x00ABCD00u | tv::kTvdacStateChgEn);
    struct Case {
      uint32_t sense;
      bool present;
      TvConnector connector;
    } cases[] = {{tv::kTvdacBSense | tv::kTvdacCSense, true, TvConnector::Composite},
                 {tv::kTvdacASense, true, TvConnector::SVideo},
                 {tv::kTvdacASense | tv::kTvdacCSense, true, TvConnector::SVideo},
                 {0, true, TvConnector::Component},
                 {tv::kTvdacBSense, false, TvConnector::Composite},
                 {tv::kTvdacASense | tv::kTvdacBSense, false, TvConnector::Composite}};
    for (const Case& c : cases) {
      dac.attached = c.sense;
      dac.sensed_with.clear();
      CHECK(tv.detect(0, mode, nullptr, &found) == DisplayStatus::Ok);
      CHECK(found.has_value() == c.present);
      if (found.has_value() != c.present) printf("  sense %08x dac %08llx\n", c.sense, (unsigned long long)rig.mmio.peek(kTvDac));
      if (c.present && found) CHECK(found.value() == c.connector);
      // The detect values: monitor detect on pipe A without the enable; the DAC at 0.7 V with the override, sense controls (not GM45).
      CHECK(dac.sensed_with.size() == 1);
      if (!dac.sensed_with.empty()) {
        const uint32_t controls = tv::kTvdacStateChgEn | tv::kTvdacASenseCtl | tv::kTvdacBSenseCtl | tv::kTvdacCSenseCtl;
        const uint32_t expected = (0x00ABCD00u & ~0x3Fu) | tv::kDacCtlOverride | 0x2Au | (gm45 ? 0u : controls);
        CHECK(dac.sensed_with[0] == expected);
      }
      // Restored: TV_CTL as it was, TV_DAC without the state-change enable.
      CHECK(rig.mmio.peek(kTvCtl) == 0x80000F35u && (rig.mmio.peek(kTvDac) & tv::kTvdacStateChgEn) == 0);
      rig.mmio.poke(kTvDac, 0x00ABCD00u | tv::kTvdacStateChgEn);
    }
    CHECK(tv.detect(0, mode, nullptr, nullptr) == DisplayStatus::InvalidArgument);
  }
  {  // The TV hotplug pin is out of detection while the DAC senses, and back afterwards.
    Rig rig(Platform::GM45, Pch::None, true);
    model_pipes(rig, true);
    DacModel dac;
    model_dac(rig, dac);
    DisplayInterrupts irq(rig.io, {});
    irq.install();
    const uint16_t pins = static_cast<uint16_t>((1u << kHotplugTv) | (1u << kHotplugCrt));
    CHECK(irq.set_hotplug_pins(pins) == DisplayStatus::Ok);
    uint16_t during = 0xFFFF;
    rig.mmio.define(kTvCtl).on_write([&](uint64_t v) {
      if ((v & tv::kTestModeMask) == tv::kTestModeMonitorDetect) during = irq.hotplug_pins();
    });
    rig.mmio.poke(0x71008, 0xC0000000u);
    IntelDisplayLegacyTv tv(rig.io);
    Optional<TvConnector> found;
    dac.attached = tv::kTvdacBSense | tv::kTvdacCSense;
    CHECK(tv.detect(1, mode_of(640, 480, 60), &irq, &found) == DisplayStatus::Ok && found && found.value() == TvConnector::Composite);
    CHECK(during == (1u << kHotplugCrt) && irq.hotplug_pins() == pins);
    irq.uninstall();
  }
  {  // A pipe whose frame counter stops: Timeout, nothing reported, registers restored.
    Rig rig(Platform::GM45, Pch::None, true);
    DacModel dac;
    model_dac(rig, dac);
    rig.mmio.poke(0x70008, 0xC0000000u);
    rig.mmio.poke(kTvCtl, 0x00000003u);
    IntelDisplayLegacyTv tv(rig.io);
    Optional<TvConnector> found = TvConnector::SVideo;
    CHECK(tv.detect(0, mode_of(640, 480, 60), nullptr, &found) == DisplayStatus::Timeout && !found.has_value());
    CHECK(rig.mmio.peek(kTvCtl) == 0x00000003u);
  }
}

static void test_mode_set() {
  for (const Platform platform : {Platform::I945GM, Platform::GM45}) {
    const bool gm45 = platform == Platform::GM45;
    Rig rig(platform, Pch::None, true);
    model_pipes(rig, gm45);
    DacModel dac;
    model_dac(rig, dac);
    IntelDisplayLegacyTv tv(rig.io);
    const Optional<TvPlan> plan = plan_tv(platform, TvSettings{}, mode_of(640, 480, 60));
    CHECK(plan.has_value());
    if (!plan) continue;
    IntelDisplayLegacyTvEncoder encoder(tv, *plan);
    CHECK(encoder.outputs() == kOutputTv && encoder.pll_output() == PllOutput::Tv);
    const GmchPipeRequest request = gmch_tv_request(*plan, 1);
    PipePlanCheck why = PipePlanCheck::Ok;
    const Optional<GmchPipePlan> pipe_plan = plan_gmch_pipe(rig.chip, request, encoder, &why);
    CHECK(pipe_plan.has_value());
    if (!pipe_plan) {
      printf("  plan refused: %s\n", pipe_plan_check_name(why));
      continue;
    }
    // The PLL runs at the TV clock (108 MHz, within the search's 0.5 %), not the pipe's 33 MHz.
    const int64_t error = int64_t{pipe_plan->port_clock_khz} - 108000;
    CHECK(error * 200 <= 108000 && -error * 200 <= 108000);
    IntelDisplayLegacyGmchModeSet ms(rig.io, {});
    // A pipe a previous driver still runs (TRANSCONF A enabled, not the mode set's) is not borrowed: detection lights pipe B.
    rig.mmio.poke(0x70008, 0x80000000u | (gm45 ? 0x40000000u : 0u));
    dac.attached = tv::kTvdacBSense | tv::kTvdacCSense;
    {
      Optional<TvConnector> seen;
      rig.mmio.clear_log();
      CHECK(detect_tv_connector(ms, encoder, nullptr, &seen) == DisplayStatus::Ok && seen && seen.value() == TvConnector::Composite);
      CHECK(!rig.mmio.writes_to(0x71008).empty() && (rig.mmio.peek(0x71008) & 0x80000000u) == 0);
      CHECK((rig.mmio.peek(0x70008) & 0x80000000u) != 0);
      // Both pipes run under the previous driver: nowhere to detect.
      rig.mmio.poke(0x71008, 0x80000000u | (gm45 ? 0x40000000u : 0u));
      CHECK(detect_tv_connector(ms, encoder, nullptr, &seen) == DisplayStatus::WrongState && !seen);
      rig.mmio.poke(0x71008, 0);
    }
    rig.mmio.poke(0x70008, 0);
    // No pipe drives the TV yet: detection lights pipe A with the plan for the duration.
    dac.attached = tv::kTvdacASense;
    Optional<TvConnector> found;
    CHECK(detect_tv_connector(ms, encoder, nullptr, &found) == DisplayStatus::Ok && found && found.value() == TvConnector::SVideo);
    CHECK(!ms.pipe_in_use(0) && (rig.mmio.peek(0x70008) & 0x80000000u) == 0);
    CHECK(ms.enable_pipe(*pipe_plan, encoder) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(kTvCtl) & (tv::kEncEnable | tv::kEncPipeSelMask)) == (tv::kEncEnable | tv::kEncPipeSelMask));
    ReadoutClocks clocks;
    PipeReadout readout;
    CHECK(read_pipe(rig.io, 1, clocks, &readout) == DisplayStatus::Ok && (readout.outputs & kOutputTv) != 0);
    // Detection on the pipe that drives the TV: the encoder stays lit afterwards.
    dac.attached = 0;
    CHECK(detect_tv_connector(ms, encoder, nullptr, &found) == DisplayStatus::Ok && found && found.value() == TvConnector::Component);
    CHECK((rig.mmio.peek(kTvCtl) & tv::kEncEnable) != 0);
    // Every pipe busy with something else: nowhere to detect.
    IntelDisplayLegacyTvEncoder other(tv, *plan);
    const Optional<GmchPipePlan> a = plan_gmch_pipe(rig.chip, gmch_tv_request(*plan, 0), other);
    CHECK(a.has_value() && ms.enable_pipe(*a, other) == DisplayStatus::Ok);
    IntelDisplayLegacyTvEncoder third(tv, *plan);
    CHECK(detect_tv_connector(ms, third, nullptr, &found) == DisplayStatus::WrongState);
    CHECK(detect_tv_connector(ms, third, nullptr, nullptr) == DisplayStatus::InvalidArgument);
    CHECK(ms.disable_pipe(0) == DisplayStatus::Ok);
    CHECK(ms.disable_pipe(1) == DisplayStatus::Ok && (rig.mmio.peek(kTvCtl) & tv::kEncEnable) == 0);
  }
  CHECK(tv_needs_scanline_counter(Platform::I965GM) && !tv_needs_scanline_counter(Platform::GM45));
}

int main() {
  test_native_modes();
  test_plans();
  test_registers();
  test_presence();
  test_sequences();
  test_detection();
  test_mode_set();
  if (g_failed) {
    printf("IntelDisplayLegacyTvTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyTvTest: all passed\n");
  return 0;
}
