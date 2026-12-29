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

// The registration and the instance of the R300 unit (DriverArchitecture.md 3.14, 4.1; docs/Hardware/AMD/R300.md 1.2, 4, 7.1): every
// device ID of the PciIds companion matches and nothing else does; DriverHost binds a board through the registry with BAR 2 lent and
// the aperture and ROM window mapped, and the instance starts the whole device (BIOS from the expansion ROM, microcode from the
// firmware folder); the probe answers; suspend and resume through the host; the failures before the device (missing services, no
// BARs, a window that cannot be mapped, no firmware, a dead card); the BAR size probe puts every register back; the expansion-ROM
// reader and its image-chain parser, with every truncation and single-bit flip of a ROM header.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdR300Board.hpp"
#include "FakeAmdRadeonBios.hpp"
#include "FakeAmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Instance.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

PciDeviceInfo info(uint16_t vendor, uint16_t device, uint8_t class_code = 0x03, uint8_t subclass = 0x00) {
  return {{1, 0, 0}, vendor, device, class_code, subclass, 0x00};
}

FakeAmdR300Board::Config config(uint16_t device, bool pcie) {
  FakeAmdR300Board::Config c;
  c.device = device;
  c.pcie = pcie;
  c.rom = finish_rom(CombiosRomBuilder().image, device);
  return c;
}

void test_patterns() {
  driver::DriverRegistry registry;
  register_amd_r300(registry);
  uint32_t rows = 0;
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    DeviceRecord record;
    CHECK(device_at(i, &record));
    for (uint8_t subclass : {uint8_t{0x00}, uint8_t{0x80}}) {
      const driver::DriverRegistry::Match m = registry.match_pci(info(0x1002, record.device, 0x03, subclass));
      CHECK(m && strcmp(m.description->name, "amd-r300") == 0 && m.match_index == i);
    }
    CHECK(!registry.match_pci(info(0x1002, record.device, 0x04)));   // a multimedia function
    CHECK(!registry.match_pci(info(0x10DE, record.device)));
    ++rows;
  }
  CHECK(rows == 205);
  // Neighbours: R200 (0x5960 RV280), R600 (0x9400), Evergreen (0x6898).
  for (uint16_t other : {uint16_t{0x5960}, uint16_t{0x9400}, uint16_t{0x6898}, uint16_t{0x0000}, uint16_t{0xFFFF}}) {
    CHECK(!registry.match_pci(info(0x1002, other)));
  }
  // Registering twice keeps one table.
  register_amd_r300(registry);
  CHECK(registry.count() == 2 && registry.at(1)->pci.size() == 205);
}

// The unit's factory, remembering the instance it built so the board can follow the device's GART while the host starts it.
AmdR300Instance* g_built = nullptr;
UniquePointer<driver::IDriverInstance> remembering_factory(const driver::DriverBindContext& context) {
  UniquePointer<driver::IDriverInstance> instance = create_amd_r300(context);
  g_built = static_cast<AmdR300Instance*>(instance.get());
  return instance;
}

// The unit's own description with the remembering factory.
void register_remembering(driver::DriverRegistry& registry) {
  driver::DriverRegistry unit;
  register_amd_r300(unit);
  driver::DriverDescription description = *unit.at(0);
  CHECK(description.create == &create_amd_r300);
  description.create = &remembering_factory;
  CHECK(registry.add(description));
}

