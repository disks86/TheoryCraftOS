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

// The SoC side and the registration of Mali Bifrost (MaliBifrostPlatform, MaliBifrostRegistration) against docs/Hardware/Arm/MaliBifrost.md sections 1,
// 4, 7 and 15, with tests/FakePlatformBus.hpp and tests/FakeResourceControl.hpp: the compatible table and its quirks, the bring-up order (power domains,
// reset, core then bus clocks, supplies) and its undo on every failure, resources left to the firmware, the MediaTek named power domains, runtime clock
// and reset control (Renesas, Allwinner), system-suspend clocks and supplies (MediaTek), the node's lines and properties, and the unit through
// DriverRegistry and DriverHost on a fake GPU: started, identified through its probe, suspended, resumed and stopped with every resource balanced.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kBase = 0x13000000;

driver::PlatformDevice node(const char* compatible, bool generic_too = true) {
  driver::PlatformDevice d = FakePlatformBus::make("gpu@13000000", compatible);
  if (generic_too && strcmp(compatible, "arm,mali-bifrost") != 0) {
    d.compatible[1].assign("arm,mali-bifrost");
    d.compatible_count = 2;
  }
  FakePlatformBus::add_range(d, "", kBase, 0x4000);
  FakePlatformBus::add_interrupt(d, "job", 64);
  FakePlatformBus::add_interrupt(d, "mmu", 65);
  FakePlatformBus::add_interrupt(d, "gpu", 66);
  FakePlatformBus::add_reference(d, Kind::Clock, "", 1, {10});
  FakePlatformBus::add_reference(d, Kind::Clock, "bus", 1, {11});
  FakePlatformBus::add_reference(d, Kind::Reset, "", 2, {5});
  FakePlatformBus::add_reference(d, Kind::Supply, "mali", 3);
  FakePlatformBus::add_reference(d, Kind::PowerDomain, "", 4, {1});
  return d;
}

void test_quirks() {
  CHECK(compatibles().size() == 12);
  CHECK(compatibles()[compatibles().size() - 1].equals("arm,mali-bifrost"));
  driver::PlatformDevice d = node("mediatek,mt8192-mali");
  const SocQuirks* q = soc_quirks(d);
  CHECK(q && q->compatible.equals("mediatek,mt8192-mali") && q->force_aarch64 && q->system_clock_off && q->power_domain_count == 5);
  d = node("amlogic,meson-g12a-mali");
  q = soc_quirks(d);
  CHECK(q && q->amlogic_power_override && !q->force_aarch64);
  d = node("renesas,r9a09g047-mali");
  CHECK(soc_quirks(d) && soc_quirks(d)->runtime_clock_reset);
  d = node("mediatek,mt8183-mali");
  CHECK(soc_quirks(d) && soc_quirks(d)->sram_supply && !soc_quirks(d)->system_clock_off);
  // A SoC string the unit does not match itself binds through the generic one.
  d = node("rockchip,rk3568-mali");
  CHECK(soc_quirks(d) && soc_quirks(d)->compatible.equals("arm,mali-bifrost"));
  d = node("arm,mali-valhall-jm", false);
  CHECK(!soc_quirks(d));
}

void test_bring_up_order() {
  EventLog log;
  FakeResourceControl resources(log);
  driver::PlatformDevice d = node("arm,mali-bifrost");
  MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
  CHECK(platform.bring_up() == PlatformError::None && platform.left_to_firmware() == 0);
  // Section 7 steps 1 to 4.
  CHECK(log.events.size() == 5);
  CHECK(log.events.size() == 5 && log.events[0] == "power_on gpu@13000000 " && log.events[1] == "reset_release gpu@13000000 " &&
        log.events[2] == "clock_enable gpu@13000000 " && log.events[3] == "clock_enable gpu@13000000 bus" && log.events[4] == "supply_enable gpu@13000000 mali");
  CHECK(resources.powered(d) && resources.enable_count(d, "") == 1 && resources.enable_count(d, "bus") == 1 && resources.supply_count(d, "mali") == 1);
  // Runtime PM on the generic compatible leaves the clocks alone.
  platform.runtime_suspend();
  CHECK(resources.enable_count(d, "") == 1);
  platform.tear_down();
  CHECK(resources.all_off() && resources.in_reset(d, "") && resources.unbalanced == 0);
  CHECK(log.events.back() == "power_off gpu@13000000 ");
}

