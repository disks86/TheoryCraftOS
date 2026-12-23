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

// The unit through the registry (DriverArchitecture.md 3.14) against the board model of FakeNvFermiGpu.hpp: the PCI patterns of table 1.5
// for both display sub-classes, a DriverHost binding the function and starting it (BAR sizing, memory decoding, BAR0 lent, the sequence
// of NvFermiDevice), the probe (name, VRAM, temperature), suspend and resume, and the refusals (no PCI bus, wrong BARs, a chip BOOT0 does
// not name, a board that was not POSTed, a dead bus, out of memory) with the command register and the engine enables given back.
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegistration.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;

namespace {

PciDeviceInfo pci_info(uint16_t vendor, uint16_t device, uint8_t cls, uint8_t sub) {
  PciDeviceInfo d{};
  d.address = {1, 0, 0};
  d.vendor_id = vendor;
  d.device_id = device;
  d.class_code = cls;
  d.subclass = sub;
  return d;
}

void patterns() {
  driver::PciMatch matches[32];
  const uint32_t n = nvf_pci_matches(matches);
  CHECK(n == 2 * 10);   // ten ID blocks (GF108 has two), two sub-classes each
  driver::DriverRegistry registry;
  register_nv_fermi(registry);
  const driver::DriverDescription* d = registry.by_name("nv-fermi");
  CHECK(d != nullptr && d->pci.size() == n && d->kind == driver::DriverKind::Gpu && d->priority == 1);
  // Every row of Tables 2 that lies in a block of table 1.5 matches, as VGA and as 3D controller; other classes and vendors do not.
  for (const tables::PciId& id : tables::kPciIds) {
    const bool in_block = nvf_pci_block_chip(id.device) != 0;
    CHECK(static_cast<bool>(registry.match_pci(pci_info(0x10de, id.device, 0x03, 0x00))) == in_block);
    CHECK(static_cast<bool>(registry.match_pci(pci_info(0x10de, id.device, 0x03, 0x02))) == in_block);
    CHECK(!registry.match_pci(pci_info(0x10de, id.device, 0x03, 0x80)));
    CHECK(!registry.match_pci(pci_info(0x10de, id.device, 0x04, 0x00)));
  }
  CHECK(registry.match_pci(pci_info(0x10de, 0x06c0, 0x03, 0)) && registry.match_pci(pci_info(0x10de, 0x06df, 0x03, 0)));
  CHECK(registry.match_pci(pci_info(0x10de, 0x0f1f, 0x03, 0)));   // GF108's second block
  CHECK(!registry.match_pci(pci_info(0x10de, 0x06bf, 0x03, 0)) && !registry.match_pci(pci_info(0x10de, 0x0400, 0x03, 0)));
  CHECK(!registry.match_pci(pci_info(0x1002, 0x06c0, 0x03, 0)));
  // Too small an output: only what fits.
  driver::PciMatch few[3];
  CHECK(nvf_pci_matches(few) == 3);
}

void bound_through_host() {
  FakeFermiBoard board(0xc0, 0x06c0);
  driver::DriverRegistry registry;
  register_nv_fermi(registry);
  driver::DriverHost host(registry, board.services());
  driver::IDriverInstance* instance = host.bind_pci(board.pci.info());
  CHECK(instance != nullptr && host.count() == 1);
  if (instance == nullptr) return;
  CHECK(StringView(instance->name()) == StringView("GF100"));
  CHECK(StringView(instance->status()).starts_with("identified"));
  CHECK((board.pci.command() & 0x2) == 0x2);
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr);
  if (probe == nullptr) return;
  CHECK(probe->vram_bytes() == 1024ull << 20 && probe->temperature_millicelsius() == 48000);
  CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr);
  // The sequence of 7.1 steps 1, 3 and 4: engines on, both interrupt trees disarmed, PBUS, PTIMER from the 27 MHz crystal.
  CHECK(board.bar0.peek(0x000200) == 0xffffffffu && board.bar0.peek(0x000640) == 0 && board.bar0.peek(0x000644) == 0);
  CHECK(board.bar0.wrote_in_order({{0x000200, 0xffffffffu}, {0x001100, 0xffffffffu}, {0x001140, 0x0000000e}}));
  CHECK(!board.bar0.writes_to(0x009200).empty() && !board.bar0.writes_to(0x009210).empty());
  // Temperature follows the sensor.
  board.bar0.poke(0x020400, 61);
  CHECK(probe->temperature_millicelsius() == 61000);
  // Suspend stops the device (no probe meanwhile); resume starts it again.
  CHECK(instance->suspend());
  CHECK(instance->probe() == nullptr && StringView(instance->status()) == StringView("stopped"));
  CHECK(instance->resume() && instance->probe() != nullptr);
  // A GPU that is gone after the wake: resume fails, the instance gives everything back.
  CHECK(instance->suspend());
  board.bar0.set_dead(true);
  CHECK(!instance->resume() && instance->probe() == nullptr);
  board.bar0.set_dead(false);
  host.stop_all();
  CHECK(board.pci.command() == 0);
  CHECK(board.arena.live_heap_allocations() == 0);
  CHECK(board.bar0.violations().empty());
  for (const std::string& v : board.bar0.violations()) printf("  violation: %s\n", v.c_str());
}

