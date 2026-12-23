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

// Host test of the AmdGfx9 registration and the probe instance (docs/Hardware/DriverArchitecture.md, Vega.md 1.1, 1.2, 4.1, 5.3,
// 7.1a, 7.2): the description (one pattern per device ID, display class), the factory's refusals, start() on a Vega 10, a Raven that the
// strap turns into a Raven2, a Vega 20 and an Aldebaran (strap at their own NBIO index), and the failure paths: no services, no BAR, an
// unmapped BAR, every allocation failing in turn, a dead device at start and at resume.
#include <stdio.h>
#include <string.h>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Device.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBase = 0xFE000000;

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake amdgfx9 pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (offset == 0x08) return 0x03800000u | revision;
    if (offset == 0x2C) return subsystem;
    return 0;
  }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t index) const override { return index == 5 ? bar_base : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  PciDeviceInfo info{{3, 0, 0}, 0x1002, 0, 0x03, 0x00, 0x00};
  uint8_t revision = 0;
  uint32_t subsystem = 0;
  uint64_t bar_base = kBarBase;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  explicit Spaces(driver::IRegisterSpace* space) : space_(space) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    last_bytes = bytes;
    return physical == kBarBase && bytes <= amdgfx9test::kBarBytes ? space_ : nullptr;
  }
  uint64_t last_bytes = 0;

 private:
  driver::IRegisterSpace* space_;
};

constexpr uint64_t nbio2_byte(uint32_t index) { return 4ull * (0x0D20 + index); }

struct Rig {
  Rig(uint16_t device, uint32_t strap_index, uint8_t rev_id) : spaces(&gpu.bar) {
    pci.info.device_id = device;
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.pci_device = pci.info;
    gpu.bar.poke(nbio2_byte(strap_index), uint32_t{rev_id} << 24 | device);
    gpu.bar.poke(nbio2_byte(0xC3), 8192);   // 8 GiB
  }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  amdgfx9test::TestAllocator allocator;
  FakePci pci;
  Spaces spaces;
  driver::DriverBindContext context;
};

void test_description() {
  driver::DriverRegistry registry;
  register_amd_gfx9(registry);
  CHECK_EQ(registry.count(), 1);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(strcmp(d->name, "amd-gfx9") == 0);
  CHECK(d->kind == driver::DriverKind::Gpu);
  CHECK_EQ(d->pci.size(), 41);
  CHECK(d->create == &create_amd_gfx9);
  CHECK_EQ(d->priority, 1);
  for (uint32_t i = 0; i < d->pci.size(); ++i) {
    PciDeviceInfo info{{0, 0, 0}, 0x1002, kPciDeviceIds[i], 0x03, 0x80, 0};
    CHECK(d->pci[i].matches(info));
    info.subclass = 0x00;
    CHECK(d->pci[i].matches(info));
    info.class_code = 0x04;
    CHECK(!d->pci[i].matches(info));
  }
}

void test_factory() {
  Rig rig(0x6860, 0x0F, 0);
  CHECK(create_amd_gfx9(rig.context));
  driver::DriverBindContext other = rig.context;
  other.pci_device.device_id = 0x6865;   // not in 1.1
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.pci_device.vendor_id = 0x10DE;
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.services.pci = nullptr;
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.services.allocator = nullptr;
  CHECK(!create_amd_gfx9(other));
}

void test_start_vega10() {
  Rig rig(0x687F, 0x0F, 1);
  rig.pci.revision = 0xC1;
  rig.pci.subsystem = 0x0B361002;
  AmdGfx9Device device(rig.context);
  CHECK(device.probe() == nullptr);
  CHECK(device.start());
  CHECK(strcmp(device.status(), "identified") == 0);
  CHECK(strcmp(device.name(), "AMD Vega 10 (GFX9)") == 0);
  CHECK(device.probe() == &device);
  CHECK(device.facts().identity.chip == Chip::kVega10);
  CHECK_EQ(device.facts().identity.pci_revision, 0xC1);
  CHECK_EQ(device.facts().identity.subsystem_vendor, 0x1002);
  CHECK_EQ(device.facts().identity.subsystem_device, 0x0B36);
  CHECK(vega10_acg(device.facts().identity));
  CHECK_EQ(device.facts().external_revision, 0x01);
  CHECK_EQ(device.facts().gb_addr_config, 0x2A114042u);
  CHECK_EQ(device.vram_bytes(), 8192ull << 20);
  CHECK_EQ(device.temperature_millicelsius(), -1);
  CHECK_EQ(rig.spaces.last_bytes, kRegisterBarBytes);
  CHECK(device.gc() != nullptr);
  // The probe writes nothing.
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  CHECK(device.suspend());
  CHECK(device.resume());
  device.stop();
  CHECK(strcmp(device.status(), "stopped") == 0);
  CHECK(device.probe() == nullptr);
  CHECK(!device.resume());
}

void test_start_others() {
  {
    Rig rig(0x15DD, 0x0F, 8);   // a Raven device ID with strap revision 8: Raven2
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kRaven2);
    CHECK_EQ(device.facts().external_revision, 0x81);
    CHECK_EQ(device.facts().gb_addr_config, 0x26013041u);
    CHECK(strcmp(device.name(), "AMD Raven2 (GFX9)") == 0);
  }
  {
    Rig rig(0x66AF, 0x11, 2);
    rig.gpu.bar.poke(amdgfx9test::gc_byte(reg::gc::kGbAddrConfig), 0x04080000);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kVega20);
    CHECK_EQ(device.facts().external_revision, 0x2A);
    CHECK_EQ(device.facts().gb_addr_config, 0x26094042u);
  }
  {
    Rig rig(0x740C, 0x15, 1);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kAldebaran);
    CHECK_EQ(device.facts().external_revision, 0x3D);
    CHECK_EQ(device.facts().identity.rev_id, 1);
  }
}

void test_failures() {
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.context.services.time = nullptr;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "missing services") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.pci.bar_base = 0;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "no register BAR") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.pci.bar_base = 0xC0000000;   // nothing lends that window and there is no mapper
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "cannot map the registers") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.context.pci_device.device_id = 0x6865;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "not a GFX9 device") == 0);
  }
  for (int64_t fail = 0; fail < 2; ++fail) {
    Rig rig(0x6860, 0x0F, 0);
    rig.allocator.fail_at = fail;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "out of memory") == 0);
    CHECK(device.probe() == nullptr);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.gpu.bar.set_dead(true);
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "not answering") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    rig.gpu.bar.set_dead(true);
    CHECK(!device.resume());
    CHECK(strcmp(device.status(), "not answering") == 0);
    rig.gpu.bar.set_dead(false);
    CHECK(device.resume());
    CHECK(strcmp(device.status(), "identified") == 0);
  }
}

}  // namespace

int main() {
  test_description();
  test_factory();
  test_start_vega10();
  test_start_others();
  test_failures();
  if (g_failed) {
    printf("AmdGfx9RegistrationTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9RegistrationTest: all passed\n");
  return 0;
}
