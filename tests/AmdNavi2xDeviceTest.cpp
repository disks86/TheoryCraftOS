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

// Host test of the AmdNavi2x registration and the probe instance (docs/Hardware/DriverArchitecture.md; Navi2x.md sections 1, 4): the
// description (one pattern per listed and per seen device ID, display class), the factory's refusals, identify() on a Navi 21 and a
// Raphael through the registry's register-space source with the discovery table read from VRAM, and the failure paths: no services, no
// BAR, an unmapped BAR, every allocation failing in turn, no discovery table, a GC 10.1 table, a dead device at start and at resume.
#include <stdio.h>
#include <string.h>
#include "FakeAmdNavi2xGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDevice.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace navi2xtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

class NoFirmware final : public driver::IFirmwareSource {
 public:
  bool read(StringView, ByteBuffer&) override { return false; }
};

struct Rig {
  explicit Rig(Kind kind, uint16_t device, uint8_t revision = 0xC3) : gpu(kind), spaces(&gpu.dev.bar) {
    pci.info.device_id = device;
    pci.revision = revision;
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.pci_device = pci.info;
  }
  FakeNavi2xGpu gpu;
  drivertest::FakeDriverTime time;
  CountingAllocator allocator;
  FakePci pci;
  Spaces spaces;
  driver::DriverBindContext context;
};

void test_description() {
  driver::DriverRegistry registry;
  register_amd_navi2x(registry);
  CHECK_EQ(registry.count(), 1);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(strcmp(d->name, "amd-navi2x") == 0);
  CHECK(d->kind == driver::DriverKind::Gpu);
  CHECK_EQ(d->pci.size(), kPciIdCount + kSeenPciIdCount);
  CHECK(d->create == &create_amd_navi2x);
  CHECK_EQ(d->priority, 1);
  auto matched = [&](uint16_t vendor, uint16_t device, uint8_t class_code, uint8_t subclass) {
    PciDeviceInfo info{{0, 0, 0}, vendor, device, class_code, subclass, 0};
    bool any = false;
    for (const driver::PciMatch& m : d->pci) any |= m.matches(info);
    return any;
  };
  for (uint32_t i = 0; i < kPciIdCount; ++i) {
    CHECK(matched(0x1002, kPciIds[i].device, 0x03, 0x00));
    CHECK(matched(0x1002, kPciIds[i].device, 0x03, 0x80));
    CHECK(!matched(0x1002, kPciIds[i].device, 0x04, 0x00));
  }
  CHECK(matched(0x1002, 0x163F, 0x03, 0x00));   // Van Gogh, seen in practice
  CHECK(!matched(0x10DE, 0x73BF, 0x03, 0x00));
  CHECK(!matched(0x1002, 0x7310, 0x03, 0x00));  // Navi 10
}

void test_factory_refusals() {
  Rig rig(Kind::kNavi21, 0x73BF);
  driver::DriverBindContext c = rig.context;
  c.services.time = nullptr;
  CHECK(!create_amd_navi2x(c));
  c = rig.context;
  c.pci_device.device_id = 0x7310;
  CHECK(!create_amd_navi2x(c));
  c = rig.context;
  c.pci_device.vendor_id = 0x10DE;
  CHECK(!create_amd_navi2x(c));
  CHECK(create_amd_navi2x(rig.context));
}