void test_bind_and_run() {
  for (uint16_t device : {uint16_t{0x4E44}, uint16_t{0x5B60}}) {
    FakeAmdR300Board board(config(device, device == 0x5B60));
    board.resolve_with([] { return g_built ? g_built->device() : nullptr; });
    driver::DriverRegistry registry;
    register_remembering(registry);
    driver::DriverHost host(registry, board.services());
    const uint32_t command = board.pci.dword(0x04);
    driver::IDriverInstance* instance = host.bind_pci(board.info());
    CHECK(instance != nullptr);
    if (!instance) continue;
    AmdR300Instance* r300 = static_cast<AmdR300Instance*>(instance);
    CHECK(r300 == g_built);
    CHECK(strcmp(instance->status(), "running") == 0 && host.count() == 1);
    CHECK(strstr(instance->name(), "ATI ") == instance->name() && strstr(instance->name(), r300->chip().name()) != nullptr);
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr && instance->display() == nullptr);
#if defined(AMD_R300_GRAPHICS_DEVICE)
    // The 3D device over the card's GTT buffers, indirect buffers and fences: a cleared pass runs on the fake CP.
    graphics::IGraphicsDevice* gd = instance->graphics_device();
    CHECK(gd != nullptr && gd == instance->graphics_device());
    if (gd) {
      graphics::ImageDesc desc;
      desc.extent = {16, 16};
      graphics::IImage* image = gd->create_image(desc);
      graphics::ICommandBuffer* commands = gd->create_command_buffer();
      CHECK(image != nullptr && commands != nullptr);
      if (image && commands) {
        graphics::RenderPassBegin pass;
        pass.color = image;
        commands->begin();
        commands->begin_render_pass(pass);
        commands->end_render_pass();
        CHECK(gd->submit(commands));
        CHECK(!gd->present(image));   // nothing connected: no screen to show it on
      }
      gd->destroy_command_buffer(commands);
      gd->destroy_image(image);
    }
#else
    CHECK(instance->graphics_device() == nullptr);
#endif
    if (probe) CHECK(probe->vram_bytes() == (32u << 20) && probe->temperature_millicelsius() == -1);
    CHECK(r300->device()->bios_present() && !board.pci.rom_decoding());   // the BIOS came from the ROM, the ROM is off again
    CHECK(board.pci.dword(0x10) == (FakeAmdR300Board::kApertureBase | 0x8u) && board.pci.dword(0x18) == FakeAmdR300Board::kMmioBase);
    uint64_t fence = 0;
    CHECK(r300->device()->emit_fence(&fence) && r300->device()->wait_fence(fence, 1'000'000) == amd_radeon::FenceWait::Done);
    CHECK(host.suspend_all() == 1 && host.resume_all() == 1 && host.count() == 1);
    CHECK(r300->device()->emit_fence(&fence) && r300->device()->wait_fence(fence, 1'000'000) == amd_radeon::FenceWait::Done);
    // A card that stopped answering after the wake is dropped.
    CHECK(host.suspend_all() == 1);
    board.mmio.set_dead(true);
    CHECK(host.resume_all() == 0 && host.instance(0) == nullptr);
    board.mmio.set_dead(false);
    CHECK(board.arena.live_device_allocations() == 0 && (board.pci.dword(0x04) & 0x6u) == (command & 0x6u));
    g_built = nullptr;
  }
}

