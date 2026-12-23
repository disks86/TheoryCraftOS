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

// The analog VGA output (DisplayLegacy.md section 12.11): register choice and limits per platform, the ADPA values of every DPMS state
// (sync polarity, pipe select per PCH, hotplug configuration), BCLRPAT on GMCH, and detection against models of the hardware: the
// PCH/Valleyview ADPA force trigger (which clears itself and sets the read-only monitor field), the GMCH force detect in PORT_HOTPLUG_EN
// (which sets PORT_HOTPLUG_STAT), and load detection with a scan-line counter (PIPEDSL advances every few reads) and a VGA sense bit
// that is set only while the purple border is on the wire: always on Gen3 with TRANSCONF force border, on Gen2 only on the border
// lines. Failure paths: triggers that never clear, a scan line that does not move, VGA decoding that cannot be routed, a pipe that is
// off, wrong platforms and arguments.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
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

static void test_limits_and_values() {
  CHECK(crt_register(make_chip(Platform::I830))->offset == 0x61100);
  CHECK(crt_register(make_chip(Platform::IvyBridge, Pch::CougarPoint))->offset == 0xE1100);
  CHECK(crt_register(make_chip(Platform::Haswell, Pch::LynxPointH))->offset == 0xE1100);
  CHECK(crt_register(make_chip(Platform::Valleyview))->offset == 0x1E1100);
  CHECK(!crt_register(make_chip(Platform::Cherryview)));   // no VGA

  CHECK(crt_max_clock_khz(make_chip(Platform::I945G)) == 400000 && crt_max_clock_khz(make_chip(Platform::GM45)) == 400000);
  CHECK(crt_max_clock_khz(make_chip(Platform::I830)) == 350000 && crt_max_clock_khz(make_chip(Platform::SandyBridge, Pch::CougarPoint)) == 350000);
  CHECK(crt_max_clock_khz(make_chip(Platform::Valleyview)) == 270000);
  CHECK(crt_max_clock_khz(make_chip(Platform::Broadwell, Pch::LynxPointLp)) == 180000);
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  CHECK(crt_mode_valid(hsw, 148500, 1920, 8) == CrtModeCheck::Ok);
  CHECK(crt_mode_valid(hsw, 24999, 640, 8) == CrtModeCheck::ClockTooLow);
  CHECK(crt_mode_valid(hsw, 180001, 1920, 8) == CrtModeCheck::ClockTooHigh);
  CHECK(crt_mode_valid(hsw, 100000, 4097, 8) == CrtModeCheck::TooWide);
  CHECK(crt_mode_valid(hsw, 100000, 1920, 10) == CrtModeCheck::WrongBpc);
  CHECK(crt_mode_valid(make_chip(Platform::G45), 400000, 2048, 8) == CrtModeCheck::Ok);
  CHECK(crt_mode_valid(make_chip(Platform::Valleyview), 270001, 2048, 8) == CrtModeCheck::ClockTooHigh);
  CHECK(crt_mode_valid(make_chip(Platform::Cherryview), 100000, 1024, 8) == CrtModeCheck::NoVga);

  CrtSettings s;
  s.pipe = 1;
  s.hsync_high = true;
  CHECK(*crt_value(make_chip(Platform::G45), s, CrtDpms::On) == (reg::kAdpaDacEnable | reg::kAdpaPipeSelMask | reg::kAdpaHsyncActiveHigh));
  CHECK(*crt_value(make_chip(Platform::Ironlake, Pch::IbexPeak), s, CrtDpms::Standby) ==
        (kAdpaHotplugConfig | reg::kAdpaDacEnable | reg::kAdpaHsyncCntlDisable | reg::kAdpaPipeSelMask | reg::kAdpaHsyncActiveHigh));
  s.pipe = 2;
  s.hsync_high = false;
  s.vsync_high = true;
  CHECK(*crt_value(make_chip(Platform::IvyBridge, Pch::CougarPoint), s, CrtDpms::Suspend) ==
        (kAdpaHotplugConfig | reg::kAdpaDacEnable | reg::kAdpaVsyncCntlDisable | (2u << 29) | reg::kAdpaVsyncActiveHigh));
  CHECK(!crt_value(make_chip(Platform::G45), s, CrtDpms::On));   // pipe C on a two-pipe register
  CHECK(!crt_value(hsw, s, CrtDpms::On));                         // Lynx Point: transcoder A only
  s.pipe = 0;
  CHECK(*crt_value(hsw, s, CrtDpms::Off) == (kAdpaHotplugConfig | reg::kAdpaHsyncCntlDisable | reg::kAdpaVsyncCntlDisable | reg::kAdpaVsyncActiveHigh));
  CHECK(kAdpaHotplugConfig == 0x00F40000u);   // 23 enable, 22 period 128, 21 warm-up 10 ms, 20 sample 4 s, 19:18 = 1 (50), 17 = 0

  Rig gmch(Platform::I945G);
  s.pipe = 1;
  CHECK(crt_set_dpms(gmch.io, s, CrtDpms::On) == DisplayStatus::Ok);
  CHECK(same_writes(gmch.mmio.writes(), {{0x61020, 0}, {0x61100, reg::kAdpaDacEnable | reg::kAdpaPipeSelMask | reg::kAdpaVsyncActiveHigh}}));
  Rig pch(Platform::SandyBridge, Pch::CougarPoint);
  CHECK(crt_set_dpms(pch.io, s, CrtDpms::Off) == DisplayStatus::Ok);
  CHECK(pch.mmio.writes().size() == 1 && pch.mmio.writes()[0].offset == 0xE1100);   // no BCLRPAT on PCH platforms
  s.pipe = 2;
  CHECK(crt_set_dpms(pch.io, s, CrtDpms::On) == DisplayStatus::InvalidArgument);   // Sandy Bridge has two pipes
  Rig chv(Platform::Cherryview);
  CHECK(crt_set_dpms(chv.io, s, CrtDpms::On) == DisplayStatus::WrongPlatform);
}

