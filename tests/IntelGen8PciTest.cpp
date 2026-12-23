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

// The PCI function of the Gen8 unit (Gen8Broadwell.md 4.1, 4.2) against FakeIntelGen8Pci: configuration accesses of every width (the
// status half never cleared by a narrow write), BAR 0 and BAR 2 sized with decoding off and given back as they were, the refusals
// (I/O BAR, unassigned, unimplemented, a 64-bit BAR at index 5, a dead function, a non-power-of-two answer), memory decoding and bus
// mastering on and only those two bits given back, and MSI: the message address of the destination core, the vector, INTx disabled,
// and every refusal (no capability, the enable bit does not stick, a vector or a destination that does not fit).
#include <stdio.h>
#include "FakeIntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
using drivertest::FakeIntelGen8Pci;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr PciAddress kFunction{0, 2, 0};

void test_config_access() {
  FakeIntelGen8Pci pci;
  IntelGen8PciConfig config(pci, kFunction);
  CHECK(config.valid());
  CHECK(config.length() == 256);
  CHECK(config.read32(0) == 0x16168086u);
  CHECK(config.read16(0) == 0x8086 && config.read16(2) == 0x1616);
  CHECK(config.read8(0x0b) == 0x03);   // class: display
  pci.set32(0x50, 0x00000263);
  CHECK(config.read16(0x50) == 0x0263 && config.read8(0x51) == 0x02);
  // A byte write keeps the rest of the dword.
  config.write8(0x51, 0x81);
  CHECK(pci.get32(0x50) == 0x00008163);
  // A 16-bit write of the command register never writes ones into the W1C status half.
  pci.status = 0x0010;
  config.write16(kPciCommand, 0x0006);
  CHECK(pci.command() == 0x0006);
  CHECK(pci.status == 0x0010 && pci.status_clears == 0);
  // Misaligned, too wide, past the end: all-ones, nothing written.
  const uint32_t writes = pci.writes;
  CHECK(config.read(0x51, 2) == ~uint64_t{0});
  CHECK(config.read(0x50, 8) == ~uint64_t{0});
  CHECK(config.read(0x100, 4) == ~uint64_t{0});
  config.write(0x53, 4, 0);
  config.write(0x100, 1, 0);
  config.write(0x50, 3, 0);
  CHECK(pci.writes == writes);
  // Not attached: all-ones.
  IntelGen8PciConfig empty;
  CHECK(!empty.valid() && empty.read32(0) == 0xFFFFFFFFu);
}

void test_bars() {
  FakeIntelGen8Pci pci;
  IntelGen8PciConfig config(pci, kFunction);
  pci.set32(0x04, 0x0003);   // decoding on, as firmware leaves it
  Gen8Bar bar;
  CHECK(gen8_probe_bar(config, kBarRegisters, &bar));
  CHECK(bar.base == FakeIntelGen8Pci::kBar0Base && bar.bytes == 16ull << 20 && !bar.prefetchable);
  CHECK(gen8_probe_bar(config, kBarAperture, &bar));
  CHECK(bar.base == FakeIntelGen8Pci::kBar2Base && bar.bytes == 256ull << 20 && bar.prefetchable);
  CHECK(pci.sizing_decoded == 0);                    // memory decoding was off while the BAR held all-ones
  CHECK(pci.command() == 0x0003);                    // and back on afterwards
  CHECK(pci.get32(0x10) == (static_cast<uint32_t>(FakeIntelGen8Pci::kBar0Base) | 0x4));
  CHECK(pci.get32(0x14) == 0);
  CHECK(pci.get32(0x18) == (static_cast<uint32_t>(FakeIntelGen8Pci::kBar2Base) | 0xc));
  // A BAR above 4 GiB.
  pci.set_bar(0x18, {0xc, 512ull << 20}, 0x4000000000ull);
  CHECK(gen8_probe_bar(config, kBarAperture, &bar));
  CHECK(bar.base == 0x4000000000ull && bar.bytes == 512ull << 20);
  CHECK(pci.get32(0x1c) == 0x40);
  // Refusals.
  CHECK(!gen8_probe_bar(config, 4, &bar) && bar.bytes == 0);   // I/O
  CHECK(!gen8_probe_bar(config, 6, &bar));
  pci.set_bar(0x24, {0x4, 4096}, 0x1000);                      // a 64-bit BAR at index 5 would need a sixth dword
  CHECK(!gen8_probe_bar(config, 5, &bar));
  pci.set_bar(0x10, {0x4, 16ull << 20}, 0);                    // not assigned
  CHECK(!gen8_probe_bar(config, kBarRegisters, &bar));
  pci.set_bar(0x10, {0x0, 0}, 0);
  pci.set32(0x10, 0xf0000000u);                                // an address but no size bits stick
  CHECK(!gen8_probe_bar(config, kBarRegisters, &bar));
  CHECK(pci.get32(0x10) == 0);                                 // (the model keeps nothing of an unimplemented BAR)
  pci.dead = true;
  CHECK(!gen8_probe_bar(config, kBarAperture, &bar));
}

