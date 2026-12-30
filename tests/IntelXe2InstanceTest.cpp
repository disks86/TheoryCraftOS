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

// The registration and the driver instance of the Xe2/Xe3 unit (IntelXe2Registration.cpp, IntelXe2Instance, DriverArchitecture.md
// 3.14 and 4.1), driven through a DriverRegistry and a DriverHost as on the machine: the PCI function is tests/FakeIntelXe2Pci.hpp,
// BAR 0 is lent through the services' register source (tests/FakeIntelXe2Device.hpp behind it).
//
// Checks: every ID of 1.2 matched by the registry (by class, Crescent Island by ID alone), Mesa's 0xE215 and other classes not; the
// factory refuses missing services and the forced-only parts; BAR sizing (6.2.5.1) with decoding off and every register put back; a
// device that does not answer fails at identification (7.1 step 7) and leaves the function as it found it (command register, BARs,
// memory); a Battlemage whose firmware reports a boot failure starts in survivability mode (15.6), offers its probe (name, memory 0,
// no temperature) and stops cleanly; a function whose BAR 0 is missing or cannot be reached is refused. A full bring-up through the
// stack is IntelXe2StackTest's (its GuC models read context memory through FakeIntelUcGgtt, which the instance does not lend).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Pci.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Instance.hpp"

namespace hardware {
void delay_us(uint64_t) {}   // DesignWareI2c's short polls (the stack's I2C master); no I2C controller is modelled here
}  // namespace hardware

using namespace hardware;
using namespace hardware::intel_xe2;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kBar0Base = 0x40'0000'0000ull;    // 64-bit, above 4 GiB as firmware places it
constexpr uint64_t kBar2Base = 0x60'0000'0000ull;
constexpr uint32_t kScratch = 0x138320;

// Lends BAR 0's model for exactly its range.
struct Windows final : driver::IRegisterSpaceSource {
  driver::IRegisterSpace* bar0 = nullptr;
  uint32_t opened = 0;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opened;
    return physical == kBar0Base && bytes <= FakeIntelXe2Device::kBar0Bytes ? bar0 : nullptr;
  }
};

struct Board {
  FakeDriverTime time;
  DmaArena arena;
  FakeInterruptLines lines;
  FakeIntelXe2Device dev;
  FakeIntelXe2Pci pci;
  Windows windows;
  driver::DriverRegistry registry;
  driver::DriverServices services;

  explicit Board(uint16_t device, uint8_t class_code = 0x03, uint8_t subclass = 0x00) : pci(device, 4, class_code, subclass) {
    pci.set_bar(0, kBar0Base, 16u << 20, false);
    pci.set_bar(2, kBar2Base, 256u << 20, true);
    windows.bar0 = &dev.regs;
    services.allocator = &arena;
    services.time = &time;
    services.interrupts = &lines;
    services.pci = &pci;
    services.register_spaces = &windows;
    register_intel_xe2(registry);
  }
  bool function_untouched() const {
    return pci.command() == 0 && pci.bar_value(0) == kBar0Base && pci.bar_value(2) == kBar2Base && pci.violations() == 0;
  }
};

void test_registration() {
  driver::DriverRegistry registry;
  register_intel_xe2(registry);
  const driver::DriverDescription* d = registry.by_name("intel-xe2");
  CHECK(d != nullptr && d->kind == driver::DriverKind::Gpu && d->create != nullptr);
  if (!d) return;
  CHECK(d->pci.size() == pci_ids().size());
  for (const Xe2PciId& id : pci_ids()) {
    PciDeviceInfo info{};
    info.vendor_id = 0x8086;
    info.device_id = id.device;
    info.class_code = 0x03;
    info.subclass = 0x00;
    CHECK(registry.match_pci(info).description == d);
    // Another class: only Crescent Island is matched by its ID alone (1.2).
    info.class_code = 0x12;
    const bool by_id = platform_properties(id.platform).match_by_id_only;
    CHECK((registry.match_pci(info).description == d) == by_id);
  }
  PciDeviceInfo mesa{};
  mesa.vendor_id = 0x8086;
  mesa.device_id = 0xE215;   // Mesa's extra Battlemage ID: not in the kernel's list
  mesa.class_code = 0x03;
  CHECK(registry.match_pci(mesa).description == nullptr);
  mesa.vendor_id = 0x1002;
  mesa.device_id = 0x64A0;
  CHECK(registry.match_pci(mesa).description == nullptr);
}

void test_factory() {
  Board b(0x64A0);
  driver::DriverBindContext context;
  context.services = b.services;
  context.pci_device = b.pci.info();
  const driver::DriverDescription* d = b.registry.by_name("intel-xe2");
  CHECK(d != nullptr);
  if (!d) return;
  {
    UniquePointer<driver::IDriverInstance> instance = d->create(context);
    CHECK(instance.get() != nullptr && strcmp(instance->status(), "not started") == 0);
  }
  driver::DriverBindContext missing = context;
  missing.services.pci = nullptr;
  CHECK(d->create(missing).get() == nullptr);
  missing = context;
  missing.services.time = nullptr;
  CHECK(d->create(missing).get() == nullptr);
  missing = context;
  missing.services.register_spaces = nullptr;
  CHECK(d->create(missing).get() == nullptr);
  // The forced-only parts (Crescent Island, Nova Lake P) and functions of another class are refused.
  driver::DriverBindContext forced = context;
  forced.pci_device.device_id = 0x674C;
  CHECK(d->create(forced).get() == nullptr);
  forced.pci_device.device_id = 0xD750;
  CHECK(d->create(forced).get() == nullptr);
  forced = context;
  forced.pci_device.class_code = 0x04;
  CHECK(d->create(forced).get() == nullptr);
  // The host: a Crescent Island function matches the description but gets no instance.
  Board ci(0x674C, 0x12, 0x00);
  driver::DriverHost host(ci.registry, ci.services);
  CHECK(host.bind_pci(ci.pci.info()) == nullptr && host.count() == 0 && ci.function_untouched());
}

