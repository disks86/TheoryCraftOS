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

// Host test of docs/Hardware/Intel/XeHPG.md 9.6 (IntelXeHpgMocs.cpp): the values of both tables, the LNCF register packing, and programming
// them through the memory-and-submission unit's MCR access on DG2 and on both Meteor Lake GTs, with a register that does not hold its value
// and a dead device.
#include <stdio.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMocs.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_tables() {
  const MocsTable& d = mocs_table(Family::Dg2);
  CHECK(&d == &mocs_table(Family::AtsM));
  CHECK(d.count == 63 && d.lncf_registers == 32 && !d.has_global);
  CHECK(d.entries[0].l3 == 0x90 && d.entries[1].l3 == 0xd0 && d.entries[2].l3 == 0x50 && d.entries[3].l3 == 0xb0);
  for (uint32_t i = 4; i < 64; ++i) CHECK(d.entries[i].l3 == 0xb0);
  CHECK(lncf_register_value(d, 0) == (0x90u | (0xd0u << 16)));
  CHECK(lncf_register_value(d, 1) == (0x50u | (0xb0u << 16)));
  CHECK(lncf_register_value(d, 31) == (0xb0u | (0xb0u << 16)));
  const MocsTable& m = mocs_table(Family::MeteorLake);
  CHECK(&m == &mocs_table(Family::ArrowLake));
  CHECK(m.count == 16 && m.lncf_registers == 8 && m.has_global);
  const uint16_t l3[16] = {0xb0, 0xb0, 0x90, 0x90, 0xd0, 0xd0, 0x10, 0x10, 0x50, 0x50, 0xb0, 0xb0, 0xb0, 0xb0, 0xb0, 0x50};
  const uint32_t global[16] = {0, 0x100, 0x100, 0x10c, 0x100, 0x10c, 0x100, 0x10c, 0x100, 0x10c, 0x100, 0x100, 0x100, 0x100, 0x104, 0x100};
  for (uint32_t i = 0; i < 16; ++i) {
    CHECK(m.entries[i].l3 == l3[i]);
    CHECK(m.entries[i].global == global[i]);
  }
  CHECK(mocs_field(9) == 18 && mocs_field(63) == 126 && mocs_field(64) == 0);
}

void test_program_dg2() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  XeHpgIdentity id;
  CHECK(identify(0x56A0, 8, nullptr, &id) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, id, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
  CHECK(program_mocs(id, rig.mcr, false) == XeHpgStatus::Ok);
  const MocsTable& d = mocs_table(Family::Dg2);
  for (uint32_t j = 0; j < 32; ++j) CHECK(bar0.regs.peek(0xb020 + 4 * j) == lncf_register_value(d, j));
  CHECK(bar0.regs.writes_to(0x4000).empty());   // no global table on DG2
  CHECK(program_mocs(id, rig.mcr, true) == XeHpgStatus::BadArgument);
  // A register that does not hold its value.
  bar0.regs.poke(0xb040, 0);
  bar0.regs.define(0xb040).read_only();
  CHECK(program_mocs(id, rig.mcr, false) == XeHpgStatus::Invalid);
  bar0.regs.set_dead(true);
  CHECK(program_mocs(id, rig.mcr, false) != XeHpgStatus::Ok);
  CHECK(program_mocs(XeHpgIdentity{}, rig.mcr, false) == XeHpgStatus::BadArgument);
}

void test_program_mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  CHECK(identify(0x7D55, 0, &bar0.regs, &id) == XeHpgStatus::Ok);
  const MocsTable& m = mocs_table(Family::MeteorLake);
  {
    xehpgtest::GtRig primary(bar0, time, id, false, {0xFF, 0x1, 0x1u << 4, 0, 4});
    CHECK(program_mocs(id, primary.mcr, false) == XeHpgStatus::Ok);
    for (uint32_t i = 0; i < 16; ++i) CHECK(bar0.regs.peek(0x4000 + 4 * i) == m.entries[i].global);
    for (uint32_t j = 0; j < 8; ++j) CHECK(bar0.regs.peek(0xb020 + 4 * j) == lncf_register_value(m, j));
    CHECK(bar0.regs.writes_to(0xb040).empty());   // only eight LNCF registers
  }
  {
    xehpgtest::GtRig media(bar0, time, id, true, {}, {0x05, 0x01});
    CHECK(program_mocs(id, media.mcr, true) == XeHpgStatus::Ok);
    for (uint32_t i = 0; i < 16; ++i) CHECK(bar0.regs.peek(xehpgtest::kMedia + 0x4000 + 4 * i) == m.entries[i].global);
    for (uint32_t j = 0; j < 8; ++j) CHECK(bar0.regs.peek(xehpgtest::kMedia + 0xb020 + 4 * j) == lncf_register_value(m, j));
  }
}

}  // namespace

int main() {
  test_tables();
  test_program_dg2();
  test_program_mtl();
  if (g_failed) {
    printf("IntelXeHpgMocsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgMocsTest: all passed\n");
  return 0;
}
