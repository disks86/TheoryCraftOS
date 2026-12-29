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

// The PCI side of section 4 of docs/Hardware/Nvidia/NV50Tesla.md: the BAR walk (BAR1 after BAR0, BAR3 after BAR1, the upper halves of
// 64-bit BARs skipped) with the sizing sequence (decoding off, all-ones, the BAR and the command register put back), the configuration
// space over dword accesses (byte and half-word reads, read-modify-write, the status half never written with ones), enabling and
// restoring the command bits, the MSI re-arm byte and the x86 message address.
#include "FakeDriverTime.hpp"
#include "FakeNv50Board.hpp"
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pci.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;

namespace {

// A configuration space as a register model whose BARs answer the all-ones write with their size mask.
struct Config {
  RegisterModel space{"config", 256};
  void bar(uint8_t index, uint32_t value, uint32_t size_mask) {
    space.poke(0x10 + 4u * index, value);
    space.define(0x10 + 4u * index).on_write([this, index, value, size_mask](uint64_t written) {
      space.poke(0x10 + 4u * index, written == 0xffffffffu ? (size_mask | (value & 0xf)) : written);
    });
  }
};

void bar_walk() {
  Config c;
  c.space.poke(0x00, 0x040010de);
  c.space.poke(0x04, 0x00100007);   // status bit 20 (a write-one-to-clear field) set, decoding on
  c.bar(0, 0xf0000000, 0xff000000);                 // 16 MiB, 32-bit
  c.bar(1, 0xd000000c, 0xf0000000);                 // 256 MiB, 64-bit prefetchable
  c.bar(2, 0x00000001, 0xffffffff);                 // its upper half: 0x1_d0000000
  c.bar(3, 0xf2000000, 0xff000000);                 // 16 MiB
  Nv50PciBars bars;
  CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::Ok);
  CHECK(bars.bar0.index == 0 && bars.bar0.base == 0xf0000000ull && bars.bar0.bytes == 0x1000000 && !bars.bar0.wide);
  CHECK(bars.bar1.index == 1 && bars.bar1.wide && bars.bar1.prefetchable && bars.bar1.base == 0x1d0000000ull);
  CHECK(bars.bar1.bytes == 0x10000000);
  CHECK(bars.bar3.index == 3 && bars.bar3.base == 0xf2000000ull && bars.bar3.bytes == 0x1000000);
  // Every BAR and the command register are back as they were; the status half was written as zeros.
  CHECK(c.space.peek(0x10) == 0xf0000000u && c.space.peek(0x14) == 0xd000000cu && c.space.peek(0x18) == 1 && c.space.peek(0x1c) == 0xf2000000u);
  for (uint64_t v : c.space.writes_to(0x04)) CHECK((v >> 16) == 0);
  CHECK((c.space.peek(0x04) & 0xffff) == 0x0007);
  // Sizing BAR0: decoding off, ones, read, value back, command back.
  CHECK(c.space.wrote_in_order({{0x04, 0x0004}, {0x10, 0xffffffffu}, {0x10, 0xf0000000u}, {0x04, 0x0007}}));
  // The 64-bit BAR1: both halves sized and put back.
  CHECK(c.space.wrote_in_order({{0x14, 0xffffffffu}, {0x18, 0xffffffffu}, {0x18, 1}, {0x14, 0xd000000cu}}));

  // A 32-bit BAR1 at index 1: BAR3 is then found at index 2 (section 4: "index 2 otherwise").
  Config d;
  d.space.poke(0x00, 0x062210de);
  d.bar(0, 0xf0000000, 0xff000000);
  d.bar(1, 0xe0000008, 0xf0000000);
  d.bar(2, 0xf3000000, 0xfe000000);
  CHECK(nv50_pci_find_bars(d.space, &bars) == Nv50PciStatus::Ok);
  CHECK(bars.bar1.index == 1 && !bars.bar1.wide && bars.bar3.index == 2 && bars.bar3.bytes == 0x2000000);
}