void test_failures() {
  driver::DriverRegistry registry;
  register_amd_r300(registry);
  {  // No microcode in the firmware folder: refused with the file in the status; nothing kept.
    FakeAmdR300Board board(config(0x4E44, false));
    driver::DriverServices services = board.services();
    driver::MemoryFirmwareSource empty(ArrayView<const driver::MemoryFirmwareSource::Image>{});
    services.firmware = &empty;
    driver::DriverBindContext context;
    context.services = services;
    context.pci_device = board.info();
    AmdR300Instance instance(context);
    CHECK(!instance.start() && strcmp(instance.status(), "no firmware: radeon/R300_cp.bin") == 0 && instance.probe() == nullptr);
    services.firmware = nullptr;   // a machine before its file system is mounted
    context.services = services;
    AmdR300Instance early(context);
    CHECK(!early.start() && strcmp(early.status(), "no firmware: radeon/R300_cp.bin") == 0);
    driver::DriverHost host(registry, services);
    CHECK(host.bind_pci(board.info()) == nullptr && host.count() == 0);
  }
  {  // No register BAR; no aperture BAR.
    FakeAmdR300Board board(config(0x4E44, false));
    board.pci.set_dword(0x18, 0);
    board.pci.set_bar(2, 0);
    driver::DriverHost host(registry, board.services());
    CHECK(host.bind_pci(board.info()) == nullptr);
    FakeAmdR300Board other(config(0x4E44, false));
    other.pci.set_dword(0x10, 1);   // an I/O BAR where the aperture should be
    driver::DriverHost host2(registry, other.services());
    CHECK(host2.bind_pci(other.info()) == nullptr);
  }
  {  // The register window is neither lent nor mappable.
    FakeAmdR300Board board(config(0x4E44, false));
    board.refuse_open(true);
    driver::DriverHost host(registry, board.services());
    CHECK(host.bind_pci(board.info()) == nullptr && board.opens() >= 1);
  }
  {  // A dead card.
    FakeAmdR300Board board(config(0x4E44, false));
    board.mmio.set_dead(true);
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdR300Instance instance(context);
    CHECK(!instance.start() && strcmp(instance.status(), "not answering") == 0);
  }
  {  // A PCIE card whose aperture cannot be mapped: its GART table has nowhere to go.
    FakeAmdR300Board board(config(0x5B60, true));
    board.refuse_aperture(true);
    driver::DriverHost host(registry, board.services());
    CHECK(host.bind_pci(board.info()) == nullptr && board.arena.live_device_allocations() == 0);
  }
  {  // Missing services, a foreign vendor, an unknown ID: the factory builds nothing.
    FakeAmdR300Board board(config(0x4E44, false));
    for (int missing = 0; missing < 4; ++missing) {
      driver::DriverBindContext context;
      context.services = board.services();
      context.pci_device = board.info();
      if (missing == 0) context.services.allocator = nullptr;
      if (missing == 1) context.services.time = nullptr;
      if (missing == 2) context.services.pci = nullptr;
      if (missing == 3) context.services.registers = nullptr, context.services.register_spaces = nullptr;
      CHECK(!create_amd_r300(context));
    }
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = info(0x10DE, 0x4E44);
    CHECK(!create_amd_r300(context));
    context.pci_device = info(0x1002, 0x9400);
    CHECK(!create_amd_r300(context));
    context.pci_device = PciDeviceInfo{};
    CHECK(!create_amd_r300(context));
  }
}

void test_bar_probe() {
  FakeAmdR300Board board(config(0x4E44, false));
  const PciAddress address = board.info().address;
  PciBarSize bar;
  CHECK(probe_memory_bar(board.pci, address, 0, &bar) && bar.base == FakeAmdR300Board::kApertureBase && bar.bytes == (32u << 20));
  CHECK(probe_memory_bar(board.pci, address, 2, &bar) && bar.base == FakeAmdR300Board::kMmioBase && bar.bytes == 0x10000);
  // Every register put back, decode on again.
  CHECK(board.pci.dword(0x10) == (FakeAmdR300Board::kApertureBase | 0x8u) && board.pci.dword(0x18) == FakeAmdR300Board::kMmioBase);
  CHECK((board.pci.dword(0x04) & 0x2u) != 0);
  CHECK(!probe_memory_bar(board.pci, address, 1, &bar));   // not implemented: hard-wired to zero
  CHECK(!probe_memory_bar(board.pci, address, 6, &bar));
  board.pci.set_dword(0x14, 0xE001);                        // an I/O BAR
  CHECK(!probe_memory_bar(board.pci, address, 1, &bar));
  const BusFacts facts = read_bus_facts(board.pci, address);
  CHECK(!facts.agp_capability && !facts.pcie_capability && !facts.agp_requested && facts.subsystem_vendor == 0x1002 && facts.subsystem_device == 1);
  board.pci.set_dword(0x0C, 1u << 23);
  CHECK(read_bus_facts(board.pci, address).multifunction);
}