struct AdpaModel {
  bool monitor = true;
  bool stuck = false;
  std::vector<uint32_t> triggers;
};

static void model_adpa(Rig& rig, uint64_t offset, AdpaModel& m) {
  rig.mmio.define(offset).read_only(reg::kAdpaCrtHotplugMonitorMask.mask()).on_write([&rig, &m, offset](uint64_t v) {
    if (!(v & reg::kAdpaCrtHotplugForceTrigger)) return;
    m.triggers.push_back(static_cast<uint32_t>(v));
    if (m.stuck) return;
    const uint32_t monitor = m.monitor ? reg::kAdpaCrtHotplugMonitorColor : 0u;
    rig.mmio.poke(offset, (v & ~uint64_t{reg::kAdpaCrtHotplugForceTrigger | reg::kAdpaCrtHotplugMonitorMask.mask()}) | monitor);
  });
}

static void test_pch_detect() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  AdpaModel m;
  model_adpa(rig, 0xE1100, m);
  rig.mmio.poke(0xE1100, reg::kAdpaDacEnable | reg::kAdpaHsyncActiveHigh);
  IntelDisplayLegacyCrtDetect crt(rig.io);
  CHECK(crt.reset() == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0xE1100) == (reg::kAdpaDacEnable | reg::kAdpaHsyncActiveHigh | kAdpaHotplugConfig));
  bool connected = false;
  CHECK(crt.detect_hotplug(&connected) == DisplayStatus::Ok && connected);
  CHECK(m.triggers.size() == 1 && !(m.triggers[0] & reg::kAdpaDacEnable));   // the trigger runs with the DAC off
  // The saved value is back (with the DAC), and the monitor field kept its status.
  CHECK((rig.mmio.peek(0xE1100) & ~uint64_t{reg::kAdpaCrtHotplugMonitorMask.mask()}) ==
        (reg::kAdpaDacEnable | reg::kAdpaHsyncActiveHigh | kAdpaHotplugConfig));
  // Later detections read the last result without a trigger, until the next reset.
  m.monitor = false;
  CHECK(crt.detect_hotplug(&connected) == DisplayStatus::Ok && connected && m.triggers.size() == 1 && !crt.force_trigger_pending());
  CHECK(crt.reset() == DisplayStatus::Ok && crt.force_trigger_pending());
  CHECK(crt.detect_hotplug(&connected) == DisplayStatus::Ok && !connected && m.triggers.size() == 2);

  // A trigger that never clears.
  Rig stuck(Platform::Ironlake, Pch::IbexPeak);
  AdpaModel sm;
  sm.stuck = true;
  model_adpa(stuck, 0xE1100, sm);
  IntelDisplayLegacyCrtDetect s(stuck.io);
  CHECK(s.detect_hotplug(&connected) == DisplayStatus::Timeout && !connected);
  CHECK(!(stuck.mmio.peek(0xE1100) & reg::kAdpaCrtHotplugForceTrigger));   // the saved value was restored
  CHECK(stuck.time.total_delay_us() >= kCrtDetectTimeoutUs);
  CHECK(s.detect_hotplug(nullptr) == DisplayStatus::InvalidArgument);

  // Valleyview: every detection triggers, and the DAC is left on.
  Rig vlv(Platform::Valleyview);
  AdpaModel vm;
  model_adpa(vlv, 0x1E1100, vm);
  vlv.mmio.poke(0x1E1100, reg::kAdpaDacEnable);
  IntelDisplayLegacyCrtDetect v(vlv.io);
  CHECK(v.detect_hotplug(&connected) == DisplayStatus::Ok && connected);
  CHECK(v.detect_hotplug(&connected) == DisplayStatus::Ok && vm.triggers.size() == 2 && (vm.triggers[1] & reg::kAdpaDacEnable));
  // Haswell: the Lynx Point DAC.
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  AdpaModel hm;
  hm.monitor = false;
  model_adpa(hsw, 0xE1100, hm);
  IntelDisplayLegacyCrtDetect h(hsw.io);
  CHECK(h.detect_hotplug(&connected) == DisplayStatus::Ok && !connected && hm.triggers.size() == 1);
}

