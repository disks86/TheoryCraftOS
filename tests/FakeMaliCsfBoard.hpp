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

// Host test board of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 4, 7.1, 8.4, 10, 14, 15): the register model (FakeMaliCsfGpu.hpp), the MCU
// firmware model (FakeMaliCsfMcu.hpp), and the CSG side of the firmware (FakeMaliCsfCsgFirmware.hpp) run on the interface section the MCU model
// published at its boot, reached through AS0 like the MCU model's own words; the RK3588 devicetree node of section 4 on a FakePlatformBus; a
// FakeResourceControl; the synthetic firmware image (FakeMaliCsfFirmwareImage.hpp) under the name the GPU_ID selects (8.1); a DmaArena; a
// FakeDriverTime; optionally FakeInterruptLines for the three lines.
//
// Assumptions of this board (beyond those of the three models, listed at their tops):
//   - The CSG model looks at the CSG requests whenever the MCU model looks at the GLB words (doorbell 0, a running firmware) and raises its JOB IRQ
//     bits in JOB_IRQ_RAWSTAT right after; a halted or stopped firmware answers neither.
//   - The CSG model's per-group state survives a firmware reboot: a group's state lives in its suspend buffer, which the reboot does not touch.
#pragma once
#include <stdint.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliCsfCsgFirmware.hpp"
#include "FakeMaliCsfFirmwareImage.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "FakeMaliCsfMcu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"

namespace drivertest {

class FakeMaliCsfBoard {
 public:
  static constexpr uint64_t kMmioBase = 0xFB00'0000, kMmioBytes = 0x20'0000;
  static constexpr uint32_t kJobIrq = 92 + 32, kMmuIrq = 93 + 32, kGpuIrq = 94 + 32;
  static constexpr uint64_t kTimerHz = 24'000'000;
  static constexpr uint32_t kJobIrqRawstat = 0x1000;

  struct Options {
    Options() {}
    uint32_t gpu_id = 0xA8670000;          // G610 (arch 10.8)
    uint32_t interface_version = 0x0300'0000;
    bool interrupts = false;               // FakeInterruptLines for job / mmu / gpu (else every line is polled)
    bool dma_coherent = false;
    uint32_t coherency_features = 1;
    std::vector<uint8_t> image = mali_csf_image::image();
  };

  explicit FakeMaliCsfBoard(Options o = {})
      : options(std::move(o)), gpu(gpu_config(options), &time), mcu(gpu, time, mcu_config(options)), resources(log) {
    firmware_file = "arm/mali/arch" + std::to_string(options.gpu_id >> 28) + "." + std::to_string((options.gpu_id >> 24) & 0xF) + "/mali_csffw.bin";
    image_entry.name = StringView(firmware_file.c_str(), firmware_file.size());
    image_entry.bytes = ConstByteView(options.image.data(), options.image.size());
    firmware = std::make_unique<hardware::driver::MemoryFirmwareSource>(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(&image_entry, 1));
    node_index = bus.add(node());
    if (options.dma_coherent) bus.set_property(node_index, "dma-coherent", {});
    mcu.on_glb_doorbell = [this] { glb_doorbell(); };
  }
  ~FakeMaliCsfBoard() { mcu.on_glb_doorbell = nullptr; }

