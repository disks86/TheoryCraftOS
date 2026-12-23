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


// The display engine object (DisplayLegacy.md sections 7.1, 14.1, 15.6, 15.7) against the register model: the bring-up order and its
// failures (power wells that do not come on, clocks that cannot be read, Cherryview without its PHY copy) with the power-well
// requests withdrawn again; the panel registers saved and restored (unlock first, backlight enables cleared); suspend and resume of
// a real GMCH mode set with two pipes (disable in reverse order, enable in pipe order, the palette passed per pipe, interrupts,
// hotplug pins and pipe events back); a GT reset on i965G (the pipe-level registers not touched before the enable, the encoder steps
// run) and on G45 (nothing done); the state rules and a bring-up failure on resume and after a reset through a recording
// IPipeLifecycle.
//
// Register model assumptions: as IntelDisplayLegacyModeSetTest (TRANSCONF bit 30 follows the enable bit on Gen4, PIPEDSL steps while
// the transcoder runs); HSW_PWR_WELL_CTL2 bit 30 follows bit 31 unless the test freezes it; the Punit model of FakeIntelDisplayLegacyRig.
// A loss of display power is RegisterModel::reset(): every register back to its reset value.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyPci.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEngine.hpp"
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

constexpr uint32_t kTransconfA = 0x70008;
constexpr uint32_t kPipedslA = 0x70000;
constexpr uint32_t kDpllA = 0x6014;
constexpr uint32_t kGen2Ier = 0x20A0;
constexpr uint64_t kNone = ~uint64_t{0};

// An encoder that records its steps with the number of register writes made before each.
class FakeEncoder final : public IModeSetEncoder {
 public:
  FakeEncoder(RegisterModel& mmio, std::vector<std::string>* journal, const char* name) : mmio_(mmio), journal_(journal), name_(name) {}
  uint32_t outputs() const override { return kOutputVga; }
  PllOutput pll_output() const override { return PllOutput::Analog; }
  DisplayStatus pre_enable(const EncoderContext& c) override { return step("pre_enable", c, DisplayStatus::Ok); }
  DisplayStatus enable(const EncoderContext& c) override { return step("enable", c, DisplayStatus::Ok); }
  DisplayStatus disable(const EncoderContext& c) override { return step("disable", c, fail_disable); }
  DisplayStatus post_disable(const EncoderContext& c) override { return step("post_disable", c, DisplayStatus::Ok); }
  DisplayStatus post_pll_disable(const EncoderContext& c) override { return step("post_pll_disable", c, DisplayStatus::Ok); }

  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& c : calls) out.push_back(c.first);
    return out;
  }
  size_t at(const char* name, int nth = 0) const {
    for (const auto& c : calls)
      if (c.first == name && nth-- == 0) return c.second;
    return ~size_t{0};
  }

  DisplayStatus fail_disable = DisplayStatus::Ok;
  std::vector<std::pair<std::string, size_t>> calls;

 private:
  DisplayStatus step(const char* name, const EncoderContext&, DisplayStatus result) {
    calls.push_back({name, mmio_.write_count()});
    if (journal_) journal_->push_back(std::string(name_) + ":" + name);
    return result;
  }
  RegisterModel& mmio_;
  std::vector<std::string>* journal_;
  const char* name_;
};

// A mode-set object that records what the engine asks of it.
class FakePipes final : public IPipeLifecycle {
 public:
  explicit FakePipes(std::vector<std::string>* journal) : journal_(journal) {}
  DisplayStatus suspend_pipes() override {
    journal_->push_back("suspend_pipes");
    kept = 1;
    return suspend_result;
  }
  DisplayStatus forget_pipes() override {
    journal_->push_back("forget_pipes");
    kept = 1;
    return forget_result;
  }
  DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) override {
    journal_->push_back("resume_pipes");
    gamma_pipes = gamma.size();
    kept = 0;
    return resume_result;
  }
  uint8_t kept_pipes() const override { return kept; }

  DisplayStatus suspend_result = DisplayStatus::Ok;
  DisplayStatus forget_result = DisplayStatus::Ok;
  DisplayStatus resume_result = DisplayStatus::Ok;
  size_t gamma_pipes = 0;
  uint8_t kept = 0;

 private:
  std::vector<std::string>* journal_;
};