void test_bring_up_failures() {
  // A failure at each step: what was switched on before is switched off again, nothing stays on.
  const char* calls[] = {"power_on", "reset_release", "clock_enable", "supply_enable"};
  for (const char* call : calls) {
    for (driver::ResourceStatus status : {driver::ResourceStatus::Timeout, driver::ResourceStatus::Failed}) {
      EventLog log;
      FakeResourceControl resources(log);
      resources.fail(call, "", status);
      if (strcmp(call, "supply_enable") == 0) {
        resources.clear_failures();
        resources.fail(call, "mali", status);
      }
      driver::PlatformDevice d = node("arm,mali-bifrost");
      MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
      CHECK(platform.bring_up() == PlatformError::Failed && platform.failed_status() == status);
      CHECK(resources.all_off() && resources.unbalanced == 0);
    }
  }
  // NotFound and Unsupported: left to the firmware, the bring-up goes on.
  {
    EventLog log;
    FakeResourceControl resources(log);
    resources.fail("clock_enable", "bus", driver::ResourceStatus::Unsupported);
    driver::PlatformDevice d = node("arm,mali-bifrost");
    MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
    CHECK(platform.bring_up() == PlatformError::None && platform.left_to_firmware() == 1);
    platform.tear_down();
    CHECK(resources.all_off() && resources.unbalanced == 0);
  }
  // No resource control at all: everything is the firmware's.
  {
    driver::PlatformDevice d = node("arm,mali-bifrost");
    MaliBifrostPlatform platform(nullptr, d, *soc_quirks(d));
    CHECK(platform.bring_up() == PlatformError::None && platform.left_to_firmware() == 5);
    platform.tear_down();
  }
}

void test_mediatek() {
  EventLog log;
  FakeResourceControl resources(log);
  driver::PlatformDevice d = FakePlatformBus::make("gpu@13000000", "mediatek,mt8186-mali");
  FakePlatformBus::add_range(d, "", kBase, 0x4000);
  FakePlatformBus::add_reference(d, Kind::Clock, "", 1);
  FakePlatformBus::add_reference(d, Kind::Supply, "mali", 3);
  FakePlatformBus::add_reference(d, Kind::PowerDomain, "core0", 4, {1});
  // One domain short of the binding: refused before anything is touched.
  {
    MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
    CHECK(platform.bring_up() == PlatformError::PowerDomains && log.events.empty());
  }
  FakePlatformBus::add_reference(d, Kind::PowerDomain, "core1", 4, {2});
  MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
  CHECK(platform.bring_up() == PlatformError::None);
  CHECK(resources.powered(d, "core0") && resources.powered(d, "core1"));
  CHECK(log.find("power_on gpu@13000000 core0") < log.find("power_on gpu@13000000 core1"));
  // System suspend: clocks then the supply off; resume in the opposite order.
  platform.system_suspend();
  CHECK(resources.enable_count(d, "") == 0 && resources.supply_count(d, "mali") == 0 && resources.powered(d, "core0"));
  const uint64_t mark = log.size();
  CHECK(platform.system_resume());
  CHECK(resources.enable_count(d, "") == 1 && resources.supply_count(d, "mali") == 1);
  CHECK(log.find("supply_enable gpu@13000000 mali", mark) < log.find("clock_enable gpu@13000000 ", mark));
  platform.tear_down();
  CHECK(resources.all_off() && resources.unbalanced == 0);
}

