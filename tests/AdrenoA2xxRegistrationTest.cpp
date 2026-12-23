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

// Host test of the A2xx unit's registration (docs/Hardware/Qualcomm/AdrenoA2xx.md 1, 4, 15, 18; docs/Hardware/DriverArchitecture.md): matching,
// the chip from the node (compatible strings, the legacy qcom,chipid cell, an ID of another generation refused) or from the GPU's registers, start()
// with the clocks, the firmware and the GPU model, the interrupt line or polling, the probe, every start failure undone, suspend/resume and stop.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA2xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA2xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBase = 0x30000000;
constexpr uint32_t kLine = 12;

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0xB000u + i;
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return bytes;
}

struct Windows final : driver::IRegisterSpaceSource {
  driver::IRegisterSpace* space = nullptr;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    return physical == kBase && bytes <= FakeAdrenoA2xxGpu::kWindowBytes ? space : nullptr;
  }
};

struct Rig {
  DmaArena arena;
  EventLog log;
  FakeAdrenoA2xxGpu gpu;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeResourceControl resources{log};
  FakePlatformBus bus;
  Windows windows;
  std::vector<uint8_t> pm4 = image(1 + 3 * 8, 1, 0x00220470u), pfp = image(1 + 10, 5, 0x00220471u);
  std::vector<driver::MemoryFirmwareSource::Image> images;
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  driver::DriverRegistry registry;

  Rig() {
    windows.space = &gpu.model;
    register_adreno_a2xx(registry);
  }
  void set_firmware(const char* pm4_name, const char* pfp_name) {
    images = {{pm4_name, ConstByteView(pm4.data(), pm4.size())}, {pfp_name, ConstByteView(pfp.data(), pfp.size())}};
    firmware = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &windows;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.firmware = &firmware;
    s.platform = &bus;
    return s;
  }
  static FakePlatformBus::Device node(std::initializer_list<const char*> compatibles, bool clocks = true) {
    FakePlatformBus::Device d = FakePlatformBus::make("gpu@30000000", *compatibles.begin());
    d.compatible_count = 0;
    for (const char* c : compatibles) d.compatible[d.compatible_count++].assign(c);
    FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", kBase, 0x20000);
    FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", kLine);
    if (clocks) {
      FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, "core_clk", 1);
      FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, "mem_iface_clk", 1);
    }
    return d;
  }
  UniquePointer<driver::IDriverInstance> make(uint32_t index) {
    const driver::PlatformDevice* device = bus.device(index);
    const driver::DriverRegistry::Match match = registry.match_platform(*device, 0);
    if (!match) return UniquePointer<driver::IDriverInstance>();
    driver::DriverBindContext context;
    context.services = services();
    context.platform_device = device;
    context.match_index = match.match_index;
    return match.description->create(context);
  }
};

void test_identify_node() {
  FakePlatformBus::Device d = Rig::node({"amd,imageon-200.1", "amd,imageon"});
  NodeIdentity id = identify_node(d, ConstByteView());
  CHECK(id.kind == NodeId::Known && id.chip.model == Model::A201);
  d = Rig::node({"qcom,adreno-225.6", "qcom,adreno"});
  id = identify_node(d, ConstByteView());
  CHECK(id.kind == NodeId::Known && id.chip.model == Model::A225 && id.chip.chip_id == 0x02020506u);
  d = Rig::node({"qcom,adreno-320.2", "qcom,adreno"});
  CHECK(identify_node(d, ConstByteView()).kind == NodeId::OtherChip);
  d = Rig::node({"qcom,adreno-3xx", "qcom,adreno"});
  CHECK(identify_node(d, ConstByteView()).kind == NodeId::NoId);
  const uint8_t cell[4] = {0x02, 0x02, 0x00, 0x00};
  id = identify_node(d, ConstByteView(cell, 4));
  CHECK(id.kind == NodeId::Known && id.chip.model == Model::A220);
  const uint8_t a3xx[4] = {0x03, 0x00, 0x06, 0x00};
  CHECK(identify_node(d, ConstByteView(a3xx, 4)).kind == NodeId::OtherChip);
  CHECK(identify_node(d, ConstByteView(cell, 3)).kind == NodeId::NoId);
}

