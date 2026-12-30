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

// Host test of the AmdSi registration and the probe instance (docs/Hardware/DriverArchitecture.md, SouthernSeaIslands.md sections 1, 4,
// 15.5): the description (one pattern per device ID, display class), the factory's refusals, start() on a GFX6 and a GFX7 card and an APU
// through the registry's register-space source (BAR index per generation, the facts read), and the failure paths: no services, no BAR,
// an unmapped BAR, every allocation failing in turn, a dead device at start and at resume.
#include <stdio.h>
#include <string.h>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiTables.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBase = 0xF0000000;

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake amdsi pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(PciAddress, uint16_t offset) const override { return offset == 0x08 ? (0x03000000u | revision) : 0; }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t index) const override { return index == bar_index ? bar_base : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  PciDeviceInfo info{{3, 0, 0}, 0x1002, 0, 0x03, 0x00, 0x00};
  uint8_t revision = 0;
  uint8_t bar_index = 2;
  uint64_t bar_base = kBarBase;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  explicit Spaces(driver::IRegisterSpace* space) : space_(space) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    last_physical = physical;
    last_bytes = bytes;
    return physical == kBarBase && bytes <= FakeAmdSiGpu::kWindow ? space_ : nullptr;
  }
  uint64_t last_physical = 0, last_bytes = 0;

 private:
  driver::IRegisterSpace* space_;
};

struct Rig {
  explicit Rig(Gen gen, uint16_t device) : gpu(gen), spaces(&gpu.bar) {
    pci.info.device_id = device;
    pci.bar_index = gen == Gen::Gfx6 ? 2 : 5;
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.pci_device = pci.info;
    gpu.bar.poke(0x5428, 2048);                 // CONFIG_MEMSIZE: 2 GiB
    gpu.bar.poke(0x5564, 0x10000000);           // CC_DRM_ID_STRAPS: internal revision 1
    gpu.bar.poke(0x2A00, 0x50000300);           // GDDR5, vendor 3
    gpu.bar.poke(0x2024, 0x007F0000);           // FB 0 .. 2 GiB - 1
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  FakePci pci;
  Spaces spaces;
  driver::DriverBindContext context;
};

void test_description() {
  driver::DriverRegistry registry;
  register_amd_si(registry);
  CHECK_EQ(registry.count(), 1);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(strcmp(d->name, "amd-si") == 0);
  CHECK(d->kind == driver::DriverKind::Gpu);
  CHECK_EQ(d->pci.size(), kPciIdCount);
  CHECK(d->create == &create_amd_si);
  for (uint32_t i = 0; i < kPciIdCount; ++i) {
    PciDeviceInfo info{{0, 0, 0}, 0x1002, kPciIds[i].device, 0x03, 0x80, 0};
    CHECK(d->pci[i].matches(info));
    info.class_code = 0x04;   // not a display controller
    CHECK(!d->pci[i].matches(info));
  }
  PciDeviceInfo nvidia{{0, 0, 0}, 0x10DE, 0x6798, 0x03, 0x00, 0};
  bool any = false;
  for (const driver::PciMatch& m : d->pci) any |= m.matches(nvidia);
  CHECK(!any);
}

void test_factory_refusals() {
  Rig rig(Gen::Gfx6, 0x6798);
  driver::DriverBindContext context = rig.context;
  context.services.allocator = nullptr;
  CHECK(!create_amd_si(context));
  context = rig.context;
  context.services.time = nullptr;
  CHECK(!create_amd_si(context));
  context = rig.context;
  context.services.pci = nullptr;
  CHECK(!create_amd_si(context));
  context = rig.context;
  context.pci_device.device_id = 0x7300;   // Fiji: not ours
  CHECK(!create_amd_si(context));
  context = rig.context;
  rig.allocator.fail_at = 0;
  CHECK(!create_amd_si(context));          // the instance itself cannot be allocated
  rig.allocator.fail_at = -1;
  CHECK(create_amd_si(context));
}

void test_start_gfx6() {
  Rig rig(Gen::Gfx6, 0x6798);
  rig.pci.revision = 0;
  rig.gpu.bar.poke(0x714, 52u << 9);
  UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
  CHECK(instance);
  if (!instance) return;
  CHECK(instance->probe() == nullptr);   // nothing before start
  CHECK(instance->start());
  CHECK_EQ(rig.spaces.last_physical, kBarBase);
  CHECK_EQ(rig.spaces.last_bytes, 0x40000);
  CHECK(strcmp(instance->status(), "identified") == 0);
  CHECK(strcmp(instance->name(), "AMD Tahiti (Southern Islands)") == 0);
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr);
  if (!probe) return;
  CHECK_EQ(probe->vram_bytes(), 2048ull << 20);
  CHECK_EQ(probe->temperature_millicelsius(), 52000);
  AmdSiDevice* device = static_cast<AmdSiDevice*>(instance.get());
  CHECK(device->facts().identity.chip == Chip::Tahiti);
  CHECK_EQ(device->facts().internal_revision, 1);
  CHECK_EQ(device->facts().external_revision, 5);
  CHECK(device->facts().memory.type == MemoryType::Gddr5);
  CHECK_EQ(device->facts().fb.end, (0x7Full << 24) | 0xFFFFFF);
  CHECK(device->facts().product != nullptr);
  // The probe only reads.
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  CHECK(instance->suspend());
  CHECK(instance->resume());
  CHECK(probe->resume());
  instance->stop();
  CHECK(instance->probe() == nullptr);
  CHECK(strcmp(instance->status(), "stopped") == 0);
  CHECK(rig.gpu.bar.violations().empty());
}

