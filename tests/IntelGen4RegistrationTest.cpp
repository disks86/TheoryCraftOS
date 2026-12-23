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

// The Gen4Gen5 unit through the driver registry and DriverHost, as the kernel drives it (DriverArchitecture.md 3.14): every device ID of
// the table matches and nothing else does; a bound instance confirms the host bridge (18.1), sizes BAR 0 and maps it, reads MSAC, turns on
// memory decoding and bus mastering with INTx off, brings the core up, and gives the command register back on stop; suspend and resume
// through the host; and every refusal: wrong host bridge, a bridge or device that does not answer, BAR 0 unassigned or too small, BAR 0 not
// mappable, no flush page, missing services.
#include <stdio.h>
#include <map>
#include "FakeIntelGen4Board.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Instance.hpp"

using namespace hardware;
using namespace hardware::intel_gen4;
using drivertest::IntelGen4Board;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Lends BAR 0 and the flush page of a board, as the kernel would map them.
struct Spaces final : driver::IRegisterSpaceSource {
  IntelGen4Board* board = nullptr;
  bool lend_bar0 = true, lend_flush = true;
  uint32_t opens = 0;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    if (lend_bar0 && physical == IntelGen4Board::kBar0Base && bytes <= board->bar0_bytes()) return board->bar0_window();
    if (lend_flush && physical == IntelGen4Board::kFlushPage && bytes <= 4096) return &board->flush;
    return nullptr;
  }
};

struct Machine {
  explicit Machine(uint16_t id) : board(id) { spaces.board = &board; }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.time = &board.rig.time;
    s.register_spaces = &spaces;
    s.pci = &board.pci;
    return s;
  }
  PciDeviceInfo info() const {
    return PciDeviceInfo{{0, 2, 0}, 0x8086, board.rig.row.device, kPciClassDisplay, 0, 0};
  }
  IntelGen4Board board;
  Spaces spaces;
};

void test_matches() {
  driver::DriverRegistry registry;
  register_intel_gen4(registry);
  CHECK(intel_gen4_pci_matches().size() == kDeviceCount);
  for (const DeviceRow& row : kDeviceTable) {
    PciDeviceInfo info{{0, 2, 0}, 0x8086, row.device, kPciClassDisplay, 0, 0};
    CHECK(registry.match_pci(info));
    info.class_code = 0x04;   // not a display function
    CHECK(!registry.match_pci(info));
  }
  // The neighbours: Gen3's G33 (0x29C2), Sandy Bridge (0x0102), another vendor.
  for (uint16_t id : {0x29C2, 0x0102, 0x2A03}) {
    PciDeviceInfo info{{0, 2, 0}, 0x8086, id, kPciClassDisplay, 0, 0};
    CHECK(!registry.match_pci(info));
  }
  PciDeviceInfo other{{0, 2, 0}, 0x1002, 0x2A42, kPciClassDisplay, 0, 0};
  CHECK(!registry.match_pci(other));
}

void test_bind(uint16_t id) {
  driver::DriverRegistry registry;
  register_intel_gen4(registry);
  Machine m(id);
  m.board.gpu.poke(0x04, 0x0003);   // firmware: I/O and memory decoding on, no bus mastering
  {
    driver::DriverHost host(registry, m.services());
    driver::IDriverInstance* instance = host.bind_pci(m.info());
    CHECK(instance != nullptr);
    if (!instance) return;
    CHECK(StringView(instance->status()) == StringView("running"));
    CHECK(StringView(instance->name()) == StringView(m.board.rig.row.name));
    auto* gen4 = static_cast<IntelGen4Instance*>(instance);
    CHECK(gen4->core() && gen4->core()->running() && gen4->aperture_bytes() == IntelGen4Board::kApertureBytes);
    CHECK((m.board.gpu.peek(0x04) & 0xFFFF) == (0x0003u | kPciCommandBusMaster | kPciCommandIntxDisable));
    CHECK(m.board.gpu.peek(0x10) == (IntelGen4Board::kBar0Base | 0x4u));   // the sizing probe put the BAR back
    CHECK(m.board.mapped_flush_page == 0);                                   // mapped through the services, not the board's mapper
    CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr);
    // The probe the pool shows the GPU through (no display of its own): name, status, stolen memory, the Ironlake MCH sensor.
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr);
    if (probe) {
      CHECK(StringView(probe->name()) == StringView(m.board.rig.row.name));
      CHECK(StringView(probe->status()) == StringView("running"));
      CHECK(probe->start() && probe->resume());
      CHECK(probe->vram_bytes() == gen4->core()->stolen().allocatable_bytes());
      CHECK(probe->vram_bytes() > 0 && probe->vram_bytes() <= (8u << 20));
      if (m.board.rig.row.group == Group::Ironlake) {
        m.board.rig.regs.poke(0x11020, (0x7Fu << 8) | 10u);   // TSFS: slope 127, intercept 10
        m.board.rig.regs.poke(0x11006, 60);                   // TR1
        CHECK(probe->temperature_millicelsius() == 50000);
        m.board.rig.regs.poke(0x11020, 0xFFFFFFFFu);          // the sensor block does not answer
        CHECK(probe->temperature_millicelsius() == -1);
      } else {
        CHECK(probe->temperature_millicelsius() == -1);       // 15.5: no sensor interface before Ironlake
      }
    }
    CHECK(host.suspend_all() == 1 && StringView(instance->status()) == StringView("suspended"));
    m.board.gpu.poke(0x04, 0);   // power was cut: the configuration space came back empty
    CHECK(host.resume_all() == 1 && StringView(instance->status()) == StringView("running"));
    CHECK((m.board.gpu.peek(0x04) & 0x6u) == 0x6u);
    host.stop_all();
    CHECK(host.count() == 0);
  }
  CHECK((m.board.gpu.peek(0x04) & 0xFFFF) == 0x0003u);   // the command register given back
}