void test_start_stop() {
  Rig rig;
  rig.set_firmware("qcom/leia_pm4_470.fw", "qcom/leia_pfp_470.fw");
  const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-220.0", "qcom,adreno"}));
  const driver::PlatformDevice& device = *rig.bus.device(index);
  const uint64_t heap = rig.arena.live_heap_allocations(), dma = rig.arena.live_device_allocations();
  {
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance);
    if (!instance) return;
    CHECK(StringView(instance->name()) == "Qualcomm Adreno 220");
    CHECK(instance->probe() == nullptr);
    CHECK(instance->shader_backend() == nullptr && instance->graphics_device() == nullptr);   // nothing before start()
    CHECK(instance->start());
    // The compiler, and on the host (the interface header builds here) the 3D device over the running GPU.
    CHECK(instance->shader_backend() && StringView(instance->shader_backend()->name()) == "Adreno A2xx ir2");
    CHECK(instance->graphics_device() && instance->graphics_device()->info().kind == graphics::DeviceKind::Gpu);
    CHECK(StringView(instance->status()).starts_with("running: A220 chip 0x02020000, protected mode, interrupts"));
    CHECK_EQ(rig.resources.enable_count(device, "core_clk"), 1);
    CHECK_EQ(rig.resources.enable_count(device, "mem_iface_clk"), 1);
    CHECK_EQ(rig.resources.rate(device, "core_clk"), 200'000'000);
    CHECK_EQ(rig.lines.attached(kLine), 1);
    IGpuProbe* probe = instance->probe();
    CHECK(probe && StringView(probe->name()) == "Qualcomm Adreno 220" && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
    CHECK(probe && probe->start() && probe->resume());
    CHECK(rig.gpu.me_init.size() == 18);
    // A raised line with nothing pending is not this GPU's.
    CHECK(!rig.lines.raise(kLine));
    CHECK_EQ(rig.lines.unhandled(kLine), 1);
    // A cause of its own: handled through the attached routine (the thread half is signalled).
    rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(reg::kRbbmReadError), 0xC0000000u | (reg::kCpIntStatus << 2));
    rig.gpu.raise_rbbm(1);
    CHECK(rig.lines.raise(kLine));
    CHECK_EQ(rig.gpu.value_of(reg::kRbbmIntStatus), 0);
    // Suspend: the GPU halted, the clocks off; resume: on again and a full init.
    CHECK(instance->suspend());
    CHECK(StringView(instance->status()) == "suspended");
    CHECK_EQ(rig.resources.enable_count(device, "core_clk"), 0);
    const uint64_t uploads = rig.gpu.model.writes_to(FakeAdrenoA2xxGpu::b(reg::kCpMeRamWaddr)).size();
    CHECK(instance->resume());
    CHECK_EQ(rig.resources.enable_count(device, "core_clk"), 1);
    CHECK_EQ(rig.gpu.model.writes_to(FakeAdrenoA2xxGpu::b(reg::kCpMeRamWaddr)).size(), uploads + 1);
    instance->stop();
    CHECK(StringView(instance->status()) == "stopped");
    CHECK(rig.resources.all_off());
    CHECK_EQ(rig.lines.attached(kLine), 0);
    CHECK_EQ(rig.gpu.value_of(reg::kCpMeCntl), 0x10000000u);
    instance->stop();   // twice is harmless
    CHECK(instance->start());   // and it starts again
  }
  CHECK(rig.resources.all_off());   // the destructor stopped it
  CHECK(rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == dma);
}

void test_polled_and_no_resources() {
  Rig rig;
  rig.set_firmware("leia_pm4_470.fw", "leia_pfp_470.fw");   // the legacy location
  rig.lines.refuse_attach = true;
  const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-220.0", "qcom,adreno"}));
  UniquePointer<driver::IDriverInstance> instance = rig.make(index);
  CHECK(instance && instance->start());
  CHECK(StringView(instance->status()).ends_with(", polled"));
  instance->stop();
  // Without a resource provider the clocks are the firmware's.
  driver::DriverBindContext context;
  context.services = rig.services();
  context.services.resources = nullptr;
  context.platform_device = rig.bus.device(index);
  UniquePointer<driver::IDriverInstance> bare = rig.registry.match_platform(*rig.bus.device(index), 0).description->create(context);
  CHECK(bare && bare->start());
  bare->stop();
}