void test_runtime_clock_reset() {
  EventLog log;
  FakeResourceControl resources(log);
  driver::PlatformDevice d = node("allwinner,sun50i-h616-mali");
  MaliBifrostPlatform platform(&resources, d, *soc_quirks(d));
  CHECK(platform.bring_up() == PlatformError::None);
  platform.runtime_suspend();
  CHECK(resources.enable_count(d, "") == 0 && resources.enable_count(d, "bus") == 0 && resources.in_reset(d, ""));
  CHECK(resources.supply_count(d, "mali") == 1 && resources.powered(d));
  CHECK(platform.runtime_resume());
  CHECK(resources.enable_count(d, "") == 1 && !resources.in_reset(d, ""));
  // A reset that will not release: the resume fails and says so.
  platform.runtime_suspend();
  resources.fail("reset_release", "", driver::ResourceStatus::Timeout);
  CHECK(!platform.runtime_resume() && platform.failed_status() == driver::ResourceStatus::Timeout);
  CHECK(platform.runtime_resume());
  platform.tear_down();
  CHECK(resources.all_off() && resources.unbalanced == 0);
}

void test_read_node() {
  FakePlatformBus bus;
  driver::PlatformDevice d = node("mediatek,mt8188-mali");
  const uint32_t index = bus.add(d);
  bus.set_property(index, "dma-coherent", {});
  bus.set_property(index, "quirks-sc", {0x00, 0x02, 0x00, 0x00});
  bus.set_property(index, "idvs-group-size", {0, 0, 0, 0x20});
  bus.set_property(index, "quirks-mmu", {1, 2, 3});   // malformed: not one cell
  const driver::PlatformDevice& added = bus.at(index);
  DeviceConfig config;
  read_node(&bus, added, *soc_quirks(added), &config);
  CHECK(config.job.present && config.job.number == 64 && config.mmu.number == 65 && config.gpu.number == 66);
  CHECK(config.dma_coherent && config.force_aarch64 && !config.overrides.amlogic_power_override);
  CHECK(config.overrides.has_shader && config.overrides.shader == 0x20000 && !config.overrides.has_jm && !config.overrides.has_mmu);
  CHECK(config.overrides.has_idvs_group_size && config.overrides.idvs_group_size == 0x20);
  // Unnamed lines are job, mmu, gpu in order; a missing one is polled.
  driver::PlatformDevice unnamed = FakePlatformBus::make("gpu@0", "arm,mali-bifrost");
  FakePlatformBus::add_interrupt(unnamed, "", 70);
  FakePlatformBus::add_interrupt(unnamed, "", 71);
  DeviceConfig c2;
  read_node(nullptr, unnamed, *soc_quirks(unnamed), &c2);
  CHECK(c2.job.present && c2.job.number == 70 && c2.mmu.number == 71 && !c2.gpu.present && !c2.dma_coherent);
  CHECK(c2.overrides.idvs_group_size == 0xF);
}

// The unit as the kernel binds it.
struct Board {
  FakeDriverTime time;
  DmaArena arena;
  FakeMaliBifrostGpu gpu{time};
  FakeMaliBifrostJobManager jm{gpu, arena};
  FakeInterruptLines lines;
  EventLog log;
  FakeResourceControl resources{log};
  FakePlatformBus bus;
  struct Spaces final : driver::IRegisterSpaceSource {
    Board* board = nullptr;
    uint64_t asked_bytes = 0;
    driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      asked_bytes = bytes;
      return physical == kBase ? &board->gpu.regs : nullptr;
    }
  } spaces;
  Board() { spaces.board = this; }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.platform = &bus;
    return s;
  }
};

