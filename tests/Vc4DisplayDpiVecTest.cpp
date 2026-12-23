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

// The DPI (S4) and VEC (S5) outputs of Vc4Display against register models (docs/Hardware/Broadcom/Vc4Display.md sections 12.12, 12.13 and 15):
// every DPI_C bus format, the clock-edge, data-enable and sync bits (composite, inverted, switched off), bind with its ID check, the pixel clock; the
// VEC mode rules of both line systems at every boundary, the ten TV standards, the exact enable writes on BCM2835 (with its power domain) and BCM2711,
// the custom subcarrier halves, disable and power-down, and every failure path leaving nothing on. Expected words are worked out by hand.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDpi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayVec.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using Kind = driver::PlatformReferenceKind;
using RS = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode kPanel{33000, 800, 840, 888, 928, 480, 493, 496, 525, false, false};

// --- DPI

DpiPanel panel(DpiBusFormat format, bool falling = false, bool de_low = false) {
  DpiPanel p;
  p.bus_format = format;
  p.pixel_data_falling_edge = falling;
  p.data_enable_low = de_low;
  return p;
}

void dpi_words() {
  const DpiSync positive{};
  // ENABLE 1 | OUTPUT_ENABLE_MODE 0x10000 | FORMAT << 11 | ORDER << 14.
  CHECK(dpi_control(panel(DpiBusFormat::Rgb888), positive) == 0x13001);         // FORMAT 6
  CHECK(dpi_control(panel(DpiBusFormat::Default), positive) == 0x12001);        // FORMAT 4
  CHECK(dpi_control(panel(DpiBusFormat::Rgb666), positive) == 0x12001);         // FORMAT 4
  CHECK(dpi_control(panel(DpiBusFormat::Rgb666Padhi), positive) == 0x12801);    // FORMAT 5
  CHECK(dpi_control(panel(DpiBusFormat::Rgb565), positive) == 0x10801);         // FORMAT 1
  CHECK(dpi_control(panel(DpiBusFormat::Rgb565Padhi), positive) == 0x11001);    // FORMAT 2
  CHECK(dpi_control(panel(DpiBusFormat::Bgr888), positive) == 0x17001);         // FORMAT 6, ORDER BGR 0x4000
  // BGR888, falling edge (0x400), DE low (0x80), hsync negative (HSYNC_INVERT 0x200), vsync with no polarity (VSYNC_DISABLE 0x4).
  DpiSync mixed;
  mixed.hsync = SyncPolarity::Negative;
  mixed.vsync = SyncPolarity::None;
  CHECK(dpi_control(panel(DpiBusFormat::Bgr888, true, true), mixed) == 0x17685);
  // Neither line has a polarity: both disabled (0xc).
  DpiSync none;
  none.hsync = none.vsync = SyncPolarity::None;
  CHECK(dpi_control(panel(DpiBusFormat::Rgb888), none) == 0x1300d);
  // Composite sync: no OUTPUT_ENABLE_MODE and no per-line bits; negative composite sync inverts the enable line.
  DpiSync composite;
  composite.composite = true;
  composite.hsync = composite.vsync = SyncPolarity::Negative;
  CHECK(dpi_control(panel(DpiBusFormat::Rgb888), composite) == 0x3001);
  composite.composite_negative = true;
  CHECK(dpi_control(panel(DpiBusFormat::Rgb888), composite) == 0x3081);
  // From a mode's polarity flags.
  DisplayMode m = kPanel;
  m.hsync_negative = true;
  m.vsync_negative = true;
  const DpiSync from_mode = dpi_sync_of(m);
  CHECK(from_mode.hsync == SyncPolarity::Negative && from_mode.vsync == SyncPolarity::Negative && !from_mode.composite);
  CHECK(dpi_control(panel(DpiBusFormat::Rgb888), from_mode) == 0x13301);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(DpiStatus::BadClock); ++i) CHECK(dpi_status_name(static_cast<DpiStatus>(i))[0] != '?');
}

