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

// Host test of the AmdPolaris registration and the probe instance (docs/Hardware/DriverArchitecture.md; VolcanicIslandsPolaris.md
// sections 1, 4, 7.2): the description (one pattern per device ID, display class), the factory's refusals, start() on a discrete card
// and on an APU through the registry's register-space source (BAR 5, the facts read, the 67FF override), and the failure paths: no
// services, no BAR, an unmapped BAR, allocation failures, a dead device at start and at resume.
#include <stdio.h>
#include <string.h>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBase = 0xE0000000;

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake polaris pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (offset == 0x08) return 0x03000000u | revision;
    if (offset == 0x2C) return subsystem;
    return 0;
  }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t index) const override { return index == bar_index ? bar_base : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  PciDeviceInfo info{{3, 0, 0}, 0x1002, 0, 0x03, 0x00, 0x00};
  uint8_t revision = 0;
  uint32_t subsystem = 0;
  uint8_t bar_index = 5;
  uint64_t bar_base = kBarBase;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  explicit Spaces(driver::IRegisterSpace* space) : space_(space) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    last_physical = physical;
    last_bytes = bytes;
    return physical == kBarBase && bytes <= 0x40000 ? space_ : nullptr;
  }
  uint64_t last_physical = 0, last_bytes = 0;

 private:
  driver::IRegisterSpace* space_;
};

struct Rig {
  Rig(uint16_t device, bool apu, uint8_t revision = 0) : gpu(apu), spaces(&gpu) {
    pci.info.device_id = device;
    pci.revision = revision;
    pci.subsystem = 0x0B361458;
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.pci_device = pci.info;
    gpu.poke(reg::kConfigMemsize, 8192);                 // 8 GiB
    gpu.poke(reg::kPcieEfuse4, 0x10000000);              // rev_id 1
    gpu.poke(reg::kMcSeqMisc0, 0x50000000);              // GDDR5
    gpu.poke(kMcSeqMisc0Fiji, 0x60000000);               // HBM
    gpu.poke(reg::kMcArbRamcfg, 1u << 8);                // 64-bit channels
    gpu.poke(reg::kMcSharedChmap, 3u << 12);             // 8 channels
    gpu.poke(reg::kMcVmFbLocation, 0x00FF00F4);
    gpu.set_smc(kApuRevisionSmcAddress, 2u << 9);        // APU rev_id 2
    gpu.set_smc(0xC0300014, 61u << 9);                   // CTF_TEMP 61 C
  }
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  fakepolaris::TestAllocator allocator;
  FakePci pci;
  Spaces spaces;
  driver::DriverBindContext context;
};

// The probe-level device: identification only, the engines left as the firmware set them up (AmdPolarisDeviceTest covers the engines).
UniquePointer<driver::IDriverInstance> probe_only(UniquePointer<driver::IDriverInstance> instance) {
  if (instance) {
    DeviceOptions options;
    options.engines = false;
    static_cast<AmdPolarisDevice*>(instance.get())->set_options(options);
  }
  return instance;
}

void test_description() {
  driver::DriverRegistry registry;
  register_amd_polaris(registry);
  CHECK_EQ(registry.count(), 1);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(strcmp(d->name, "amd-polaris") == 0);
  CHECK(d->kind == driver::DriverKind::Gpu);
  CHECK_EQ(d->pci.size(), tables::kPciIdCount);
  CHECK(d->create == &create_amd_polaris);
  for (uint32_t i = 0; i < tables::kPciIdCount; ++i) {
    PciDeviceInfo info{{0, 0, 0}, 0x1002, tables::kPciIds[i].device, 0x03, 0x80, 0};
    CHECK(d->pci[i].matches(info));
    info.class_code = 0x04;
    CHECK(!d->pci[i].matches(info));
  }
  PciDeviceInfo nvidia{{0, 0, 0}, 0x10DE, 0x67DF, 0x03, 0x00, 0};
  PciDeviceInfo tahiti{{0, 0, 0}, 0x1002, 0x6798, 0x03, 0x00, 0};
  bool any = false;
  for (const driver::PciMatch& m : d->pci) any |= m.matches(nvidia) | m.matches(tahiti);
  CHECK(!any);
}

void test_factory_refusals() {
  Rig rig(0x67DF, false);
  driver::DriverBindContext context = rig.context;
  context.services.allocator = nullptr;
  CHECK(!create_amd_polaris(context));
  context = rig.context;
  context.services.time = nullptr;
  CHECK(!create_amd_polaris(context));
  context = rig.context;
  context.services.pci = nullptr;
  CHECK(!create_amd_polaris(context));
  context = rig.context;
  context.pci_device.device_id = 0x6798;   // Tahiti: not ours
  CHECK(!create_amd_polaris(context));
  context = rig.context;
  rig.allocator.fail_at = 0;
  CHECK(!create_amd_polaris(context));
}

