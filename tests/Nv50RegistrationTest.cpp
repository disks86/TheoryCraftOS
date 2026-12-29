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

// The unit through the registry (DriverArchitecture.md 3.14), against the board model: the PCI patterns of NV50Tesla.PciIds.md, a
// DriverHost binding the function and starting it end to end (BAR walk of section 4, BAR0 lent, the VRAM windows mapped, 7.1, the
// interrupt choice of section 4), the probe, suspend and resume, and the start failing at each PCI step and for every allocation with
// the command register and memory given back. Single-threaded (KernelStubs).
#include "FakeNv50Board.hpp"
#include "FakeNv50VbiosImage.hpp"
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tables.hpp"

namespace hardware::nv_nv50 {
void register_nv50(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::nv_nv50;
using nv50test::FakeNv50Board;

namespace {

PciDeviceInfo pci_info(uint16_t vendor, uint16_t device, uint8_t cls) {
  PciDeviceInfo d{};
  d.address = {1, 0, 0};
  d.vendor_id = vendor;
  d.device_id = device;
  d.class_code = cls;
  return d;
}

void patterns() {
  driver::DriverRegistry registry;
  register_nv50(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("nv50-tesla");
  CHECK(d != nullptr && d->pci.size() == kNv50PciRangeCount && d->kind == driver::DriverKind::Gpu);
  for (const Nv50PciDevice& row : kNv50PciDevices) CHECK(registry.match_pci(pci_info(0x10de, row.device, 0x03)));
  for (const Nv50PciRange& range : kNv50PciRanges) {
    CHECK(registry.match_pci(pci_info(0x10de, range.first, 0x03)) && registry.match_pci(pci_info(0x10de, range.last, 0x03)));
  }
  CHECK(!registry.match_pci(pci_info(0x10de, 0x0040, 0x03)));   // NV40
  CHECK(!registry.match_pci(pci_info(0x10de, 0x06c0, 0x03)));   // GF100
  CHECK(!registry.match_pci(pci_info(0x1002, 0x0400, 0x03)));
  CHECK(!registry.match_pci(pci_info(0x10de, 0x0400, 0x04)));   // a multimedia function
}

void bound_through_host(uint16_t chipset, bool msi_allowed) {
  FakeNv50Board board(chipset);
  board.install_prom(nv50test::Nv50VbiosImage().rom);
  board.pci.power_management = true;
  driver::DriverRegistry registry;
  register_nv50(registry);
  driver::DriverHost host(registry, board.services());
  board.pci.set_command(0);
  driver::IDriverInstance* instance = host.bind_pci(board.pci.info());
  CHECK(instance != nullptr && host.count() == 1);
  if (instance == nullptr) return;
  CHECK(StringView(instance->status()) == StringView("running"));
  const Nv50Chip chip = nv50test::chip(chipset);
  CHECK(StringView(instance->name()) == StringView(chip.row->code_name));
  CHECK((board.pci.command() & 0x6) == 0x6);   // memory decoding and bus mastering
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr && probe->vram_bytes() == nv50test::kBoardVram && probe->temperature_millicelsius() == -1);
  CHECK(probe != nullptr && probe->start() && probe->resume());
  CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr);
  // Section 4: a message line is asked for only where MSI is allowed. The host tests have no core message address (KernelStubs), so
  // the message cannot be programmed: the line is given back and the device polls; INTR_EN_0 is never armed.
  CHECK((board.lines.message_lines_left == 7) == msi_allowed);
  CHECK(board.lines.total_attached() == 0);
  for (uint64_t v : board.bar0.writes_to(0x140)) CHECK(v == 0);
  // The board was posted: no init script ran (C2).
  CHECK(board.bar0.writes_to(0x001580).empty());
  // Suspend keeps the device and its channels (15.5): the instance heap is saved, the function disabled and put in D3hot through its PM
  // capability. Resume brings it back to D0 with its header, and, the devinit state being lost over a sleep (15.5), POSTs it again:
  // the boot scripts and the output script of the TMDS output (OR 1) run although the board looks posted.
  const uint32_t bar1_register = board.pci.read32({1, 0, 0}, 0x14);
  CHECK(instance->suspend());
  CHECK(instance->probe() == nullptr && StringView(instance->status()) == StringView("suspended"));
  CHECK(board.pci.command() == 0 && board.pci.power_state() == 3 && board.pci.d3_entries == 1);
  CHECK(board.arena.live_device_allocations() != 0);   // the device and its saved heap
  board.pci.write32({1, 0, 0}, 0x14, 0);              // the sleep lost the BAR assignment
  CHECK(instance->resume() && StringView(instance->status()) == StringView("running") && instance->probe() != nullptr);
  CHECK(board.pci.power_state() == 0 && (board.pci.command() & 0x6) == 0x6 && board.pci.read32({1, 0, 0}, 0x14) == bar1_register);
  CHECK(board.bar0.writes_to(0x001580).size() == 1 && board.bar0.writes_to(0x001588).size() == 1);
  CHECK(board.bar0.writes_to(0x612800).size() == 1);
  // A second suspend and resume POSTs again; a plain stop and start does not.
  CHECK(instance->suspend() && instance->resume());
  CHECK(board.bar0.writes_to(0x001580).size() == 2);
  // A function that does not leave D3hot: resume gives up on the saved state and starts the device from scratch.
  board.pci.stuck_in_d3 = true;
  CHECK(instance->suspend());
  CHECK(instance->resume() && StringView(instance->status()) == StringView("running"));
  board.pci.stuck_in_d3 = false;
  board.pci.write32({1, 0, 0}, 0x64, 0);
  CHECK(board.bar0.writes_to(0x001580).size() == 3);
  instance->stop();
  CHECK(instance->start());
  CHECK(board.bar0.writes_to(0x001580).size() == 3);
  host.stop_all();
  CHECK(board.pci.command() == 0);   // the two bits the unit set are put back
  CHECK(board.arena.live_device_allocations() == 0);
  CHECK(board.bar0.violations().empty());
}

// Builds the instance through the registered factory, so that its status can be read after a failed start.
UniquePointer<driver::IDriverInstance> make(FakeNv50Board& board, const driver::DriverServices& services) {
  driver::DriverRegistry registry;
  register_nv50(registry);
  driver::DriverBindContext context;
  context.services = services;
  context.pci_device = board.pci.info();
  return registry.by_name("nv50-tesla")->create(context);
}

void expect_refusal(FakeNv50Board& board, const char* status) {
  UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
  CHECK(instance);
  if (!instance) return;
  const uint16_t command = board.pci.command();
  CHECK(!instance->start());
  CHECK(StringView(instance->status()) == StringView(status));
  CHECK(instance->probe() == nullptr);
  CHECK(board.pci.command() == command);
  CHECK(board.arena.live_device_allocations() == 0);
}

void refusals() {
  {
    FakeNv50Board board(0x84);
    board.pci.remove_bar(3);
    expect_refusal(board, nv50_pci_status_name(Nv50PciStatus::BadBar3));
  }
  {
    FakeNv50Board board(0x84);
    board.pci.unassign_bar(1);
    expect_refusal(board, nv50_pci_status_name(Nv50PciStatus::BadBar1));
  }
  {
    FakeNv50Board board(0x84);
    board.pci.write32({1, 0, 0}, 0x00, 0x040010deu & 0xffff0000u);   // vendor 0
    expect_refusal(board, nv50_pci_status_name(Nv50PciStatus::NotNvidia));
  }
  {
    FakeNv50Board board(0x84);
    board.pci.dead = true;
    expect_refusal(board, nv50_pci_status_name(Nv50PciStatus::NoDevice));
  }
  {
    FakeNv50Board board(0x84);
    board.pci.decode_stuck_off = true;
    expect_refusal(board, "pci: memory decoding or bus mastering stays off");
  }
  {
    FakeNv50Board board(0x84);
    board.refuse_bar0 = true;   // neither lent nor mappable
    expect_refusal(board, "pci: BAR0 not mapped");
  }
  {
    FakeNv50Board board(0x84);
    board.set_posted(false);   // and no VBIOS anywhere
    expect_refusal(board, "devinit: board not posted and no VBIOS image");
    CHECK(board.bar0.writes_to(0x200).empty());
  }
  {
    // Not posted, with a VBIOS whose first boot script stops at an undefined opcode: nothing after the script runs.
    FakeNv50Board board(0x84);
    board.set_posted(false);
    nv50test::Nv50VbiosLayout layout;
    layout.script0 = {{0x001580, 0x11}, {0xffffffffu, 0x01}};
    board.install_prom(nv50test::Nv50VbiosImage(layout).rom);
    expect_refusal(board, "devinit: a VBIOS boot script failed");
    CHECK(board.bar0.writes_to(0x001580).size() == 1 && board.bar0.writes_to(0x001584).empty());
    CHECK(board.bar0.writes_to(0x200).empty());
  }
  {
    // Not posted, with a good VBIOS: the start POSTs the board itself.
    FakeNv50Board board(0x84);
    board.set_posted(false);
    board.install_prom(nv50test::Nv50VbiosImage().rom);
    UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
    CHECK(instance && instance->start() && StringView(instance->status()) == StringView("running"));
    CHECK(board.bar0.writes_to(0x001580).size() == 1 && board.bar0.writes_to(0x001584).size() == 1);
    CHECK(board.bar0.writes_to(0x001588).size() == 1 && board.bar0.writes_to(0x612800).size() == 1);
    if (instance) instance->stop();
  }
  {
    // The factory refuses without the services it needs.
    FakeNv50Board board(0x84);
    driver::DriverServices s = board.services();
    s.pci = nullptr;
    CHECK(!make(board, s));
    s = board.services();
    s.time = nullptr;
    CHECK(!make(board, s));
    s = board.services();
    s.registers = nullptr;
    s.register_spaces = nullptr;
    CHECK(!make(board, s));
  }
}

void allocation_failures() {
  bool done = false;
  for (uint32_t n = 0; !done && n < 400; ++n) {
    FakeNv50Board board(0x96);
    board.arena.fail_after(n);
    UniquePointer<driver::IDriverInstance> instance = make(board, board.services());
    const bool started = instance && instance->start();
    board.arena.clear_failures();
    if (started) {
      done = true;
      instance->stop();
    }
    instance.reset();
    CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0);
  }
  CHECK(done);
}

}  // namespace

int main() {
  patterns();
  bound_through_host(0x84, true);
  bound_through_host(0x94, true);
  bound_through_host(0xaa, false);   // MCP77/78: MSI broken (section 4)
  bound_through_host(0xa5, true);
  refusals();
  allocation_failures();
  return nv50test::report("Nv50RegistrationTest");
}
