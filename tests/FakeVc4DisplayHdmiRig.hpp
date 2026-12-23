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

// Host tests only: one HDMI encoder of Vc4Display wired to FakeVc4DisplayHdmi, FakeResourceControl and FakeDriverTime, with the device's register
// ranges at the CPU addresses of section 4 of docs/Hardware/Broadcom/Vc4Display.md (bus 0x7e...... seen at 0x20000000 on BCM2835, 0xfe000000 on
// BCM2711; BCM2712 at 0x10_7c......). Used by Vc4DisplayHdmiAudioTest and Vc4DisplayHdmiCecTest.
//
// Clock rates of the pretend firmware: HSM 216 MHz before any mode, `cec` 27 MHz, `audio` 216 MHz (BCM2711/2712).
#pragma once
#include <stdint.h>
#include <string>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc4DisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"

namespace drivertest {

struct Vc4HdmiRig {
  using HdmiVariant = hardware::vc4_display::HdmiVariant;
  using Kind = hardware::driver::PlatformReferenceKind;

  EventLog log;
  DmaArena arena{1 << 20};
  FakeVc4DisplayHdmi hw;
  FakeResourceControl resources{log};
  FakeDriverTime time{&log};
  hardware::driver::PlatformDevice device;
  hardware::vc4_display::HdmiConfig config;
  hardware::vc4_display::HdmiEncoder encoder;

  static bool is_bcm2712(HdmiVariant v) { return v == HdmiVariant::Bcm2712Hdmi0 || v == HdmiVariant::Bcm2712Hdmi1; }
  static bool is_port1(HdmiVariant v) { return v == HdmiVariant::Bcm2711Hdmi1 || v == HdmiVariant::Bcm2712Hdmi1; }

  // `named_ranges` false gives a BCM2835 device whose two ranges carry no names (the `hd` range is then found by position).
  static hardware::driver::PlatformDevice make_device(HdmiVariant v, bool named_ranges = true) {
    const bool bcm2835 = v == HdmiVariant::Bcm2835;
    hardware::driver::PlatformDevice d =
        FakePlatformBus::make(bcm2835 ? "hdmi@7e902000" : (is_bcm2712(v) ? "hdmi@7c701400" : "hdmi@7ef00700"),
                              bcm2835 ? "brcm,bcm2835-hdmi" : (is_bcm2712(v) ? "brcm,bcm2712-hdmi0" : "brcm,bcm2711-hdmi0"));
    if (bcm2835) {
      FakePlatformBus::add_range(d, named_ranges ? "hdmi" : "", 0x20902000, 0x600);
      FakePlatformBus::add_range(d, named_ranges ? "hd" : "", 0x20808000, 0x100);
      FakePlatformBus::add_reference(d, Kind::Clock, "pixel", 1);
      FakePlatformBus::add_reference(d, Kind::Clock, "hdmi", 1);
    } else if (is_bcm2712(v)) {
      FakePlatformBus::add_range(d, "hdmi", is_port1(v) ? 0x107c706400ull : 0x107c701400ull, 0x300);
      FakePlatformBus::add_range(d, "hd", 0x107c720000ull, 0x100);
      for (const char* c : {"hdmi", "bvb", "audio", "cec"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 1);
      FakePlatformBus::add_reference(d, Kind::Reset, "", 2);
    } else {
      FakePlatformBus::add_range(d, "hdmi", is_port1(v) ? 0xfef05700ull : 0xfef00700ull, 0x300);
      FakePlatformBus::add_range(d, "hd", 0xfef20000ull, 0x100);
      for (const char* c : {"hdmi", "bvb", "audio", "cec"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 1);
      FakePlatformBus::add_reference(d, Kind::Reset, "", 2);
    }
    return d;
  }
  static hardware::vc4_display::HdmiConfig make_config(HdmiVariant v) {
    hardware::vc4_display::HdmiConfig c;
    c.port = is_port1(v) ? 1 : 0;
    c.max_tmds_hz = v == HdmiVariant::Bcm2835 ? 162'000'000 : (v == HdmiVariant::Bcm2711Hdmi1 ? 340'000'000 : 600'000'000);
    c.firmware_max_core_hz = 600'000'000;
    return c;
  }
  explicit Vc4HdmiRig(HdmiVariant v, bool named_ranges = true)
      : hw(v, &log), device(make_device(v, named_ranges)), config(make_config(v)), encoder(arena, hw.regs, &resources, device, time, config) {
    resources.set_rate(device, "hdmi", 216'000'000);
    if (v != HdmiVariant::Bcm2835) {
      resources.set_rate(device, "cec", 27'000'000);
      resources.set_rate(device, "audio", 216'000'000);
    }
  }
  std::string res(const char* call, const char* name) { return std::string(call) + " " + device.name.view().data() + " " + name; }
};

}  // namespace drivertest
