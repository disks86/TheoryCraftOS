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

// Host test of docs/Hardware/Intel/XeHPG.md 9.9 (IntelXeHpgAuxTable.cpp): the entry formats, the per-engine registers, the context setup
// and invalidation command sequences, and the table itself walked independently from its memory (a walker written here from 9.9, not
// the driver's translate), with allocation failure at every index, overlapping maps and unmapping.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "DmaArena.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

// An independent walker of 9.9: reads the tables at their bus addresses as the hardware would.
uint64_t read_entry(uint64_t table, uint32_t index) {
  uint64_t value = 0;
  memcpy(&value, reinterpret_cast<const void*>(table + 8ull * index), 8);   // test code: the arena is mapped 1:1
  return value;
}

bool hardware_walk(uint64_t root, uint64_t main, uint64_t* ccs) {
  const uint64_t e3 = read_entry(root, (main >> 36) & 0xfff);
  if ((e3 & 1) == 0) return false;
  const uint64_t e2 = read_entry(e3 & 0xffffffff8000ull, (main >> 24) & 0xfff);
  if ((e2 & 1) == 0) return false;
  if ((e2 & 0x7fe) != 0) return false;   // the L1 table is 2 KiB aligned: no other low bits
  const uint64_t e1 = read_entry(e2 & 0xfffffffff800ull, (main >> 20) & 0xf);
  if ((e1 & 1) == 0) return false;
  if ((e1 >> 52) != 0) return false;     // format bits written 0
  *ccs = e1 & 0xfffffffff000ull;
  return true;
}

void test_entries_and_registers() {
  uint64_t e = 0;
  CHECK(aux_l3_entry(0x8000, &e) && e == 0x8001);
  CHECK(!aux_l3_entry(0x4000, &e));                 // L2 tables are 32 KiB aligned
  CHECK(aux_l2_entry(0x800, &e) && e == 0x801);
  CHECK(!aux_l2_entry(0x400, &e));
  CHECK(aux_l1_entry(0x1000, &e) && e == 0x1001);
  CHECK(!aux_l1_entry(0x100, &e));
  CHECK(!aux_l1_entry(1ull << 48, &e));
  CHECK(aux_l1_index(0x00f0'0000) == 0xf && aux_l2_index(0xf00'0000) == 0xf && aux_l3_index(0xf'0000'0000ull) == 0);
  CHECK(aux_l3_index(0xfff0'0000'0000ull) == 0xfff);
  AuxEngineRegisters r;
  const struct {
    EngineClass c;
    uint32_t i, low;
  } rows[] = {{EngineClass::Render, 0, 0x4200},       {EngineClass::Video, 0, 0x4210},        {EngineClass::Video, 1, 0x4220},
              {EngineClass::Video, 2, 0x4290},        {EngineClass::Video, 3, 0x42a0},        {EngineClass::VideoEnhance, 0, 0x4230},
              {EngineClass::VideoEnhance, 1, 0x42b0}, {EngineClass::Compute, 0, 0x42c0},      {EngineClass::Copy, 0, 0x4240}};
  for (const auto& row : rows) {
    CHECK(aux_engine_registers(row.c, row.i, &r));
    CHECK(r.base_low == row.low && r.base_high == row.low + 4 && r.invalidate == row.low + 8);
  }
  CHECK(!aux_engine_registers(EngineClass::Video, 4, &r));
  CHECK(!aux_engine_registers(EngineClass::Compute, 1, &r));
  CHECK(!aux_engine_registers(EngineClass::Other, 0, &r));
}