void test_start_navi21() {
  Rig rig(Kind::kNavi21, 0x73BF);
  AmdNavi2xDevice device(rig.context);
  CHECK(device.probe() == nullptr);
  CHECK(device.identify());
  CHECK(strcmp(device.status(), "identified") == 0);
  CHECK(strcmp(device.name(), "AMD Navi 21 (RDNA 2)") == 0);
  CHECK(device.probe() == nullptr);   // identified, not started
  CHECK_EQ(rig.spaces.last_bytes, kRegisterWindowBytes);
  const DeviceFacts& f = device.facts();
  CHECK(f.identity.chip == Chip::kNavi21);
  CHECK_EQ(f.identity.sdma_instances, 4);
  CHECK_EQ(f.identity.vcn_instances, 2);
  CHECK_EQ(f.identity.display_pipes, 6);
  CHECK_EQ(f.pci_revision, 0xC3);
  CHECK_EQ(f.strap_revision, 1);
  CHECK_EQ(f.external_revision, 0x29);   // the RX 6800 capture of 1.1
  CHECK(f.product && strcmp(f.product, "AMD Radeon RX 6800") == 0);
  CHECK_EQ(device.vram_bytes(), 16ull << 30);
  CHECK_EQ(device.temperature_millicelsius(), -1);   // no engines: no SMU to ask
  CHECK(!device.suspend() && !device.resume());     // nothing started
  // start(): identification again, then the firmware source, then the windows; each refusal leaves nothing behind.
  CHECK(!device.start());
  CHECK(strcmp(device.status(), "no firmware source") == 0);
  CHECK(device.probe() == nullptr && device.mmio() == nullptr && device.engines() == nullptr);
  NoFirmware none;
  rig.context.services.firmware = &none;
  AmdNavi2xDevice device2(rig.context);
  CHECK(!device2.start());
  CHECK(strcmp(device2.status(), "no frame-buffer BAR") == 0);   // the fake bus has only BAR 5
  CHECK(device2.probe() == nullptr && device2.mmio() == nullptr && device2.vram_cpu().empty());
  device2.stop();
  CHECK(strcmp(device2.status(), "stopped") == 0);
  // A device that stops answering is found out by identification.
  AmdNavi2xDevice device3(rig.context);
  rig.gpu.dev.bar.set_dead(true);
  CHECK(!device3.identify());
  CHECK(strcmp(device3.status(), "not answering") == 0);
  CHECK(device3.probe() == nullptr);
}

void test_start_raphael() {
  Rig rig(Kind::kRaphael, 0x164E, 0xC1);
  rig.gpu.dev.bar.poke(0x0378C, 512);   // a 512 MiB carve-out: the table was placed for 16 GiB, so put it again
  rig.gpu.dev.put_vram((512ull << 20) - hardware::amd_core::kDiscoveryTailBytes, discovery_binary(Kind::kRaphael));
  AmdNavi2xDevice device(rig.context);
  CHECK(device.identify());
  const DeviceFacts& f = device.facts();
  CHECK(f.identity.chip == Chip::kRaphael);
  CHECK(f.identity.reset == ResetMethod::kMode2);
  CHECK(f.identity.nbio_sequences == NbioSequences::kNbio72);
  CHECK_EQ(f.strap_revision, 1);          // at the "YC" strap location of NBIO 7.5.0
  CHECK_EQ(f.external_revision, 0x02);    // the Raphael capture of 1.1
  CHECK_EQ(device.vram_bytes(), 512ull << 20);
  CHECK(strcmp(device.name(), "AMD Raphael (RDNA 2)") == 0);
}

void test_failures() {
  {
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.context.services.pci = nullptr;
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "missing services") == 0);
  }
  {
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.pci.bar_base = 0;
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "no register BAR") == 0);
  }
  {
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.pci.bar_base = 0xE0000000;   // no window there, and no mapper
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "cannot map the registers") == 0);
  }
  for (int64_t n = 0; n < 4; ++n) {   // each of the allocations of start() failing in turn
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.allocator.fail_at = n;
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(device.probe() == nullptr);
  }
  {
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.gpu.dev.bar.set_dead(true);
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "not answering") == 0);
  }
  {
    Rig rig(Kind::kNavi21, 0x73BF);
    rig.gpu.dev.vram.clear();   // no table
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "no IP discovery table") == 0);
  }
  {
    Rig rig(Kind::kNavi10, 0x73BF);   // a listed ID whose table says GC 10.1: the table wins
    AmdNavi2xDevice device(rig.context);
    CHECK(!device.identify());
    CHECK(strcmp(device.status(), "not a GC 10.3 chip") == 0);
  }
}

}  // namespace

int main() {
  test_description();
  test_factory_refusals();
  test_start_navi21();
  test_start_raphael();
  test_failures();
  if (g_failed) {
    printf("AmdNavi2xDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xDeviceTest: all passed\n");
  return 0;
}
