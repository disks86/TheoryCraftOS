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

// VgpuVenusRing and VgpuVenusContext used from several threads at once (tests/HostThreads.cpp: real kernel mutexes): submitters sharing one
// ring (every command lands once, each thread's commands in its own order, the ring wrapping many times), a thread making replied calls on
// the same ring meanwhile, and queue-ring binding from every thread. The host model (tests/FakeVgpuVenusHost.hpp) runs from whichever thread
// waits, one at a time. Blobs are created before the threads start (the device model's blob table is not shared with the host thread).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "FakeVgpuVenusHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenus.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_add_fetch(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Fake = FakeVgpuDevice;
constexpr uint64_t kWindow = 4 * 1024 * 1024;
constexpr int kThreads = 4;
constexpr int kPerThread = 300;

// The driver's clock for this test: the test clock, with one wait at a time. FakeDriverTime runs the host thread (a timer) inside the
// delay_us that reaches it, unlocked; without this, the other test threads' waits would move the shared clock seconds ahead while that
// thread is descheduled in the middle of a host round (on a loaded machine), and a ring wait would time out on virtual time the host never
// had. One wait at a time keeps the test clock from passing a host round that has not finished, as real time cannot.
class SerializedTime final : public hardware::driver::ITimeSource {
 public:
  explicit SerializedTime(FakeDriverTime& inner) : inner_(inner) {}
  uint64_t now_us() const override { return inner_.now_us(); }
  void delay_us(uint64_t us) override {
    std::lock_guard<std::mutex> one_wait(mutex_);
    inner_.delay_us(us);
  }

 private:
  FakeDriverTime& inner_;
  std::mutex mutex_;
};

std::vector<uint8_t> venus_capset() {
  std::vector<uint8_t> c(160, 0);
  auto put = [&](uint32_t at, uint32_t v) { memcpy(&c[at], &v, 4); };
  put(0x000, 1);
  put(0x00c, 4);
  put(0x010, 1);
  put(0x094, 1);
  put(0x098, 1);
  return c;
}

void test_shared_ring() {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  SerializedTime driver_time(time);
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  std::vector<uint8_t> window(kWindow + 65536);
  fake.offered |= Fake::kVirgl | Fake::kBlob | Fake::kContextInit;
  fake.capsets.push_back({4, 0, venus_capset()});
  fake.shm_base = (reinterpret_cast<uint64_t>(window.data()) + 65535) & ~uint64_t{65535};
  fake.shm_length = kWindow;
  FakeVgpuVenusHost host(fake, time, 50);
  host.idle_after_us = 0;
  VgpuDevice::Settings s;
  s.allocator = &memory;
  s.time = &driver_time;
  s.interrupts = &lines;
  VgpuDevice device(mmio, s);
  CHECK(mmio.probe() == VgpuMmioTransport::Probe::Ok && device.start());
  VgpuResources resources(device.control(), memory, &device.resource_ids());
  VgpuContexts contexts(device, memory);
  VgpuBlobs blobs(device, resources, contexts, memory);
  VgpuCapsets capsets(device, memory);
  CHECK(blobs.initialize());
  VgpuVenusContext venus(device, capsets, contexts, blobs, resources, fake.mapper(), memory);
  CHECK(venus.open(StringView("threads")) == VgpuVenusStatus::Ok);
  VgpuVenusRing ring(venus);
  VgpuVenusRing::Params p;
  p.buffer_size = 1024;   // 64 commands: the ring wraps about twenty times
  p.direct_order = 0;
  CHECK(ring.create(p) == VgpuVenusStatus::Ok);
  // The reply blob exists before the threads start.
  uint8_t command[64];
  VgpuVenusEncoder e{ByteView(command)};
  e.command(wire::venus::kVkEnumerateInstanceVersion, wire::venus::kCommandFlagGenerateReply);
  e.count(1);
  uint8_t reply[32];
  CHECK(ring.call(e.bytes(), ByteView(reply)) == VgpuVenusStatus::Ok);

  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kPerThread; ++i) {
        uint8_t buffer[16];
        VgpuVenusEncoder enc{ByteView(buffer)};
        enc.command(wire::venus::kVkDeviceWaitIdle);
        enc.handle((uint64_t{static_cast<uint32_t>(t) + 1} << 32) | static_cast<uint32_t>(i));
        uint32_t seqno = 0;
        CHECK(ring.submit(enc.bytes(), &seqno) == VgpuVenusStatus::Ok);
        if (i % 50 == 49) CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
        const uint32_t q = venus.bind_queue_ring();
        CHECK(q != 0);
        venus.release_queue_ring(q);
      }
    });
  }
  threads.emplace_back([&] {
    for (int i = 0; i < 40; ++i) {
      uint8_t out[32] = {};
      CHECK(ring.call(e.bytes(), ByteView(out)) == VgpuVenusStatus::Ok);
      uint32_t version = 0;
      memcpy(&version, out + 16, 4);
      CHECK(version == FakeVgpuVenusHost::kApiVersion);
    }
  });
  for (std::thread& th : threads) th.join();
  CHECK(ring.wait(ring.tail()) == VgpuVenusStatus::Ok);
  const std::vector<uint64_t> handles = host.wait_idle_handles();
  CHECK(handles.size() == static_cast<size_t>(kThreads) * kPerThread);
  // Each thread's commands ran once, in the order it submitted them.
  for (int t = 0; t < kThreads; ++t) {
    int64_t last = -1;
    int count = 0;
    for (uint64_t h : handles) {
      if ((h >> 32) != static_cast<uint64_t>(t) + 1) continue;
      CHECK(static_cast<int64_t>(h & 0xffffffffu) == last + 1);
      last = static_cast<int64_t>(h & 0xffffffffu);
      ++count;
    }
    CHECK(count == kPerThread);
  }
  CHECK(!host.fatal());
  CHECK(venus.bind_queue_ring() == 1);   // every bind was released
  for (const std::string& v : fake.violations()) printf("  device model: %s\n", v.c_str());
  for (const std::string& v : host.violations()) printf("  host model: %s\n", v.c_str());
  CHECK(fake.violations().empty() && host.violations().empty());
  venus.close();
  device.stop();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_shared_ring();
  if (g_failed) {
    printf("VgpuVenusThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VgpuVenusThreadsTest: all passed\n");
  return 0;
}