void test_bar_sizing() {
  Board b(0x64A0);
  Xe2PciBar bar;
  CHECK(xe2_read_bar(b.pci, b.pci.info().address, 0, &bar));
  CHECK(bar.memory && bar.is64 && !bar.prefetchable && bar.base == kBar0Base && bar.size == (16u << 20));
  CHECK(xe2_read_bar(b.pci, b.pci.info().address, 2, &bar));
  CHECK(bar.is64 && bar.prefetchable && bar.base == kBar2Base && bar.size == (256u << 20));
  CHECK(!xe2_read_bar(b.pci, b.pci.info().address, 4, &bar) && bar.size == 0);   // not implemented
  CHECK(!xe2_read_bar(b.pci, b.pci.info().address, 6, &bar));
  CHECK(b.function_untouched());
  // Decoding was off during the sizing writes and back on (as found) after.
  b.pci.write32(b.pci.info().address, kPciCommand, kPciCommandMemory);
  CHECK(xe2_read_bar(b.pci, b.pci.info().address, 0, &bar) && b.pci.violations() == 0 && b.pci.command() == kPciCommandMemory);
}

void test_dead_device() {
  Board b(0x64A0);
  b.dev.regs.set_dead(true);
  driver::DriverHost host(b.registry, b.services);
  CHECK(host.bind_pci(b.pci.info()) == nullptr && host.count() == 0);
  CHECK(b.function_untouched());
  CHECK(b.arena.live_device_allocations() == 0 && b.windows.opened == 1);
  // The same through an instance kept by the test, for its status text.
  driver::DriverBindContext context;
  context.services = b.services;
  context.pci_device = b.pci.info();
  IntelXe2Instance instance(context);
  CHECK(!instance.start() && strcmp(instance.status(), "failed: identification (GMD_ID)") == 0);
  CHECK(instance.probe() == nullptr && instance.stack() == nullptr && b.function_untouched());
  CHECK(instance.shader_backend() == nullptr && instance.graphics_device() == nullptr);
  CHECK(instance.graphics_status() == Xe2RenderStatus::NotReady);
  CHECK(strcmp(instance.name(), "Intel Lunar Lake graphics (Xe2)") == 0);
}

void test_missing_bar() {
  {
    Board b(0x64A0);
    b.pci.set_bar(0, 0, 0, false);
    driver::DriverBindContext context;
    context.services = b.services;
    context.pci_device = b.pci.info();
    IntelXe2Instance instance(context);
    CHECK(!instance.start() && strncmp(instance.status(), "failed: BAR 0", 13) == 0 && b.pci.command() == 0);
  }
  {
    // BAR 0 neither lent nor mappable.
    Board b(0x64A0);
    b.windows.bar0 = nullptr;
    driver::DriverBindContext context;
    context.services = b.services;
    context.pci_device = b.pci.info();
    IntelXe2Instance instance(context);
    CHECK(!instance.start() && strcmp(instance.status(), "failed: BAR 0 cannot be mapped") == 0 && b.function_untouched());
  }
}

void test_survivability() {
  Board b(0xE20B);
  b.dev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest&) {
    FakeIntelXe2Device::PcodeAnswer a;
    a.data0 = 1;   // the power controller is ready
    return a;
  });
  b.dev.regs.poke(kScratch, (2u << 29) | (4u << 1));   // breadcrumb version 2, a critical boot failure (15.6)
  driver::DriverHost host(b.registry, b.services);
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info());
  CHECK(instance != nullptr);
  if (!instance) return;
  CHECK(strcmp(instance->status(), "survivability mode") == 0 && strcmp(instance->name(), "Intel Arc Battlemage (Xe2)") == 0);
  CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr);
  CHECK(static_cast<IntelXe2Instance*>(instance)->graphics_status() == Xe2RenderStatus::NotReady);   // no xe backend in the mode
  CHECK(instance->shader_backend() == nullptr);   // nothing runs in the mode (11.6's compiler comes with a running device)
  // The services 15.6 lets run in the mode: the SoC remapper and telemetry; no flash without FDO mode, no I2C controller in this model
  // (its endpoint record reads 0), and no local-memory manager.
  IntelXe2Stack* stack = static_cast<IntelXe2Instance*>(instance)->stack();   // the factory's instances are IntelXe2Instance
  IntelXe2Services* services = stack ? stack->services() : nullptr;
  CHECK(services != nullptr && stack->vram() == nullptr);
  if (services) CHECK(services->remapper() && services->pmt() && !services->nvm() && !services->i2c() && !services->mert());
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr);
  if (probe) {
    CHECK(probe->start() && probe->resume() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
    CHECK(strcmp(probe->name(), instance->name()) == 0 && strcmp(probe->status(), "survivability mode") == 0);
  }
  CHECK(b.pci.command() == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK(instance->suspend() && instance->resume() && strcmp(instance->status(), "survivability mode") == 0);
  host.stop_all();
  CHECK(b.function_untouched() && b.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_registration();
  test_factory();
  test_bar_sizing();
  test_dead_device();
  test_missing_bar();
  test_survivability();
  if (g_failed != 0) {
    printf("IntelXe2InstanceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2InstanceTest: all checks passed\n");
  return 0;
}