void test_chip_from_registers() {
  Rig rig;
  rig.set_firmware("qcom/yamato_pm4.fw", "qcom/yamato_pfp.fw");
  // KGSL numbering: core 0, major 1, minor 0 = A205.
  rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(reg::kRbbmPeriphid1), 0x0);
  rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(reg::kRbbmPeriphid2), 0x10);
  rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(reg::kRbbmPatchRelease), 0x00030000u);
  const uint32_t index = rig.bus.add(Rig::node({"qcom,kgsl-3d0"}));
  UniquePointer<driver::IDriverInstance> instance = rig.make(index);
  CHECK(instance);
  if (!instance) return;
  CHECK(StringView(instance->name()) == "Qualcomm Adreno 2xx");
  CHECK(instance->start());
  CHECK(StringView(instance->name()) == "Qualcomm Adreno 205");
  CHECK(StringView(instance->status()).starts_with("running: A205 chip 0x00010003"));
  instance->stop();
  // A reading that is no A2xx: refused, clocks off again.
  Rig other;
  other.set_firmware("qcom/yamato_pm4.fw", "qcom/yamato_pfp.fw");
  other.gpu.model.poke(FakeAdrenoA2xxGpu::b(reg::kRbbmPeriphid1), 0x3);
  const uint32_t i2 = other.bus.add(Rig::node({"qcom,kgsl-3d0"}));
  UniquePointer<driver::IDriverInstance> refused = other.make(i2);
  CHECK(refused && !refused->start());
  CHECK(StringView(refused->status()).starts_with("not an A2xx: chip 0x03000000"));
  CHECK(other.resources.all_off());
}

void test_refusals() {
  {
    // Another generation's ID: the factory declines.
    Rig rig;
    const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-320.2", "qcom,adreno"}));
    CHECK(!rig.make(index));
  }
  {
    // No firmware: named, everything off.
    Rig rig;
    const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-225.6", "qcom,adreno"}));
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && !instance->start());
    CHECK(StringView(instance->status()) == "no firmware: qcom/a225_pm4.fw");
    CHECK(rig.resources.all_off());
    CHECK(rig.gpu.model.writes_to(FakeAdrenoA2xxGpu::b(reg::kCpMeCntl)).empty());
  }
  {
    // A clock that does not come on: the one before it goes off again.
    Rig rig;
    rig.set_firmware("qcom/leia_pm4_470.fw", "qcom/leia_pfp_470.fw");
    const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-220.0", "qcom,adreno"}));
    rig.resources.fail("clock_enable", "mem_iface_clk", driver::ResourceStatus::Failed);
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && !instance->start());
    CHECK(StringView(instance->status()) == "clock: mem_iface_clk");
    CHECK(rig.resources.all_off());
    CHECK(rig.resources.unbalanced == 0);
  }
  {
    // A fixed clock is fine; a failing rate is not.
    Rig rig;
    rig.set_firmware("qcom/leia_pm4_470.fw", "qcom/leia_pfp_470.fw");
    const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-220.0", "qcom,adreno"}));
    rig.resources.fail("clock_set_rate", "core_clk", driver::ResourceStatus::Unsupported);
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && instance->start());
    instance->stop();
    rig.resources.fail("clock_set_rate", "core_clk", driver::ResourceStatus::Failed);
    CHECK(!instance->start());
    CHECK(StringView(instance->status()) == "clock rate: failed");
    CHECK(rig.resources.all_off());
  }
  {
    // The GPU does not answer CP_ME_INIT: the init fails, everything is undone.
    Rig rig;
    rig.set_firmware("qcom/leia_pm4_470.fw", "qcom/leia_pfp_470.fw");
    rig.gpu.consume = false;
    const uint32_t index = rig.bus.add(Rig::node({"qcom,adreno-220.0", "qcom,adreno"}));
    const uint64_t heap = rig.arena.live_heap_allocations(), dma = rig.arena.live_device_allocations();
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && !instance->start());
    CHECK(StringView(instance->status()) == "init failed: CP_ME_INIT did not complete");
    CHECK(rig.resources.all_off());
    CHECK_EQ(rig.lines.attached(kLine), 0);
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == dma);
  }
  {
    // No register range of that name and more than one range: refused.
    Rig rig;
    FakePlatformBus::Device d = Rig::node({"qcom,adreno-220.0", "qcom,adreno"});
    d.ranges[0].name.assign("other");
    FakePlatformBus::add_range(d, "more", kBase + 0x100000, 0x1000);
    const uint32_t index = rig.bus.add(d);
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && !instance->start());
    CHECK(StringView(instance->status()).starts_with("no register range"));
  }
  {
    // A window too small.
    Rig rig;
    FakePlatformBus::Device d = Rig::node({"qcom,adreno-220.0", "qcom,adreno"});
    d.ranges[0].bytes = 0x1000;
    const uint32_t index = rig.bus.add(d);
    UniquePointer<driver::IDriverInstance> instance = rig.make(index);
    CHECK(instance && !instance->start());
  }
}

}  // namespace

int main() {
  test_identify_node();
  test_start_stop();
  test_polled_and_no_resources();
  test_chip_from_registers();
  test_refusals();
  if (g_failed) {
    printf("AdrenoA2xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxRegistrationTest: all passed\n");
  return 0;
}