struct GmchModel {
  bool monitor = true;
  bool stuck = false;
  uint32_t forces = 0;
};

static void model_gmch_hotplug(Rig& rig, GmchModel& m) {
  rig.mmio.define(0x61114).write_one_to_clear(0xFFFFFFFFu);
  rig.mmio.define(0x61110).on_write([&rig, &m](uint64_t v) {
    if (!(v & reg::kCrtHotplugForceDetect)) return;
    ++m.forces;
    if (m.stuck) return;
    rig.mmio.poke(0x61110, v & ~uint64_t{reg::kCrtHotplugForceDetect});
    rig.mmio.poke(0x61114, (m.monitor ? reg::kCrtHotplugMonitorMono : 0u) | reg::kCrtHotplugIntStatus);
  });
}

static void test_gmch_detect() {
  bool connected = false;
  for (Platform p : {Platform::I965G, Platform::G45, Platform::GM45, Platform::I945GM}) {
    Rig rig(p);
    GmchModel m;
    model_gmch_hotplug(rig, m);
    rig.mmio.poke(0x61110, reg::kCrtHotplugIntEn);
    IntelDisplayLegacyCrtDetect crt(rig.io);
    CHECK(crt.reset() == DisplayStatus::Ok && rig.mmio.writes().empty());   // nothing to configure in ADPA
    CHECK(crt.detect_hotplug(&connected) == DisplayStatus::Ok && connected);
    CHECK(m.forces == (p == Platform::G45 ? 2u : 1u));
    CHECK(rig.mmio.peek(0x61110) == reg::kCrtHotplugIntEn);   // the other enables kept
    CHECK(rig.mmio.peek(0x61114) == reg::kCrtHotplugMonitorMono);   // the event cleared, the status left
  }
  Rig none(Platform::I965GM);
  GmchModel nm;
  nm.monitor = false;
  model_gmch_hotplug(none, nm);
  IntelDisplayLegacyCrtDetect n(none.io);
  CHECK(n.detect_hotplug(&connected) == DisplayStatus::Ok && !connected);
  Rig stuck(Platform::G45);
  GmchModel sm;
  sm.stuck = true;
  model_gmch_hotplug(stuck, sm);
  IntelDisplayLegacyCrtDetect s(stuck.io);
  CHECK(s.detect_hotplug(&connected) == DisplayStatus::Timeout);
  // No hotplug: load detection only.
  Rig i915(Platform::I915G);
  IntelDisplayLegacyCrtDetect l(i915.io);
  CHECK(l.detect_hotplug(&connected) == DisplayStatus::WrongPlatform);
  Rig chv(Platform::Cherryview);
  IntelDisplayLegacyCrtDetect c(chv.io);
  CHECK(c.detect_hotplug(&connected) == DisplayStatus::WrongPlatform && c.reset() == DisplayStatus::WrongPlatform);
}