void test_commands() {
  const XeHpgIdentity m = mtl();
  uint32_t space[32] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 32));
  const uint64_t root = 0x1'2345'8000ull;
  CHECK(emit_aux_context_setup(m, w, EngineClass::Render, root) == XeHpgStatus::Ok);
  const uint32_t render[9] = {0x11000007u, 0x4200, 0x23458000u, 0x4204, 1, 0x42c0, 0x23458000u, 0x42c4, 1};
  CHECK(w.count() == 9);
  for (uint32_t i = 0; i < 9; ++i) CHECK(space[i] == render[i]);
  IntelMemCommandWriter v(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_context_setup(m, v, EngineClass::Video, root) == XeHpgStatus::Ok);
  CHECK(space[1] == 0x4210 && space[5] == 0x4290 && space[7] == 0x4294);
  IntelMemCommandWriter e(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_context_setup(m, e, EngineClass::VideoEnhance, root) == XeHpgStatus::Ok);
  CHECK(e.count() == 5 && space[0] == 0x11000003u && space[1] == 0x4230 && space[3] == 0x4234);
  IntelMemCommandWriter c(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_context_setup(m, c, EngineClass::Copy, root) == XeHpgStatus::Ok);
  CHECK(space[1] == 0x4240);

  IntelMemCommandWriter i(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_invalidate(m, i, EngineClass::Video, 2, true) == XeHpgStatus::Ok);
  const uint32_t inv[7] = {0x11000001u | (1u << 17), 0x4298, 1, 0x0e000002u | (1u << 16) | (1u << 15) | (4u << 12), 0, 0x4298, 0};
  CHECK(i.count() == 7);
  for (uint32_t k = 0; k < 7; ++k) CHECK(space[k] == inv[k]);
  IntelMemCommandWriter i2(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_invalidate(m, i2, EngineClass::Compute, 0, false) == XeHpgStatus::Ok);
  CHECK(space[0] == 0x11000001u && space[1] == 0x42c8);

  IntelMemCommandWriter bad(ArrayView<uint32_t>(space, 32));
  CHECK(emit_aux_context_setup(dg2(), bad, EngineClass::Render, root) == XeHpgStatus::Unsupported);   // flat CCS instead
  CHECK(emit_aux_context_setup(m, bad, EngineClass::Render, root + 0x1000) == XeHpgStatus::BadArgument);
  CHECK(emit_aux_context_setup(m, bad, EngineClass::Other, root) == XeHpgStatus::Unsupported);
  CHECK(emit_aux_invalidate(m, bad, EngineClass::Video, 5, false) == XeHpgStatus::BadArgument);
  CHECK(emit_aux_invalidate(dg2(), bad, EngineClass::Render, 0, false) == XeHpgStatus::Unsupported);
  CHECK(emit_aux_invalidate(XeHpgIdentity{}, bad, EngineClass::Render, 0, false) == XeHpgStatus::BadArgument);
  CHECK(bad.count() == 0);
  uint32_t small[6] = {};
  IntelMemCommandWriter full(ArrayView<uint32_t>(small, 6));
  CHECK(emit_aux_invalidate(m, full, EngineClass::Render, 0, true) == XeHpgStatus::NoSpace);
  CHECK(emit_aux_context_setup(m, full, EngineClass::Render, root) == XeHpgStatus::NoSpace);
  CHECK(full.count() == 0);
}

