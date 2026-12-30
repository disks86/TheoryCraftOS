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

// The registration and the probe instance of the R600/R700 unit (docs/Hardware/AMD/R600R700.md 1.2, 1.3, 4, 9.1, 15.6;
// DriverArchitecture.md 3.14, 4.1): every device id of the PciIds companion matches (VGA and "other display" functions), nothing else
// does; DriverHost binds a function through the registry with the register model lent for BAR 2; the probe reads the chip, the bus
// (AGP, PCI Express), the memory and the temperature, and writes neither configuration space nor registers; suspend and resume,
// a card that stops answering, and the failures before the device (no BAR, no services, dead registers, no memory, every allocation).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAmdR600Pci.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_r600;
namespace driver = hardware::driver;
using drivertest::DmaArena;
using drivertest::FakeAmdR600Pci;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMmioBase = 0xFE00'0000ull;
constexpr uint64_t kVramBytes = 256ull << 20;

// One card: configuration space, the register model of BAR 2 with the probe's registers, the time source and the allocator.
struct Card {
  explicit Card(uint16_t device, uint8_t subclass = 0x00) : pci(device, subclass) {
    pci.set_bar(AmdR600Chip::kRegisterBar, kMmioBase);
    pci.set_bar(AmdR600Chip::kFramebufferBar, 0xC000'0000ull);
    pci.lend(kMmioBase, &bar);
    bar.poke(r6::kGrbmStatus, 0x00003028u);
    bar.poke(r6::kConfigMemsize, kVramBytes);
    bar.poke(r6::kRamcfg, 1u << 7);          // 64-bit channels (R6xx)
    bar.poke(r7::kMcArbRamcfg, 1u << 8);     // 64-bit channels (R7xx)
    bar.poke(r6::kChmap, 1u << 12);          // two channels
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.time = &time;
    s.pci = &pci;
    s.register_spaces = &pci;
    return s;
  }
  FakeAmdR600Pci pci;
  RegisterModel bar{"bar2", 0x10000};
  FakeDriverTime time;
  DmaArena arena;
};

hardware::PciDeviceInfo info(uint16_t vendor, uint16_t device, uint8_t class_code = 0x03, uint8_t subclass = 0x00) {
  return {{1, 0, 0}, vendor, device, class_code, subclass, 0x00};
}

void test_patterns() {
  driver::DriverRegistry registry;
  register_amd_r600(registry);
  uint32_t rows = 0;
  for (uint32_t i = 0; i < AmdR600Chip::row_count(); ++i) {
    AmdR600DeviceRow row;
    CHECK(AmdR600Chip::row_at(i, &row));
    for (uint8_t subclass : {uint8_t{0x00}, uint8_t{0x80}}) {
      const driver::DriverRegistry::Match m = registry.match_pci(info(0x1002, row.device, 0x03, subclass));
      CHECK(m && strcmp(m.description->name, "amd-r600") == 0 && m.match_index == i);
    }
    CHECK(!registry.match_pci(info(0x1002, row.device, 0x04)));   // a multimedia function (the HDMI audio of the card) is not ours
    CHECK(!registry.match_pci(info(0x10DE, row.device)));
    ++rows;
  }
  CHECK(rows == 132);
  // Neighbours of the table: R500 (0x7100), Evergreen (0x6898), SI (0x6798), the unlisted rv770ce id (0x994E, 1.2).
  for (uint16_t other : {uint16_t{0x7100}, uint16_t{0x6898}, uint16_t{0x6798}, uint16_t{0x994E}, uint16_t{0x0000}, uint16_t{0xFFFF}}) {
    CHECK(!registry.match_pci(info(0x1002, other)));
  }
}

void test_probe(uint16_t device, Family family, bool igp) {
  Card card(device);
  if (family >= Family::RV770) {
    card.bar.poke(r7::kCgMultThermalStatus, uint32_t{120} << 16);   // 60 degrees (half degrees, 15.6)
  } else {
    card.bar.poke(r6::kCgThermalStatus, 55u);
  }
  driver::DriverRegistry registry;
  register_amd_r600(registry);
  driver::DriverHost host(registry, card.services());
  driver::IDriverInstance* instance = host.bind_pci(card.pci.info());
  CHECK(instance != nullptr);
  if (!instance) return;
  // The host tests lend the registers but map no frame buffer: the probe runs, the display does not (AmdR600AtomTest and
  // AmdR600KmsTest drive the display stack itself).
  CHECK(strcmp(instance->status(), "identified; no display: no frame buffer mapping") == 0 && host.count() == 1);
  hardware::IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr && instance->display() == nullptr && instance->graphics_device() == nullptr);
  if (!probe) return;
  AmdR600DeviceRow row;
  CHECK(AmdR600Chip::find_row(device, &row));
  CHECK(strstr(instance->name(), row.product) != nullptr && strstr(instance->name(), "AMD ") == instance->name());
  CHECK(probe->vram_bytes() == kVramBytes);
  const int32_t t = probe->temperature_millicelsius();
  if (family == Family::R600) {
    CHECK(t == -1);
  } else if (family >= Family::RV770) {
    CHECK(t == 60000);
  } else {
    CHECK(t == 55000);
  }
  // A probe only reads (GpuProbe.hpp): nothing written to the card's registers or its configuration space.
  if (!igp) CHECK(card.bar.writes().empty());
  CHECK(card.pci.config_writes() == 0 && card.pci.foreign_accesses() == 0);
  // Suspend and resume; a card that stopped answering after the wake is dropped by the host.
  CHECK(host.suspend_all() == 1 && host.resume_all() == 1 && host.count() == 1);
  card.bar.set_dead(true);
  CHECK(host.suspend_all() == 1 && host.resume_all() == 0 && host.instance(0) == nullptr);   // the slot stays, empty
}

