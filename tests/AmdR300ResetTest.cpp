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

// GPU soft reset of R300-R500 and RS4xx-RS7xx (AMD/R300/AmdR300Reset) against docs/Hardware/AMD/R300.md 15.3: the exact register and
// configuration-space order of the legacy and the AVIVO form, the waits, the busy check after the pulses, and the cases where nothing
// may be done (engine idle, no PCI access, a device that reads all ones).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdR300Pci.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Reset.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kBusy = reset_reg::kRbbmGuiActive | reset_reg::kRbbmVapBusy | reset_reg::kRbbmGaBusy | (1u << 16);

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  BusFacts bus;
  bus.pcie_capability = true;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

// RBBM_SOFT_RESET as 15.3 describes its effect: the VAP and GA pulse ends their busy bits, the CP pulse the CP and GUI busy bits.
struct Rig {
  explicit Rig(uint16_t id, bool vap_stuck = false)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        pci(id), mc(access, layout()) {
    model.define(0x03C2).width(1);
    model.poke(0x0150, 0x14);
    spaces.set_mc(0x08, 1u << 4);
    spaces.set_mc(0x00, 0x3);
    spaces.set_mc(0x90, 1);
    model.poke(reset_reg::kRbbmStatus, kBusy);
    model.define(reset_reg::kRbbmSoftReset).on_write([this, vap_stuck](uint64_t v) {
      if ((v & (reset_reg::kSoftResetVap | reset_reg::kSoftResetGa)) != 0 && !vap_stuck)
        model.poke_bits(reset_reg::kRbbmStatus, 0, reset_reg::kRbbmVapBusy | reset_reg::kRbbmGaBusy);
      if ((v & reset_reg::kSoftResetCp) != 0) model.poke_bits(reset_reg::kRbbmStatus, 0, reset_reg::kRbbmGuiActive | (1u << 16));
    });
    pci.set_dword(0x04, 0x02B00007);   // status bits set, memory, I/O and bus master on
    pci.set_dword(0x10, 0xD0000008);
    pci.set_dword(0x18, 0xFE9F0000);
    pci.set_dword(0x3C, 0x0000010B);
  }
  static AddressLayout layout() {
    AddressLayout l;
    l.vram_start = 0xD0000000, l.vram_end = 0xDFFFFFFF;
    return l;
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  FakeAmdR300Pci pci;
  AmdR300MemoryController mc;
};

void check_pci_sequence(const FakeAmdR300Pci& pci) {
  const std::vector<FakeAmdR300Pci::ConfigWrite> w = pci.writes();
  // The bus-master bit off (status half written as zeros), then dwords 15 down to 1, the command register last with bus master on.
  CHECK(w.size() == 16);
  if (w.size() != 16) return;
  CHECK(w[0].offset == 0x04 && w[0].value == 0x0003);
  for (uint32_t i = 1; i < 16; ++i) CHECK(w[i].offset == (16 - i) * 4);
  CHECK(w[15].value == 0x0007);
  CHECK(w[15 - (0x10 / 4 - 1)].value == 0xD0000008);   // BAR 0 restored
  CHECK(pci.bus_master());
  CHECK((pci.dword(0x04) >> 16) == 0x02B0);            // no status bit cleared by the restore
  CHECK(pci.foreign_accesses() == 0);
}

void test_legacy() {
  Rig rig(0x4E44);   // R300
  rig.model.poke(reset_reg::kCpRbCntl, 0x00020914);
  rig.model.poke(reset_reg::kBusCntl, 0x00000101);
  AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
  CHECK(reset.engine_busy());
  rig.model.clear_log();
  const uint64_t before = rig.time.total_delay_us();
  const ResetResult result = reset.reset();
  CHECK(result.status == ResetStatus::Done);
  CHECK((result.rbbm_status & (reset_reg::kRbbmVapBusy | reset_reg::kRbbmGaBusy)) == 0);
  CHECK(rig.model.wrote_in_order({
      {0x0740, 0},                                       // display stop (9.2): CP queue off
      {0x0260, 1u << 31},                                // cursor lock: the legacy display stop ran
      {reset_reg::kCpCsqCntl, 0},                        // step 2
      {reset_reg::kCpRbCntl, 0x00020914u | (1u << 31)},
      {reset_reg::kCpRbRptrWr, 0},
      {reset_reg::kCpRbWptr, 0},
      {reset_reg::kCpRbCntl, 0x00020914u},
      {reset_reg::kBusCntl, 0x101u | 0x44u},             // step 4
      {reset_reg::kBusCntl, 0x101u | 0x42u},
      {reset_reg::kBusCntl, 0x101u | 0x40u},
      {reset_reg::kRbbmSoftReset, reset_reg::kSoftResetVap | reset_reg::kSoftResetGa},   // step 5
      {reset_reg::kRbbmSoftReset, 0},
      {reset_reg::kRbbmSoftReset, reset_reg::kSoftResetCp},                             // step 6
      {reset_reg::kRbbmSoftReset, 0},
      {reset_reg::kBusCntl, 0x101u},                     // step 7: bus mastering on again
      {0x023C, 0xD0000000u},                             // step 9: display resume
  }));
  CHECK(rig.model.read_count(reset_reg::kRbbmSoftReset) == 2);
  CHECK(rig.time.total_delay_us() - before == 3 * 1000 + 1000 + 2 * (500'000 + 1000));
  check_pci_sequence(rig.pci);
  CHECK(rig.model.violations().empty() && rig.spaces.protocol_errors() == 0);
}

void test_avivo() {
  Rig rig(0x7140);   // RV515
  rig.model.poke(reset_reg::kCpRbCntl, 0x00000914);
  AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
  rig.model.clear_log();
  const uint64_t before = rig.time.total_delay_us();
  const ResetResult result = reset.reset();
  CHECK(result.status == ResetStatus::Done && result.display_timeouts == 0);
  CHECK(rig.model.writes_to(reset_reg::kBusCntl).empty());
  CHECK(rig.model.writes_to(reset_reg::kRbbmSoftReset) ==
        std::vector<uint64_t>({reset_reg::kSoftResetVap | reset_reg::kSoftResetGa, 0, reset_reg::kSoftResetCp, 0, reset_reg::kSoftResetMc, 0}));
  CHECK(rig.model.wrote_in_order({
      {0x0300, 0},   // AVIVO display stop: VGA render off
      {reset_reg::kCpCsqCntl, 0},
      {reset_reg::kCpRbCntl, 0x914u | (1u << 31)},
      {reset_reg::kCpRbRptrWr, 0},
      {reset_reg::kCpRbWptr, 0},
      {reset_reg::kCpRbCntl, 0x914u},
      {reset_reg::kRbbmSoftReset, reset_reg::kSoftResetMc},
      {0x6110, 0xD0000000u},   // AVIVO display resume
  }));
  // 1 ms after the bus-master bit, three pulses, and the display stop (100 us) and resume (1 ms) waits.
  CHECK(rig.time.total_delay_us() - before == 1000 + 3 * (500'000 + 1000) + 100 + 1000);
  check_pci_sequence(rig.pci);
  CHECK(rig.model.violations().empty() && rig.spaces.protocol_errors() == 0);
}

void test_failures() {
  {
    Rig rig(0x4E44, true);   // VAP stays busy: Failed, but the display is resumed and PCI restored
    AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
    const ResetResult result = reset.reset();
    CHECK(result.status == ResetStatus::Failed && (result.rbbm_status & reset_reg::kRbbmVapBusy) != 0);
    CHECK(rig.pci.bus_master());
    CHECK(!rig.model.writes_to(0x023C).empty());
    CHECK(reset_status_name(result.status)[0] != '?');
  }
  {
    Rig rig(0x791E, true);   // RS690, AVIVO form
    AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
    CHECK(reset.reset().status == ResetStatus::Failed);
    CHECK(rig.model.writes_to(reset_reg::kBusCntl).empty());
  }
  {
    Rig rig(0x4E44);   // idle: nothing to do, nothing written
    rig.model.poke(reset_reg::kRbbmStatus, 0);
    AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
    rig.model.clear_log();
    CHECK(reset.reset().status == ResetStatus::NotNeeded);
    CHECK(rig.model.write_count() == 0 && rig.pci.writes().empty());
    CHECK(reset.reset(true).status == ResetStatus::Done);   // forced
    CHECK(rig.pci.writes().size() == 16);
  }
  {
    Rig rig(0x4E44);   // no PCI access
    AmdR300Reset reset(rig.access, nullptr, {1, 0, 0}, rig.mc);
    rig.model.clear_log();
    CHECK(reset.reset().status == ResetStatus::NoPci);
    CHECK(rig.model.write_count() == 0);
  }
  {
    Rig rig(0x7140);   // all ones
    rig.model.set_dead(true);
    AmdR300Reset reset(rig.access, &rig.pci, {1, 0, 0}, rig.mc);
    rig.model.clear_log();
    CHECK(reset.reset(true).status == ResetStatus::DeviceLost);
    CHECK(rig.model.write_count() == 0 && rig.pci.writes().empty());
  }
}

}  // namespace

int main() {
  test_legacy();
  test_avivo();
  test_failures();
  if (g_failed != 0) {
    printf("AmdR300ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300ResetTest: all passed\n");
  return 0;
}
