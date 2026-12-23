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

// The PGRAPH firmware register lists of the Maxwell/Pascal unit against docs/Hardware/Nvidia/MaxwellPascal.md 8.1 (formats), 7.9 step 4
// and 7.10 step 4 (their use): the paths per chip, the record layouts (sw_ctx triples with the ignored index, the class and method index
// of sw_method_init), every rule the parser checks, every truncated prefix and every single-bit flip of valid files, allocation failure
// at every index, the loader with missing files, and the register-list writer's exact writes; a parsed method list sent through the
// method-default port gives the words of 11.1.
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrPorts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using F = NvMaxwellGrListFile;

namespace {

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  return out;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_paths() {
  FixedString<64> path;
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x120), F::SwNonctx, &path) == NvMaxwellStatus::Ok);
  CHECK(path.equals("nvidia/gm200/gr/sw_nonctx.bin"));
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x13b), F::SwCtx, &path) == NvMaxwellStatus::Ok);
  CHECK(path.equals("nvidia/gp10b/gr/sw_ctx.bin"));
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x12b), F::SwBundleInit, &path) == NvMaxwellStatus::Ok);
  CHECK(path.equals("nvidia/gm20b/gr/sw_bundle_init.bin"));
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x138), F::SwMethodInit, &path) == NvMaxwellStatus::Ok);
  CHECK(path.equals("nvidia/gp108/gr/sw_method_init.bin"));
  // GM107/GM108 use the built-in lists (8.1).
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x117), F::SwNonctx, &path) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x118), F::SwNonctx, &path) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_gr_list_path(nvmaxtest::chip(0x120), F::SwNonctx, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK_EQ(nvmaxwell_gr_list_record_bytes(F::SwCtx), 12u);
  CHECK_EQ(nvmaxwell_gr_list_record_bytes(F::SwNonctx), 8u);
}

void test_parse() {
  drivertest::DmaArena arena(1u << 20);
  List<NvMaxwellGrListEntry> list(arena);
  NvMaxwellGrListParse info;
  // sw_nonctx: {addr, data} pairs.
  const auto nonctx = words({0x404000, 0xc0000000, 0x418880, 0x12345678});
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(nonctx), list, &info) == NvMaxwellStatus::Ok);
  CHECK_EQ(list.count(), 2u);
  CHECK_EQ(info.records, 2u);
  CHECK_EQ(list[0].address, 0x404000u);
  CHECK_EQ(list[0].value, 0xc0000000u);
  CHECK_EQ(list[0].count, 1u);
  CHECK_EQ(list[1].address, 0x418880u);
  CHECK_EQ(list[1].value, 0x12345678u);
  CHECK_EQ(list[1].klass, 0u);
  // sw_ctx: {addr, index, data}; the index is ignored but counted when not 0.
  const auto ctx = words({0x419f78, 0, 0x00010beb, 0x418800, 7, 0x1});
  CHECK(nvmaxwell_parse_gr_list(F::SwCtx, view(ctx), list, &info) == NvMaxwellStatus::Ok);
  CHECK_EQ(list.count(), 2u);
  CHECK_EQ(list[0].address, 0x419f78u);
  CHECK_EQ(list[0].value, 0x00010bebu);
  CHECK_EQ(list[1].value, 1u);
  CHECK_EQ(info.nonzero_index, 1u);
  // sw_bundle_init: bundle numbers are not registers (no alignment rule).
  const auto bundles = words({0x0001e100, 1, 0x00000039, 0});
  CHECK(nvmaxwell_parse_gr_list(F::SwBundleInit, view(bundles), list, &info) == NvMaxwellStatus::Ok);
  CHECK_EQ(list[0].address, 0x1e100u);
  CHECK_EQ(list[1].address, 0x39u);
  // sw_method_init: class in bits 15:0, method index in 31:16 (byte offset index << 2); groups are runs of one class.
  const auto methods = words({(0x0044u << 16) | 0xb197, 5, (0x0045u << 16) | 0xb197, 6, (0x0100u << 16) | 0xa140, 7,
                              (0x0fffu << 16) | 0xb197, 8});
  CHECK(nvmaxwell_parse_gr_list(F::SwMethodInit, view(methods), list, &info) == NvMaxwellStatus::Ok);
  CHECK_EQ(list.count(), 4u);
  CHECK_EQ(list[0].klass, 0xb197u);
  CHECK_EQ(list[0].address, 0x110u);
  CHECK_EQ(list[1].address, 0x114u);
  CHECK_EQ(list[2].klass, 0xa140u);
  CHECK_EQ(list[2].address, 0x400u);
  CHECK_EQ(list[3].address, 0x3ffcu);
  CHECK_EQ(info.classes, 3u);
  // Sent through the method-default port: data, then 0x80000000 | class | offset << 14 (11.1).
  nvmaxtest::Bar0 bar0;
  CHECK(nvmaxwell_gr_send_method_defaults(bar0, list.view()) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kGrMethodDefaultData, 5}, {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | (0x110u << 14)},
                            {reg::kGrMethodDefaultData, 6}, {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | (0x114u << 14)},
                            {reg::kGrMethodDefaultData, 7}, {reg::kGrMethodDefaultAddress, 0x80000000u | 0xa140 | (0x400u << 14)},
                            {reg::kGrMethodDefaultData, 8}, {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | (0x3ffcu << 14)}}));
}