// TRANSCONF state follows the enable bit (Gen4); PIPEDSL moves while the transcoder runs.
void model_pipes(Rig& rig, bool gen4) {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint32_t conf = kTransconfA + 0x1000 * pipe;
    const uint32_t dsl = kPipedslA + 0x1000 * pipe;
    rig.mmio.define(conf).on_write([&rig, conf, gen4](uint64_t v) {
      if (!gen4) return;
      const uint64_t state = (v & 0x80000000u) ? 0x40000000u : 0u;
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | state);
    });
    rig.mmio.define(dsl).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 800 : v;
    });
  }
}

// HSW_PWR_WELL_CTL2 bit 30 follows any request (CTL1 to CTL4 bit 31) unless `frozen`.
void model_hsw_well(Rig& rig, const bool* frozen) {
  const auto update = [&rig, frozen](uint64_t) {
    if (frozen && *frozen) return;
    const uint64_t any = (rig.mmio.peek(0x45400) | rig.mmio.peek(0x45404) | rig.mmio.peek(0x45408) | rig.mmio.peek(0x4540C)) & (1u << 31);
    const uint64_t ctl2 = rig.mmio.peek(0x45404);
    rig.mmio.poke(0x45404, any ? (ctl2 | (1u << 30)) : (ctl2 & ~uint64_t{1u << 30}));
  };
  for (uint64_t r : {0x45400, 0x45404, 0x45408, 0x4540C}) rig.mmio.define(r).on_write(update);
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

size_t index_of(const RegisterModel& mmio, uint64_t offset, uint32_t value, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~size_t{0};
}

size_t first_write(const RegisterModel& mmio, uint64_t offset, size_t from = 0) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~size_t{0};
}

bool written_between(const RegisterModel& mmio, uint64_t offset, size_t from, size_t to) {
  const auto all = mmio.writes();
  for (size_t i = from; i < all.size() && i < to; ++i)
    if (all[i].offset == offset) return true;
  return false;
}

}  // namespace

static void test_tables() {
  PanelRegisters::Backlight list[PanelRegisters::kMaxBacklight];
  CHECK(backlight_save_list(Platform::I945G, list) == 1 && list[0].r == &reg::kBlcPwmCtl && list[0].enable_bits == 0);
  CHECK(backlight_save_list(Platform::Pineview, list) == 1);
  CHECK(backlight_save_list(Platform::G45, list) == 2 && list[0].r == &reg::kBlcPwmCtl && list[1].r == &reg::kBlcPwmCtl2 &&
        list[1].enable_bits == reg::kBlmPwmEnable);
  CHECK(backlight_save_list(Platform::IvyBridge, list) == 4 && list[0].r == &reg::kBlcPwmPchCtl2 && list[1].r == &reg::kBlcPwmPchCtl1 &&
        list[1].enable_bits == reg::kBlmPchPwmEnable && list[2].r == &reg::kBlcPwmCpuCtl2 && list[2].enable_bits == reg::kBlmPwmEnable &&
        list[3].r == &reg::kBlcPwmCpuCtl);
  CHECK(backlight_save_list(Platform::Broadwell, list) == 2 && list[0].r == &reg::kBlcPwmPchCtl2 && list[1].r == &reg::kBlcPwmPchCtl1);
  CHECK(backlight_save_list(Platform::Cherryview, list) == 4 && list[0].r == &reg::kVlvBlcPwmCtl && list[0].index == 0 &&
        list[1].r == &reg::kVlvBlcPwmCtl2 && list[2].index == 1 && list[3].index == 1 && list[3].enable_bits == reg::kBlmPwmEnable);
  for (Platform p : {Platform::I830, Platform::I845G, Platform::I85x, Platform::I865G, Platform::I915G, Platform::I915GM, Platform::I945G,
                     Platform::I945GM, Platform::G33, Platform::Pineview, Platform::I965G, Platform::I965GM})
    CHECK(gt_reset_clobbers_display(p));
  for (Platform p : {Platform::G45, Platform::GM45, Platform::Ironlake, Platform::SandyBridge, Platform::IvyBridge, Platform::Valleyview,
                     Platform::Haswell, Platform::Broadwell, Platform::Cherryview})
    CHECK(!gt_reset_clobbers_display(p));
}

