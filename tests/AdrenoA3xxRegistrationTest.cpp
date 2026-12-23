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

// Host test of the AdrenoA3xx registry entry (AdrenoA3xxRegistration) against docs/Hardware/DriverArchitecture.md and docs/Hardware/Qualcomm/AdrenoA3xx.md
// 1.2, 4 and 8: matching the generic compatibles, declining nodes of other generations or unknown chips, the legacy qcom,chipid node, start() over the
// registry's services (register window lent, firmware, resources, interrupt), the status texts of each failure (no clock, no iommus, a small window,
// no operating points, no firmware, a bad image, a power failure, a CP that does not idle), operating points from v1, from the core clock with only a
// v2 table, and the A320 default, probe(), suspend/resume and stop.
#include <stdio.h>
#include <string>
#include <vector>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxRig;
using drivertest::FakePlatformBus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Lender final : driver::IRegisterSpaceSource {
  driver::IRegisterSpace* space = nullptr;
  uint64_t base = 0, bytes = 0;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t length) override { return physical == base && length <= bytes ? space : nullptr; }
};

struct Bench {
  A3xxRig rig;
  FakePlatformBus bus;
  Lender lender;
  uint32_t index = 0;

  explicit Bench(const driver::PlatformDevice& node) {
    index = bus.add(node);
    lender.space = &rig.gpu.regs;
    lender.base = 0x04300000;
    lender.bytes = 0x20000;
  }
  driver::DriverBindContext context() {
    driver::DriverBindContext c;
    c.services.allocator = &rig.arena;
    c.services.register_spaces = &lender;
    c.services.time = &rig.time;
    c.services.interrupts = &rig.lines;
    c.services.resources = &rig.resources;
    c.services.firmware = &rig.source;
    c.services.platform = &bus;
    c.platform_device = &bus.at(index);
    return c;
  }
};

std::vector<uint8_t> opp(std::initializer_list<std::pair<uint32_t, uint32_t>> rows) {
  std::vector<uint8_t> out;
  for (const auto& [khz, uv] : rows)
    for (const uint32_t v : {khz, uv})
      for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
  return out;
}

