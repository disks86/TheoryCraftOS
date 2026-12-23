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

// The A4xx unit through the driver registry (AdrenoA4xxRegistration): which nodes it takes (mainline compatibles, the generic "qcom,adreno", KGSL
// nodes with `qcom,chipid`) and which it leaves to the other Adreno units, the instance's start with the window, line and resources from the node,
// its status text for each failure, suspend/resume and stop.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class Windows final : public driver::IRegisterSpaceSource {
 public:
  RegisterModel* model = nullptr;
  uint64_t base = 0;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override { return physical == base && bytes <= model->length() ? model : nullptr; }
};

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}

driver::PlatformDevice node(const char* first, const char* second, uint64_t window = 0x10000) {
  driver::PlatformDevice d = FakePlatformBus::make("gpu@1c00000", first);
  if (second) {
    d.compatible[1].assign(second);
    d.compatible_count = 2;
  }
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0x01c00000, window);
  FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", 65);
  for (const char* c : {"core", "iface", "rbbmtimer"}) FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, c, 1);
  return d;
}

struct Board {
  Board() : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, &lines, 65) {
    windows.model = &regs;
    windows.base = 0x01c00000;
    images[0] = {"qcom/a420_pm4.fw", ConstByteView(pm4.data(), pm4.size())};
    images[1] = {"qcom/a420_pfp.fw", ConstByteView(pfp.data(), pfp.size())};
    services.allocator = &arena;
    services.register_spaces = &windows;
    services.time = &time;
    services.interrupts = &lines;
    services.resources = &res;
    services.firmware = &firmware;
    services.platform = &bus;
  }
  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  Windows windows;
  FakePlatformBus bus;
  std::vector<uint8_t> pm4 = firmware_file(64, 0x1000), pfp = firmware_file(48, 0x2000);
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  driver::DriverServices services;
};

UniquePointer<driver::IDriverInstance> create(Board& board, driver::DriverRegistry& registry, uint32_t index) {
  const driver::PlatformDevice* d = board.bus.device(index);
  const driver::DriverRegistry::Match match = registry.match_platform(*d);
  if (!match) return UniquePointer<driver::IDriverInstance>();
  driver::DriverBindContext context;
  context.services = board.services;
  context.platform_device = d;
  return match.description->create(context);
}

