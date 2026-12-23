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

// Host tests only: everything an AdrenoA3xxGpu runs against: the GPU model, time, interrupt lines, resources, firmware, an APQ8064-like A320 node, and
// command buffers the model can run.
#pragma once
#include <stdint.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA3xxFirmware.hpp"
#include "FakeAdrenoA3xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"

namespace drivertest {

inline constexpr uint32_t kA3xxIrq = 112;

// An A320 node as the APQ8064 devicetree describes it (4): reg, interrupt, clocks, the iommus reference, a v1 table.
inline hardware::driver::PlatformDevice a3xx_node(const char* compatible = "qcom,adreno-320.2") {
  using hardware::driver::PlatformReferenceKind;
  hardware::driver::PlatformDevice d = FakePlatformBus::make("adreno-3xx@4300000", compatible);
  (void)d.compatible[1].assign("qcom,adreno");
  d.compatible_count = 2;
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0x04300000, 0x20000);
  FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", kA3xxIrq);
  for (const char* clock : {"core", "iface", "mem", "mem_iface"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, clock, 1, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "vdd", 2);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "gfx-mem", 4);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Iommu, "", 5);
  return d;
}

struct A3xxRig {
  DmaArena arena;
  EventLog log;
  FakeAdrenoA3xxGpu gpu;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeResourceControl resources{log};
  FakeAdrenoA3xxFirmware source;
  hardware::driver::PlatformDevice device = a3xx_node();
  hardware::adreno_a3xx::ChipConfig chip = hardware::adreno_a3xx::chip_config(0x03020002);
  hardware::adreno_a3xx::PowerPlan plan;
  std::unique_ptr<hardware::adreno_a3xx::AdrenoA3xxPower> power;
  hardware::adreno_a3xx::AdrenoA3xxFirmware firmware{arena};
  hardware::adreno_a3xx::GpuConfig config;
  std::vector<std::unique_ptr<hardware::driver::DmaBuffer>> buffers;
  bool with_resources = true;

  A3xxRig() {
    gpu.irq = [this] { (void)lines.raise(kA3xxIrq); };
    source.add_family("a300_pm4.fw", "a300_pfp.fw");
  }

  // Builds the configuration (points: 450, 320, 200 MHz with voltages, unless `points` is given).
  hardware::adreno_a3xx::GpuConfig& configure() {
    using namespace hardware::adreno_a3xx;
    const char* missing = "";
    (void)plan_power(device, chip, &plan, &missing);
    power = std::make_unique<AdrenoA3xxPower>(with_resources ? &resources : nullptr, device, plan);
    (void)firmware.load(&source, *chip.info);
    config = GpuConfig();
    config.registers = &gpu.regs;
    config.allocator = &arena;
    config.time = &time;
    config.interrupts = &lines;
    config.has_interrupt = true;
    config.interrupt = kA3xxIrq;
    config.power = power.get();
    config.chip = chip;
    config.firmware = &firmware;
    config.points.count = 3;
    config.points.points[0] = {200'000'000, 900000};
    config.points.points[1] = {450'000'000, 1050000};
    config.points.points[2] = {320'000'000, 950000};
    return config;
  }

  // A command buffer of `words` (copied into DMA memory below 4 GiB).
  hardware::adreno_cs::SubmitCmd buffer(const std::vector<uint32_t>& words, hardware::adreno_cs::CmdType type = hardware::adreno_cs::CmdType::Buffer) {
    auto memory = std::make_unique<hardware::driver::DmaBuffer>();
    if (!memory->allocate(arena, words.size() * 4 + 4, 64, hardware::driver::DmaZone::Below4G)) abort();
    for (size_t i = 0; i < words.size(); ++i)
      for (int s = 0; s < 4; ++s) memory->view()[i * 4 + s] = static_cast<uint8_t>(words[i] >> (8 * s));
    hardware::adreno_cs::SubmitCmd cmd;
    cmd.address = memory->bus();
    cmd.dwords = static_cast<uint32_t>(words.size());
    cmd.type = type;
    buffers.push_back(std::move(memory));
    return cmd;
  }
  // A buffer that writes `value` to CP_SCRATCH_REG7 (Mesa's per-draw counter register) and pads with a NOP.
  hardware::adreno_cs::SubmitCmd marker(uint32_t value) {
    using namespace hardware::adreno_cs;
    return buffer({pkt0(0x57f, 1), value, pkt3(op::kCpNop, 1), 0});
  }
};

}  // namespace drivertest