// A pipe scanning 640x480 (vtotal 525): PIPEDSL advances one line every `reads_per_line` reads.
struct ScanModel {
  uint32_t reads_per_line = 4;
  uint32_t reads = 0;
  bool frozen = false;
  bool monitor = true;
};

static uint32_t current_line(const ScanModel& s) { return (s.reads / s.reads_per_line) % 525; }

class FakeVga final : public IVgaPorts {
 public:
  FakeVga(Rig& rig, ScanModel& scan, uint8_t pipe) : rig_(rig), scan_(scan), pipe_(pipe) {}
  bool decoding = false;
  bool can_acquire = true;
  int acquired = 0, released = 0;
  uint32_t sense_reads = 0;
  bool decoding_enabled() override { return decoding; }
  bool acquire() override {
    if (!can_acquire) return false;
    ++acquired;
    return true;
  }
  void release() override { ++released; }
  void out8(uint16_t, uint8_t) override { ++writes; }
  int writes = 0;
  uint8_t in8(uint16_t port) override {
    if (port != 0x3C2) return 0xFF;
    ++sense_reads;
    const uint64_t tb = 0x1000u * pipe_;
    const bool purple = rig_.mmio.peek(0x60020 + tb) == kCrtLoadBorderColor;
    const bool forced = (rig_.mmio.peek(0x70008 + tb) & reg::kTransconfForceBorder) != 0;
    const uint32_t vblank = static_cast<uint32_t>(rig_.mmio.peek(0x60010 + tb));
    const uint32_t line = current_line(scan_);
    const uint32_t vactive = 480, vstart = (vblank & 0xFFFF) + 1, vend = (vblank >> 16) + 1;
    const bool border = (line >= vactive && line < vstart) || (line >= vend && line < 525);
    const bool lit = purple && (forced || border);
    return (scan_.monitor && lit) ? 0x10 : 0x00;
  }

 private:
  Rig& rig_;
  ScanModel& scan_;
  uint8_t pipe_;
};

static void lit_pipe(Rig& rig, ScanModel& scan, uint8_t pipe, uint32_t vblank) {
  const uint64_t tb = 0x1000u * pipe;
  rig.mmio.poke(0x70008 + tb, reg::kTransconfEnable);
  rig.mmio.poke(0x6000C + tb, (524u << 16) | 479u);
  rig.mmio.poke(0x60010 + tb, vblank);
  rig.mmio.poke(0x60014 + tb, (491u << 16) | 489u);   // vsync 490 to 492
  rig.mmio.poke(0x60020 + tb, 0x00123456);
  rig.mmio.define(0x70000 + tb).on_read([&scan](uint64_t) -> uint64_t {
    if (!scan.frozen) ++scan.reads;
    return current_line(scan);
  });
}