void test_registration() {
  auto board = std::make_unique<Board>();
  driver::PlatformDevice d = node("renesas,r9a09g047-mali");
  board->bus.add(d);
  driver::DriverRegistry registry;
  register_mali_bifrost(registry);
  {
    driver::DriverHost host(registry, board->services());
    const driver::DriverHost::Started started = host.start_platform_devices(board->bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && strcmp(instance->name(), "Arm Mali Bifrost GPU") == 0);
    if (instance) {
      CHECK(std::string(instance->status()).find("running: Arm Mali-G52 r1 MP2 (Bifrost), interrupts") == 0);
      IGpuProbe* probe = instance->probe();
      CHECK(probe && strcmp(probe->name(), "Arm Mali-G52 r1 MP2 (Bifrost)") == 0 && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
      CHECK(board->spaces.asked_bytes == reg::kWindowBytes);
      // U3: the Bifrost shader compiler of MaliIsa, built for the GPU_ID the device read (G52 r1: 0x74021000).
      gpu::IShaderBackend* backend = instance->shader_backend();
      CHECK(backend != nullptr);
      if (backend) {
        CHECK(backend->supports(gpu::ShaderBackendStage::Vertex) && backend->supports(gpu::ShaderBackendStage::Fragment));
        CHECK(!backend->supports(gpu::ShaderBackendStage::Compute) && !backend->supports(gpu::ShaderBackendStage::Geometry));
        gpu::ShaderSource source;
        source.stage = gpu::ShaderBackendStage::Fragment;
        source.text = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
        gpu::ShaderBinary binary(board->arena);
        CHECK(backend->compile(source, gpu::ShaderOptions(), binary) == gpu::ShaderError::None);
        CHECK(binary.code.size() > 0 && binary.metadata.target[mali_isa::bifrost_target::kGpuId] == 0x74021000u);
        CHECK((binary.metadata.target[mali_isa::bifrost_target::kFlags] & mali_isa::bifrost_target::kFlagBlend) != 0);
        gpu::ShaderBinary bad(board->arena);
        source.text = "FRAG\nMOV OUT[9], IN[0]\n";
        CHECK(backend->compile(source, gpu::ShaderOptions(), bad) != gpu::ShaderError::None);
      }
      const driver::PlatformDevice& bound = board->bus.at(0);
      CHECK(board->resources.enable_count(bound, "") == 1 && board->resources.supply_count(bound, "mali") == 1);
      CHECK(host.suspend_all() == 1 && std::string(instance->status()).find("suspended") == 0);
      // (Renesas: runtime clock and reset control: suspended means the clocks are off)
      CHECK(board->resources.enable_count(bound, "") == 0 && board->resources.in_reset(bound, ""));
      CHECK(host.resume_all() == 1 && std::string(instance->status()).find("running: resumed") == 0);
    }
    CHECK(instance && instance->shader_backend() != nullptr);
    host.stop_all();
  }
  CHECK(board->resources.all_off() && board->resources.unbalanced == 0);
  CHECK(board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
}

void test_registration_failures() {
  // No window of 16 KiB.
  {
    auto board = std::make_unique<Board>();
    driver::PlatformDevice d = node("arm,mali-bifrost");
    d.ranges[0].bytes = 0x2000;
    board->bus.add(d);
    driver::DriverRegistry registry;
    register_mali_bifrost(registry);
    driver::DriverHost host(registry, board->services());
    CHECK(host.start_platform_devices(board->bus).started == 0);
    CHECK(board->resources.all_off());
  }
  // A GPU that does not answer its reset: the SoC side is switched off again.
  {
    auto board = std::make_unique<Board>();
    board->gpu.soft_reset_never_completes = board->gpu.hard_reset_never_completes = true;
    board->bus.add(node("arm,mali-bifrost"));
    driver::DriverRegistry registry;
    register_mali_bifrost(registry);
    driver::DriverHost host(registry, board->services());
    CHECK(host.start_platform_devices(board->bus).started == 0);
    CHECK(board->resources.all_off() && board->arena.live_heap_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_quirks();
  test_bring_up_order();
  test_bring_up_failures();
  test_mediatek();
  test_runtime_clock_reset();
  test_read_node();
  test_registration();
  test_registration_failures();
  if (g_failed) {
    printf("MaliBifrostPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostPlatformTest: all passed\n");
  return 0;
}
