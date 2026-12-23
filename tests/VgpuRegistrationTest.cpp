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

// The virtio-gpu unit through the driver registry and DriverHost, as the kernel drives it: "virtio,mmio" nodes (one a GPU, one another
// virtio device, one with no window), the PCI function 1af4:1050, missing services, the interrupt line, suspend and resume of every instance.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"

using namespace hardware;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Fake = FakeVgpuDevice;
constexpr uint64_t kNetBase = 0x0A00'0200;
constexpr uint32_t kGpuLine = 48, kNetLine = 49;

// Two virtio-mmio devices side by side, the GPU and a network card.
struct Machine {
  DmaArena memory;
  Fake gpu{memory};
  Fake net{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakePlatformBus bus;
  struct Spaces final : driver::IRegisterSpaceSource {
    Machine* m = nullptr;
    driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical == kNetBase && bytes <= Fake::kMmioBytes) return &m->net.mmio();
      return m->gpu.spaces().open(physical, bytes);
    }
  } spaces;
  Machine() {
    spaces.m = this;
    net.device_id = 1;
    gpu.raise = [this] { (void)lines.raise(kGpuLine); };
    gpu.capsets.push_back({1, 1, std::vector<uint8_t>(308)});
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    s.register_spaces = &spaces;
    s.platform = &bus;
    s.pci = &gpu.pci();
    return s;
  }
  void add_nodes(bool with_gpu = true) {
    FakePlatformBus::Device netnode = FakePlatformBus::make("virtio_mmio@a000200", "virtio,mmio");
    FakePlatformBus::add_range(netnode, "reg", kNetBase, Fake::kMmioBytes);
    FakePlatformBus::add_interrupt(netnode, "irq", kNetLine);
    bus.add(netnode);
    if (with_gpu) {
      FakePlatformBus::Device gpunode = FakePlatformBus::make("virtio_mmio@a000000", "virtio,mmio");
      FakePlatformBus::add_range(gpunode, "reg", Fake::kMmioBase, Fake::kMmioBytes);
      FakePlatformBus::add_interrupt(gpunode, "irq", kGpuLine);
      bus.add(gpunode);
    }
    FakePlatformBus::Device empty = FakePlatformBus::make("virtio_mmio@a000400", "virtio,mmio");   // no window at all
    bus.add(empty);
  }
};

void test_platform() {
  driver::DriverRegistry registry;
  virtio_gpu::register_virtio_gpu(registry);
  {
    Machine m;
    m.add_nodes();
    driver::DriverHost host(registry, m.services());
    const driver::DriverHost::Started started = host.start_platform_devices(m.bus);
    CHECK(started.matched == 3);
    CHECK(started.started == 1);
    CHECK(host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (instance) {
      CHECK(strcmp(instance->name(), "virtio-gpu") == 0);
      CHECK(strcmp(instance->status(), "running") == 0);
    }
    CHECK(m.gpu.status() == 15);
    CHECK(m.lines.attached(kGpuLine) == 1);
    // The network card was only looked at: no write reached it.
    bool wrote = false;
    for (const Fake::Access& a : m.net.accesses()) wrote |= a.write;
    CHECK(!wrote);
    CHECK(m.net.status() == 0);
    // Suspend and resume every instance.
    CHECK(host.suspend_all() == 1);
    CHECK(m.gpu.status() == 0);
    CHECK(m.lines.attached(kGpuLine) == 0);
    CHECK(host.resume_all() == 1);
    CHECK(m.gpu.status() == 15);
    CHECK(m.lines.attached(kGpuLine) == 1);
    host.stop_all();
    CHECK(m.gpu.status() == 0);
    CHECK(m.lines.attached(kGpuLine) == 0);
    CHECK(m.memory.live_device_allocations() == 0);
    CHECK(m.gpu.violations().empty());
  }
  {
    // Only other virtio devices: nothing starts, nothing is written.
    Machine m;
    m.add_nodes(false);
    driver::DriverHost host(registry, m.services());
    const driver::DriverHost::Started started = host.start_platform_devices(m.bus);
    CHECK(started.started == 0);
    CHECK(host.count() == 0);
  }
  {
    // A GPU that will not take its features: the instance does not start, the device is left reset.
    Machine m;
    m.gpu.refuse_features_ok = true;
    m.add_nodes();
    driver::DriverHost host(registry, m.services());
    const driver::DriverHost::Started started = host.start_platform_devices(m.bus);
    CHECK(started.started == 0);
    CHECK(m.gpu.status() == 0);
    CHECK(m.memory.live_device_allocations() == 0);
  }
  {
    // No time source: the factory refuses, nothing is touched.
    Machine m;
    m.add_nodes();
    driver::DriverServices services = m.services();
    services.time = nullptr;
    driver::DriverHost host(registry, services);
    const driver::DriverHost::Started started = host.start_platform_devices(m.bus);
    CHECK(started.started == 0);
    CHECK(m.gpu.accesses().empty());
  }
}

void test_pci() {
  driver::DriverRegistry registry;
  virtio_gpu::register_virtio_gpu(registry);
  {
    Machine m;
    driver::DriverHost host(registry, m.services());
    driver::IDriverInstance* instance = host.bind_pci(m.gpu.pci_info());
    CHECK(instance != nullptr);
    CHECK(m.gpu.status() == 15);
    CHECK(m.gpu.violations().empty());
    if (instance) CHECK(strcmp(instance->status(), "running") == 0);
    host.stop_all();
    CHECK(m.gpu.status() == 0);
    CHECK(m.memory.live_device_allocations() == 0);
  }
  {
    // Another virtio PCI function (a network card, 1af4:1041) is not claimed.
    Machine m;
    driver::DriverHost host(registry, m.services());
    PciDeviceInfo info = m.gpu.pci_info();
    info.device_id = 0x1041;
    CHECK(host.bind_pci(info) == nullptr);
    // The transitional GPU ID does not exist (virtio-gpu is modern-only): 1af4:1010 is not claimed either.
    info.device_id = 0x1010;
    CHECK(host.bind_pci(info) == nullptr);
  }
  {
    // A function without the virtio capabilities fails to start and is left alone.
    Machine m;
    m.gpu.pci_capabilities = false;
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.gpu.pci_info()) == nullptr);
    CHECK(m.gpu.status() == 0);
  }
  {
    // No PCI bus service: refused in the factory.
    Machine m;
    driver::DriverServices services = m.services();
    services.pci = nullptr;
    driver::DriverHost host(registry, services);
    CHECK(host.bind_pci(m.gpu.pci_info()) == nullptr);
  }
}

}  // namespace

int main() {
  test_platform();
  test_pci();
  if (g_failed) {
    printf("VgpuRegistrationTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuRegistrationTest: all passed\n");
  return 0;
}