void test_parse_rules() {
  drivertest::DmaArena arena(1u << 20);
  List<NvMaxwellGrListEntry> list(arena);
  const auto good = words({0x404000, 1});
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(good), list) == NvMaxwellStatus::Ok);
  // Empty, partial records.
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, ConstByteView(), list) == NvMaxwellStatus::BadFirmware);
  CHECK_EQ(list.count(), 0u);
  CHECK(nvmaxwell_parse_gr_list(F::SwCtx, view(good), list) == NvMaxwellStatus::BadFirmware);   // 8 bytes is not a 12-byte record
  // Unaligned and out-of-BAR0 registers.
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(words({0x404002, 1})), list) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(words({0x01000000, 1})), list) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(words({0x00fffffc, 1})), list) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_parse_gr_list(F::SwCtx, view(words({0x404001, 0, 1})), list) == NvMaxwellStatus::BadFirmware);
  // Class 0 and method indices past 0xfff.
  CHECK(nvmaxwell_parse_gr_list(F::SwMethodInit, view(words({0x00440000, 1})), list) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_parse_gr_list(F::SwMethodInit, view(words({0x1000b197, 1})), list) == NvMaxwellStatus::BadFirmware);
  CHECK_EQ(list.count(), 0u);
  // A failure after good records leaves the list empty.
  CHECK(nvmaxwell_parse_gr_list(F::SwNonctx, view(words({0x404000, 1, 0x404000, 2, 0x404003, 3})), list) == NvMaxwellStatus::BadFirmware);
  CHECK_EQ(list.count(), 0u);
}

