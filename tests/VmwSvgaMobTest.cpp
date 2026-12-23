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

// MOB page tables and OTables (Svga.md 9.3, 9.4): the page-count formula of 9.3 step 4 against the table builder at every depth for both entry widths,
// the entries a device would walk (decoded back to the data pages), the refusals, the commands' exact words, and the OTable plan.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMob.hpp"

using namespace hardware::vmw_svga;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// 9.3 step 4, written out independently.
uint64_t formula_pages(uint64_t data_pages, bool wide) {
  const uint64_t entry = wide ? 8 : 4;
  uint64_t size = data_pages * 4096, pages = 0;
  while (size > 4096) {
    size = (size + 4095) / 4096 * entry;
    pages += (size + 4095) / 4096;
  }
  return pages;
}

uint64_t entry_at(const std::vector<uint8_t>& memory, uint64_t page, uint64_t index, bool wide) {
  const uint64_t at = page * 4096 + index * (wide ? 8 : 4);
  uint64_t v = 0;
  for (uint32_t b = 0; b < (wide ? 8u : 4u); ++b) v |= uint64_t{memory.at(at + b)} << (8 * b);
  return v;
}

// Walks the table the way the device does and returns the data PPNs.
std::vector<uint64_t> walk(const MobTable& t, const std::vector<uint8_t>& memory, const std::vector<uint64_t>& table_ppns, bool wide, uint64_t pages) {
  std::vector<uint64_t> out;
  const uint64_t per = wide ? 512 : 1024;
  auto page_of = [&](uint64_t ppn) -> uint64_t {
    for (uint64_t i = 0; i < table_ppns.size(); ++i)
      if (table_ppns[i] == ppn) return i;
    return ~uint64_t{0};
  };
  const uint32_t depth = wide ? t.pt_depth - def::kMobfmtPt640 : t.pt_depth - def::kMobfmtPt0;
  if (depth == 0) {
    out.push_back(t.base);
    return out;
  }
  if (depth == 1) {
    const uint64_t root = page_of(t.base);
    for (uint64_t i = 0; i < pages; ++i) out.push_back(entry_at(memory, root, i, wide));
    return out;
  }
  const uint64_t root = page_of(t.base);
  for (uint64_t i = 0; i < pages; ++i) {
    const uint64_t l1 = page_of(entry_at(memory, root, i / per, wide));
    if (l1 == ~uint64_t{0}) return {};
    out.push_back(entry_at(memory, l1, i % per, wide));
  }
  return out;
}

void build_and_check(uint64_t pages, bool wide) {
  std::vector<uint64_t> data(pages);
  for (uint64_t i = 0; i < pages; ++i) data[i] = 0x100000 + i * 3 + (wide ? 0x100000000ull : 0);
  const uint64_t table_pages = mob_table_pages(pages, wide);
  CHECK(table_pages == formula_pages(pages, wide));
  std::vector<uint8_t> memory(table_pages * 4096, 0xCD);
  std::vector<uint64_t> table_ppns(table_pages);
  for (uint64_t i = 0; i < table_pages; ++i) table_ppns[i] = 0x5000 + i * 7;
  MobTable t;
  const MobStatus s = build_mob_table(ArrayView<const uint64_t>(data.data(), data.size()), ByteView(memory.data(), memory.size()),
                                      ArrayView<const uint64_t>(table_ppns.data(), table_ppns.size()), wide, 2, t);
  CHECK(s == MobStatus::Ok);
  if (s != MobStatus::Ok) return;
  CHECK(t.size_bytes == pages * 4096);
  const uint32_t depth = mob_depth(pages, wide);
  CHECK(t.pt_depth == (wide ? def::kMobfmtPt640 : def::kMobfmtPt0) + depth);
  CHECK(walk(t, memory, table_ppns, wide, pages) == data);
  // No stale bytes: past the entries, the rest of every table page is zero.
  const uint64_t entry = wide ? 8 : 4, per = 4096 / entry;
  const uint64_t level1 = depth == 0 ? 0 : (pages + per - 1) / per;
  bool clean = true;
  for (uint64_t i = pages * entry; i < level1 * 4096; ++i) clean &= memory[i] == 0;
  if (depth == 2)
    for (uint64_t i = level1 * 4096 + level1 * entry; i < memory.size(); ++i) clean &= memory[i] == 0;
  CHECK(clean);
}

void test_tables() {
  for (bool wide : {true, false}) {
    for (uint64_t pages : {1ull, 2ull, 511ull, 512ull, 513ull, 1023ull, 1024ull, 1025ull, 4000ull, 70000ull}) build_and_check(pages, wide);
  }
  CHECK(mob_depth(1, true) == 0 && mob_depth(512, true) == 1 && mob_depth(513, true) == 2);
  CHECK(mob_depth(512 * 512, true) == 2 && mob_depth(512 * 512 + 1, true) == 3);
  CHECK(mob_depth(1024, false) == 1 && mob_depth(1025, false) == 2);
  CHECK(mob_table_pages(1, true) == 0 && mob_table_pages(2, true) == 1 && mob_table_pages(513, true) == 3);
  CHECK(formula_pages(512 * 512, true) == mob_table_pages(512 * 512, true));
}

