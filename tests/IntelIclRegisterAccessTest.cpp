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

// docs/Hardware/Intel/Gen11IceLake.md 18 item 16: every register the unit writes, checked against the PRM's access types
// (Gen11IceLake.RegisterAccess.md, generated into IntelIclRegisterAccess.hpp). The generated table itself (order, the masked registers
// the main document names), the workaround lists (a masked row is a masked register and the other way round, no row on a read-only
// register or read-only bits), the 11.4 register values (enable bits on every masked one), and every MMIO write of a full GT bring-up
// with requests on every engine, on Ice Lake and Elkhart Lake (no write to a read-only register or to read-only bits only, every write
// to a masked register carries enable bits, and sets no value bit without its enable bit).
#include <stdio.h>
#include <set>
#include "FakeIntelIclBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using drivertest::FakeIntelIclBoard;
using intel_mem::MemStatus;

static void test_table() {
  CHECK(access::kRegisterCount > 2000 && access::kMaskedCount >= 20);
  bool sorted = true;
  for (uint32_t i = 1; i < access::kRegisterCount; ++i) sorted &= access::kRegisters[i - 1].offset < access::kRegisters[i].offset;
  CHECK(sorted);
  // Every entry is found by its own offset; offsets between entries are not.
  bool found = true;
  for (const access::RegisterAccess& r : access::kRegisters) found &= access::find(r.offset) == &r;
  CHECK(found);
  CHECK(access::find(0x2001) == nullptr && access::find(0xFFFFFFFFu) == nullptr && access::find(0) != nullptr);
  // Masked registers the main document names (5.2, 11.4), on every engine where they are per engine.
  for (uint32_t base : {0x2000u, 0x22000u, 0x1C0000u, 0x1D0000u, 0x1C8000u}) {
    for (uint32_t rel : {0x9Cu, 0xC0u, 0x29Cu}) {
      const access::RegisterAccess* r = access::find(base + rel);
      CHECK(r != nullptr && (r->flags & access::kMasked) != 0);
    }
  }
  for (uint32_t off : {0x7000u, 0x7008u, 0xE18Cu}) {
    const access::RegisterAccess* r = access::find(off);
    CHECK(r != nullptr && (r->flags & access::kMasked) != 0);
  }
  // Not masked: L3CNTLREG (written whole), TCCNTLREG; reset values the PRM prints.
  const access::RegisterAccess* l3 = access::find(0x7034);
  CHECK(l3 && (l3->flags & access::kMasked) == 0 && (l3->flags & access::kReadOnly) == 0);
  const access::RegisterAccess* tc = access::find(0xB0A4);
  CHECK(tc && (tc->flags & access::kMasked) == 0 && tc->reset_known == 0xFFFFFFFFu && tc->reset == 0x5);
  // Engine registers of engines no Gen11 part has are not in the table (POCS 0x18000 + ...).
  CHECK(access::find(0x1809C) == nullptr);
}

// A write breaks the PRM's rules: the description, or nullptr.
static const char* violation(uint32_t offset, uint64_t value) {
  const access::RegisterAccess* r = access::find(offset);
  if (r == nullptr) return nullptr;
  if (r->flags & access::kReadOnly) return "read-only register";
  if (r->flags & access::kMasked) {
    const uint32_t enable = static_cast<uint32_t>(value >> 16) & 0xFFFFu;
    if (enable == 0) return "masked register without enable bits";
    if ((static_cast<uint32_t>(value) & 0xFFFFu & ~enable) != 0) return "masked register: value bit without its enable bit";
  }
  return nullptr;
}

static void test_violation_checks() {
  // The checker itself: a masked write without enables, a value bit without its enable, a read-only register.
  CHECK(violation(0x209C, 0x00000100u) != nullptr);
  CHECK(violation(0x209C, 0x01000300u) != nullptr);
  CHECK(violation(0x209C, 0x01000100u) == nullptr && violation(0x209C, 0x01000000u) == nullptr);
  uint32_t read_only = 0;
  for (const access::RegisterAccess& r : access::kRegisters) {
    if (r.flags & access::kReadOnly) {
      read_only = r.offset;
      break;
    }
  }
  CHECK(read_only != 0 && violation(read_only, 0) != nullptr);
  CHECK(violation(0x2001, 0) == nullptr);   // not described: not judged
}