void test_start_discrete() {
  Rig rig(0x67DF, false, 0xE7);
  UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
  CHECK(static_cast<bool>(instance));
  if (!instance) return;
  CHECK(strcmp(instance->status(), "not started") == 0);
  CHECK(instance->probe() == nullptr);
  CHECK(instance->start());
  CHECK_EQ(rig.spaces.last_physical, kBarBase);
  CHECK_EQ(rig.spaces.last_bytes, kRegisterWindowBytes);
  CHECK(strcmp(instance->name(), "AMD Polaris 10 (Ellesmere)") == 0);
  CHECK(strcmp(instance->status(), "identified") == 0);
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr);
  if (!probe) return;
  CHECK_EQ(probe->vram_bytes(), uint64_t{8192} << 20);
  CHECK_EQ(probe->temperature_millicelsius(), 61000);
  AmdPolarisDevice* device = static_cast<AmdPolarisDevice*>(probe);
  const DeviceFacts& facts = device->facts();
  CHECK(facts.identity.chip == Chip::Polaris10);
  CHECK_EQ(facts.identity.subsystem_vendor, 0x1458);
  CHECK_EQ(facts.identity.subsystem_device, 0x0B36);
  CHECK_EQ(facts.rev_id, 1);
  CHECK_EQ(facts.external_revision, 0x51);
  CHECK(facts.variants.p20);
  CHECK(!facts.variants.p22);
  CHECK(facts.vram_type == VramType::Gddr5);
  CHECK_EQ(facts.vram_width_bits, 512);
  CHECK_EQ(facts.fb.base, uint64_t{0xF4} << 24);
  // The probe only reads: nothing written but index registers of the SMC pair.
  for (const FakeAmdPolarisGpu::Write& w : rig.gpu.writes()) CHECK(w.index == reg::kSmcIndIndex11);
  CHECK(instance->suspend());
  CHECK(instance->resume());
  rig.gpu.set_dead(true);
  CHECK(!instance->resume());
  CHECK(strcmp(instance->status(), "not answering") == 0);
  rig.gpu.set_dead(false);
  CHECK(instance->resume());
  instance->stop();
  CHECK(strcmp(instance->status(), "stopped") == 0);
  CHECK(instance->probe() == nullptr);
  CHECK(!instance->resume());
}

void test_start_67ff_and_fiji() {
  Rig rig(0x67FF, false, 0xF3);
  UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
  CHECK(instance && instance->start());
  if (!instance) return;
  CHECK(strcmp(instance->name(), "AMD Polaris 10 (Ellesmere)") == 0);
  instance->stop();
  Rig fiji(0x7300, false);
  UniquePointer<driver::IDriverInstance> f = probe_only(create_amd_polaris(fiji.context));
  CHECK(f && f->start());
  if (!f) return;
  const DeviceFacts& facts = static_cast<AmdPolarisDevice*>(f->probe())->facts();
  CHECK(facts.vram_type == VramType::Hbm);   // read from 0xA71 on Fiji
  CHECK_EQ(facts.external_revision, 0x3D);
  f->stop();
}

void test_start_apu() {
  Rig rig(0x98E4, true);
  UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
  CHECK(instance && instance->start());
  if (!instance) return;
  CHECK(strcmp(instance->name(), "AMD Stoney Ridge") == 0);
  const DeviceFacts& facts = static_cast<AmdPolarisDevice*>(instance->probe())->facts();
  CHECK_EQ(facts.rev_id, 2);
  CHECK_EQ(facts.external_revision, 0x63);
  CHECK(facts.vram_type == VramType::Unknown);
  CHECK_EQ(instance->probe()->temperature_millicelsius(), -1);
  CHECK(!rig.gpu.writes_to(reg::kMp0pubIndIndex).empty());
  instance->stop();
}

void test_start_failures() {
  {
    Rig rig(0x67DF, false);
    rig.pci.bar_base = 0;
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no register BAR") == 0);
  }
  {
    Rig rig(0x67DF, false);
    rig.pci.bar_index = 2;   // BAR 5 empty, BAR 2 holds something: not the registers
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    CHECK(instance && !instance->start());
  }
  {
    Rig rig(0x67DF, false);
    rig.pci.bar_base = kBarBase + 0x100000;   // the source has no window there
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "cannot map the registers") == 0);
  }
  {
    Rig rig(0x67DF, false);
    rig.gpu.set_dead(true);
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "not answering") == 0);
    if (instance) CHECK(instance->probe() == nullptr);
  }
  {
    Rig rig(0x67DF, false);
    rig.gpu.poke(reg::kConfigMemsize, 0xFFFFFFFF);   // in reset
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    CHECK(instance && !instance->start());
  }
  {
    Rig rig(0x67DF, false);
    UniquePointer<driver::IDriverInstance> instance = probe_only(create_amd_polaris(rig.context));
    rig.allocator.fail_at = rig.allocator.count;   // the access object cannot be allocated
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "out of memory") == 0);
    rig.allocator.fail_at = -1;
    if (instance) CHECK(instance->start());
    if (instance) instance->stop();
  }
  {
    Rig rig(0x67DF, false);
    driver::DriverBindContext context = rig.context;
    context.services.allocator = nullptr;
    AmdPolarisDevice device(context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "missing services") == 0);
  }
  {
    Rig rig(0x67DF, false);
    driver::DriverBindContext context = rig.context;
    context.pci_device.device_id = 0x1234;
    AmdPolarisDevice device(context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "not a GFX8 device") == 0);
  }
  {
    // With the engines (the default) a machine without a firmware source is left alone.
    Rig rig(0x67DF, false);
    UniquePointer<driver::IDriverInstance> instance = create_amd_polaris(rig.context);
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no firmware source") == 0);
    if (instance) CHECK(instance->probe() == nullptr);
  }
  CHECK_EQ(smu7_temperature_millicelsius(0x3FE00), 511000);
  CHECK_EQ(smu7_temperature_millicelsius(0x1FF), 0);
}

}  // namespace

int main() {
  test_description();
  test_factory_refusals();
  test_start_discrete();
  test_start_67ff_and_fiji();
  test_start_apu();
  test_start_failures();
  if (g_failed) {
    printf("AmdPolarisRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisRegistrationTest: all passed\n");
  return 0;
}