struct DpiRig {
  EventLog log;
  RegisterModel regs{"dpi", 0x8c};
  FakeResourceControl resources{log};
  driver::PlatformDevice device = make();
  static driver::PlatformDevice make() {
    driver::PlatformDevice d = FakePlatformBus::make("dpi@7e208000", "brcm,bcm2835-dpi");
    FakePlatformBus::add_range(d, "", 0x20208000, 0x8c);
    FakePlatformBus::add_reference(d, Kind::Clock, "core", 1);
    FakePlatformBus::add_reference(d, Kind::Clock, "pixel", 1);
    return d;
  }
  DpiRig() { regs.poke(reg::kDpiId, reg::kDpiIdValue); }
};

void dpi_device() {
  {
    DpiRig rig;
    Dpi dpi(rig.regs, rig.resources, rig.device, panel(DpiBusFormat::Rgb666, true));
    // Steps before bind are refused.
    CHECK(!dpi.pre_configure(kPanel) && dpi.last_status() == DpiStatus::NotBound && rig.regs.write_count() == 0);
    CHECK(dpi.bind() == DpiStatus::Ok && dpi.bound() && rig.resources.enable_count(rig.device, "core") == 1);
    CHECK(dpi.bind() == DpiStatus::Ok && rig.resources.enable_count(rig.device, "core") == 1);
    CHECK(dpi.connected() && dpi.kind() == Encoder::Dpi);
    // Interlaced and clockless modes are refused without a write.
    DisplayMode interlaced = kPanel;
    interlaced.interlaced = true;
    CHECK(dpi.check(interlaced) == DpiStatus::Interlaced && !dpi.pre_configure(interlaced) && dpi.last_status() == DpiStatus::Interlaced);
    DisplayMode clockless = kPanel;
    clockless.clock_khz = 0;
    CHECK(dpi.check(clockless) == DpiStatus::BadClock && rig.regs.write_count() == 0);
    // Enable: DPI_C 0 then the word (18-bit 666 FORMAT 4, falling edge, positive syncs: 0x12401), then the pixel clock at 33 MHz.
    CHECK(dpi.pre_configure(kPanel) && dpi.running());
    CHECK(rig.regs.wrote_exactly({{0x00, 0}, {0x00, 0x12401}}));
    CHECK(rig.resources.rate(rig.device, "pixel") == 33'000'000 && rig.resources.enable_count(rig.device, "pixel") == 1);
    CHECK(rig.log.in_order({"clock_set_rate dpi@7e208000 pixel 33000000", "clock_enable dpi@7e208000 pixel"}));
    CHECK(dpi.pre_enable(kPanel) && dpi.post_enable(kPanel));
    // An explicit composite sync replaces the mode's flags at the next enable; a new mode restarts the clock at the new rate.
    DpiSync composite;
    composite.composite = true;
    composite.composite_negative = true;
    dpi.set_sync(composite);
    DisplayMode faster = kPanel;
    faster.clock_khz = 40000;
    rig.regs.clear_log();
    CHECK(dpi.pre_configure(faster));
    CHECK(rig.regs.wrote_exactly({{0x00, 0}, {0x00, 0x2481}}));   // FORMAT 4, falling edge 0x400, enable inverted 0x80
    CHECK(rig.resources.rate(rig.device, "pixel") == 40'000'000 && rig.resources.enable_count(rig.device, "pixel") == 1);
    dpi.clear_sync();
    // Disable: post-disable does nothing; power-down stops the pixel clock (twice is harmless).
    dpi.post_disable();
    dpi.power_down();
    dpi.power_down();
    CHECK(!dpi.running() && rig.resources.enable_count(rig.device, "pixel") == 0);
    CHECK(dpi.take_over());
    dpi.unbind();
    CHECK(!dpi.bound() && rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.regs.violations().empty());
  }
  {
    // ID mismatch: the core clock goes off again.
    DpiRig rig;
    rig.regs.poke(reg::kDpiId, 0);
    Dpi dpi(rig.regs, rig.resources, rig.device, DpiPanel{});
    CHECK(dpi.bind() == DpiStatus::NotPresent && !dpi.bound() && rig.resources.all_off());
    CHECK(!dpi.take_over());
  }
  {
    // Core clock refused.
    DpiRig rig;
    rig.resources.fail("clock_enable", "core", RS::Failed);
    Dpi dpi(rig.regs, rig.resources, rig.device, DpiPanel{});
    CHECK(dpi.bind() == DpiStatus::ClockFailed && rig.resources.all_off() && rig.regs.read_count(reg::kDpiId) == 0);
  }
  {
    // Pixel clock refused (rate, then enable): DPI_C goes back to 0 and nothing stays on; the destructor unbinds.
    DpiRig rig;
    {
      Dpi dpi(rig.regs, rig.resources, rig.device, DpiPanel{});
      CHECK(dpi.bind() == DpiStatus::Ok);
      rig.resources.fail("clock_set_rate", "pixel", RS::Failed);
      CHECK(!dpi.pre_configure(kPanel) && dpi.last_status() == DpiStatus::ClockFailed && !dpi.running());
      CHECK(rig.regs.peek(reg::kDpiC) == 0);
      rig.resources.fail("clock_enable", "pixel", RS::Failed);
      CHECK(!dpi.pre_configure(kPanel) && rig.resources.enable_count(rig.device, "pixel") == 0 && rig.regs.peek(reg::kDpiC) == 0);
      CHECK(dpi.pre_configure(kPanel) && dpi.running());
    }
    CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0);
  }
}

