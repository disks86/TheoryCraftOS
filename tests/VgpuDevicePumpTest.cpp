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

// The virtio-gpu unit where there are no threads (tests/KernelStubs.cpp, as in early boot): the completion work never runs on its own, so
// the wait loops must pump it. Bring-up, a command round trip with the interrupt line attached and with it refused, and a display event.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kLine = 33;

void run(bool refuse_line) {
  DmaArena memory;
  FakeVgpuDevice fake(memory);
  FakeDriverTime time;
  FakeInterruptLines lines;
  lines.refuse_attach = refuse_line;
  fake.raise = [&] { (void)lines.raise(kLine); };
  fake.capsets.push_back({2, 2, std::vector<uint8_t>(1404)});
  VgpuMmioTransport mmio(fake.mmio());
  CHECK(mmio.probe() == VgpuMmioTransport::Probe::Ok);
  VgpuDevice::Settings settings;
  settings.allocator = &memory;
  settings.time = &time;
  settings.interrupts = &lines;
  settings.has_line = true;
  settings.line = kLine;
  settings.level = true;
  settings.active_high = true;
  VgpuDevice device(mmio, settings);
  CHECK(device.start());
  CHECK(!device.threaded());
  CHECK(device.interrupts_attached() == !refuse_line);
  CHECK(device.capset_count() == 1);
  // Deferred answers: the wait loop of a fence wait must pump the completion work.
  fake.auto_answer = false;
  VgpuCommandBuffer<wire::CtrlHdr::kBytes> cmd(wire::kCmdGetDisplayInfo);
  VgpuRequest r;
  r.command = cmd.view();
  r.response_bytes = wire::RespDisplayInfo::kBytes;
  r.fence = true;
  VgpuStatus status = VgpuStatus::Ok;
  const uint64_t fence = device.control().submit_async(r, &status);
  CHECK(fence != 0);
  time.at(1'000, [&] { fake.answer_pending(); });
  CHECK(device.control().wait_fence(fence, 100'000) == VgpuStatus::Ok);
  fake.auto_answer = true;
  // A display event, found by the next poll.
  const uint32_t generation = device.display_generation();
  fake.scanouts[0].width = 1024;
  fake.display_event();
  device.poll();
  CHECK(device.display_generation() != generation);
  VgpuScanout s;
  CHECK(device.scanout(0, &s) && s.width == 1024);
  CHECK(fake.events_cleared() == 1);
  CHECK(fake.violations().empty());
  device.stop();
  CHECK(memory.live_device_allocations() == 0);
  CHECK(lines.attached(kLine) == 0);
}

}  // namespace

int main() {
  run(false);
  run(true);
  if (g_failed) {
    printf("VgpuDevicePumpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuDevicePumpTest: all passed\n");
  return 0;
}