void test_bus_kind() {
  {  // An AGP board (an HD 3850 AGP shares its id with the PCIe card: 1.3 tells them apart by the capability).
    Card card(0x9505);
    card.pci.add_capability(0x01, 0x50);
    card.pci.add_capability(kPciCapabilityAgp, 0x58);
    driver::DriverBindContext context;
    context.services = card.services();
    context.pci_device = card.pci.info();
    AmdR600Device device(context);
    CHECK(device.start());
    CHECK(device.chip().agp() && !device.chip().pcie() && device.chip().dma_address_bits() == 32);
    CHECK(device.chip().radeon().subsystem_vendor() == 0x1043 && device.chip().radeon().subsystem_device() == 0x0B00);
    device.stop();
    CHECK(strcmp(device.status(), "stopped") == 0 && device.probe() == nullptr);
  }
  {  // PCI Express.
    Card card(0x9440);
    card.pci.add_capability(0x01, 0x50);
    card.pci.add_capability(kPciCapabilityPciExpress, 0x58);
    driver::DriverBindContext context;
    context.services = card.services();
    context.pci_device = card.pci.info();
    AmdR600Device device(context);
    CHECK(device.start());
    CHECK(!device.chip().agp() && device.chip().pcie() && device.chip().dma_address_bits() == 40 && device.chip().r7xx());
    CHECK(device.memory().channels == 2 && device.memory().channel_bits == 64);
    device.stop();
  }
}

void test_failures() {
  driver::DriverRegistry registry;
  register_amd_r600(registry);
  {  // No register BAR.
    Card card(0x9400);
    card.pci.set_bar(AmdR600Chip::kRegisterBar, 0);
    driver::DriverHost host(registry, card.services());
    CHECK(host.bind_pci(card.pci.info()) == nullptr && host.count() == 0);
  }
  {  // The window is neither lent nor mappable (no mapper).
    Card card(0x9400);
    card.pci.lend(kMmioBase, nullptr);
    driver::DriverHost host(registry, card.services());
    CHECK(host.bind_pci(card.pci.info()) == nullptr && card.pci.opens() == 1);
  }
  {  // A card that answers all-ones, and one that reports no memory.
    Card dead(0x9400);
    dead.bar.set_dead(true);
    driver::DriverHost host(registry, dead.services());
    CHECK(host.bind_pci(dead.pci.info()) == nullptr);
    Card empty(0x9400);
    empty.bar.poke(r6::kConfigMemsize, 0);
    driver::DriverHost host2(registry, empty.services());
    CHECK(host2.bind_pci(empty.pci.info()) == nullptr);
  }
  {  // Missing services: the factory builds nothing.
    Card card(0x9400);
    for (int missing = 0; missing < 3; ++missing) {
      driver::DriverBindContext context;
      context.services = card.services();
      if (missing == 0) context.services.allocator = nullptr;
      if (missing == 1) context.services.time = nullptr;
      if (missing == 2) context.services.pci = nullptr;
      context.pci_device = card.pci.info();
      CHECK(!create_amd_r600(context));
    }
    driver::DriverBindContext context;
    context.services = card.services();
    context.pci_device = info(0x1002, 0x6798);
    CHECK(!create_amd_r600(context));   // not one of ours
    // start() on an instance built around the factory: an id outside the table, and a non-AMD vendor.
    AmdR600Device other(context);
    CHECK(!other.start() && other.probe() == nullptr && strcmp(other.status(), "not an R600/R700 device") == 0);
    context.pci_device = info(0x10DE, 0x9400);
    AmdR600Device foreign(context);
    CHECK(!foreign.start() && strcmp(foreign.status(), "not an AMD device") == 0);
    CHECK(!foreign.resume() && foreign.temperature_millicelsius() == -1);
  }
  // Allocation failure at every index: nothing bound, nothing leaked, then success.
  bool bound = false;
  for (uint32_t n = 0; n < 16 && !bound; ++n) {
    Card card(0x9501);
    const uint64_t heap = card.arena.live_heap_allocations();
    {
      driver::DriverHost host(registry, card.services());
      card.arena.fail_after(n);
      driver::IDriverInstance* instance = host.bind_pci(card.pci.info());
      card.arena.fail_after(~0u);
      bound = instance != nullptr;
      CHECK(bound == (host.count() == 1));
      host.stop_all();
    }
    CHECK(card.arena.live_heap_allocations() == heap);
  }
  CHECK(bound);
}

}  // namespace

int main() {
  test_patterns();
  test_probe(0x9400, Family::R600, false);    // HD 2900 XT: no temperature read-out
  test_probe(0x9501, Family::RV670, false);
  test_probe(0x94C3, Family::RV610, false);
  test_probe(0x9612, Family::RS780, true);
  test_probe(0x9440, Family::RV770, false);
  test_probe(0x9490, Family::RV730, false);
  test_probe(0x954F, Family::RV710, false);
  test_probe(0x94B3, Family::RV740, false);
  test_bus_kind();
  test_failures();
  if (g_failed) {
    printf("AmdR600RegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600RegistrationTest: all passed\n");
  return 0;
}