static void test_bring_up() {
  {  // Ivy Bridge: fixed CDCLK, raw clock from the PCH, the reference clock, VGA off. A second call is refused.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xC6204, 125);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::Ok && engine.initialized() && !engine.suspended());
    CHECK(engine.clocks().cdclk_khz == 400000 && engine.clocks().rawclk_khz == 125000 && engine.clocks().vco_khz == 0);
    CHECK((rig.mmio.peek(0x41000) & reg::kVgaDispDisable) != 0);
    // Clock gating (ILK_DSPCLK_GATE_D) before the reference clock, the VGA plane last.
    const size_t gate = first_write(rig.mmio, rig.io.address(reg::kIlkDspclkGateD));
    const size_t vga = first_write(rig.mmio, 0x41000);
    CHECK(gate != ~size_t{0} && vga != ~size_t{0} && gate < vga);
    CHECK(engine.initialize() == DisplayStatus::WrongState);
    CHECK(rig.mmio.violations().empty());
  }
  {  // A dead raw clock: DeviceGone, not initialized, the VGA plane untouched.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::DeviceGone && !engine.initialized());
    CHECK(rig.mmio.writes_to(0x41000).empty());
  }
  {  // G45: the straps through configuration space, the raw clock from CLKCFG; without the bus NotAvailable.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x10C38, 0xFFFFFFF8u | 2);
    rig.mmio.poke(0x10C00, 2);   // desktop CLKCFG code 2: 800 MHz FSB
    IntelDisplayLegacyEngine none(rig.io, {});
    CHECK(none.initialize() == DisplayStatus::NotAvailable && !none.initialized());
    FakePci bus;
    bus.add(0, 2, 0, 0x8086, 0x2E22, 0x03, 0x00);
    bus.set_config(0, 2, 0, 0xF0, 0x0020);
    EngineConfig config;
    config.pci = &bus;
    IntelDisplayLegacyEngine engine(rig.io, config);
    CHECK(engine.initialize() == DisplayStatus::Ok);
    CHECK(engine.clocks().cdclk_khz == 444444 && engine.clocks().vco_khz == 5333333 && engine.clocks().rawclk_khz == 200000);
    CHECK((rig.mmio.peek(0x71400) & reg::kVgaDispDisable) != 0);
  }
  {  // i945G: no raw clock in the document (0), fixed CDCLK.
    Rig rig(Platform::I945G);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::Ok && engine.clocks().cdclk_khz == 400000 && engine.clocks().rawclk_khz == 0);
  }
  {  // Haswell ULT: the BIOS request taken over, power well 2 on, then the clocks.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    bool frozen = false;
    model_hsw_well(rig, &frozen);
    const uint32_t lcpll = 1u << 30 | 1u << 26;
    rig.mmio.poke(0x130040, lcpll);
    rig.mmio.poke(0xC6204, 24);
    rig.mmio.poke(0x45400, 0x80000000u);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(0x45404) & 0xC0000000u) == 0xC0000000u && (rig.mmio.peek(0x45400) & 0x80000000u) == 0);
    CHECK(engine.clocks().cdclk_khz == lcpll_cdclk(rig.chip, lcpll, false).value() && engine.clocks().rawclk_khz == 24000);
    CHECK((rig.mmio.peek(0x41000) & reg::kVgaDispDisable) != 0);
  }
  {  // Haswell: the well never reports on: Timeout, the request withdrawn, nothing else written.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = true;
    model_hsw_well(rig, &frozen);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::Timeout && !engine.initialized());
    CHECK((rig.mmio.peek(0x45404) & 0x80000000u) == 0 && rig.mmio.writes_to(0x41000).empty());
  }
  {  // Haswell: the well comes on but the raw clock cannot be read: DeviceGone and the driver's request withdrawn again.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = false;
    model_hsw_well(rig, &frozen);
    rig.mmio.poke(0x130040, 1u << 30 | 1u << 26);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::DeviceGone && !engine.initialized());
    CHECK(!rig.mmio.writes_to(0x45404).empty() && (rig.mmio.peek(0x45404) & 0xC0000000u) == 0);
  }
  {  // Cherryview without the PHY copy: refused before any access.
    Rig rig(Platform::Cherryview);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::InvalidArgument && rig.mmio.accesses().empty());
  }
  {  // Valleyview: raw clock and CDCLK from the CCK, the display well and the DPIO common lane well on, DPIO_CMNRST set.
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x61, 0xFFFFFFFFu);   // every well power gated
    rig.boxes.set_iosf(0x14, 0x08, 1);             // VCO 1600 MHz
    rig.boxes.set_iosf(0x14, 0x6B, 11u << 8 | 11); // CDCLK 266667
    rig.boxes.set_iosf(0x14, 0x6C, 15u << 8);      // reference 200000
    IntelDisplayLegacyEngine engine(rig.io, {});
    const DisplayStatus vlv_status = engine.initialize();
    if (vlv_status != DisplayStatus::Ok) printf("valleyview: %s\n", display_status_name(vlv_status));
    CHECK(vlv_status == DisplayStatus::Ok);
    CHECK(engine.clocks().cdclk_khz == 266667 && engine.clocks().rawclk_khz == 200000 && engine.clocks().vco_khz == 1600000);
    const uint32_t status = rig.boxes.iosf(0x04, 0x61);
    CHECK(((status >> 6) & 3u) == 0 && ((status >> 10) & 3u) == 0);   // display (3) and DPIO common BC (5) on
    CHECK((rig.mmio.peek(0x182110) & reg::kDpioCmnrst) != 0);

    // Section 7.5, change_cdclk: a DSI pipe needs 320000 on Valleyview. The Punit's DSPFREQSTAT is made to follow DSPFREQGUAR (the rig's
    // Punit model keeps it); the guarantee level 2, BISOC 12 and the PFI credits are written and the clock recorded.
    rig.boxes.on_iosf_write([&rig](uint8_t unit, uint32_t address, uint32_t value) {
      if (unit == 0x04 && address == 0x36) rig.boxes.set_iosf(0x04, 0x36, (value & 0x3FFFFFFFu) | ((value >> 14) & 3u) << 30);
    });
    PipeDemand dsi;
    dsi.pixel_rate_khz = 150000;
    dsi.dsi = true;
    CHECK(engine.change_cdclk(ArrayView<const PipeDemand>(&dsi, 1)) == DisplayStatus::Ok && engine.clocks().cdclk_khz == 320000);
    CHECK(((rig.boxes.iosf(0x04, 0x36) >> 14) & 3u) == 2 && (rig.boxes.iosf(0x03, 0x11) & 0x7Fu) == 12);
    CHECK(!rig.mmio.writes_to(rig.io.address(reg::kGciControl)).empty());
    // Already there: nothing is sent.
    const size_t requests = rig.boxes.iosf_requests().size();
    CHECK(engine.change_cdclk(ArrayView<const PipeDemand>(&dsi, 1)) == DisplayStatus::Ok && rig.boxes.iosf_requests().size() == requests);
    // More than the maximum (400000): refused, the clock unchanged.
    PipeDemand big;
    big.pixel_rate_khz = 400000;
    CHECK(engine.change_cdclk(ArrayView<const PipeDemand>(&big, 1)) == DisplayStatus::InvalidArgument && engine.clocks().cdclk_khz == 320000);
    // 400000 needs the CCK divider, which nothing confirms without a model (and the Punit hook is gone): Timeout, the old value kept.
    rig.boxes.on_iosf_write([](uint8_t, uint32_t, uint32_t) {});
    PipeDemand fast;
    fast.pixel_rate_khz = 340000;   // over 320000 * 0.9: 400000
    CHECK(engine.change_cdclk(ArrayView<const PipeDemand>(&fast, 1)) == DisplayStatus::Timeout && engine.clocks().cdclk_khz == 320000);
  }
  {  // change_cdclk where the CDCLK cannot change, and before initialize().
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xC6204, 125);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.change_cdclk({}) == DisplayStatus::WrongState);
    CHECK(engine.initialize() == DisplayStatus::Ok && engine.change_cdclk({}) == DisplayStatus::WrongPlatform);
  }
  {  // Valleyview: the DPIO common well never comes on: Timeout and the display well gated again.
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.stuck_wells = 1u << 5;
    rig.boxes.set_iosf(0x04, 0x61, 0xFFFFFFFFu);
    rig.boxes.set_iosf(0x14, 0x08, 1);
    rig.boxes.set_iosf(0x14, 0x6B, 11u << 8 | 11);
    rig.boxes.set_iosf(0x14, 0x6C, 15u << 8);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::Timeout && !engine.initialized());
    CHECK(((rig.boxes.iosf(0x04, 0x61) >> 6) & 3u) == 3u);
  }
  {  // Valleyview without a sideband: NoSideband before anything is written.
    Rig rig(Platform::Valleyview, Pch::None, false, false, false);
    IntelDisplayLegacyEngine engine(rig.io, {});
    CHECK(engine.initialize() == DisplayStatus::NoSideband && rig.mmio.write_count() == 0);
  }
}

