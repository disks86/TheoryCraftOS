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

// The unit through the registry, as the kernel reaches it (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/XeHPG.md
// 1.2, the factory's service checks, DriverHost::bind_pci on the board model, the probe (4.1), suspend_all / resume_all (15.7) and
// stop_all (15.4), and a start() that fails leaving the card untouched so that the host can offer it to the next unit.
#include <stdio.h>
#include <string.h>
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInstance.hpp"

using namespace hardware::intel_xehpg;
using xehpgtest::FakeXeHpgBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_matches() {
  const ArrayView<const hardware::driver::PciMatch> matches = xehpg_pci_matches();
  CHECK(matches.size() == kDeviceCount && kDeviceCount == 38);
  for (uint32_t i = 0; i < matches.size(); ++i) {
    CHECK(matches[i].vendor == 0x8086 && matches[i].device == kDevices[i].id && matches[i].device_mask == 0xFFFF);
    CHECK(matches[i].class_code == 0x03 && matches[i].subclass == 0xFF);
  }
  hardware::driver::DriverRegistry registry;
  register_intel_xehpg(registry);
  CHECK(registry.count() == 1);
  hardware::PciDeviceInfo info{};
  info.vendor_id = 0x8086;
  info.device_id = 0x7D55;
  info.class_code = 0x03;
  CHECK(registry.match_pci(info).description != nullptr);
  info.device_id = 0x9A49;   // Tiger Lake: another family
  CHECK(registry.match_pci(info).description == nullptr);
  info.device_id = 0x56A0;
  info.class_code = 0x02;    // not a display function
  CHECK(registry.match_pci(info).description == nullptr);
}

void test_host_life_cycle() {
  FakeXeHpgBoard b(0x56A0, 256ull << 20);
  b.bar0.regs.poke(0x145978, 61);
  hardware::driver::DriverRegistry registry;
  register_intel_xehpg(registry);
  const uint64_t heap = b.arena.live_heap_allocations();
  {
    hardware::driver::DriverHost host(registry, b.services());
    hardware::driver::IDriverInstance* instance = host.bind_pci(b.info());
    CHECK(instance != nullptr);
    if (instance) {
      CHECK(strcmp(instance->name(), "Arc A770") == 0);
      CHECK(strcmp(instance->status(), "running (execlists)") == 0);
      hardware::IGpuProbe* probe = instance->probe();
      CHECK(probe != nullptr && instance->display() == nullptr && instance->graphics_device() == nullptr);
      if (probe) {
        CHECK(probe->start() && probe->resume());
        CHECK(probe->vram_bytes() == (15ull * 1024 + 512) << 20);
        CHECK(probe->temperature_millicelsius() == 61000);
        CHECK(strcmp(probe->name(), "Arc A770") == 0);
      }
      CHECK((b.pci.command() & 4u) != 0);
      // The default options poll (the host has no APIC ids to send a message to): no vector attached.
      CHECK(b.lines.total_attached() == 0);

      CHECK(host.suspend_all() == 1);
      CHECK(strcmp(instance->status(), "suspended") == 0);
      CHECK(instance->probe() == nullptr);
      CHECK(b.bar0.regs.peek(0xa090) == 0);
      CHECK(host.resume_all() == 1);
      CHECK(strcmp(instance->status(), "running (execlists)") == 0);
      CHECK(b.bar0.regs.peek(0xa090) != 0);
    }
    host.stop_all();
    CHECK(host.count() == 0);
    CHECK((b.pci.command() & 4u) == 0);
    CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) == 0);
    CHECK(b.bar0.flr_count() == 2);   // load and unload (15.4)
  }
  CHECK(b.arena.live_heap_allocations() == heap);
}

void test_refusals() {
  hardware::driver::DriverRegistry registry;
  register_intel_xehpg(registry);
  // A card whose boot firmware never finishes: start() fails, the host keeps no instance, the card is left without bus mastering.
  {
    FakeXeHpgBoard b(0x56A1, 256ull << 20);
    b.bar0.pcode_ready_after = ~0u;
    hardware::driver::DriverHost host(registry, b.services());
    CHECK(host.bind_pci(b.info()) == nullptr);
    CHECK(host.count() == 0);
    CHECK((b.pci.command() & 4u) == 0);
  }
  // Without the PCI service or a register source the factory refuses.
  {
    FakeXeHpgBoard b(0x56A0, 256ull << 20);
    hardware::driver::DriverServices s = b.services();
    s.pci = nullptr;
    hardware::driver::DriverHost host(registry, s);
    CHECK(host.bind_pci(b.info()) == nullptr);
    CHECK(b.pci.writes.empty());
  }
  {
    FakeXeHpgBoard b(0x56A0, 256ull << 20);
    hardware::driver::DriverServices s = b.services();
    s.register_spaces = nullptr;
    hardware::driver::DriverHost host(registry, s);
    CHECK(host.bind_pci(b.info()) == nullptr);
    CHECK(b.pci.writes.empty());
  }
  // A Meteor Lake part through the host: both GTs, no FLR.
  {
    FakeXeHpgBoard b(0x7D55, 256ull << 20);
    hardware::driver::DriverHost host(registry, b.services());
    hardware::driver::IDriverInstance* instance = host.bind_pci(b.info());
    CHECK(instance && strcmp(instance->status(), "running (execlists)") == 0);
    CHECK(instance && instance->probe() && instance->probe()->temperature_millicelsius() == -1);
    CHECK(instance && instance->probe() && instance->probe()->vram_bytes() == 15ull << 20);
    host.stop_all();
    CHECK(b.bar0.flr_count() == 0);
  }
}

}  // namespace

int main() {
  test_matches();
  test_host_life_cycle();
  test_refusals();
  if (g_failed == 0) printf("IntelXeHpgRegistrationTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