void test_matching() {
  driver::DriverRegistry registry;
  register_adreno_a4xx(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("adreno-a4xx");
  CHECK(d && d->kind == driver::DriverKind::Gpu);
  Board board;
  const uint32_t mainline = board.bus.add(node("qcom,adreno-430.2", "qcom,adreno"));
  const uint32_t a330 = board.bus.add(node("qcom,adreno-330.1", "qcom,adreno"));   // an A3xx: another unit's
  const uint32_t kgsl = board.bus.add(node("qcom,kgsl-3d0", nullptr));
  board.bus.set_property(kgsl, "qcom,chipid", {0x04, 0x01, 0x08, 0x00});
  const uint32_t kgsl_a3xx = board.bus.add(node("qcom,kgsl-3d0", nullptr));
  board.bus.set_property(kgsl_a3xx, "qcom,chipid", {0x03, 0x00, 0x06, 0x00});
  const uint32_t kgsl_bad = board.bus.add(node("qcom,kgsl-3d0", nullptr));
  board.bus.set_property(kgsl_bad, "qcom,chipid", {0x04, 0x01, 0x08});   // truncated
  const uint32_t hex = board.bus.add(node("qcom,adreno-04000500", "qcom,adreno"));
  const uint32_t generic = board.bus.add(node("qcom,adreno", nullptr));      // no chip ID at all
  const uint32_t a440 = board.bus.add(node("qcom,adreno-440.0", "qcom,adreno"));   // not in the catalog
  CHECK(chip_for_node(*board.bus.device(mainline), &board.bus) == find_chip(0x04030002));
  CHECK(chip_for_node(*board.bus.device(kgsl), &board.bus) == find_chip(0x04010800));
  CHECK(chip_for_node(*board.bus.device(hex), &board.bus) == find_chip(0x04000500));
  CHECK(!chip_for_node(*board.bus.device(a330), &board.bus) && !chip_for_node(*board.bus.device(kgsl_a3xx), &board.bus));
  CHECK(!chip_for_node(*board.bus.device(kgsl_bad), &board.bus) && !chip_for_node(*board.bus.device(generic), &board.bus));
  CHECK(!chip_for_node(*board.bus.device(a440), &board.bus) && !chip_for_node(*board.bus.device(kgsl), nullptr));
  CHECK(create(board, registry, mainline) && create(board, registry, kgsl) && create(board, registry, hex));
  CHECK(!create(board, registry, a330) && !create(board, registry, kgsl_a3xx) && !create(board, registry, kgsl_bad));
  CHECK(!create(board, registry, generic) && !create(board, registry, a440));
  CHECK(board.arena.live_heap_allocations() == 0);
}

void test_instance() {
  driver::DriverRegistry registry;
  register_adreno_a4xx(registry);
  {
    Board board;
    board.bus.add(node("qcom,adreno-420.0", "qcom,adreno"));
    UniquePointer<driver::IDriverInstance> instance = create(board, registry, 0);
    CHECK(instance && StringView(instance->name()).equals("Qualcomm Adreno A4xx") && StringView(instance->status()).equals("not started"));
    CHECK(!adreno_a4xx_gpu(*instance));
    CHECK(instance->start());
    CHECK(StringView(instance->status()).equals("running: A420 chip 0x04020000, interrupts, 3D device (system memory)"));
    CHECK(instance->start());   // (already running)
    AdrenoA4xxGpu* gpu = adreno_a4xx_gpu(*instance);
    CHECK(gpu && gpu->powered() && board.lines.attached(65) == 1);
    CHECK(instance->graphics_device() && !instance->display());   // (the 3D device: system memory on an OCMEM part)
    GpuBuffer b;
    CHECK(gpu->create_buffer(64, &b));
    for (uint32_t i = 0; i < 16; ++i) b.view()[i * 4 + 3] = 0x80;
    b.clean();
    GpuSubmit s;
    s.buffers[0] = {b.gpu, 16, CommandBufferType::Buffer};
    s.count = 1;
    uint64_t f = 0;
    CHECK(gpu->submit(s, &f) == GpuSubmitError::None && gpu->wait(f, 1'000'000) == driver::FenceStatus::Done);
    CHECK(instance->suspend() && StringView(instance->status()).equals("suspended") && board.res.all_off());
    CHECK(instance->resume() && StringView(instance->status()).equals("running: resumed"));
    CHECK(gpu->submit(s, &f) == GpuSubmitError::None && gpu->wait(f, 1'000'000) == driver::FenceStatus::Done);
    gpu->destroy_buffer(&b);
    instance->stop();
    CHECK(StringView(instance->status()).equals("stopped") && board.res.all_off() && board.lines.attached(65) == 0);
    instance->stop();
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
  }
  {
    // Polled: the line cannot be attached.
    Board board;
    board.lines.refuse_attach = true;
    board.bus.add(node("qcom,adreno-405.0", "qcom,adreno"));
    UniquePointer<driver::IDriverInstance> instance = create(board, registry, 0);
    CHECK(instance && instance->start() && StringView(instance->status()).equals("running: A405 chip 0x04000500, polled, 3D device (GMEM)"));
    CHECK(instance->graphics_device() && instance->graphics_device()->info().limits.stencil);
  }
  struct Case {
    const char* why;
    void (*prepare)(Board&, driver::PlatformDevice&);
  };
  const Case cases[] = {
      {"no register window (64 KiB or more) in the node", [](Board&, driver::PlatformDevice& d) { d.ranges[0].bytes = 0x8000; }},
      {"the register window could not be mapped", [](Board& b, driver::PlatformDevice&) { b.windows.base = 0x1234000; }},
      {"no clock and power control for the GPU's clocks, supplies and power domain", [](Board& b, driver::PlatformDevice&) { b.services.resources = nullptr; }},
      {"no firmware source for a420_pm4.fw and a420_pfp.fw", [](Board& b, driver::PlatformDevice&) { b.services.firmware = nullptr; }},
      {"the GPU is behind an IOMMU this kernel has no driver for",
       [](Board&, driver::PlatformDevice& d) { FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Iommu, "", 9, {1}); }},
      {"firmware missing or bad", [](Board& b, driver::PlatformDevice&) { b.images[0].bytes = ConstByteView(); }},
      {"power-up failed: clock", [](Board& b, driver::PlatformDevice&) { b.res.fail("clock_enable", "iface", driver::ResourceStatus::Failed); }},
      {"the CP did not start: CP not idle after CP_ME_INIT", [](Board& b, driver::PlatformDevice&) { b.gpu.hung = true; }},
  };
  for (const Case& c : cases) {
    Board board;
    driver::PlatformDevice d = node("qcom,adreno-430.0", "qcom,adreno");
    c.prepare(board, d);
    board.bus.add(d);
    UniquePointer<driver::IDriverInstance> instance = create(board, registry, 0);
    CHECK(instance);
    if (!instance) continue;
    CHECK(!instance->start());
    if (!StringView(instance->status()).equals(c.why)) {
      printf("  status \"%s\", wanted \"%s\"\n", instance->status(), c.why);
      ++g_failed;
    }
    CHECK(board.res.all_off() && board.lines.attached(65) == 0 && board.arena.live_device_allocations() == 0);
    CHECK(instance->suspend() && instance->resume());   // (not started: nothing to do)
  }
}

}  // namespace

int main() {
  test_matching();
  test_instance();
  if (g_failed) {
    printf("AdrenoA4xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxRegistrationTest: all passed\n");
  return 0;
}