static void test_gmch_suspend_resume() {
  // i965G with two pipes, interrupts, hotplug and an extra pipe event, a saved panel and a palette for pipe A on resume.
  Rig rig(Platform::I965G);
  model_pipes(rig, true);
  InterruptConfig ic;
  DisplayInterrupts irq(rig.io, ic);
  GmchModeSetConfig msc;
  msc.interrupts = &irq;
  IntelDisplayLegacyGmchModeSet ms(rig.io, msc);
  EngineConfig config;
  config.interrupts = &irq;
  config.pipes = &ms;
  IntelDisplayLegacyEngine engine(rig.io, config);
  CHECK(engine.suspend() == DisplayStatus::WrongState);   // before initialize()
  CHECK(engine.initialize() == DisplayStatus::Ok);
  irq.install();
  const uint16_t pins = irq.hotplug_pins_supported();
  CHECK(pins != 0);
  CHECK(irq.set_hotplug_pins(pins) == DisplayStatus::Ok);

  std::vector<std::string> journal;
  FakeEncoder a(rig.mmio, &journal, "a"), b(rig.mmio, &journal, "b");
  GmchPipeRequest ra;
  ra.mode = xga();
  GmchPipeRequest rb;
  rb.pipe = 1;
  rb.mode = svga();
  const Optional<GmchPipePlan> pa = plan_gmch_pipe(rig.chip, ra, a);
  const Optional<GmchPipePlan> pb = plan_gmch_pipe(rig.chip, rb, b);
  CHECK(pa.has_value() && pb.has_value());
  if (!pa.has_value() || !pb.has_value()) return;
  CHECK(ms.enable_pipe(pa.value(), a) == DisplayStatus::Ok && ms.enable_pipe(pb.value(), b) == DisplayStatus::Ok);
  const uint32_t extra = irq.supported_pipe_events() & ~kPipeVblank & (0u - (irq.supported_pipe_events() & ~kPipeVblank));
  CHECK(extra != 0 && irq.enable_pipe_events(1, extra) == DisplayStatus::Ok);

  // The panel registers the family unit programmed.
  const uint32_t on = 0x07D00001u, off = 0x01F40001u, divisor = 0x00270F05u;
  rig.mmio.poke(rig.io.address(reg::kPpOnDelays), on);
  rig.mmio.poke(rig.io.address(reg::kPpOffDelays), off);
  rig.mmio.poke(rig.io.address(reg::kPpDivisor), divisor);
  rig.mmio.poke(0x61254, 0x12340800u);
  rig.mmio.poke(0x61250, reg::kBlmPwmEnable | reg::kBlmPipeB);
  engine.save_panel_registers();
  CHECK(engine.panel_registers().valid && engine.panel_registers().pps_count == 1 && engine.panel_registers().pps[0].divisor == divisor);

  // Suspend: pipe B is disabled before pipe A, both kept, interrupts off.
  journal.clear();
  CHECK(engine.suspend() == DisplayStatus::Ok && engine.suspended());
  CHECK(journal.size() >= 2 && journal[0] == "b:disable");
  CHECK(!ms.pipe_in_use(0) && !ms.pipe_in_use(1) && ms.kept_pipes() == 3);
  CHECK(rig.mmio.peek(kGen2Ier) == 0);
  CHECK(engine.suspend() == DisplayStatus::WrongState);
  CHECK(engine.recover_after_reset(DisplayReset::FunctionLevel) == DisplayStatus::WrongState);

  // The loss.
  rig.mmio.reset();
  CHECK(rig.mmio.peek(rig.io.address(reg::kPpOnDelays)) == 0);

  // Resume: unlock, delays, divider; the backlight without its enable; the pipes in pipe order with the palette of pipe A.
  std::vector<Rgb16> palette(256);
  for (size_t i = 0; i < palette.size(); ++i) palette[i] = Rgb16{0x8000, static_cast<uint16_t>(i << 8), 0x1200};
  const ArrayView<const Rgb16> gammas[1] = {ArrayView<const Rgb16>(palette.data(), palette.size())};
  journal.clear();
  const size_t start = rig.mmio.write_count();
  CHECK(engine.resume(ArrayView<const ArrayView<const Rgb16>>(gammas, 1)) == DisplayStatus::Ok && !engine.suspended());
  const size_t unlock = first_write(rig.mmio, rig.io.address(reg::kPpControl), start);
  const size_t on_at = index_of(rig.mmio, rig.io.address(reg::kPpOnDelays), on, start);
  const size_t off_at = index_of(rig.mmio, rig.io.address(reg::kPpOffDelays), off, start);
  const size_t div_at = index_of(rig.mmio, rig.io.address(reg::kPpDivisor), divisor, start);
  CHECK(unlock != kNone && unlock < on_at && on_at < off_at && off_at < div_at && div_at != kNone);
  CHECK((rig.mmio.writes()[unlock].value & 0xFFFF0000u) == 0xABCD0000u);
  CHECK(rig.mmio.peek(0x61254) == 0x12340800u && rig.mmio.peek(0x61250) == reg::kBlmPipeB);
  CHECK(index_of(rig.mmio, 0x61250, reg::kBlmPipeB, start) < index_of(rig.mmio, 0x61254, 0x12340800u, start) ||
        index_of(rig.mmio, 0x61254, 0x12340800u, start) < index_of(rig.mmio, 0x61250, reg::kBlmPipeB, start));
  CHECK((rig.mmio.peek(0x71400) & reg::kVgaDispDisable) != 0);
  CHECK((journal == std::vector<std::string>{"a:pre_enable", "a:enable", "b:pre_enable", "b:enable"}));
  CHECK(ms.pipe_in_use(0) && ms.pipe_in_use(1) && ms.kept_pipes() == 0);
  CHECK((rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) != 0 && (rig.mmio.peek(kTransconfA + 0x1000) & reg::kTransconfEnable) != 0);
  CHECK(index_of(rig.mmio, 0xA000 + 255 * 4, palette8_word(palette[255]), start) != kNone);   // pipe A: the given palette
  CHECK(index_of(rig.mmio, 0xA800 + 255 * 4, 0xFFFFFF, start) != kNone);                     // pipe B: the linear ramp
  // The panel registers came back before the VGA plane was disabled, and both before the first pipe register (section 7.1).
  CHECK(div_at < first_write(rig.mmio, 0x71400, start) && first_write(rig.mmio, 0x71400, start) < a.at("pre_enable", 1));
  CHECK(rig.mmio.peek(kGen2Ier) != 0 && irq.hotplug_pins() == pins);
  CHECK((irq.enabled_pipe_events(1) & extra) == extra && (irq.enabled_pipe_events(0) & kPipeVblank) != 0);
  CHECK(engine.resume() == DisplayStatus::WrongState);

  // A failing disable step during suspend is returned; the pipe is kept and set again on resume.
  a.fail_disable = DisplayStatus::LinkFailed;
  CHECK(engine.suspend() == DisplayStatus::LinkFailed && engine.suspended() && ms.kept_pipes() == 3);
  a.fail_disable = DisplayStatus::Ok;
  rig.mmio.reset();
  CHECK(engine.resume() == DisplayStatus::Ok && ms.pipe_in_use(0) && ms.pipe_in_use(1));
  CHECK(rig.mmio.violations().empty());
}