// Every truncated prefix and every single-bit flip: no crash, no out-of-bounds read (ASan), and a flip that breaks a checked rule is refused.
void test_truncation_and_flips() {
  drivertest::DmaArena arena(1u << 20);
  List<NvMaxwellGrListEntry> list(arena);
  struct Case {
    F file;
    std::vector<uint8_t> bytes;
  };
  const Case cases[] = {
      {F::SwNonctx, words({0x404000, 0xc0000000, 0x418880, 0x1, 0x419cc0, 0x8})},
      {F::SwCtx, words({0x419f78, 0, 0x00010beb, 0x418800, 0, 0x1})},
      {F::SwBundleInit, words({0x1e100, 1, 0x39, 0, 0x3a, 0})},
      {F::SwMethodInit, words({0x0044b197, 5, 0x0045b197, 6, 0x0100a140, 7})},
  };
  for (const Case& c : cases) {
    const uint32_t record = nvmaxwell_gr_list_record_bytes(c.file);
    for (size_t n = 0; n < c.bytes.size(); ++n) {
      std::vector<uint8_t> prefix(c.bytes.begin(), c.bytes.begin() + n);
      const NvMaxwellStatus s = nvmaxwell_parse_gr_list(c.file, view(prefix), list);
      const bool whole_records = n != 0 && n % record == 0;
      CHECK(whole_records ? s == NvMaxwellStatus::Ok : s == NvMaxwellStatus::BadFirmware);
      if (s == NvMaxwellStatus::Ok) CHECK_EQ(list.count(), n / record);
    }
    for (size_t bit = 0; bit < c.bytes.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = c.bytes;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const NvMaxwellStatus s = nvmaxwell_parse_gr_list(c.file, view(flipped), list);
      const size_t offset = bit / 8;
      const uint32_t field_bit = static_cast<uint32_t>((offset % 4) * 8 + bit % 8);
      const bool address_field = offset % record < 4;
      bool must_fail = false;
      if (address_field) {
        if (c.file == F::SwNonctx || c.file == F::SwCtx) must_fail = field_bit < 2 || field_bit >= 24;
        if (c.file == F::SwMethodInit) must_fail = field_bit >= 28;   // index past 0xfff (the classes have several bits set)
      }
      if (must_fail) {
        CHECK(s == NvMaxwellStatus::BadFirmware);
      } else {
        CHECK(s == NvMaxwellStatus::Ok);
        CHECK_EQ(list.count(), c.bytes.size() / record);
      }
    }
  }
}

void test_allocation_failure() {
  const auto bytes = words({0x404000, 1, 0x404004, 2, 0x404008, 3});
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena(1u << 20);
    const uint64_t before = arena.live_heap_allocations();
    NvMaxwellStatus s = NvMaxwellStatus::Ok;
    {
      List<NvMaxwellGrListEntry> list(arena);
      arena.fail_after(n);
      s = nvmaxwell_parse_gr_list(F::SwNonctx, view(bytes), list);
      arena.clear_failures();
      CHECK(s == NvMaxwellStatus::Ok || s == NvMaxwellStatus::OutOfMemory);
      if (s != NvMaxwellStatus::Ok) CHECK_EQ(list.count(), 0u);
    }
    CHECK_EQ(arena.live_heap_allocations(), before);
    if (s == NvMaxwellStatus::Ok) break;
    if (n > 8) {
      CHECK(false);
      break;
    }
  }
}

