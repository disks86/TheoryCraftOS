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

// GET_CAPSET with its cache (VgpuCapsets, docs/Hardware/Virtual/VirtioGpu.md sections 10 and 17) against tests/FakeVgpuDevice.hpp: a
// capset that fits the command slot and one that does not (received into a chained DMA buffer), the version check against max_version,
// unknown IDs, the cache (one GET_CAPSET per (id, version)), short destinations, a device without capsets, an error answer, the 5 s
// timeout with the buffer kept for the device, and memory running out at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using R = VgpuCapsets::Result;

std::vector<uint8_t> pattern(size_t bytes, uint8_t seed) {
  std::vector<uint8_t> v(bytes);
  for (size_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>(seed + i * 13);
  return v;
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  VgpuDevice device{mmio, settings()};
  Rig() {
    fake.offered |= Fake::kVirgl;
    fake.capsets.push_back({2, 2, pattern(1408, 1)});    // VIRGL2: the caps v2 size, fits the slot
    fake.capsets.push_back({4, 0, pattern(6000, 2)});    // larger than the slot holds
    fake.capsets.push_back({6, 0, {}});                  // an empty one
  }
  VgpuDevice::Settings settings() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    return s;
  }
  bool start() { return mmio.probe() == VgpuMmioTransport::Probe::Ok && device.start(); }
};

void test_fetch_and_cache() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.device.capset_count() == 3);
  VgpuCapsets capsets(rig.device, rig.memory);
  CHECK(capsets.max_size(2) == 1408 && capsets.max_size(4) == 6000 && capsets.max_size(9) == 0);
  std::vector<uint8_t> out(8192, 0xEE);
  uint32_t copied = 0;
  // In the slot.
  CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::Ok);
  CHECK(copied == 1408 && memcmp(out.data(), rig.fake.capsets[0].data.data(), 1408) == 0 && out[1408] == 0xEE);
  CHECK(capsets.get(2, 1, ByteView(out.data(), out.size()), &copied) == R::Ok && copied == 1408);   // a lower version is another entry
  // Chained after the slot.
  CHECK(capsets.get(4, 0, ByteView(out.data(), out.size()), &copied) == R::Ok);
  CHECK(copied == 6000 && memcmp(out.data(), rig.fake.capsets[1].data.data(), 6000) == 0);
  CHECK(capsets.get(6, 0, ByteView(out.data(), out.size()), &copied) == R::Ok && copied == 0);
  const uint32_t asked = rig.fake.count(wire::kCmdGetCapset);
  CHECK(asked == 4 && capsets.fetches() == 4 && capsets.cached() == 4);
  // The GET_CAPSET commands carry the ID and version asked for.
  const auto raw = rig.fake.raw(wire::kCmdGetCapset);
  uint32_t id = 0, version = 0;
  memcpy(&id, &raw[0][24], 4);
  memcpy(&version, &raw[0][28], 4);
  CHECK(raw.size() == 4 && raw[0].size() == 32 && id == 2 && version == 2);
  // From the cache: no new command; a short destination gets the first bytes.
  CHECK(capsets.get(4, 0, ByteView(out.data(), 100), &copied) == R::Ok && copied == 100);
  CHECK(memcmp(out.data(), rig.fake.capsets[1].data.data(), 100) == 0);
  CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::Ok && copied == 1408);
  CHECK(rig.fake.count(wire::kCmdGetCapset) == asked);
  // Refused before anything is sent.
  CHECK(capsets.get(2, 3, ByteView(out.data(), out.size()), &copied) == R::Unknown && copied == 0);   // above max_version
  CHECK(capsets.get(9, 0, ByteView(out.data(), out.size()), &copied) == R::Unknown);
  CHECK(capsets.get(2, 2, ByteView(), &copied) == R::BadRequest);
  CHECK(rig.fake.count(wire::kCmdGetCapset) == asked);
  CHECK(rig.fake.violations().empty());
  // After a resume the cache may be forgotten: asked again.
  capsets.device_reset(true);
  CHECK(capsets.cached() == 0);
  CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::Ok && rig.fake.count(wire::kCmdGetCapset) == asked + 1);
  rig.device.stop();
  CHECK(capsets.get(4, 1, ByteView(out.data(), out.size()), &copied) != R::Ok);
  capsets.device_reset(true);
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_no_capsets_and_errors() {
  {
    Rig rig;
    rig.fake.capsets.clear();
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    uint8_t out[16];
    uint32_t copied = 0;
    CHECK(capsets.get(2, 0, ByteView(out, sizeof(out)), &copied) == R::NoCapsets);
    rig.device.stop();
  }
  {
    // The device answers with an error (it changed its mind about the version): not cached.
    Rig rig;
    CHECK(rig.start());
    rig.fake.capsets[0].max_version = 0;
    VgpuCapsets capsets(rig.device, rig.memory);
    std::vector<uint8_t> out(2048);
    uint32_t copied = 0;
    CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::DeviceError && copied == 0 && capsets.cached() == 0);
    rig.device.stop();
  }
  {
    // No answer within 5 s: Timeout (EBUSY); the chained buffer stays with the device until it is reset.
    Rig rig;
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    rig.fake.drop_types = {wire::kCmdGetCapset};
    std::vector<uint8_t> out(8192);
    uint32_t copied = 0;
    const uint64_t start = rig.time.now_us();
    CHECK(capsets.get(4, 0, ByteView(out.data(), out.size()), &copied) == R::Timeout);
    CHECK(rig.time.now_us() - start >= VgpuCapsets::kTimeoutUs);
    CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::Timeout);
    const uint64_t held = rig.memory.live_device_allocations();
    rig.device.stop();
    capsets.device_reset(false);
    CHECK(held > 0 && rig.memory.live_device_allocations() == 0);
  }
  // Memory runs out at every allocation: never a crash, never a leak, never a wrong copy.
  for (uint32_t n = 0; n < 8; ++n) {
    Rig rig;
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    std::vector<uint8_t> out(8192, 0);
    uint32_t copied = 0;
    rig.memory.fail_after(n);
    const R a = capsets.get(4, 0, ByteView(out.data(), out.size()), &copied);
    CHECK(a == R::Ok || a == R::OutOfMemory);
    if (a == R::Ok) CHECK(copied == 6000 && memcmp(out.data(), rig.fake.capsets[1].data.data(), 6000) == 0);
    const R b = capsets.get(2, 2, ByteView(out.data(), out.size()), &copied);
    CHECK(b == R::Ok || b == R::OutOfMemory);
    rig.memory.fail_after(~0u);
    CHECK(capsets.get(2, 2, ByteView(out.data(), out.size()), &copied) == R::Ok && copied == 1408);
    rig.device.stop();
    capsets.device_reset(true);
    CHECK(rig.memory.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_fetch_and_cache();
  test_no_capsets_and_errors();
  if (g_failed) {
    printf("VgpuCapsetsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuCapsetsTest: all passed\n");
  return 0;
}