static void test_gt_reset() {
  {  // i965G: the display goes with the GT. Forget without pipe-level writes, then the full bring-up and the enable sequence.
    Rig rig(Platform::I965G);
    model_pipes(rig, true);
    InterruptConfig ic;
    DisplayInterrupts irq(rig.io, ic);
    GmchModeSetConfig msc;
    msc.interrupts = &irq;
    IntelDisplayLegacyGmchModeSet ms(rig.io, msc);
    EngineConfig config;
    config.interrupts = &irq;
    config.pipes = &ms;
    IntelDisplayLegacyEngine engine(rig.io, config);
    bool again = true;
    CHECK(engine.recover_after_reset(DisplayReset::Gt, {}, &again) == DisplayStatus::WrongState && !again);   // before initialize()
    CHECK(engine.initialize() == DisplayStatus::Ok);
    irq.install();
    FakeEncoder a(rig.mmio, nullptr, "a");
    GmchPipeRequest ra;
    ra.mode = xga();
    const Optional<GmchPipePlan> pa = plan_gmch_pipe(rig.chip, ra, a);
    CHECK(pa.has_value());
    if (!pa.has_value()) return;
    CHECK(ms.enable_pipe(pa.value(), a) == DisplayStatus::Ok);
    rig.mmio.poke(rig.io.address(reg::kPpOnDelays), 0x07D00001u);
    engine.save_panel_registers();
    rig.mmio.reset();   // the GT reset took the display with it
    const size_t start = rig.mmio.write_count();
    CHECK(engine.recover_after_reset(DisplayReset::Gt, {}, &again) == DisplayStatus::Ok && again);
    CHECK((a.names() == std::vector<std::string>{"pre_enable", "enable", "disable", "post_disable", "post_pll_disable", "pre_enable", "enable"}));
    // Between the forget and the new enable, no transcoder or PLL write except what the enable sequence makes after the bring-up.
    const size_t forgotten = a.at("post_pll_disable");
    CHECK(!written_between(rig.mmio, kTransconfA, start, forgotten) && !written_between(rig.mmio, kDpllA, start, forgotten));
    CHECK(first_write(rig.mmio, 0x71400, start) > forgotten && first_write(rig.mmio, 0x71400, start) < a.at("pre_enable", 1));
    CHECK(rig.mmio.peek(rig.io.address(reg::kPpOnDelays)) == 0x07D00001u);
    CHECK(ms.pipe_in_use(0) && (rig.mmio.peek(kTransconfA) & reg::kTransconfEnable) != 0 && rig.mmio.peek(kGen2Ier) != 0);
    CHECK(!engine.suspended());
  }
  {  // G45 keeps its display through a GT reset: nothing is done.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x10C38, 0xFFFFFFF8u | 2);
    FakePci bus;
    bus.add(0, 2, 0, 0x8086, 0x2E22, 0x03, 0x00);
    bus.set_config(0, 2, 0, 0xF0, 0x0020);
    std::vector<std::string> journal;
    FakePipes pipes(&journal);
    EngineConfig config;
    config.pci = &bus;
    config.pipes = &pipes;
    IntelDisplayLegacyEngine engine(rig.io, config);
    CHECK(engine.initialize() == DisplayStatus::Ok);
    const size_t before = rig.mmio.write_count();
    bool again = true;
    CHECK(engine.recover_after_reset(DisplayReset::Gt, {}, &again) == DisplayStatus::Ok && !again);
    CHECK(rig.mmio.write_count() == before && journal.empty());
    // A function-level reset does reach it.
    CHECK(engine.recover_after_reset(DisplayReset::FunctionLevel, {}, &again) == DisplayStatus::Ok && again);
    CHECK((journal == std::vector<std::string>{"forget_pipes", "resume_pipes"}));
  }
}