static void test_load_detect() {
  bool connected = false;
  {  // Gen3 without hotplug: force border, next vblank, one sense read.
    Rig rig(Platform::I915GM);
    ScanModel scan;
    lit_pipe(rig, scan, 1, (524u << 16) | 479u);
    FakeVga vga(rig, scan, 1);
    IntelDisplayLegacyCrtDetect crt(rig.io);
    CHECK(crt.detect_load(vga, 1, &connected) == DisplayStatus::Ok && connected);
    CHECK(vga.sense_reads == 1 && vga.acquired == 1 && vga.released == 1 && vga.writes == 0);
    CHECK(rig.mmio.peek(0x71008) == reg::kTransconfEnable && rig.mmio.peek(0x61020) == 0x00123456);   // restored
    CHECK(rig.mmio.writes_to(0x71008).front() == (reg::kTransconfEnable | reg::kTransconfForceBorder));
    scan.monitor = false;
    vga.decoding = true;   // already routed: neither acquired nor released
    CHECK(crt.detect_load(vga, 1, &connected) == DisplayStatus::Ok && !connected && vga.acquired == 1 && vga.released == 1);
    // The scan line stops: Timeout, and everything is restored.
    scan.frozen = true;
    scan.reads = 0;
    CHECK(crt.detect_load(vga, 1, &connected) == DisplayStatus::Timeout);
    CHECK(rig.mmio.peek(0x71008) == reg::kTransconfEnable && rig.mmio.peek(0x61020) == 0x00123456);
    // No VGA routing, a dark pipe, a pipe the chip lacks.
    vga.decoding = false;
    vga.can_acquire = false;
    CHECK(crt.detect_load(vga, 1, &connected) == DisplayStatus::Refused);
    vga.can_acquire = true;
    rig.mmio.poke(0x70008, 0);
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::WrongState);
    CHECK(crt.detect_load(vga, 2, &connected) == DisplayStatus::InvalidArgument);
  }
  {  // Gen2 without a border: one is made from the vsync start, then the border line is sampled.
    Rig rig(Platform::I830);
    ScanModel scan;
    lit_pipe(rig, scan, 0, (524u << 16) | 479u);
    FakeVga vga(rig, scan, 0);
    IntelDisplayLegacyCrtDetect crt(rig.io);
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::Ok && connected);
    CHECK(rig.mmio.writes_to(0x60010) == (std::vector<uint64_t>{(524u << 16) | 489u, (524u << 16) | 479u}));
    CHECK(vga.sense_reads >= 1 && rig.mmio.writes_to(0x70008).empty());   // no force border on Gen2
    CHECK(rig.mmio.peek(0x60020) == 0x00123456);
    scan.monitor = false;
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::Ok && !connected);
  }
  {  // Gen2 with a bottom border already (blank from line 490): no timing change.
    Rig rig(Platform::I845G);
    ScanModel scan;
    lit_pipe(rig, scan, 0, (524u << 16) | 489u);
    FakeVga vga(rig, scan, 0);
    IntelDisplayLegacyCrtDetect crt(rig.io);
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::Ok && connected);
    CHECK(rig.mmio.writes_to(0x60010).empty());
    // A frozen scan line during the wait: Timeout.
    scan.frozen = true;
    scan.reads = 600 * 4;   // line 75: inside the active area, never reaches the sample line
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::Timeout);
  }
  {
    Rig rig(Platform::G45);
    ScanModel scan;
    FakeVga vga(rig, scan, 0);
    IntelDisplayLegacyCrtDetect crt(rig.io);
    CHECK(crt.detect_load(vga, 0, &connected) == DisplayStatus::WrongPlatform);   // has hotplug
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyCrtDetect i(ivb.io);
    CHECK(i.detect_load(vga, 0, &connected) == DisplayStatus::WrongPlatform);
  }
}

int main() {
  test_limits_and_values();
  test_pch_detect();
  test_gmch_detect();
  test_load_detect();
  if (g_failed) {
    printf("IntelDisplayLegacyCrtTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyCrtTest: all passed\n");
  return 0;
}