  // The RK3588 node of section 4.
  static hardware::driver::PlatformDevice node() {
    using hardware::driver::PlatformReferenceKind;
    auto d = FakePlatformBus::make("gpu@fb000000", "rockchip,rk3588-mali");
    d.compatible[1].assign("arm,mali-valhall-csf");
    d.compatible_count = 2;
    d.enabled = true;
    FakePlatformBus::add_range(d, "", kMmioBase, kMmioBytes);
    FakePlatformBus::add_interrupt(d, "job", kJobIrq);
    FakePlatformBus::add_interrupt(d, "mmu", kMmuIrq);
    FakePlatformBus::add_interrupt(d, "gpu", kGpuIrq);
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "core", 1, {10});
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "coregroup", 1, {11});
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "stacks", 1, {12});
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "mali", 2);
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "sram", 3);
    FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 4, {12});
    return d;
  }
  const hardware::driver::PlatformDevice& device() const { return *bus.device(node_index); }

  // The configuration a MaliCsfDevice gets on this board.
  hardware::mali_csf::MaliCsfDeviceConfig config() {
    hardware::mali_csf::MaliCsfDeviceConfig c;
    c.allocator = &arena;
    c.gpu = &gpu.registers();
    c.time = &time;
    c.interrupts = options.interrupts ? &lines : nullptr;
    c.resources = &resources;
    c.firmware = firmware.get();
    c.device = &device();
    if (hardware::mali_csf::describe_platform(device(), &bus, {}, &c.platform) != hardware::mali_csf::PlatformError::None) described_ok = false;
    c.system_timer_hz = kTimerHz;
    return c;
  }

  // The interrupt controller's view: every line whose block has a STATUS bit (RAWSTAT & MASK) raised is pulled (FakeInterruptLines runs the routines).
  void pulse() {
    if (!options.interrupts) return;
    RegisterModel& r = gpu.registers();
    if ((r.peek(0x1000) & r.peek(0x1008)) != 0) (void)lines.raise(kJobIrq);
    if ((r.peek(0x2000) & r.peek(0x2008)) != 0) (void)lines.raise(kMmuIrq);
    if ((r.peek(0x20) & r.peek(0x28)) != 0) (void)lines.raise(kGpuIrq);
  }

  // CSG-side firmware events (the CSG model's), with their JOB IRQ bits raised.
  void raise_csg_event(uint32_t slot, uint32_t bits) {
    if (!csg) return;
    csg->raise_csg_event(slot, bits);
    raise_job_bits();
  }
  void raise_cs_event(uint32_t slot, uint32_t cs, uint32_t bits, uint32_t word = 0, uint64_t info = 0) {
    if (!csg) return;
    csg->raise_cs_event(slot, cs, bits, word, info);
    raise_job_bits();
  }

  std::vector<std::string> violations() {
    std::vector<std::string> all;
    for (const std::string& v : mcu.violations) all.push_back("mcu: " + v);
    if (csg)
      for (const std::string& v : csg->violations) all.push_back("csg: " + v);
    for (const std::string& v : gpu.registers().violations()) all.push_back("registers: " + v);
    return all;
  }

  DmaArena arena;                          // (first: everything below may hold its memory)
  EventLog log;
  FakeDriverTime time;
  Options options;
  FakeMaliCsfGpu gpu;
  FakeMaliCsfMcu mcu;
  std::unique_ptr<FakeMaliCsfCsgFirmware> csg;   // from the first look of a booted firmware on
  FakeResourceControl resources;
  FakeInterruptLines lines;
  FakePlatformBus bus;
  uint32_t node_index = 0;
  std::string firmware_file;
  hardware::driver::MemoryFirmwareSource::Image image_entry;
  std::unique_ptr<hardware::driver::MemoryFirmwareSource> firmware;
  bool described_ok = true;
  uint32_t csg_looks = 0;

 private:
  static FakeMaliCsfGpu::Config gpu_config(const Options& o) {
    FakeMaliCsfGpu::Config c;
    c.gpu_id = o.gpu_id;
    c.coherency_features = o.coherency_features;
    return c;
  }
  static FakeMaliCsfMcu::Config mcu_config(const Options& o) {
    FakeMaliCsfMcu::Config c;
    c.version = o.interface_version;
    c.code_va = mali_csf_image::kCodeVa;
    c.core_dump_va = mali_csf_image::kCoreDumpVa;
    c.verbosity_va = mali_csf_image::kVerbosityVa;
    c.fwlog_vars_va = mali_csf_image::kFwlogSizeVa;
    return c;
  }
  FakeMaliCsfCsgFirmware::Placement placement() const {
    const FakeMaliCsfMcu::Config& c = mcu.config();
    FakeMaliCsfCsgFirmware::Placement p;
    p.glb_in = FakeMaliCsfMcu::kGlbInput;
    p.glb_out = FakeMaliCsfMcu::kGlbOutput;
    p.csg_in_base = FakeMaliCsfMcu::kCsgInputBase;
    p.csg_in_stride = 0x80;
    p.csg_out_base = FakeMaliCsfMcu::kCsgOutputBase;
    p.csg_out_stride = 0x20;
    p.cs_in_base = FakeMaliCsfMcu::kCsBase;
    p.cs_in_stride = 0x60;
    p.cs_out_base = FakeMaliCsfMcu::kCsBase + c.group_num * c.stream_num * 0x60;
    p.cs_out_stride = 0xE0;
    return p;
  }
  void raise_job_bits() {
    if (const uint32_t bits = csg->take_irq()) gpu.registers().poke_bits(kJobIrqRawstat, bits);
  }
  void glb_doorbell() {
    if (!csg) {
      uint8_t* section = mcu.translate(mcu.config().shared_va);
      if (!section) return;
      FakeMaliCsfCsgFirmware::Config c;
      c.version = options.interface_version;
      c.group_num = mcu.config().group_num;
      c.stream_num = mcu.config().stream_num;
      c.cs_features = mcu.config().cs_features;
      c.response_delay_us = 0;
      csg = std::make_unique<FakeMaliCsfCsgFirmware>(time, c, placement(), section, mcu.config().shared_bytes);
    }
    ++csg_looks;
    csg->look();
    raise_job_bits();
  }
};

}  // namespace drivertest