void test_rom_reader() {
  const std::vector<uint8_t> image = finish_rom(CombiosRomBuilder().image, 0x4E44);
  CHECK(rom_chain_bytes(ConstByteView(image.data(), image.size())) == image.size());
  uint16_t vendor = 0, device = 0;
  CHECK(rom_image_ids(ConstByteView(image.data(), image.size()), &vendor, &device) && vendor == 0x1002 && device == 0x4E44);
  // Two chained images: the first not last.
  std::vector<uint8_t> two = image;
  two.at(0x1C0 + 0x15) = 0;
  two.insert(two.end(), image.begin(), image.end());
  two.resize(two.size() + 4096, 0xFF);
  CHECK(rom_chain_bytes(ConstByteView(two.data(), two.size())) == 2 * image.size());
  // Every truncation: never more than what is there, and the whole image only when it is all there.
  for (size_t n = 0; n <= image.size(); ++n) {
    const uint64_t bytes = rom_chain_bytes(ConstByteView(image.data(), n));
    CHECK(bytes <= n && (bytes == image.size()) == (n == image.size()));
    (void)rom_image_ids(ConstByteView(image.data(), n), &vendor, &device);
  }
  // Every single-bit flip of the header and the PCI data structure: the result stays inside the image.
  for (size_t byte = 0; byte < 0x1C0 + 0x18; ++byte) {
    if (byte >= 0x1A && byte < 0x1C0) continue;
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = image;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint64_t bytes = rom_chain_bytes(ConstByteView(flipped.data(), flipped.size()));
      CHECK(bytes <= flipped.size());
      (void)rom_image_ids(ConstByteView(flipped.data(), flipped.size()), &vendor, &device);
    }
  }
  // The kernel sources: the expansion ROM is read and switched off again; a missing ROM, ATRM and VFCT answer false.
  FakeAmdR300Board board(config(0x4E44, false));
  AmdR300BiosSources::Config c;
  c.pci = &board.pci;
  c.function = board.info().address;
  c.vendor_id = 0x1002, c.device_id = 0x4E44;
  c.mapper = &board;
  c.aperture = ConstByteView(board.aperture().data(), board.aperture().size());
  AmdR300BiosSources sources(c);
  ByteBuffer out(host_allocator());
  CHECK(sources.expansion_rom(out) && out.size() == image.size() && memcmp(out.view().data(), image.data(), image.size()) == 0);
  CHECK(!board.pci.rom_decoding() && (board.pci.dword(0x30) & 0xFFFFF800u) == FakeAmdR300Board::kRomBase);
  CHECK(!sources.atrm(out) && !sources.vfct(out) && out.size() == 0);
  CHECK(!sources.platform_rom(out));   // the board maps no legacy shadow
  board.aperture()[0] = 0x55, board.aperture()[1] = 0xAA;
  uint8_t start[4] = {};
  CHECK(sources.read_aperture(ByteView(start, 4)) && start[0] == 0x55 && start[1] == 0xAA);
  CHECK(!sources.read_aperture(ByteView()));
  FakeAmdR300Board::Config bare = config(0x4E44, false);
  bare.rom.clear();
  FakeAmdR300Board none(bare);
  c.pci = &none.pci, c.mapper = &none;
  AmdR300BiosSources no_rom(c);
  CHECK(!no_rom.expansion_rom(out));
  c.mapper = nullptr;
  AmdR300BiosSources no_mapper(c);
  CHECK(!no_mapper.expansion_rom(out) && !no_mapper.platform_rom(out));
}

}  // namespace

int main() {
  test_patterns();
  test_bind_and_run();
  test_failures();
  test_bar_probe();
  test_rom_reader();
  if (g_failed != 0) {
    printf("AmdR300RegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300RegistrationTest: all passed\n");
  return 0;
}