void test_load() {
  drivertest::DmaArena arena(1u << 20);
  const auto nonctx = words({0x404000, 0xc0000000});
  const auto ctx = words({0x419f78, 0, 0x000107eb});
  const auto bundles = words({0x1e100, 1});
  const auto methods = words({0x0044c197, 5, 0x0045c197, 6});
  const auto bad = words({0x404002, 1});
  using Image = hardware::driver::MemoryFirmwareSource::Image;
  using hardware::driver::MemoryFirmwareSource;
  {
    const Image images[] = {{"nvidia/gp104/gr/sw_nonctx.bin", view(nonctx)}, {"nvidia/gp104/gr/sw_ctx.bin", view(ctx)},
                            {"nvidia/gp104/gr/sw_bundle_init.bin", view(bundles)}, {"nvidia/gp104/gr/sw_method_init.bin", view(methods)}};
    MemoryFirmwareSource source{ArrayView<const Image>(images)};
    NvMaxwellGrFirmwareLists lists(arena);
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x134), &source, arena, lists) == NvMaxwellStatus::Ok);
    CHECK_EQ(lists.nonctx.count(), 1u);
    CHECK_EQ(lists.ctx.count(), 1u);
    CHECK_EQ(lists.ctx[0].value, 0x000107ebu);
    CHECK_EQ(lists.bundles.count(), 1u);
    CHECK_EQ(lists.methods.count(), 2u);
    CHECK_EQ(lists.method_classes, 1u);
    CHECK_EQ(lists.ctx_nonzero_index, 0u);
    // Another chip's files are not taken.
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x136), &source, arena, lists) == NvMaxwellStatus::NoFirmware);
    CHECK_EQ(lists.nonctx.count(), 0u);
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x117), &source, arena, lists) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x134), nullptr, arena, lists) == NvMaxwellStatus::NoFirmware);
  }
  {
    // A missing last file, or a bad one: every list emptied.
    const Image images[] = {{"nvidia/gp104/gr/sw_nonctx.bin", view(nonctx)}, {"nvidia/gp104/gr/sw_ctx.bin", view(ctx)},
                            {"nvidia/gp104/gr/sw_bundle_init.bin", view(bundles)}};
    MemoryFirmwareSource source{ArrayView<const Image>(images)};
    NvMaxwellGrFirmwareLists lists(arena);
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x134), &source, arena, lists) == NvMaxwellStatus::NoFirmware);
    CHECK_EQ(lists.nonctx.count() + lists.ctx.count() + lists.bundles.count(), 0u);
    const Image broken[] = {{"nvidia/gp104/gr/sw_nonctx.bin", view(nonctx)}, {"nvidia/gp104/gr/sw_ctx.bin", view(bad)},
                            {"nvidia/gp104/gr/sw_bundle_init.bin", view(bundles)}, {"nvidia/gp104/gr/sw_method_init.bin", view(methods)}};
    MemoryFirmwareSource broken_source{ArrayView<const Image>(broken)};
    CHECK(nvmaxwell_load_gr_lists(nvmaxtest::chip(0x134), &broken_source, arena, lists) == NvMaxwellStatus::BadFirmware);
    CHECK_EQ(lists.nonctx.count(), 0u);
  }
}

void test_write_list() {
  nvmaxtest::Bar0 bar0;
  static constexpr NvMaxwellGrListEntry kList[] = {{0x404000, 0xc0000000, 1, 4, 0}, {0x418000, 7, 3, 0x8, 0}};
  CHECK(nvmaxwell_gr_write_list(bar0, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x404000, 0xc0000000}, {0x418000, 7}, {0x418008, 7}, {0x418010, 7}}));
  // Checked before anything is written.
  nvmaxtest::Bar0 untouched;
  static constexpr NvMaxwellGrListEntry kBad[] = {{0x404000, 1, 1, 4, 0}, {0xfffff8, 1, 3, 4, 0}};
  CHECK(nvmaxwell_gr_write_list(untouched, ArrayView<const NvMaxwellGrListEntry>(kBad)) == NvMaxwellStatus::BadArgument);
  static constexpr NvMaxwellGrListEntry kZero[] = {{0x404000, 1, 0, 4, 0}};
  CHECK(nvmaxwell_gr_write_list(untouched, ArrayView<const NvMaxwellGrListEntry>(kZero)) == NvMaxwellStatus::BadArgument);
  static constexpr NvMaxwellGrListEntry kStride[] = {{0x404000, 1, 2, 2, 0}};
  CHECK(nvmaxwell_gr_write_list(untouched, ArrayView<const NvMaxwellGrListEntry>(kStride)) == NvMaxwellStatus::BadArgument);
  CHECK(untouched.writes().empty());
  // The generated GM107 init list goes through the same writer: one write per register it names.
  nvmaxtest::Bar0 gm107;
  CHECK(nvmaxwell_gr_write_list(gm107, ArrayView<const NvMaxwellGrListEntry>(kNvMaxwellGm107GrInit)) == NvMaxwellStatus::Ok);
  CHECK_EQ(gm107.writes().size(), kNvMaxwellGm107GrInitWrites);
}

}  // namespace

int main() {
  test_paths();
  test_parse();
  test_parse_rules();
  test_truncation_and_flips();
  test_allocation_failure();
  test_load();
  test_write_list();
  return nvmaxtest::report("NvMaxwellGrFirmwareTest");
}