static void test_workaround_lists() {
  const ArrayView<const IclWorkaround> lists[3] = {gt_workarounds(), render_workarounds(), context_workarounds()};
  uint32_t checked = 0;
  for (const ArrayView<const IclWorkaround>& list : lists) {
    for (const IclWorkaround& w : list) {
      const access::RegisterAccess* r = access::find(w.offset);
      if (r == nullptr) continue;   // the open PRM does not describe every register (RegisterAccess.md "How to read it")
      ++checked;
      const bool masked_row = (w.flags & kWaMasked) != 0;
      const bool masked_reg = (r->flags & access::kMasked) != 0;
      if (masked_row != masked_reg) printf("  %s at 0x%X: row masked %d, PRM masked %d\n", w.id, w.offset, masked_row, masked_reg);
      CHECK(masked_row == masked_reg);
      CHECK((r->flags & access::kReadOnly) == 0);
      // A set bit the hardware cannot take would never verify.
      if ((w.set & r->read_only) != 0) printf("  %s at 0x%X sets read-only bits 0x%llX\n", w.id, w.offset, (unsigned long long)(w.set & r->read_only));
      CHECK((w.set & r->read_only) == 0);
      if (masked_row) CHECK(((w.set | w.clear) & 0xFFFF0000u) == 0);
    }
  }
  CHECK(checked >= 10);
}

static void test_render_state_values() {
  struct V {
    uint32_t offset, value;
  } const values[] = {{0xE18C, kSamplerModeHeaderless},       {0xE194, kHalfSliceChicken7TexelOffset}, {0x7008, kGtModeBindingTable256},
                      {0x20D8, kCsDebugMode2AbsoluteConstants}, {0xB0A4, kTccntlregValue},               {0x7000, kCacheMode0DisableRepacking},
                      {0x2580, kCsChicken1UserValue},           {0x7034, kL3ConfigValue}};
  for (const V& v : values) {
    const char* why = violation(v.offset, v.value);
    if (why) printf("  0x%X = 0x%X: %s\n", v.offset, v.value, why);
    CHECK(why == nullptr);
  }
}

static void test_bring_up_writes(uint16_t id) {
  FakeIntelIclBoard b(id);
  {
    IclGtResources r;
    r.device = b.device;
    r.mmio = &b.gt.regs();
    r.gtt = &b.gtt;
    r.bus.bar0_bytes = kBar0Bytes;
    r.bus.bar2_bytes = 256 * FakeIntelIclBoard::kMiB;
    r.bus.config = &b.config;
    r.time = &b.gt.rig.time;
    r.allocator = &b.arena;
    IclGtOptions o;
    o.first_request_timeout_us = 20'000;
    o.request_timeout_us = 20'000;
    o.poll_interval_us = 10;
    IntelIclGt gt(r, o);
    CHECK(gt.start(false) == MemStatus::Ok);
    for (uint32_t i = 0; i < kIclEngineCount; ++i) {
      const IclEngine e = static_cast<IclEngine>(i);
      if (!b.topology.has(e)) continue;
      IclRequest req;
      uint64_t fence = 0;
      CHECK(gt.submit_kernel(e, req, &fence) == MemStatus::Ok && gt.wait(e, fence, 200'000) == driver::FenceStatus::Done);
    }
  }
  uint32_t described = 0;
  std::set<uint32_t> registers;
  for (const drivertest::RegisterModel::Write& w : b.gt.regs().writes()) {
    const uint32_t offset = static_cast<uint32_t>(w.offset);
    if (access::find(offset) == nullptr) continue;
    ++described;
    registers.insert(offset);
    const char* why = violation(offset, w.value);
    if (why) printf("  write 0x%X = 0x%llX (%s): %s\n", offset, (unsigned long long)w.value, access::find(offset)->name, why);
    CHECK(why == nullptr);
  }
  CHECK(described > 50 && registers.size() > 20);
}

int main() {
  test_table();
  test_violation_checks();
  test_workaround_lists();
  test_render_state_values();
  test_bring_up_writes(0x8A52);
  test_bring_up_writes(0x4571);
  if (g_failed) {
    printf("IntelIclRegisterAccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclRegisterAccessTest: all passed\n");
  return 0;
}