// --- VEC

const DisplayMode kNtsc480i{13500, 720, 734, 798, 858, 480, 486, 492, 525, true, false};
const DisplayMode kPal576i{13500, 720, 732, 796, 864, 576, 581, 586, 625, true, false};
const DisplayMode kNtsc240p{13500, 720, 734, 798, 858, 240, 243, 246, 262, false, false};   // Downstream 6
const DisplayMode kPal288p{13500, 720, 740, 804, 864, 288, 290, 293, 312, false, false};    // Downstream 6

DisplayMode v(const DisplayMode& base, uint32_t vdisplay, uint32_t vsync_start, uint32_t vsync_end, uint32_t vtotal) {
  DisplayMode m = base;
  m.vdisplay = vdisplay;
  m.vsync_start = vsync_start;
  m.vsync_end = vsync_end;
  m.vtotal = vtotal;
  return m;
}

void vec_modes() {
  // The table: htotal per standard.
  const uint16_t htotals[kTvStandardCount] = {858, 858, 858, 864, 858, 858, 864, 864, 864, 858};
  for (uint32_t i = 0; i < kTvStandardCount; ++i) {
    CHECK(tv_standard_info(static_cast<TvStandard>(i)).htotal == htotals[i]);
    CHECK(tv_standard_name(static_cast<TvStandard>(i))[0] != '?');
  }
  // The standard modes (per field: 240/243/246/262 and 288/290/293/312).
  CHECK(vec_check_mode(kNtsc480i, TvStandard::Ntsc) == VecStatus::Ok && vec_check_mode(kNtsc480i, TvStandard::PalM) == VecStatus::Ok);
  CHECK(vec_check_mode(kPal576i, TvStandard::Pal) == VecStatus::Ok && vec_check_mode(kPal576i, TvStandard::Secam) == VecStatus::Ok);
  CHECK(vec_check_mode(kNtsc240p, TvStandard::Ntsc) == VecStatus::Ok && vec_check_mode(kPal288p, TvStandard::PalN) == VecStatus::Ok);
  // htotal against the standard.
  CHECK(vec_check_mode(kNtsc480i, TvStandard::Pal) == VecStatus::BadHtotal && vec_check_mode(kPal576i, TvStandard::Ntsc) == VecStatus::BadHtotal);
  DisplayMode wide = kNtsc240p;
  wide.htotal = 900;
  CHECK(vec_check_mode(wide, TvStandard::Ntsc) == VecStatus::BadHtotal);
  // hdisplay a multiple of 4; a non-zero hsync.
  DisplayMode odd = kNtsc240p;
  odd.hdisplay = 718;
  CHECK(vec_check_mode(odd, TvStandard::Ntsc) == VecStatus::BadHdisplay);
  DisplayMode nosync = kNtsc240p;
  nosync.hsync_end = nosync.hsync_start;
  CHECK(vec_check_mode(nosync, TvStandard::Ntsc) == VecStatus::NoHsync);
  // 525 lines: vtotal 262 at most, vdisplay 1..253, vsync after the active lines, 3 lines, then at least 4.
  CHECK(vec_check_mode(v(kNtsc240p, 240, 243, 246, 263), TvStandard::Ntsc) == VecStatus::BadVtotal);
  CHECK(vec_check_mode(v(kNtsc240p, 253, 254, 257, 262), TvStandard::Ntsc) == VecStatus::Ok);
  CHECK(vec_check_mode(v(kNtsc240p, 254, 255, 258, 262), TvStandard::Ntsc) == VecStatus::BadVdisplay);
  CHECK(vec_check_mode(v(kNtsc240p, 240, 240, 243, 262), TvStandard::Ntsc) == VecStatus::BadVsync);
  CHECK(vec_check_mode(v(kNtsc240p, 240, 243, 247, 262), TvStandard::Ntsc) == VecStatus::BadVsync);
  CHECK(vec_check_mode(v(kNtsc240p, 240, 241, 244, 262), TvStandard::Ntsc) == VecStatus::Ok);
  CHECK(vec_check_mode(v(kNtsc240p, 240, 255, 258, 262), TvStandard::Ntsc) == VecStatus::Ok);       // 4 lines after
  CHECK(vec_check_mode(v(kNtsc240p, 240, 256, 259, 262), TvStandard::Ntsc) == VecStatus::BadVsync); // 3 lines after
  // 625 lines: 312, 1..305, 3 lines, then at least 2; the vsync must also start after the active lines.
  CHECK(vec_check_mode(v(kPal288p, 288, 290, 293, 313), TvStandard::Pal) == VecStatus::BadVtotal);
  CHECK(vec_check_mode(v(kPal288p, 305, 306, 309, 312), TvStandard::Pal) == VecStatus::Ok);
  CHECK(vec_check_mode(v(kPal288p, 306, 307, 310, 312), TvStandard::Pal) == VecStatus::BadVdisplay);
  CHECK(vec_check_mode(v(kPal288p, 288, 307, 310, 312), TvStandard::Pal) == VecStatus::Ok);       // 2 lines after
  CHECK(vec_check_mode(v(kPal288p, 288, 308, 311, 312), TvStandard::Pal) == VecStatus::BadVsync);  // 1 line after
  CHECK(vec_check_mode(v(kPal288p, 288, 288, 291, 312), TvStandard::Pal) == VecStatus::BadVsync);
  CHECK(vec_check_mode(v(kPal288p, 288, 290, 292, 312), TvStandard::Pal) == VecStatus::BadVsync);  // 2-line vsync
  // Interlaced: the rules apply per field (576/576/582/625 is 288/288/291/312: the vsync starts on the last active line).
  CHECK(vec_check_mode(v(kPal576i, 576, 576, 582, 625), TvStandard::Pal) == VecStatus::BadVsync);
  CHECK(vec_check_mode(v(kNtsc480i, 480, 486, 492, 527), TvStandard::Ntsc) == VecStatus::BadVtotal);   // 263 lines per field
  // Unordered or empty.
  CHECK(vec_check_mode(v(kNtsc240p, 0, 243, 246, 262), TvStandard::Ntsc) == VecStatus::BadOrder);
  CHECK(vec_check_mode(v(kNtsc240p, 250, 243, 246, 262), TvStandard::Ntsc) == VecStatus::BadOrder);
  // DAC configuration: BCM2835 0x0c | 0x0c << 16 | 0x46 << 24; BCM2711 0x80 << 16 | 0x61 << 24.
  CHECK(vec_dac_config(Generation::Gen4) == 0x460c000c && vec_dac_config(Generation::Gen5) == 0x61800000);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(VecStatus::ClockFailed); ++i) CHECK(vec_status_name(static_cast<VecStatus>(i))[0] != '?');
}