UniquePointer<driver::IDriverInstance> make(FakeFermiBoard& board, const driver::DriverServices& services) {
  driver::DriverRegistry registry;
  register_nv_fermi(registry);
  driver::DriverBindContext context;
  context.services = services;
  context.pci_device = board.pci.info();
  return registry.by_name("nv-fermi")->create(context);
}

void expect_refusal(FakeFermiBoard& board, const char* starts) {
  UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
  CHECK(instance);
  if (!instance) return;
  const uint32_t enables = static_cast<uint32_t>(board.bar0.peek(0x000200));
  CHECK(!instance->start());
  CHECK(StringView(instance->status()).starts_with(starts));
  if (!StringView(instance->status()).starts_with(starts)) printf("  status: %s\n", instance->status());
  CHECK(instance->probe() == nullptr && board.pci.command() == 0);
  CHECK(static_cast<uint32_t>(board.bar0.peek(0x000200)) == enables || board.bar0.peek(0x000000) == 0);
}

void refusals() {
  // The factory needs an allocator, a time source, a PCI bus and a way to reach registers.
  {
    FakeFermiBoard board(0xc0, 0x06c0);
    driver::DriverServices s = board.services();
    s.pci = nullptr;
    CHECK(!make(board, s));
    s = board.services();
    s.register_spaces = nullptr;
    CHECK(!make(board, s));
    s = board.services();
    s.time = nullptr;
    CHECK(!make(board, s));
  }
  // BARs that are not a Fermi board's: an I/O BAR 0.
  {
    FakeFermiBoard board(0xc0, 0x06c0);
    board.pci.set_bar_raw(4, 0x0000e001, 0xffffff01);
    expect_refusal(board, "pci: the BARs");
  }
  // BOOT0 names a chip outside table 1.1 (a Kepler GK104).
  {
    FakeFermiBoard board(0xe4, 0x06c0);
    expect_refusal(board, "not a Fermi chip");
  }
  // Not POSTed: 0x02240c bit 1 clear and no VGA mode left in CR00/CR1A.
  {
    FakeFermiBoard board(0xc4, 0x0e22);
    board.bar0.poke(0x02240c, 0);
    expect_refusal(board, "not posted");
    CHECK(board.bar0.writes_to(0x000200).empty());
  }
  // BAR0 not lent and nothing maps it.
  {
    FakeFermiBoard board(0xc0, 0x06c0);
    driver::DriverServices s = board.services();
    struct None final : driver::IRegisterSpaceSource {
      driver::IRegisterSpace* open(uint64_t, uint64_t) override { return nullptr; }
    } none;
    s.register_spaces = &none;
    UniquePointer<driver::IDriverInstance> instance = make(board, s);
    CHECK(instance && !instance->start() && StringView(instance->status()) == StringView("pci: BAR0 not mapped"));
    CHECK(board.pci.command() == 0);
  }
  // A dead bus behind a live configuration space.
  {
    FakeFermiBoard board(0xc0, 0x06c0);
    board.bar0.set_dead(true);
    expect_refusal(board, "no device");
  }
  // The temperature without the calibration fuse: -1.
  {
    FakeFermiBoard board(0xd9, 0x1040);
    board.bar0.poke(0x0212a8, 0);
    UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
    CHECK(instance && instance->start() && instance->probe() != nullptr);
    if (instance && instance->probe()) CHECK(instance->probe()->temperature_millicelsius() == -1 && StringView(instance->name()) == StringView("GF119"));
    if (instance) instance->stop();
  }
  // Out of memory for the device object: refused, nothing left.
  {
    FakeFermiBoard board(0xc0, 0x06c0);
    UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
    CHECK(instance);
    board.arena.fail_after(0, false);
    CHECK(instance && !instance->start() && StringView(instance->status()) == StringView("out of memory"));
    CHECK(board.pci.command() == 0);
  }
}

}  // namespace

int main() {
  patterns();
  bound_through_host();
  refusals();
  return nvfermitest::report("NvFermiRegistrationTest");
}
