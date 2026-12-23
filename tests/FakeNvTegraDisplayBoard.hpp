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

// Host tests only: the display of one Tegra SoC as the DC tests use it: the model of tests/FakeNvTegraDisplay.hpp, the DC nodes (and the hub node on
// Tegra186/194) with their clocks, resets and power domains (Tegra.md 4.2), a FakeResourceControl whose observer tells the model which heads have their
// clock and are out of reset and which window groups are, interrupt lines, a virtual clock, and the NvTegraDc (and NvTegraDisplayHub) objects built on
// them.
#pragma once
#include <string.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTegraDisplay.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayHub.hpp"

namespace drivertest {

struct FakeNvTegraDisplayBoard {
  static constexpr uint32_t kLine = 105;   // DC0's interrupt; DC n has kLine + n

  hardware::nv_tegra::NvTegraSoc soc;
  bool nv;
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeInterruptLines lines{&log};
  FakeNvTegraDisplay display;
  hardware::driver::PlatformDevice nodes[3];
  hardware::driver::PlatformDevice hub_node;
  hardware::nv_tegra::NvTegraDisplayHub hub;
  hardware::nv_tegra::NvTegraDc dc[3];
  hardware::nv_tegra::NvTegraDc::Config configs[3];
  int clock_count[3] = {};

  // `domain`: the legacy DC nodes name their power domain ("dis"/"disb"); `interrupts`: lines are attached (else the heads poll).
  explicit FakeNvTegraDisplayBoard(hardware::nv_tegra::NvTegraSoc s, bool domain = true, bool interrupts = true)
      : soc(s), nv(s == hardware::nv_tegra::NvTegraSoc::Tegra186 || s == hardware::nv_tegra::NvTegraSoc::Tegra194), display(nv, &log) {
    using RefKind = hardware::driver::PlatformReferenceKind;
    const uint32_t heads = nv ? 3 : 2;
    static const char* kNames[3] = {"dc@54200000", "dc@54240000", "dc@15220000"};
    for (uint32_t i = 0; i < heads; ++i) {
      nodes[i] = FakePlatformBus::make(kNames[i], nv ? "nvidia,tegra186-dc" : "nvidia,tegra124-dc");
      FakePlatformBus::add_range(nodes[i], "", 0x54200000 + 0x40000 * i, 0x40000);
      FakePlatformBus::add_interrupt(nodes[i], "", kLine + i);
      FakePlatformBus::add_reference(nodes[i], RefKind::Clock, "dc", 1, {27 + i});
      FakePlatformBus::add_reference(nodes[i], RefKind::Clock, "parent", 1, {70});
      FakePlatformBus::add_reference(nodes[i], RefKind::Reset, "dc", 1, {27 + i});
      if (domain && !nv) FakePlatformBus::add_reference(nodes[i], RefKind::PowerDomain, i == 0 ? "dis" : "disb", 3, {i});
    }
    if (nv) {
      hub_node = FakePlatformBus::make("display-hub@15200000", s == hardware::nv_tegra::NvTegraSoc::Tegra194 ? "nvidia,tegra194-display" : "nvidia,tegra186-display");
      for (const char* clock : {"disp", "dsc", "hub"}) FakePlatformBus::add_reference(hub_node, RefKind::Clock, clock, 1, {1});
      for (const char* reset : {"misc", "wgrp0", "wgrp1", "wgrp2", "wgrp3", "wgrp4", "wgrp5"}) FakePlatformBus::add_reference(hub_node, RefKind::Reset, reset, 1, {1});
      hardware::nv_tegra::NvTegraDisplayHub::Config hc;
      hc.device = &hub_node;
      hc.soc = hardware::nv_tegra::soc_info(s);
      hc.resources = &resources;
      hc.time = &time;
      (void)hub.initialize(hc);
    }
    // Every reset starts asserted. (The observer runs under the resource control's lock, which serializes clock_count.)
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice& d, const std::string& name) {
      for (uint32_t i = 0; i < 3; ++i) {
        if (&d != &nodes[i] && strcmp(d.name.c_str(), nodes[i].name.c_str()) != 0) continue;
        if (name == "dc" && !strcmp(call, "clock_enable")) display.set_clock(i, ++clock_count[i] > 0);
        if (name == "dc" && !strcmp(call, "clock_disable")) display.set_clock(i, --clock_count[i] > 0);
        if (name == "dc" && !strcmp(call, "reset_release")) display.set_out_of_reset(i, true);
        if (name == "dc" && !strcmp(call, "reset_assert")) display.set_out_of_reset(i, false);
      }
      if (nv && !strcmp(d.name.c_str(), hub_node.name.c_str()) && name.rfind("wgrp", 0) == 0) {
        const uint32_t group = static_cast<uint32_t>(name[4] - '0');
        if (group < 6) display.set_group_reset(group, !strcmp(call, "reset_assert"));
      }
    };
    for (uint32_t i = 0; i < heads; ++i) {
      hardware::nv_tegra::NvTegraDc::Config& c = configs[i];
      c.device = &nodes[i];
      c.soc = hardware::nv_tegra::soc_info(s);
      c.pipe = i;
      c.registers = &display.head(i);
      c.resources = &resources;
      c.time = &time;
      c.interrupts = interrupts ? &lines : nullptr;
      c.interrupt_number = kLine + i;
      c.has_interrupt = true;
      c.hub = nv ? &hub : nullptr;
      if (s == hardware::nv_tegra::NvTegraSoc::Tegra20 && i == 1) c.coupled = &dc[0];
    }
  }

  // Builds the heads (after a test has changed `configs`).
  bool build() {
    const uint32_t heads = nv ? 3 : 2;
    for (uint32_t i = 0; i < heads; ++i) {
      if (!dc[i].initialize(configs[i])) return false;
      if (nv && !hub.add_head(&dc[i])) return false;
    }
    return true;
  }
};

// 1920x1080 at 60 Hz (CEA-861 VIC 16).
inline hardware::nv_tegra::NvTegraMode mode_1080p() {
  hardware::nv_tegra::NvTegraMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  return m;
}

}  // namespace drivertest