void test_table() {
  const XeHpgIdentity m = mtl();
  drivertest::DmaArena arena;
  {
    XeHpgAuxTable t(arena);
    CHECK(t.map(0, 0x1000, 1u << 20) == XeHpgStatus::NotReady);
    CHECK(t.initialize(dg2()) == XeHpgStatus::Unsupported);
    CHECK(t.initialize(m) == XeHpgStatus::Ok);
    CHECK((t.root() & 0x7fff) == 0 && t.table_count() == 1);
    // 3 MiB of main surface across an L2 boundary (16 MiB) and an L3 boundary (64 GiB) at once is two maps.
    const uint64_t main1 = (16ull << 20) - (1ull << 20);
    CHECK(t.map(main1, 0x10'0000'0000ull, 3ull << 20) == XeHpgStatus::Ok);
    uint64_t ccs = 0;
    CHECK(hardware_walk(t.root(), main1, &ccs) && ccs == 0x10'0000'0000ull);
    CHECK(hardware_walk(t.root(), main1 + (1ull << 20), &ccs) && ccs == 0x10'0000'1000ull);
    CHECK(hardware_walk(t.root(), main1 + (2ull << 20) + 0x5000, &ccs) && ccs == 0x10'0000'2000ull);
    CHECK(t.translate(main1 + (2ull << 20) + 0x5000).value() == 0x10'0000'2000ull + 0x50);
    CHECK(!hardware_walk(t.root(), main1 - (1ull << 20), &ccs));
    const uint64_t main2 = 0x10'0000'0000ull;   // L3 index 1
    CHECK(t.map(main2, 0x20'0000'0000ull, 1ull << 20) == XeHpgStatus::Ok);
    CHECK(hardware_walk(t.root(), main2, &ccs) && ccs == 0x20'0000'0000ull);
    CHECK(t.table_count() == 1 + 2 + 3);   // L3, two L2, three L1
    // Overlap: nothing changed.
    CHECK(t.map(main1 + (2ull << 20), 0x30'0000'0000ull, 2ull << 20) == XeHpgStatus::Busy);
    CHECK(!hardware_walk(t.root(), main1 + (3ull << 20), &ccs));
    CHECK(hardware_walk(t.root(), main1 + (2ull << 20), &ccs) && ccs == 0x10'0000'2000ull);
    // Rules.
    CHECK(t.map(main1 + 4096, 0x1000, 1ull << 20) == XeHpgStatus::BadArgument);
    CHECK(t.map(0x4000'0000, 0x1100, 1ull << 20) == XeHpgStatus::BadArgument);
    CHECK(t.map(0x4000'0000, 0x1000, 4096) == XeHpgStatus::BadArgument);
    CHECK(t.map((1ull << 48) - (1ull << 20), 0x1000, 2ull << 20) == XeHpgStatus::BadArgument);
    CHECK(t.map(0x4000'0000, 0, 1ull << 20) == XeHpgStatus::BadArgument);
    // Unmap.
    CHECK(!t.needs_invalidate());
    CHECK(t.unmap(main1, 1ull << 20) == XeHpgStatus::Ok);
    CHECK(t.needs_invalidate());
    CHECK(!hardware_walk(t.root(), main1, &ccs));
    CHECK(hardware_walk(t.root(), main1 + (1ull << 20), &ccs));
    t.invalidated();
    CHECK(t.unmap(main1, 1ull << 20) == XeHpgStatus::Ok && !t.needs_invalidate());   // nothing was mapped there
    CHECK(t.unmap(main1, 4096) == XeHpgStatus::BadArgument);
    CHECK(t.map(main1, 0x40'0000'0000ull, 1ull << 20) == XeHpgStatus::Ok);           // the table is kept for the next map
    CHECK(t.table_count() == 6);
    t.shutdown();
    CHECK(!t.ready() && arena.live_device_allocations() == 0);
  }
  // Allocation failure at every index: nothing mapped after a failure.
  for (uint32_t n = 0;; ++n) {
    XeHpgAuxTable t(arena);
    CHECK(t.initialize(m) == XeHpgStatus::Ok);
    arena.fail_after(n);
    const XeHpgStatus st = t.map((16ull << 20) - (1ull << 20), 0x10'0000'0000ull, 3ull << 20);
    arena.clear_failures();
    if (st == XeHpgStatus::Ok) break;
    CHECK(st == XeHpgStatus::OutOfMemory);
    uint64_t ccs = 0;
    for (uint64_t k = 0; k < 3; ++k) CHECK(!hardware_walk(t.root(), (15ull << 20) + (k << 20), &ccs));
    CHECK(t.map((16ull << 20) - (1ull << 20), 0x10'0000'0000ull, 3ull << 20) == XeHpgStatus::Ok);   // and it works afterwards
    if (n > 32) {
      CHECK(false);
      break;
    }
  }
  CHECK(arena.live_device_allocations() == 0);
  {
    drivertest::DmaArena tiny(16 * 1024);
    XeHpgAuxTable t(tiny);
    CHECK(t.initialize(m) == XeHpgStatus::OutOfMemory);
    CHECK(!t.ready());
  }
}

}  // namespace

int main() {
  test_entries_and_registers();
  test_commands();
  test_table();
  if (g_failed != 0) {
    printf("IntelXeHpgAuxTableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgAuxTableTest: all passed\n");
  return 0;
}
