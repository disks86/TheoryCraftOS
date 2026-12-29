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

// Host tests only: a board around the Tegra integrated GPU (docs/Hardware/Nvidia/Tegra.md 4.4, 7.7): the devicetree node with the GPU's clocks, reset,
// supply (and power domain on GP10B), the resource control, a PMC that holds the 3D partition clamped until it is removed, the SoC fuses, the BAR0
// model (FakeNvTegraGpu.hpp) and a fake clock. The model answers only while the "gpu" clock runs, the "gpu" reset is released and the partition is
// unclamped (or the power domain is on).
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraGpu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpu.hpp"

namespace drivertest {

class FakeNvTegraPmc final : public hardware::nv_tegra::INvTegraPmc {
 public:
  explicit FakeNvTegraPmc(EventLog* log) : log_(log) {}
  std::atomic<bool> clamped{true};
  hardware::driver::ResourceStatus answer = hardware::driver::ResourceStatus::Ok;
  std::function<void()> observer;
  hardware::driver::ResourceStatus remove_clamping(hardware::nv_tegra::NvTegraPmcPartition partition) override {
    log_->add(partition == hardware::nv_tegra::NvTegraPmcPartition::Gpu3d ? "pmc remove_clamping 3d" : "pmc remove_clamping ?");
    if (answer == hardware::driver::ResourceStatus::Ok) clamped = false;
    if (observer) observer();
    return answer;
  }

 private:
  EventLog* log_;
};

class FakeNvTegraFuses final : public hardware::nv_tegra::INvTegraSocFuses {
 public:
  bool has_speedo = true;
  int32_t speedo = 2000, speedo_id = 0;
  bool has_calib0 = false;
  uint32_t calib0 = 0;
  bool gpu_speedo(int32_t* value, int32_t* id) override {
    if (!has_speedo) return false;
    *value = speedo;
    *id = speedo_id;
    return true;
  }
  bool read(uint32_t offset, uint32_t* value) override {
    if (offset != hardware::nv_tegra::kFuseReservedCalib0 || !has_calib0) return false;
    *value = calib0;
    return true;
  }
};

struct NvTegraGpuBoard {
  using Kind = hardware::driver::PlatformReferenceKind;
  using Chip = hardware::nv_tegra::NvTegraGpuChip;

  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeNvTegraPmc pmc{&log};
  FakeNvTegraFuses fuses;
  FakeNvTegraGpu model;
  hardware::driver::PlatformDevice node;
  hardware::nv_tegra::NvTegraGpu gpu;
  hardware::nv_tegra::NvTegraGpu::Config config;

  static uint32_t boot0_of(Chip chip) { return uint32_t{hardware::nv_tegra::gpu_chip(chip).chip_id} << 20 | 0xa1; }

  explicit NvTegraGpuBoard(Chip chip) : model(&log, boot0_of(chip), chip == Chip::Gm20b) {
    const hardware::nv_tegra::NvTegraGpuChipInfo& info = hardware::nv_tegra::gpu_chip(chip);
    node = FakePlatformBus::make("gpu@57000000", info.compatible ? info.compatible : "pci");
    FakePlatformBus::add_range(node, "", 0x57000000, 0x1000000);
    FakePlatformBus::add_range(node, "", 0x58000000, 0x1000000);
    FakePlatformBus::add_reference(node, Kind::Clock, "gpu", 1, {184});
    FakePlatformBus::add_reference(node, Kind::Clock, "pwr", 1, {263});
    if (info.has_ref_clock) FakePlatformBus::add_reference(node, Kind::Clock, "ref", 1, {300});
    FakePlatformBus::add_reference(node, Kind::Reset, "gpu", 1, {184});
    if (info.has_vdd) FakePlatformBus::add_reference(node, Kind::Supply, "vdd", 2);
    if (chip == Chip::Gp10b) FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 3, {1});
    resources.set_rate(node, "gpu", chip == Chip::Gp10b ? 1300500000 : 38400000);
    resources.observer = [this](const char*, const hardware::driver::PlatformDevice&, const std::string&) { update(); };
    pmc.observer = [this] { update(); };
    config.device = &node;
    config.bar0 = &model;
    config.resources = &resources;
    config.time = &time;
    config.fuses = &fuses;
    config.pmc = &pmc;
  }

  // Called under the resource control's lock: reads its state directly.
  void update() {
    const bool unclamped = node.reference_count_of(Kind::PowerDomain) ? resources.powered(node) : !pmc.clamped;
    model.set_powered(resources.enable_count(node, "gpu") > 0 && !resources.in_reset(node, "gpu") && unclamped);
  }
};

}  // namespace drivertest