struct VecRig {
  EventLog log;
  RegisterModel regs{"vec", 0x1000};
  FakeResourceControl resources{log};
  driver::PlatformDevice device;
  explicit VecRig(bool domain) : device(make(domain)) {}
  static driver::PlatformDevice make(bool domain) {
    driver::PlatformDevice d = FakePlatformBus::make(domain ? "vec@7e806000" : "vec@7ec13000", domain ? "brcm,bcm2835-vec" : "brcm,bcm2711-vec");
    FakePlatformBus::add_range(d, "", domain ? 0x20806000 : 0xfec13000, 0x1000);
    FakePlatformBus::add_reference(d, Kind::Clock, "", 1);
    if (domain) FakePlatformBus::add_reference(d, Kind::PowerDomain, "", 2, {7});
    return d;
  }
};

void vec_bcm2835() {
  VecRig rig(true);
  Vec vec(rig.regs, rig.resources, rig.device, Generation::Gen4);
  CHECK(vec.standard() == TvStandard::Ntsc && vec.connected() && vec.kind() == Encoder::Vec);
  CHECK(vec.pre_configure(kNtsc480i) && vec.running() && vec.powered());
  // Power domain first, then 108 MHz, then the clock on.
  CHECK(rig.log.in_order({"power_on vec@7e806000 ", "clock_set_rate vec@7e806000  108000000", "clock_enable vec@7e806000 "}));
  CHECK(rig.resources.powered(rig.device) && rig.resources.rate(rig.device, "") == 108'000'000);
  // 12.13 steps 2 .. 13 for NTSC, interlaced, BCM2835: CONFIG2 UV_DIG_DIS | RGB_DIG_DIS = 0x60; CONFIG0 NTSC | PDEN = 0x40; CONFIG1 C_CVBS_CVBS 0x1c00;
  // no custom frequency; DAC_MISC VID_ACT | DAC_RST_N = 0x101; CFG VEC_EN 0x8.
  CHECK(rig.regs.wrote_exactly({{0xc0, 1}, {0x10c, 1}, {0xc4, 0}, {0x108, 0x28}, {0x144, 0xac}, {0x148, 0xec}, {0x18c, 0x60}, {0x1a0, 0},
                                {0x210, 0x460c000c}, {0x204, 0}, {0x104, 0x40}, {0x188, 0x1c00}, {0x214, 0x101}, {0x208, 0x8}}));
  CHECK(vec.pre_enable(kNtsc480i) && vec.post_enable(kNtsc480i));
  // Disable: CFG 0, DAC_MISC VCD | BIAS | DAC | LDO power-down = 0x66; then the clock and the domain.
  rig.regs.clear_log();
  vec.post_disable();
  CHECK(rig.regs.wrote_exactly({{0x208, 0}, {0x214, 0x66}}) && !vec.running() && vec.powered());
  vec.post_disable();
  CHECK(rig.regs.write_count() == 2);
  vec.power_down();
  CHECK(!vec.powered() && rig.resources.all_off() && rig.resources.unbalanced == 0);
  CHECK(rig.log.in_order({"clock_disable vec@7e806000 ", "power_off vec@7e806000 "}));
  // SECAM on 625 lines: CONFIG0 SECAM_STD (bit 21), CUSTOM_FREQ with 0x29c71c72: FREQ3_2 = 0x29c7, FREQ1_0 = 0x1c72.
  vec.set_standard(TvStandard::Secam);
  rig.regs.clear_log();
  CHECK(vec.pre_configure(kPal576i));
  CHECK(rig.regs.wrote_in_order({{0x104, 0x200000}, {0x188, 0x1c01}, {0x180, 0x29c7}, {0x184, 0x1c72}, {0x214, 0x101}, {0x208, 0x8}}));
  // Power-down without a post-disable (the pixel valve refused the mode after pre-configure): the output goes off first.
  rig.regs.clear_log();
  vec.power_down();
  CHECK(rig.regs.wrote_exactly({{0x208, 0}, {0x214, 0x66}}) && rig.resources.all_off());
  CHECK(rig.regs.violations().empty());
}