void bar_refusals() {
  Nv50PciBars bars;
  {
    Config c;
    c.space.poke(0x00, 0xffffffffu);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::NoDevice);
  }
  {
    Config c;
    c.space.poke(0x00, 0x00001002);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::NotNvidia);
  }
  {
    Config c;   // BAR0 of 1 MiB: smaller than the 16 MiB of registers
    c.space.poke(0x00, 0x040010de);
    c.bar(0, 0xf0000000, 0xfff00000);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::BadBar0);
  }
  {
    Config c;   // BAR0 an I/O BAR
    c.space.poke(0x00, 0x040010de);
    c.bar(0, 0x0000e001, 0xffffff80);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::BadBar0);
  }
  {
    Config c;   // no BAR after BAR0
    c.space.poke(0x00, 0x040010de);
    c.bar(0, 0xf0000000, 0xff000000);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::BadBar1);
  }
  {
    Config c;   // BAR1, then only an I/O BAR
    c.space.poke(0x00, 0x040010de);
    c.bar(0, 0xf0000000, 0xff000000);
    c.bar(1, 0xd0000008, 0xf0000000);
    c.bar(5, 0x0000e001, 0xffffff80);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::BadBar3);
  }
  {
    Config c;   // BAR3 unassigned by the firmware
    c.space.poke(0x00, 0x040010de);
    c.bar(0, 0xf0000000, 0xff000000);
    c.bar(1, 0xd0000008, 0xf0000000);
    c.bar(2, 0x00000000, 0xff000000);
    CHECK(nv50_pci_find_bars(c.space, &bars) == Nv50PciStatus::BadBar3);
  }
  {
    Config c;   // a 64-bit BAR in the last register cannot exist
    Nv50PciBar bar;
    c.space.poke(0x24, 0xd000000c);
    CHECK(!nv50_pci_read_bar(c.space, 5, &bar) && !nv50_pci_read_bar(c.space, 6, &bar));
  }
  {
    // The size mask answer that is not a power of two is refused.
    Config c;
    Nv50PciBar bar;
    c.bar(0, 0xf0000000, 0xfe800000);
    CHECK(!nv50_pci_read_bar(c.space, 0, &bar));
  }
}

void config_space() {
  nv50test::FakeNv50Pci bus(0x0400);
  Nv50PciConfig config(bus, {1, 0, 0});
  CHECK(config.valid() && config.length() == 256);
  CHECK(config.read16(0x00) == 0x10de && config.read16(0x02) == 0x0400 && config.read8(0x0b) == 0x03);
  CHECK(config.read32(0x01) == 0xffffffffu && config.read32(0x100) == 0xffffffffu);   // misaligned, outside
  bus.set_command(0x0000);
  bus.write32({1, 0, 0}, 0x04, 0x00100000);   // status half with a bit set
  uint16_t previous = 0xffff;
  CHECK(nv50_pci_enable(config, &previous) && previous == 0);
  CHECK(bus.command() == 0x0006);
  nv50_pci_restore(config, previous);
  CHECK(bus.command() == 0);
  // Restoring touches only the two bits the unit set.
  CHECK(nv50_pci_enable(config, &previous));
  bus.set_command(0x0406);   // someone set INTx disable meanwhile
  nv50_pci_restore(config, previous);
  CHECK(bus.command() == 0x0400);
  // The re-arm byte: 0xff into byte 0x68, the rest of the dword unchanged.
  bus.write32({1, 0, 0}, 0x68, 0x12345600);
  nv50_pci_msi_rearm(config);
  CHECK(bus.read32({1, 0, 0}, 0x68) == 0x123456ff);
  // Through a register model: one dword read and one dword write.
  RegisterModel model("config", 256);
  model.poke(0x68, 0xa5a5a500);
  nv50_pci_msi_rearm(model);
  CHECK(model.peek(0x68) == 0xa5a5a5ff || model.writes_to(0x68).size() == 1);
  uint64_t address = 0;
  CHECK(nv50_msi_address(3, &address) && address == 0xfee03000ull);
  CHECK(!nv50_msi_address(0x100, &address));
  bus.dead = true;
  CHECK(!nv50_pci_enable(config, &previous));
}

}  // namespace

