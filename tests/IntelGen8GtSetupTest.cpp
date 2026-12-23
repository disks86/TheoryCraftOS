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

// The GT setup of docs/Hardware/Intel/Gen8Broadwell.md section 7 step 7 and the global workarounds of 16.2 against the register model:
// the Broadwell and Cherryview write sequences and their order, the eDRAM hash mask, the L3SQCREG1 credit procedure (DOP clock gating
// off around it, the read-back, restore on failure), the GTT part through the memory-and-submission unit, a dead GT and a well that
// never wakes.
#include <stdio.h>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GtSetup.hpp"

using namespace hardware::intel_gen8;
using drivertest::IntelGen8Rig;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIdicr = 0x9008, kEcochk = 0x4090, kFfMode = 0x20a0, kPsmi = 0x2050, kUcg6 = 0x9430, kUcg1 = 0x9400;
constexpr uint32_t kMisc = 0x9424, kSqc1 = 0xb100;

void test_broadwell() {
  IntelGen8Rig rig(0x1616);
  rig.gt.regs.poke(kFfMode, 0x000A8000u);   // bits 19 and 15 set, bit 17 left alone
  rig.gt.regs.poke(kMisc, 0x5);
  rig.gt.regs.poke(kSqc1, 0x7F000000u | 0x00ffc000u | 0x3FFFu);
  rig.gt.regs.poke(kEcochk, 0x1);
  CHECK(IntelGen8GtSetup::apply(rig.uncore, rig.info, false) == MemStatus::Ok);
  const uint32_t sqc = 0x7F000000u | (15u << 19) | (1u << 14) | 0x3FFFu;
  CHECK(rig.gt.regs.wrote_in_order({
      {kEcochk, 0x41},
      {kFfMode, 0x00020000u},
      {kPsmi, 0x10001000u},
      {kUcg6, 1u << 14},
      {kMisc, 0x4},
      {kSqc1, sqc},
      {kMisc, 0x5},
      {kUcg1, 1u << 16},
  }));
  CHECK(rig.gt.regs.writes_to(kIdicr).empty());   // no eDRAM
  CHECK(rig.gt.regs.read_count(kSqc1) == 2);      // the read and the read-back
  CHECK(rig.gt.regs.violations().empty());
  CHECK(rig.fw.users(hardware::intel_mem::Domain::Render) == 0);   // the wells were given back
}

void test_broadwell_edram() {
  IntelGen8Rig rig(0x1622, 0, true);
  rig.gt.regs.poke(kIdicr, 0x00000003u);
  CHECK(IntelGen8GtSetup::apply(rig.uncore, rig.info, true) == MemStatus::Ok);
  CHECK(rig.gt.regs.writes_to(kIdicr) == std::vector<uint64_t>{0x000F0003u});
  CHECK(rig.gt.regs.wrote_in_order({{kIdicr, 0x000F0003u}, {kEcochk, 0x40}}));
}

void test_cherryview() {
  IntelGen8Rig rig(0x22b0);
  rig.gt.regs.poke(kMisc, 0x1);
  CHECK(IntelGen8GtSetup::apply(rig.uncore, rig.info, true) == MemStatus::Ok);   // eDRAM ignored on Cherryview
  CHECK(rig.gt.regs.writes_to(kIdicr).empty());
  CHECK(rig.gt.regs.writes_to(kEcochk).empty());
  CHECK(rig.gt.regs.wrote_in_order({
      {kFfMode, 0},
      {kPsmi, 0x10001000u},
      {kUcg1, 1u << 7},
      {kUcg6, 1u << 14},
      {kMisc, 0},
      {kSqc1, (19u << 19) | (1u << 14)},
      {kMisc, 1},
  }));
  CHECK(rig.gt.regs.violations().empty());
}

void test_credits() {
  CHECK(gen8_l3_credits(Gen8Platform::Broadwell).general == 30 && gen8_l3_credits(Gen8Platform::Cherryview).general == 38);
  IntelGen8Rig rig(0x1616);
  CHECK(IntelGen8GtSetup::program_l3_credits(rig.uncore, {64, 2}) == MemStatus::BadArgument);
  CHECK(IntelGen8GtSetup::program_l3_credits(rig.uncore, {31, 2}) == MemStatus::BadArgument);
  CHECK(rig.gt.regs.write_count() == 0 || rig.gt.regs.writes_to(kSqc1).empty());
  // L3SQCREG1 reads all-ones: DOP clock gating is restored all the same.
  rig.gt.regs.poke(kMisc, 0x1);
  rig.gt.regs.define(kSqc1).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
  CHECK(IntelGen8GtSetup::program_l3_credits(rig.uncore, {30, 2}) == MemStatus::Dead);
  CHECK(rig.gt.regs.writes_to(kMisc) == (std::vector<uint64_t>{0, 1}));
  CHECK(rig.gt.regs.writes_to(kSqc1).empty());
}

void test_failures() {
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.wells_answer = false;
    CHECK(IntelGen8GtSetup::apply(rig.uncore, rig.info, false) == MemStatus::NoWake);
    CHECK(rig.gt.regs.writes_to(kEcochk).empty());
  }
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.regs.define(kEcochk).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
    CHECK(IntelGen8GtSetup::apply(rig.uncore, rig.info, false) == MemStatus::Dead);
    CHECK(rig.gt.regs.writes_to(kEcochk).empty());
    CHECK(rig.gt.regs.writes_to(kPsmi).empty());
  }
}

void test_gtt_part() {
  IntelGen8Rig rig(0x1616);
  CHECK(IntelGen8GtSetup::apply_gtt_part(rig.uncore) == MemStatus::Ok);
  CHECK(rig.gt.regs.writes_to(0x4dd4) == std::vector<uint64_t>{0x67f1427fu});
  CHECK(rig.gt.regs.writes_to(0x4024) == std::vector<uint64_t>{0xf0007fffu});
  CHECK(!rig.gt.regs.writes_to(0x40e0).empty() && !rig.gt.regs.writes_to(0x40e4).empty());
  IntelGen8Rig chv(0x22b3);
  CHECK(IntelGen8GtSetup::apply_gtt_part(chv.uncore) == MemStatus::Ok);
  CHECK(chv.gt.regs.writes_to(0x4dd4) == std::vector<uint64_t>{0x5ff101ffu});
}

}  // namespace

int main() {
  test_broadwell();
  test_broadwell_edram();
  test_cherryview();
  test_credits();
  test_failures();
  test_gtt_part();
  if (g_failed) {
    printf("IntelGen8GtSetupTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8GtSetupTest: all passed\n");
  return 0;
}
