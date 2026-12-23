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

// Host tests only: a Mali Utgard board for MaliUtgardDevice. The GPU region model (FakeMaliUtgardGpu), a devicetree description of the GPU node with the
// mainline binding's names (4.2, 4.3), a FakeResourceControl whose observer tells the model that the SoC power domain went off (the PMU domains read
// back off afterwards, as after a real power loss), FakeInterruptLines, a DmaArena and a FakeDriverTime.
#pragma once
#include <stdint.h>
#include <string>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliUtgardGpu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDevice.hpp"

namespace drivertest {

struct FakeMaliUtgardBoard {
  using Model = hardware::mali_utgard::Model;
  static constexpr uint32_t kGpLine = 64, kGpMmuLine = 65, kPpMergedLine = 66, kPmuLine = 67, kPpLine = 70, kPpMmuLine = 80, kCombinedLine = 90;
  enum class Lines : uint8_t { PerUnit, Merged, Combined };

  FakeMaliUtgardBoard(Model model, uint32_t pp_mask, bool pmu, Lines lines = Lines::PerUnit)
      : resources(log), interrupts(&log), gpu(model, pp_mask, pmu, nullptr), model_(model) {
    device = FakePlatformBus::make("gpu@1c40000", model == Model::Mali400 ? "arm,mali-400" : "arm,mali-450");
    FakePlatformBus::add_range(device, "", 0x01C40000, gpu.length());
    if (lines == Lines::Combined) {
      FakePlatformBus::add_interrupt(device, "combined", kCombinedLine);
    } else {
      FakePlatformBus::add_interrupt(device, "gp", kGpLine);
      FakePlatformBus::add_interrupt(device, "gpmmu", kGpMmuLine);
      if (lines == Lines::Merged) FakePlatformBus::add_interrupt(device, "pp", kPpMergedLine);
      for (uint32_t i = 0; i < 8; ++i) {
        if ((pp_mask >> i & 1u) == 0) continue;
        FakePlatformBus::add_interrupt(device, ("pp" + std::to_string(i)).c_str(), kPpLine + i);
        FakePlatformBus::add_interrupt(device, ("ppmmu" + std::to_string(i)).c_str(), kPpMmuLine + i);
      }
      if (pmu) FakePlatformBus::add_interrupt(device, "pmu", kPmuLine);
    }
    using Kind = hardware::driver::PlatformReferenceKind;
    FakePlatformBus::add_reference(device, Kind::PowerDomain, "", 1, {4});
    FakePlatformBus::add_reference(device, Kind::Clock, "bus", 2, {10});
    FakePlatformBus::add_reference(device, Kind::Clock, "core", 2, {11});
    FakePlatformBus::add_reference(device, Kind::Reset, "", 3, {7});
    FakePlatformBus::add_reference(device, Kind::Supply, "mali", 4);
    const uint32_t all = model == Model::Mali400 ? 0x3Fu : model == Model::Mali450 ? 0x0Fu : 0x03u;
    const bool has_pmu = pmu;
    resources.observer = [this, all, has_pmu](const char* call, const FakeResourceControl::Device&, const std::string&) {
      if (has_pmu && std::string(call) == "power_off") gpu.set_pmu_off(all);   // the SoC domain went off: every GPU domain with it
    };
  }

  hardware::mali_utgard::MaliUtgardDevice::Config config() {
    hardware::mali_utgard::MaliUtgardDevice::Config c;
    c.allocator = &arena;
    c.time = &time;
    c.region = &gpu;
    c.device = &device;
    c.resources = &resources;
    c.interrupts = &interrupts;
    c.model = model_;
    return c;
  }
  // Completes the GP job and raises its line.
  void gp_done() {
    gpu.gp_complete(true, true);
    (void)interrupts.raise(kGpLine);
  }

  EventLog log;
  DmaArena arena{64ull << 20};
  FakeDriverTime time;
  FakeResourceControl resources;
  FakeInterruptLines interrupts;
  FakeMaliUtgardGpu gpu;
  FakePlatformBus::Device device;

 private:
  Model model_;
};

}  // namespace drivertest