void vec_bcm2711() {
  VecRig rig(false);
  {
    Vec vec(rig.regs, rig.resources, rig.device, Generation::Gen5);
    // NTSC-4.43 progressive (240p): CONFIG2 adds PROG_SCAN 0x8000; DAC 0x61800000; CONFIG0 NTSC (0), CONFIG1 0x1c01, FREQ 0x2a09 / 0x8acb.
    vec.set_standard(TvStandard::Ntsc443);
    CHECK(vec.pre_configure(kNtsc240p));
    CHECK(!rig.log.contains("power_on vec@7ec13000 "));   // no power domain on BCM2711
    CHECK(rig.regs.wrote_exactly({{0xc0, 1}, {0x10c, 1}, {0xc4, 0}, {0x108, 0x28}, {0x144, 0xac}, {0x148, 0xec}, {0x18c, 0x8060}, {0x1a0, 0},
                                  {0x210, 0x61800000}, {0x204, 0}, {0x104, 0}, {0x188, 0x1c01}, {0x180, 0x2a09}, {0x184, 0x8acb},
                                  {0x214, 0x101}, {0x208, 0x8}}));
    // The other standards' CONFIG0 / CONFIG1 / frequency.
    struct Expect {
      TvStandard standard;
      const DisplayMode* mode;
      uint32_t config0, config1;
    };
    const Expect expects[] = {
        {TvStandard::NtscJ, &kNtsc240p, 0x0, 0x1c00},   {TvStandard::Pal, &kPal288p, 0x1, 0x1c00},    {TvStandard::Pal60, &kNtsc240p, 0x2, 0x1c01},
        {TvStandard::PalM, &kNtsc240p, 0x2, 0x1c00},    {TvStandard::PalN, &kPal288p, 0x3, 0x1c00},   {TvStandard::Mono50, &kPal288p, 0x181, 0x1c00},
        {TvStandard::Mono60, &kNtsc240p, 0x182, 0x1c00},
    };
    for (const Expect& e : expects) {
      vec.post_disable();
      vec.set_standard(e.standard);
      rig.regs.clear_log();
      CHECK(vec.pre_configure(*e.mode));
      CHECK(rig.regs.peek(reg::kVecConfig0) == e.config0 && rig.regs.peek(reg::kVecConfig1) == e.config1);
      const bool custom = (e.config1 & 1) != 0;
      CHECK(rig.regs.writes_to(reg::kVecFreq32).empty() == !custom);
      if (custom) CHECK(rig.regs.peek(reg::kVecFreq32) == 0x2a09 && rig.regs.peek(reg::kVecFreq10) == 0x8acb);
    }
    // The power stays up across the re-enables: one clock reference.
    CHECK(rig.resources.enable_count(rig.device, "") == 1);
    // A mode the standard refuses: nothing written, the status says why.
    rig.regs.clear_log();
    vec.set_standard(TvStandard::Pal);
    CHECK(!vec.pre_configure(kNtsc240p) && vec.last_status() == VecStatus::BadHtotal && rig.regs.write_count() == 0);
    CHECK(vec.check(kPal288p) == VecStatus::Ok);
  }
  // The destructor switched the output and the clock off.
  CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.regs.peek(reg::kVecCfg) == 0);
}