void test_refusals() {
  MobTable t;
  std::vector<uint64_t> data(600, 1);
  std::vector<uint8_t> memory(3 * 4096);
  std::vector<uint64_t> ppns = {10, 11, 12};
  const ArrayView<const uint64_t> d(data.data(), data.size()), p(ppns.data(), ppns.size());
  CHECK(build_mob_table(ArrayView<const uint64_t>(), ByteView(), ArrayView<const uint64_t>(), true, 2, t) == MobStatus::Empty);
  CHECK(build_mob_table(d, ByteView(memory.data(), memory.size()), p, true, 1, t) == MobStatus::TooLarge);   // needs depth 2
  CHECK(build_mob_table(d, ByteView(memory.data(), 2 * 4096), p, true, 2, t) == MobStatus::TableSpaceWrong);
  CHECK(build_mob_table(d, ByteView(memory.data(), memory.size()), p.first(2), true, 2, t) == MobStatus::TableSpaceWrong);
  CHECK(build_mob_table(d, ByteView(memory.data(), memory.size()), p, true, 2, t) == MobStatus::Ok);
  std::vector<uint64_t> high = {0x100000000ull, 1};
  std::vector<uint8_t> one(4096);
  std::vector<uint64_t> one_ppn = {5};
  CHECK(build_mob_table(ArrayView<const uint64_t>(high.data(), 2), ByteView(one.data(), one.size()), ArrayView<const uint64_t>(one_ppn.data(), 1), false,
                        2, t) == MobStatus::PpnTooLarge);
  CHECK(build_mob_table(ArrayView<const uint64_t>(high.data(), 2), ByteView(one.data(), one.size()), ArrayView<const uint64_t>(one_ppn.data(), 1), true,
                        2, t) == MobStatus::Ok);
  CHECK(mob_status_name(MobStatus::TooLarge)[0] != 0);
}

std::vector<uint32_t> words_of(ConstByteView v) {
  std::vector<uint32_t> out;
  for (uint64_t i = 0; i + 4 <= v.size(); i += 4) out.push_back(v[i] | v[i + 1] << 8 | v[i + 2] << 16 | uint32_t{v[i + 3]} << 24);
  return out;
}

void test_commands() {
  uint8_t buffer[256] = {};
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  MobTable t;
  t.pt_depth = def::kMobfmtPt641;
  t.base = 0x123456789ull;
  t.size_bytes = 8192;
  CHECK(write_define_mob64(writer, 7, t));
  CHECK(write_destroy_mob(writer, 7));
  CHECK(write_set_otable_base64(writer, def::kOtableSurface, t, 0));
  CHECK(write_clear_otable(writer, def::kOtableSurface));
  CHECK(write_grow_otable(writer, def::kOtableSurface, t, 4096));
  CHECK(check_stream(writer.written(), true) == StreamError::None);
  const std::vector<uint32_t> w = words_of(writer.written());
  const std::vector<uint32_t> expected = {
      cmd::k3dDefineGbMob64, 20, 7, def::kMobfmtPt641, 0x23456789, 0x1, 8192,
      cmd::k3dDestroyGbMob, 4, 7,
      cmd::k3dSetOtableBase64, 24, def::kOtableSurface, 0x23456789, 0x1, 8192, 0, def::kMobfmtPt641,
      cmd::k3dSetOtableBase, 20, def::kOtableSurface, 0, 0, 0, def::kMobfmtInvalid,
      cmd::k3dGrowOtable, 24, def::kOtableSurface, 0x23456789, 0x1, 8192, 4096, def::kMobfmtPt641};
  CHECK(w == expected);
  // Valid bytes beyond the table, or a table over 4 GiB, are refused.
  CHECK(!write_grow_otable(writer, def::kOtableSurface, t, 8193));
  MobTable large = t;
  large.size_bytes = 0x100000000ull;
  CHECK(!write_define_mob64(writer, 1, large));
  CHECK(!write_set_otable_base64(writer, 0, large, 0));
}

void test_otables() {
  VmwSvgaDeviceInfo info;
  OTablePlan plan = plan_otables(info);
  CHECK(plan.count == 5);
  CHECK(plan.tables[0].type == def::kOtableMob && plan.tables[0].size_bytes == 208 * 4096);   // 53032 * 16 = 848512 -> 208 pages
  CHECK(plan.tables[1].size_bytes == 32768 * 64);
  CHECK(plan.tables[2].size_bytes == 4096);
  CHECK(plan.tables[3].size_bytes == (20000 * 16 + 4095) / 4096 * 4096);
  CHECK(plan.tables[4].size_bytes == 4096);
  uint64_t offset = 0;
  for (uint32_t i = 0; i < plan.count; ++i) {
    CHECK(plan.tables[i].offset == offset);
    CHECK(plan.tables[i].size_bytes % 4096 == 0);
    offset += plan.tables[i].size_bytes;
  }
  CHECK(plan.total_bytes == offset);
  info.shader_model = ShaderModel::Sm40;
  plan = plan_otables(info);
  CHECK(plan.count == 6 && plan.tables[5].type == def::kOtableDxcontext);
  // The largest table needs depth 1; all fit the default limit.
  for (uint32_t i = 0; i < plan.count; ++i) CHECK(mob_depth(plan.tables[i].size_bytes / 4096, true) <= 1);
  CHECK(otable_max_depth(info) == 1);
  info.capabilities2 = reg::kCap2OtablePtdepth2;
  CHECK(otable_max_depth(info) == 2);
}

}  // namespace

int main() {
  test_tables();
  test_refusals();
  test_commands();
  test_otables();
  if (g_failed) {
    printf("VmwSvgaMobTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaMobTest: all passed\n");
  return 0;
}