// 15.5 step 5 and resume: the header saved, decoding and bus mastering off, D3hot through PMCSR, 200 us; resume to D0 with the 10 ms
// recovery, the header back from the top down with the command register last.
void power() {
  drivertest::FakeDriverTime time;
  Config c;
  c.space.poke(0x00, 0x040010de);
  c.space.poke(0x04, 0x00100006);
  c.space.poke(0x0c, 0x00004010);
  c.space.poke(0x10, 0xf0000000);
  c.space.poke(0x14, 0xd000000c);
  c.space.poke(0x3c, 0x0000010b);
  c.space.poke(0x64, 0x0008);       // PMCSR: D0, No_Soft_Reset
  Nv50PciSaved saved;
  const uint64_t t0 = time.now_us();
  CHECK(nv50_pci_suspend(c.space, time, 0x60, &saved));
  CHECK(saved.valid && saved.d3 && saved.header[4] == 0xf0000000u && saved.header[15] == 0x10b);
  CHECK((c.space.peek(0x04) & 0x7) == 0 && (c.space.peek(0x64) & 3) == 3 && (c.space.peek(0x64) & 0x8) == 0x8);
  CHECK(c.space.wrote_in_order({{0x04, 0x0000}, {0x64, 0x000b}}));
  CHECK(time.now_us() - t0 == 200);
  // The sleep: the BARs and the interrupt line are lost.
  c.space.poke(0x10, 0);
  c.space.poke(0x14, 0);
  c.space.poke(0x3c, 0);
  c.space.clear_log();
  CHECK(nv50_pci_resume(c.space, time, saved));
  CHECK((c.space.peek(0x64) & 3) == 0 && time.now_us() - t0 == 200 + 10000);
  CHECK(c.space.peek(0x10) == 0xf0000000u && c.space.peek(0x14) == 0xd000000cu && c.space.peek(0x3c) == 0x10b);
  CHECK((c.space.peek(0x04) & 0xffff) == 0x0006);
  CHECK(c.space.wrote_in_order({{0x64, 0x0008}, {0x3c, 0x10b}, {0x14, 0xd000000cu}, {0x10, 0xf0000000u}, {0x04, 0x0006}}));
  CHECK(c.space.writes_to(0x0c).empty());   // unchanged words are not written

  // Without a PM capability the function stays in D0 (disabled), and comes back the same way.
  Config d;
  d.space.poke(0x00, 0x040010de);
  d.space.poke(0x04, 0x00000006);
  CHECK(nv50_pci_suspend(d.space, time, 0, &saved) && !saved.d3 && (d.space.peek(0x04) & 0x6) == 0);
  CHECK(nv50_pci_resume(d.space, time, saved) && (d.space.peek(0x04) & 0x6) == 0x6);

  // Refusals: a dead function saves nothing; one that stays in D3hot, answers all-ones or comes back as another device is not resumed.
  Config dead;
  dead.space.poke(0x00, 0xffffffffu);
  CHECK(!nv50_pci_suspend(dead.space, time, 0x60, &saved) && !saved.valid);
  CHECK(!nv50_pci_resume(dead.space, time, saved));
  Config stuck;
  stuck.space.poke(0x00, 0x040010de);
  CHECK(nv50_pci_suspend(stuck.space, time, 0x60, &saved));
  stuck.space.define(0x64).on_write([&stuck](uint64_t v) { stuck.space.poke(0x64, v | 3); });
  CHECK(!nv50_pci_resume(stuck.space, time, saved));
  Config gone;
  gone.space.poke(0x00, 0x040010de);
  CHECK(nv50_pci_suspend(gone.space, time, 0x60, &saved));
  gone.space.poke(0x64, 0xffff);
  CHECK(!nv50_pci_resume(gone.space, time, saved));
  Config other;
  other.space.poke(0x00, 0x040010de);
  CHECK(nv50_pci_suspend(other.space, time, 0, &saved));
  other.space.poke(0x00, 0x062210de);
  CHECK(!nv50_pci_resume(other.space, time, saved));
}

int main() {
  bar_walk();
  bar_refusals();
  config_space();
  power();
  return nv50test::report("Nv50PciTest");
}