void vec_failures() {
  {
    // The domain refuses: nothing else happens.
    VecRig rig(true);
    Vec vec(rig.regs, rig.resources, rig.device, Generation::Gen4);
    rig.resources.fail("power_on", "", RS::Failed);
    CHECK(!vec.pre_configure(kNtsc480i) && vec.last_status() == VecStatus::ClockFailed && !vec.powered());
    CHECK(rig.regs.write_count() == 0 && rig.resources.all_off() && !rig.log.contains("clock_enable vec@7e806000 "));
  }
  {
    // The clock rate refuses: the domain goes back off.
    VecRig rig(true);
    Vec vec(rig.regs, rig.resources, rig.device, Generation::Gen4);
    rig.resources.fail("clock_set_rate", "", RS::Failed);
    CHECK(!vec.pre_configure(kNtsc480i) && rig.resources.all_off() && rig.regs.write_count() == 0);
    // The clock enable refuses.
    rig.resources.fail("clock_enable", "", RS::Failed);
    CHECK(!vec.pre_configure(kNtsc480i) && rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.regs.write_count() == 0);
    // Then it works.
    CHECK(vec.pre_configure(kNtsc480i) && rig.resources.powered(rig.device));
    vec.post_disable();
    vec.power_down();
    CHECK(rig.resources.all_off());
  }
  {
    // A refused mode touches neither the resources nor the registers.
    VecRig rig(true);
    Vec vec(rig.regs, rig.resources, rig.device, Generation::Gen4);
    CHECK(!vec.pre_configure(v(kNtsc240p, 240, 243, 247, 262)) && vec.last_status() == VecStatus::BadVsync);
    CHECK(rig.log.size() == 0 && rig.regs.write_count() == 0);
    vec.power_down();   // nothing to undo
    CHECK(rig.resources.unbalanced == 0 && vec.take_over());
  }
}

}  // namespace

int main() {
  dpi_words();
  dpi_device();
  vec_modes();
  vec_bcm2835();
  vec_bcm2711();
  vec_failures();
  if (g_failed) {
    printf("Vc4DisplayDpiVecTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayDpiVecTest: all passed\n");
  return 0;
}
