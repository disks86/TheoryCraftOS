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

// Host tests only: the board under a Vc4V3dDevice - the V3D block model (FakeVc4V3dBlock), its interrupt line, a resource control whose observer
// powers, clocks and resets the model, the DMA arena and the fake clock - and the jobs the device tests submit: a clear-only job (no binning list, a
// rendering list that clears a 64 x 64 RGBA8888 raster buffer) and a binning job (binning configuration, START_TILE_BINNING, the primitive format,
// INCREMENT_SEMAPHORE, FLUSH; its rendering list waits on the semaphore and branches into the binned tile list).
#pragma once
#include <stdint.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc4V3dBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDevice.hpp"

namespace drivertest {

struct FakeVc4V3dBoard {
  static constexpr uint32_t kLine = 74;   // (any number: the BCM2835 controller numbers it bank 1 line 10)

  EventLog log;
  DmaArena arena{160ull << 20};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeVc4V3dBlock block{time, lines, kLine};
  FakeResourceControl resources{log};
  hardware::driver::PlatformDevice device;
  int domain = 0, clock = 0;

  FakeVc4V3dBoard() {
    using Kind = hardware::driver::PlatformReferenceKind;
    device = FakePlatformBus::make("v3d@7ec00000", "brcm,bcm2835-v3d");
    FakePlatformBus::add_range(device, "", 0x3fc00000, 0x1000);
    FakePlatformBus::add_interrupt(device, "", kLine);
    FakePlatformBus::add_reference(device, Kind::PowerDomain, "", 1, {10});
    FakePlatformBus::add_reference(device, Kind::Clock, "", 2, {5});
    FakePlatformBus::add_reference(device, Kind::Reset, "", 3, {0});
    block.arena = &arena;
    block.set_powered(false);
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice&, const std::string&) {
      const std::string c = call;
      if (c == "power_on") ++domain;
      if (c == "power_off") --domain;
      if (c == "clock_enable") ++clock;
      if (c == "clock_disable") --clock;
      if (c == "reset_assert") block.reset_pulse();
      block.set_powered(domain > 0 && clock > 0);
    };
  }

  hardware::vc4_v3d::Vc4V3dDevice::Config config(bool with_reset = true) {
    hardware::vc4_v3d::Vc4V3dDevice::Config c;
    c.allocator = &arena;
    c.time = &time;
    c.registers = &block.regs;
    c.window = hardware::vc4_v3d::DmaWindow{0, 1ull << 32};
    c.resources = &resources;
    c.device = &device;
    c.has_power_domain = c.has_clock = true;
    c.has_reset = with_reset;
    c.interrupts = &lines;
    c.has_interrupt = true;
    c.interrupt = kLine;
    c.expected_version = 21;
    return c;
  }
};

// A job and the buffers it names. Buffer 0 is the colour buffer.
struct FakeVc4V3dJob {
  std::vector<uint8_t> bcl;
  std::vector<hardware::vc4_v3d::Vc4V3dBuffer*> buffers;
  hardware::vc4_v3d::Vc4V3dSubmit submit;

  hardware::vc4_v3d::SubmitError run(hardware::vc4_v3d::Vc4V3dDevice& device, uint64_t* seqno, uint32_t perfmon = 0) {
    submit.bin_cl = ConstByteView(bcl.data(), bcl.size());
    return device.submit(submit, ArrayView<hardware::vc4_v3d::Vc4V3dBuffer* const>(buffers.data(), buffers.size()), perfmon, seqno);
  }
};

inline FakeVc4V3dJob fake_vc4v3d_job(allocators::IAllocator& allocator, hardware::vc4_v3d::Vc4V3dBuffer* color, bool binning) {
  using namespace hardware::vc4_v3d;
  FakeVc4V3dJob job;
  job.buffers.push_back(color);
  if (binning) {
    Vc4V3dControlList cl(allocator);
    cl.tile_binning_mode_config(0, 0, 0, 1, 1, 0);
    cl.start_tile_binning();
    cl.primitive_list_format(1, 2);
    cl.increment_semaphore();
    cl.flush();
    job.bcl.assign(cl.bytes().data(), cl.bytes().data() + cl.bytes().size());
  }
  job.submit.width = 64;
  job.submit.height = 64;
  job.submit.color_write.hindex = 0;
  job.submit.color_write.bits = kRenderColorRgba8888 << kRenderColorFormatShift;
  job.submit.clear_color[0] = job.submit.clear_color[1] = 0xff336699;
  job.submit.flags = kSubmitUseClearColor;
  return job;
}

}  // namespace drivertest