void test_command() {
  FakeIntelGen8Pci pci;
  IntelGen8PciConfig config(pci, kFunction);
  pci.set32(0x04, 0x0400);   // INTx disable, nothing decoding
  uint16_t previous = 0;
  CHECK(gen8_enable_function(config, &previous));
  CHECK(previous == 0x0400);
  CHECK(pci.command() == 0x0406);
  // Someone sets INTx disable off meanwhile: restore gives back only memory and bus master.
  pci.set32(0x04, 0x0006);
  gen8_restore_function(config, previous);
  CHECK(pci.command() == 0x0000);
  // Already on: nothing written.
  pci.set32(0x04, 0x0006);
  const uint32_t writes = pci.writes;
  CHECK(gen8_enable_function(config, &previous) && previous == 0x0006);
  CHECK(pci.writes == writes);
  gen8_restore_function(config, previous);
  CHECK(pci.writes == writes && pci.command() == 0x0006);
  // The bits do not stick.
  pci.set32(0x04, 0x0000);
  pci.stuck_command = true;
  CHECK(!gen8_enable_function(config, &previous));
  pci.stuck_command = false;
  pci.dead = true;
  CHECK(!gen8_enable_function(config, &previous));
  gen8_restore_function(config, 0x0006);   // a dead function: nothing written
}

void test_msi() {
  uint64_t address = 0;
  CHECK(gen8_msi_address(0, &address) && address == 0xFEE00000ull);
  CHECK(gen8_msi_address(0x23, &address) && address == 0xFEE23000ull);
  CHECK(gen8_msi_address(255, &address) && address == 0xFEEFF000ull);
  CHECK(!gen8_msi_address(256, &address));
  CHECK(!gen8_msi_address(~uint64_t{0}, &address));   // the host test stubs' "no core id"
  {
    FakeIntelGen8Pci pci;
    IntelGen8Msi msi(pci, kFunction);
    CHECK(msi.enable(0x41, 3));
    CHECK(msi.enabled());
    const uint16_t cap = FakeIntelGen8Pci::kMsiCapability;
    CHECK(pci.get32(cap + 4) == 0xFEE03000u && pci.get32(cap + 8) == 0 && pci.get32(cap + 12) == 0x41);
    CHECK(((pci.get32(cap) >> 16) & 1u) == 1);
    CHECK((pci.command() & 0x0400) != 0);   // INTx off while MSI delivers
    msi.disable();
    CHECK(!msi.enabled() && ((pci.get32(cap) >> 16) & 1u) == 0);
  }
  {
    FakeIntelGen8Pci pci;
    pci.has_msi = false;
    IntelGen8Msi msi(pci, kFunction);
    CHECK(!msi.enable(0x41, 0) && !msi.enabled());
  }
  {
    FakeIntelGen8Pci pci;
    pci.msi_refuses = true;
    IntelGen8Msi msi(pci, kFunction);
    CHECK(!msi.enable(0x41, 0) && !msi.enabled());
    CHECK((pci.command() & 0x0400) == 0);   // INTx left alone
  }
  {
    FakeIntelGen8Pci pci;
    IntelGen8Msi msi(pci, kFunction);
    const uint32_t writes = pci.writes;
    CHECK(!msi.enable(0x100, 0));
    CHECK(!msi.enable(0x41, 300));
    CHECK(pci.writes == writes && !msi.enabled());
  }
}

}  // namespace

int main() {
  test_config_access();
  test_bars();
  test_command();
  test_msi();
  if (g_failed) {
    printf("IntelGen8PciTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen8PciTest: all passed\n");
  return 0;
}