void refuse(Machine& m, const char* why) {
  driver::DriverRegistry registry;
  register_intel_gen4(registry);
  m.board.gpu.poke(0x04, 0x0003);
  const uint64_t device = m.board.arena.live_device_allocations();
  driver::DriverHost host(registry, m.services());
  driver::IDriverInstance* instance = host.bind_pci(m.info());
  if (instance) printf("  %s: started anyway\n", why);
  CHECK(instance == nullptr);
  CHECK((m.board.gpu.peek(0x04) & 0xFFFF) == 0x0003u);
  CHECK(m.board.arena.live_device_allocations() == device);
}

void test_refusals() {
  {
    Machine m(0x2A42);
    m.board.bridge.poke(0x00, 0x8086u | (0x2E20u << 16));   // a desktop G45 bridge under a GM45
    refuse(m, "wrong bridge");
    CHECK(m.board.rig.regs.accesses().empty());                // nothing touched on the device
  }
  {
    Machine m(0x0046);
    m.board.bridge.poke(0x00, 0x8086u | (0x0062u << 16));      // Arrandale's second bridge ID: accepted
    driver::DriverRegistry registry;
    register_intel_gen4(registry);
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) != nullptr);
  }
  {
    Machine m(0x2E22);
    m.board.bridge.set_dead(true);
    refuse(m, "dead bridge");
  }
  {
    Machine m(0x29A2);
    m.board.gpu.poke(0x10, 0);
    m.board.gpu.poke(0x14, 0);
    m.board.gpu.define(0x10).on_write([&](uint64_t) { m.board.gpu.poke(0x10, 0); });
    refuse(m, "BAR 0 unassigned");
  }
  {
    Machine m(0x2E22);
    m.board.bar(0x10, IntelGen4Board::kBar0Base, 1u << 20, false);   // 1 MiB on a G4X, which needs 4 MiB
    refuse(m, "BAR 0 too small");
  }
  {
    Machine m(0x2E22);
    m.spaces.lend_bar0 = false;
    refuse(m, "BAR 0 not mapped");
  }
  {
    Machine m(0x2E22);
    m.spaces.lend_flush = false;
    refuse(m, "flush page not mapped");
    CHECK(m.board.rig.regs.peek(0x203C) == 0);   // no ring was started
  }
  {
    Machine m(0x2A02);
    m.board.gpu.poke(0x60, uint64_t{0x04} << 16);   // MSAC 0b10: not in the table, BAR 2 decides
    driver::DriverRegistry registry;
    register_intel_gen4(registry);
    driver::DriverHost host(registry, m.services());
    driver::IDriverInstance* instance = host.bind_pci(m.info());
    CHECK(instance && static_cast<IntelGen4Instance*>(instance)->aperture_bytes() == IntelGen4Board::kApertureBytes);
  }
  // Missing services: no instance is built.
  {
    Machine m(0x2E22);
    driver::DriverRegistry registry;
    register_intel_gen4(registry);
    driver::DriverServices s = m.services();
    s.pci = nullptr;
    driver::DriverHost a(registry, s);
    CHECK(a.bind_pci(m.info()) == nullptr);
    s = m.services();
    s.register_spaces = nullptr;
    driver::DriverHost b(registry, s);
    CHECK(b.bind_pci(m.info()) == nullptr);
    s = m.services();
    s.time = nullptr;
    driver::DriverHost c(registry, s);
    CHECK(c.bind_pci(m.info()) == nullptr);
  }
  // The device stops answering on resume: the host drops it.
  {
    Machine m(0x2A42);
    driver::DriverRegistry registry;
    register_intel_gen4(registry);
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) != nullptr);
    CHECK(host.suspend_all() == 1);
    m.board.rig.regs.set_dead(true);
    CHECK(host.resume_all() == 0 && host.instance(0) == nullptr);   // the slot stays, empty
  }
}

}  // namespace

int main() {
  test_matches();
  for (uint16_t id : {0x29A2, 0x2A02, 0x2E22, 0x2A42, 0x0042, 0x0046}) test_bind(id);
  test_refusals();
  if (g_failed != 0) {
    printf("IntelGen4RegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4RegistrationTest: all passed\n");
  return 0;
}