void test_registry() {
  driver::DriverRegistry registry;
  register_adreno_a3xx(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("adreno-a3xx");
  CHECK(d && d->kind == driver::DriverKind::Gpu && d->create == &create_adreno_a3xx);
  CHECK(registry.match_platform(drivertest::a3xx_node()).description == d);
  CHECK(registry.match_platform(FakePlatformBus::make("x", "qcom,kgsl-3d0")).description == d);
  CHECK(!registry.match_platform(FakePlatformBus::make("x", "qcom,adreno-320.2")));   // the specific string alone is not listed
}

void test_factory() {
  // A4xx and an unknown A3xx patch: declined.
  for (const char* compatible : {"qcom,adreno-420.2", "qcom,adreno-320.9", "qcom,adreno-205.0"}) {
    Bench bench(drivertest::a3xx_node(compatible));
    CHECK(!create_adreno_a3xx(bench.context()));
  }
  // The legacy node with qcom,chipid.
  {
    driver::PlatformDevice legacy = drivertest::a3xx_node("qcom,kgsl-3d0");
    legacy.compatible_count = 1;
    Bench bench(legacy);
    CHECK(!create_adreno_a3xx(bench.context()));
    bench.bus.set_property(bench.index, "qcom,chipid", {0x03, 0x02, 0x00, 0x02});
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
    CHECK(instance && std::string(instance->name()) == "Qualcomm Adreno 320");
    CHECK(chip_of_node(bench.context().services, legacy).valid() == false);   // (the property belongs to the bus's copy of the node)
    CHECK(chip_of_node(bench.context().services, bench.bus.at(bench.index)).chip_id == 0x03020002);
  }
  // Missing services.
  {
    Bench bench(drivertest::a3xx_node());
    driver::DriverBindContext c = bench.context();
    c.services.time = nullptr;
    CHECK(!create_adreno_a3xx(c));
  }
}

void test_start() {
  Bench bench(drivertest::a3xx_node());
  bench.bus.set_property(bench.index, "operating-points", opp({{450000, 1050000}, {200000, 900000}}));
  UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
  CHECK(instance.get() != nullptr);
  if (!instance) return;
  CHECK(std::string(instance->status()) == "not started" && instance->probe() == nullptr && instance->graphics_device() == nullptr);
  CHECK(instance->start());
  CHECK(std::string(instance->status()) == "running: A320 chip 0x03020002, pm4 0x00001001, interrupts");
  // L2: the 3D device on the running GPU (its rendering is AdrenoA3xxGraphicsDeviceTest's).
  graphics::IGraphicsDevice* graphics = instance->graphics_device();
  CHECK(graphics && std::string(graphics->info().name) == "Qualcomm Adreno A320" && graphics->info().accelerated);
  CHECK(graphics && graphics->create_command_buffer() != nullptr);
  IGpuProbe* probe = instance->probe();
  CHECK(probe && std::string(probe->name()) == "Qualcomm Adreno 320" && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
  CHECK(bench.rig.gpu.me_inits.size() == 1 && bench.rig.lines.attached(drivertest::kA3xxIrq) == 1);
  CHECK(instance->suspend() && std::string(instance->status()) == "suspended");
  CHECK(instance->resume() && std::string(instance->status()) == "running: resumed");
  instance->stop();
  CHECK(instance->graphics_device() == nullptr);
  CHECK(std::string(instance->status()) == "stopped" && bench.rig.resources.all_off() && bench.rig.lines.attached(drivertest::kA3xxIrq) == 0);
  CHECK(instance->start());
  instance->stop();
}

std::string start_status(Bench& bench) {
  UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
  if (!instance) return "(declined)";
  const bool started = instance->start();
  const std::string status = instance->status();
  if (!started) CHECK(bench.rig.resources.all_off());
  return status;
}

void test_failures() {
  {
    driver::PlatformDevice node = drivertest::a3xx_node();
    node.reference_count = 0;   // no clocks, no iommus
    Bench bench(node);
    CHECK(start_status(bench) == "bad node: no clock core");
  }
  {
    driver::PlatformDevice node = drivertest::a3xx_node();
    --node.reference_count;   // the iommus reference is the last
    Bench bench(node);
    CHECK(start_status(bench) == "bad node: no iommus reference (9.1)");
  }
  {
    driver::PlatformDevice node = drivertest::a3xx_node();
    node.ranges[0].bytes = 0x1000;
    Bench bench(node);
    CHECK(start_status(bench) == "bad node: register window missing or too small");
  }
  {
    Bench bench(drivertest::a3xx_node());
    bench.lender.space = nullptr;
    CHECK(start_status(bench) == "registers could not be mapped");
  }
  {
    // An A330 without a table: no points (A320 only has a default).
    Bench bench(drivertest::a3xx_node("qcom,adreno-330.2"));
    CHECK(start_status(bench) == "bad node: no usable operating points");
    bench.bus.set_property(bench.index, "operating-points", {1, 2, 3});
    CHECK(start_status(bench) == "bad node: no usable operating points");
  }
  {
    // Only a v2 table: the core clock's current rate.
    driver::PlatformDevice node = drivertest::a3xx_node("qcom,adreno-330.2");
    Bench bench(node);
    bench.bus.set_property(bench.index, "operating-points-v2", {0, 0, 0, 7});
    bench.rig.resources.set_rate(bench.bus.at(bench.index), "core", 578'000'000);
    bench.rig.source.add_family("a330_pm4.fw", "a330_pfp.fw");
    CHECK(start_status(bench) ==
          "running: A330 chip 0x03030002, pm4 0x00001001, interrupts, operating-points-v2 not read: core clock rate used, no GMEM: no OCMEM node (sram)");
  }
  {
    Bench bench(drivertest::a3xx_node());
    bench.rig.source.files.clear();
    CHECK(start_status(bench) == "no firmware: qcom/a300_pm4.fw");
    bench.rig.source.files.push_back({"qcom/a300_pm4.fw", {1, 2, 3}});
    bench.rig.source.files.push_back({"qcom/a300_pfp.fw", drivertest::FakeAdrenoA3xxFirmware::image(1, 4)});
    CHECK(start_status(bench) == "bad firmware: qcom/a300_pm4.fw");
  }
  {
    Bench bench(drivertest::a3xx_node());
    bench.rig.resources.fail("supply_enable", "vdd", driver::ResourceStatus::Timeout);
    CHECK(start_status(bench) == "no power: vdd supply timed out");
  }
  {
    Bench bench(drivertest::a3xx_node());
    bench.rig.gpu.hang = true;
    CHECK(start_status(bench) == "bring-up: CP not idle after CP_ME_INIT");
  }
  {
    // Polled when the line cannot be attached; firmware power without resources.
    Bench bench(drivertest::a3xx_node());
    bench.rig.lines.refuse_attach = true;
    driver::DriverBindContext c = bench.context();
    c.services.resources = nullptr;
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(c);
    CHECK(instance && instance->start());
    CHECK(std::string(instance->status()) == "running: A320 chip 0x03020002, pm4 0x00001001, polled, power left to the firmware");
  }
}

}  // namespace

int main() {
  test_registry();
  test_factory();
  test_start();
  test_failures();
  if (g_failed) {
    printf("AdrenoA3xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxRegistrationTest: all passed\n");
  return 0;
}