void test_start_gfx7_and_apu() {
  {
    Rig rig(Gen::Gfx7, 0x67B0);
    rig.gpu.smc_poke(0xC0300014, 61u << 9);
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && instance->start());
    if (!instance || !instance->probe()) return;
    CHECK(strcmp(instance->name(), "AMD Hawaii (Sea Islands)") == 0);
    CHECK_EQ(instance->probe()->temperature_millicelsius(), 61000);
    CHECK_EQ(static_cast<AmdSiDevice*>(instance.get())->facts().external_revision, 0x28);
    instance->stop();
  }
  {
    Rig rig(Gen::Gfx7, 0x9830);   // Kabini
    rig.gpu.smc_poke(0xC0300E0C, 8 * 99);
    rig.gpu.bar.poke(0x2A00, 0xFFFF0000);   // an APU's MC_SEQ_MISC0 is not read
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && instance->start());
    if (!instance || !instance->probe()) return;
    AmdSiDevice* device = static_cast<AmdSiDevice*>(instance.get());
    CHECK(device->facts().memory.type == MemoryType::Unknown);
    CHECK_EQ(rig.gpu.bar.read_count(0x2A00), 0);
    CHECK_EQ(instance->probe()->temperature_millicelsius(), 50000);
    instance->stop();
  }
}

void test_start_failures() {
  {
    Rig rig(Gen::Gfx6, 0x6798);
    rig.pci.bar_base = 0;
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no register BAR") == 0);
  }
  {
    Rig rig(Gen::Gfx7, 0x665C);
    rig.pci.bar_index = 2;   // the BAR is at the GFX6 index, so BAR 5 reads 0
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && !instance->start());
  }
  {
    Rig rig(Gen::Gfx6, 0x6798);
    rig.pci.bar_base = 0xE0000000;   // a window the source does not have, and no mapper
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "cannot map the registers") == 0);
  }
  {
    Rig rig(Gen::Gfx6, 0x6798);
    rig.gpu.bar.set_dead(true);
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && !instance->start());
    if (instance) {
      CHECK(strcmp(instance->status(), "not answering") == 0);
      CHECK(instance->probe() == nullptr);
    }
  }
  // Every allocation after the instance failing in turn: start() fails cleanly, then succeeds when memory is back.
  for (int64_t fail = 1; fail <= 4; ++fail) {
    Rig rig(Gen::Gfx6, 0x6798);
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance);
    if (!instance) continue;
    rig.allocator.count = 1;
    rig.allocator.fail_at = fail;
    const bool started = instance->start();
    if (fail <= 3) {
      CHECK(!started);
      CHECK(strcmp(instance->status(), "out of memory") == 0);
      rig.allocator.fail_at = -1;
      CHECK(instance->start());
    } else {
      CHECK(started);   // start() makes three allocations (the third the display engine, 0x6798 being a Tahiti)
    }
    instance->stop();
  }
  // Dead after a wake.
  {
    Rig rig(Gen::Gfx6, 0x6798);
    UniquePointer<driver::IDriverInstance> instance = create_amd_si(rig.context);
    CHECK(instance && instance->start());
    if (!instance) return;
    rig.gpu.bar.set_dead(true);
    CHECK(!instance->resume());
    CHECK(strcmp(instance->status(), "not answering") == 0);
    rig.gpu.bar.set_dead(false);
    CHECK(instance->resume());
    instance->stop();
    CHECK(!instance->resume());   // stopped: nothing to resume
  }
}

}  // namespace

int main() {
  test_description();
  test_factory_refusals();
  test_start_gfx6();
  test_start_gfx7_and_apu();
  test_start_failures();
  if (g_failed) {
    printf("AmdSiRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiRegistrationTest: all passed\n");
  return 0;
}