static void test_state_and_failures() {
  // Ivy Bridge with a recording mode set: the order of the calls, the panel registers of a PCH machine, a bring-up that fails on
  // resume and after a reset (retried with resume()), failures of the mode set passed up.
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  rig.mmio.poke(0xC6204, 125);
  std::vector<std::string> journal;
  FakePipes pipes(&journal);
  EngineConfig no_pipes;
  IntelDisplayLegacyEngine bare(rig.io, no_pipes);
  CHECK(bare.initialize() == DisplayStatus::Ok);
  CHECK(bare.suspend() == DisplayStatus::WrongState && bare.recover_after_reset(DisplayReset::FunctionLevel) == DisplayStatus::WrongState);

  EngineConfig config;
  config.pipes = &pipes;
  IntelDisplayLegacyEngine engine(rig.io, config);
  CHECK(engine.resume() == DisplayStatus::WrongState);
  CHECK(engine.initialize() == DisplayStatus::Ok);
  const uint32_t pp_on = rig.io.address(reg::kPpOnDelays), pp_control = rig.io.address(reg::kPpControl);
  CHECK(pp_on == 0xC7208);
  rig.mmio.poke(pp_on, 0x47D00001u);
  rig.mmio.poke(0xC8254, 0x0FA00800u);
  rig.mmio.poke(0xC8250, reg::kBlmPchPwmEnable | reg::kBlmPchPolarity);
  rig.mmio.poke(0x48250, reg::kBlmPwmEnable | 1u << 29);
  rig.mmio.poke(0x48254, 0x00000400u);
  CHECK(engine.suspend() == DisplayStatus::Ok);
  CHECK((journal == std::vector<std::string>{"suspend_pipes"}));
  CHECK(engine.recover_after_reset(DisplayReset::FunctionLevel) == DisplayStatus::WrongState);   // while suspended

  // The loss also took the raw clock: resume stops after the bring-up, stays suspended, the pipes untouched.
  rig.mmio.reset();
  CHECK(engine.resume() == DisplayStatus::DeviceGone && engine.suspended());
  CHECK((journal == std::vector<std::string>{"suspend_pipes"}));
  rig.mmio.poke(0xC6204, 125);
  const size_t start = rig.mmio.write_count();
  const ArrayView<const Rgb16> gammas[2] = {};
  CHECK(engine.resume(ArrayView<const ArrayView<const Rgb16>>(gammas, 2)) == DisplayStatus::Ok && !engine.suspended());
  CHECK((journal == std::vector<std::string>{"suspend_pipes", "resume_pipes"}) && pipes.gamma_pipes == 2);
  // PCH sequencer: unlocked, then the delays; the PWM registers in the enable order without their enables.
  const size_t unlock = first_write(rig.mmio, pp_control, start);
  CHECK(unlock != kNone && rig.mmio.writes()[unlock].value == 0xABCD0000u && unlock < index_of(rig.mmio, pp_on, 0x47D00001u, start));
  CHECK(rig.mmio.peek(0xC8250) == reg::kBlmPchPolarity && rig.mmio.peek(0x48250) == 1u << 29 && rig.mmio.peek(0xC8254) == 0x0FA00800u &&
        rig.mmio.peek(0x48254) == 0x400u);
  const size_t pch2 = first_write(rig.mmio, 0xC8254, start), pch1 = first_write(rig.mmio, 0xC8250, start);
  const size_t cpu2 = first_write(rig.mmio, 0x48250, start), cpu = first_write(rig.mmio, 0x48254, start);
  CHECK(pch2 < pch1 && pch1 < cpu2 && cpu2 < cpu && cpu != kNone);

  // Failures of the mode set are passed up; the engine's state still follows.
  pipes.suspend_result = DisplayStatus::Timeout;
  CHECK(engine.suspend() == DisplayStatus::Timeout && engine.suspended());
  pipes.resume_result = DisplayStatus::LinkFailed;
  CHECK(engine.resume() == DisplayStatus::LinkFailed && !engine.suspended());
  pipes.resume_result = DisplayStatus::Ok;

  // A function-level reset whose bring-up fails: the engine is left as after suspend() and resume() finishes the job.
  journal.clear();
  rig.mmio.reset();
  bool again = false;
  CHECK(engine.recover_after_reset(DisplayReset::FunctionLevel, {}, &again) == DisplayStatus::DeviceGone && again && engine.suspended());
  CHECK((journal == std::vector<std::string>{"forget_pipes"}));
  rig.mmio.poke(0xC6204, 125);
  CHECK(engine.resume() == DisplayStatus::Ok && !engine.suspended());
  CHECK((journal == std::vector<std::string>{"forget_pipes", "resume_pipes"}));
  // A forget failure is reported after the recovery ran to its end.
  journal.clear();
  pipes.forget_result = DisplayStatus::LinkFailed;
  CHECK(engine.recover_after_reset(DisplayReset::FunctionLevel) == DisplayStatus::LinkFailed && !engine.suspended());
  CHECK((journal == std::vector<std::string>{"forget_pipes", "resume_pipes"}));
  // A GT reset leaves Ivy Bridge alone.
  journal.clear();
  CHECK(engine.recover_after_reset(DisplayReset::Gt, {}, &again) == DisplayStatus::Ok && !again && journal.empty());
  CHECK(rig.mmio.violations().empty());
}

static void test_dead_device_on_resume() {
  // A device that reads all-ones after the loss: the bring-up fails with DeviceGone, nothing is re-enabled.
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  rig.mmio.poke(0xC6204, 125);
  std::vector<std::string> journal;
  FakePipes pipes(&journal);
  EngineConfig config;
  config.pipes = &pipes;
  IntelDisplayLegacyEngine engine(rig.io, config);
  CHECK(engine.initialize() == DisplayStatus::Ok);
  CHECK(engine.suspend() == DisplayStatus::Ok);
  rig.mmio.set_dead(true);
  CHECK(engine.resume() == DisplayStatus::DeviceGone && engine.suspended());
  CHECK((journal == std::vector<std::string>{"suspend_pipes"}));
  rig.mmio.set_dead(false);
  CHECK(engine.resume() == DisplayStatus::Ok);
}

int main() {
  test_tables();
  test_bring_up();
  test_gmch_suspend_resume();
  test_gt_reset();
  test_state_and_failures();
  test_dead_device_on_resume();
  if (g_failed) {
    printf("IntelDisplayLegacyEngineTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyEngineTest: all passed\n");
  return 0;
}
