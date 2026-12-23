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

// Host test of the Cloud AI 100 PCI layer (QcomAicPci, docs/Hardware/Qualcomm/CloudAi100.md 4.1 and 7.1) against tests/FakeQcomAicPci.hpp: BAR decoding
// and sizing with decoding switched off, the family's BAR mask, the size and assignment checks, the command register and the DMA ownership.
#include <stdio.h>
#include <string>
#include "FakeQcomAicPci.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicPci.hpp"

using namespace hardware::qcom_aic;
using drivertest::FakeQcomAicPci;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr hardware::PciAddress kAddress{3, 0, 0};

void test_aic100() {
  FakeQcomAicPci pci(0xa100);
  pci.set32(4, 0x00100006u);   // memory and bus master on, as the firmware may leave it; a status bit set
  uint8_t before[256];
  for (int i = 0; i < 256; ++i) before[i] = pci.config[i];
  QcomAicPci function(pci, kAddress);
  CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::Ok);
  CHECK(pci.violations.empty());
  CHECK(function.memory_bar_mask() == 0x15);
  CHECK(function.bar(0).is64 && function.bar(0).size == 4096 && function.bar(2).size == (2u << 20) && function.bar(4).size == (64u << 10));
  CHECK(function.mhi_base() == pci.bar_base(0) && function.dbc_base() == pci.bar_base(2) && function.mhi_base() >= 0x40'0000'0000ull);
  // Everything put back: BARs, the command register (and the status half never written with ones).
  bool same = true;
  for (int i = 0; i < 256; ++i) same &= before[i] == pci.config[i];
  CHECK(same);
  CHECK(pci.log.front().offset == 4 && (pci.log.front().value & 0xffff0000u) == 0 && (pci.log.front().value & 3u) == 0);
  CHECK(pci.log.back().offset == 4 && pci.log.back().value == 0x0006u);
  // Enable: memory and bus master, DMA claimed; disable takes both back.
  drivertest::FakeQcomAicDmaOwnership ownership;
  pci.set32(4, 0);
  function.enable();
  CHECK(pci.command() == (kPciCommandMemory | kPciCommandBusMaster) && ownership.claims == 1 && function.enabled());
  function.enable();   // twice: nothing more
  CHECK(ownership.claims == 1);
  function.disable();
  CHECK(pci.command() == 0 && ownership.releases == 1 && !function.enabled());
  function.disable();
  CHECK(ownership.releases == 1);
  function.enable();
}

void test_aic200() {
  FakeQcomAicPci pci(0xa110);
  QcomAicPci function(pci, kAddress);
  CHECK(function.probe(family_config(Family::Aic200)) == PciStatus::Ok);
  CHECK(function.memory_bar_mask() == 0x17 && !function.bar(1).is64 && function.mhi_base() == pci.bar_base(1));
  CHECK(pci.violations.empty());
  // The AIC100 mask does not fit an AIC200's BARs.
  CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::WrongBars);
}

void test_refusals() {
  {
    FakeQcomAicPci pci(0xa100);
    pci.remove_bar(4);
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::WrongBars);
    CHECK(function.memory_bar_mask() == 0x05);
  }
  {
    FakeQcomAicPci pci(0xa100);
    uint64_t next = 0x50'0000'0000ull;
    pci.remove_bar(4);                   // BAR4 as a 32-bit BAR, and a BAR too many at 5
    pci.add_bar(4, 64u << 10, next, false);
    pci.add_bar(5, 4096, next, false);
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::WrongBars);
    CHECK(function.memory_bar_mask() == 0x35);
  }
  {
    FakeQcomAicPci pci(0xa100);
    pci.set32(0x10, 4);   // BAR0 implemented but not assigned
    pci.set32(0x14, 0);
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::BarUnassigned);
  }
  {
    FakeQcomAicPci pci(0xa100);
    pci.bar_size[2] = 0x20000;   // a DBC BAR without room for the 16 windows
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::BarTooSmall);
  }
  {
    FakeQcomAicPci pci(0xa100);
    pci.bar_size[0] = 2048;   // MHI BAR below 4 KiB
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::BarTooSmall);
  }
  {
    FakeQcomAicPci pci(0xa100);
    pci.present = false;
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::Absent);
    CHECK(pci.log.empty());   // nothing written to a function that is not there
  }
  {
    FakeQcomAicPci pci(0xa100);
    pci.set32(0, 0x10021002u);   // another vendor at that address
    QcomAicPci function(pci, kAddress);
    CHECK(function.probe(family_config(Family::Aic100)) == PciStatus::Absent);
  }
  CHECK(std::string(pci_status_name(PciStatus::WrongBars)) == "memory BARs do not match the family");
}

}  // namespace

int main() {
  test_aic100();
  test_aic200();
  test_refusals();
  if (g_failed) {
    printf("QcomAicPciTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomAicPciTest: all passed\n");
  return 0;
}
