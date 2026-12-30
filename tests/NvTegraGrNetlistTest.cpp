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

// Host test of the Tegra GPU's gr netlist files (NvTegraGrNetlist; docs/Hardware/Nvidia/Tegra.md 8.1, 8.5): the av, aiv and method list layouts
// written here from the document, the rules on every entry, the file names per chip, loading through a firmware source, and every truncation and
// every single-bit flip of a list (each must parse or be refused, never read out of bounds).
//
// Run: tests/run_host_tests.sh NvTegraGrNetlistTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrNetlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware::nv_tegra;
using drivertest::DmaArena;
using hardware::driver::MemoryFirmwareSource;
namespace E = uapi_err;
using Chip = NvTegraGpuChip;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put32(Bytes& b, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
Bytes av(std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
  Bytes b;
  for (const auto& [a, d] : entries) {
    put32(b, a);
    put32(b, d);
  }
  return b;
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

void test_lists() {
  NvTegraGrList list;
  // Registers: {addr, data}.
  const Bytes regs = av({{0x400500, 0x1}, {0x419e44, 0xdeadbeef}});
  CHECK(list.parse(NvTegraGrListKind::Registers, view(regs)) == 0);
  CHECK(list.count() == 2 && list.av(0).address == 0x400500 && list.av(0).data == 1 && list.av(1).address == 0x419e44 && list.av(1).data == 0xdeadbeef);
  CHECK(list.av(2).address == 0 && list.av(2).data == 0);   // past the end: the zero entry
  CHECK(list.aiv(0).address == 0 && list.method(0).class_id == 0);   // other kinds' accessors refuse
  CHECK(list.parse(NvTegraGrListKind::Registers, ConstByteView()) == 0 && list.count() == 0);
  // Misaligned, outside BAR0, a partial entry.
  CHECK(list.parse(NvTegraGrListKind::Registers, view(av({{0x400502, 0}}))) == E::kEinval && list.count() == 0);
  CHECK(list.parse(NvTegraGrListKind::Registers, view(av({{0x1000000, 0}}))) == E::kEinval);
  CHECK(list.parse(NvTegraGrListKind::Registers, view(av({{0xfffffc, 0}}))) == 0);
  Bytes partial = regs;
  partial.pop_back();
  CHECK(list.parse(NvTegraGrListKind::Registers, view(partial)) == E::kEinval);
  // Bundles: any address.
  CHECK(list.parse(NvTegraGrListKind::Bundles, view(av({{0x1, 2}, {0xffffffff, 3}}))) == 0 && list.count() == 2 && list.av(1).address == 0xffffffff);
  // Context: {addr, index, data}, 12 bytes.
  Bytes ctx;
  put32(ctx, 0x418800), put32(ctx, 7), put32(ctx, 0x1234);
  CHECK(list.parse(NvTegraGrListKind::Context, view(ctx)) == 0 && list.count() == 1);
  CHECK(list.aiv(0).address == 0x418800 && list.aiv(0).index == 7 && list.aiv(0).data == 0x1234 && list.av(0).address == 0);
  CHECK(list.parse(NvTegraGrListKind::Context, view(regs)) == E::kEinval);   // 16 bytes: not a whole number of 12-byte entries
  Bytes bad_ctx;
  put32(bad_ctx, 0x418801), put32(bad_ctx, 0), put32(bad_ctx, 0);
  CHECK(list.parse(NvTegraGrListKind::Context, view(bad_ctx)) == E::kEinval);
  // Methods: class = addr & 0xffff, method byte offset = (addr & 0xffff0000) >> 14.
  const Bytes methods = av({{0x0204b197, 5}, {0x0001b197, 6}, {0x0010b1c0, 7}});
  CHECK(list.parse(NvTegraGrListKind::Methods, view(methods)) == 0 && list.count() == 3 && list.class_count() == 2);
  CHECK(list.class_at(0) == 0xb197 && list.class_at(1) == 0xb1c0 && list.class_at(2) == 0);
  CHECK(list.method(0).class_id == 0xb197 && list.method(0).method == 0x810 && list.method(0).data == 5);
  CHECK(list.method(1).method == 0x4 && list.method(2).class_id == 0xb1c0 && list.method(2).method == 0x40);
  CHECK(list.parse(NvTegraGrListKind::Methods, view(av({{0x00010000, 0}}))) == E::kEinval);    // class 0
  CHECK(list.parse(NvTegraGrListKind::Methods, view(av({{0x1000b197, 0}}))) == E::kEinval);    // method index 0x1000
  CHECK(list.parse(NvTegraGrListKind::Methods, view(av({{0x0fffb197, 0}}))) == 0 && list.method(0).method == 0x3ffc);
  // At most 16 classes.
  Bytes sixteen, seventeen;
  for (uint32_t c = 1; c <= 17; ++c) {
    Bytes& target = c <= 16 ? sixteen : seventeen;
    put32(target, c), put32(target, 0);
  }
  CHECK(list.parse(NvTegraGrListKind::Methods, view(sixteen)) == 0 && list.class_count() == 16);
  seventeen.insert(seventeen.begin(), sixteen.begin(), sixteen.end());
  CHECK(list.parse(NvTegraGrListKind::Methods, view(seventeen)) == E::kEinval && list.count() == 0 && list.class_count() == 0);
  // A file larger than the limit is refused before it is walked.
  Bytes huge((kGrNetlistFileMax + 8), 0);
  CHECK(list.parse(NvTegraGrListKind::Bundles, view(huge)) == E::kEinval);
}

// Every truncation and every single-bit flip: parse succeeds or fails cleanly; a parsed list reads only within its file.
void test_fuzz() {
  const Bytes files[4] = {av({{0x400500, 1}, {0x404000, 0xc0000000}, {0x419e44, 0x1fffff}}), {}, av({{0x1, 2}, {0x1000, 3}}),
                          av({{0x0204b197, 5}, {0x0001b197, 6}, {0x0010b1c0, 7}})};
  Bytes ctx;
  for (uint32_t i = 0; i < 3; ++i) put32(ctx, 0x418800 + 4 * i), put32(ctx, i), put32(ctx, 0x100 * i);
  const NvTegraGrListKind kinds[4] = {NvTegraGrListKind::Registers, NvTegraGrListKind::Context, NvTegraGrListKind::Bundles, NvTegraGrListKind::Methods};
  uint32_t accepted = 0, refused = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    const Bytes& file = k == 1 ? ctx : files[k];
    for (size_t n = 0; n <= file.size(); ++n) {
      Bytes cut(file.begin(), file.begin() + static_cast<long>(n));
      NvTegraGrList list;
      const int r = list.parse(kinds[k], view(cut));
      const uint32_t entry = k == 1 ? kGrAivBytes : kGrAvBytes;
      CHECK((r == 0) == (n % entry == 0));
      if (r == 0) CHECK(list.count() == n / entry);
    }
    for (size_t bit = 0; bit < file.size() * 8; ++bit) {
      Bytes flipped = file;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      NvTegraGrList list;
      const int r = list.parse(kinds[k], view(flipped));
      CHECK(r == 0 || r == E::kEinval);
      if (r == 0) {
        ++accepted;
        for (uint32_t i = 0; i <= list.count(); ++i) {
          (void)list.av(i), (void)list.aiv(i), (void)list.method(i);
        }
        if (kinds[k] == NvTegraGrListKind::Registers) {
          for (uint32_t i = 0; i < list.count(); ++i) CHECK((list.av(i).address & 3) == 0 && list.av(i).address < kGrRegisterLimit);
        }
      } else {
        ++refused;
      }
    }
  }
  // Flips of a register address's high or low bits are refused; data flips are accepted.
  CHECK(accepted > 0 && refused > 0);
}

void test_names() {
  FixedString<64> name;
  CHECK(nv_tegra_gr_file_name(Chip::Gk20a, NvTegraGrFile::SwCtx, &name) && name.view().equals(StringView("nvidia/gk20a/sw_ctx.bin")));
  CHECK(nv_tegra_gr_file_name(Chip::Gm20b, NvTegraGrFile::FecsInst, &name) && name.view().equals(StringView("nvidia/gm20b/gr/fecs_inst.bin")));
  CHECK(nv_tegra_gr_file_name(Chip::Gp10b, NvTegraGrFile::SwMethodInit, &name) &&
        name.view().equals(StringView("nvidia/gp10b/gr/sw_method_init.bin")));
  CHECK(nv_tegra_gr_file_name(Chip::Gp10b, NvTegraGrFile::GpccsData, &name) && name.view().equals(StringView("nvidia/gp10b/gr/gpccs_data.bin")));
  CHECK(nv_tegra_gr_file_name(Chip::Gm20b, NvTegraGrFile::SwBundleInit, &name) &&
        name.view().equals(StringView("nvidia/gm20b/gr/sw_bundle_init.bin")));
  CHECK(nv_tegra_gr_file_name(Chip::Gk20a, NvTegraGrFile::SwNonctx, &name) && name.view().equals(StringView("nvidia/gk20a/sw_nonctx.bin")));
  CHECK(!nv_tegra_gr_file_name(Chip::Gv11b, NvTegraGrFile::SwCtx, &name));
  CHECK(!nv_tegra_gr_file_name(Chip::Ga10b, NvTegraGrFile::SwCtx, &name));
  CHECK(!nv_tegra_gr_file_name(Chip::Gk20a, NvTegraGrFile::Count, &name));
  CHECK(!nv_tegra_gr_file_name(Chip::Gk20a, NvTegraGrFile::SwCtx, nullptr));
}

void test_load() {
  DmaArena arena;
  const Bytes nonctx = av({{0x400500, 1}});
  Bytes ctx;
  put32(ctx, 0x418800), put32(ctx, 0), put32(ctx, 9);
  const Bytes bundles = av({{0x1000, 2}});
  const Bytes methods = av({{0x0204b197, 5}});
  const Bytes fecs_inst(0x200, 0x11), fecs_data(0x100, 0x22), gpccs_inst(0x180, 0x33), gpccs_data(0x80, 0x44);
  std::vector<MemoryFirmwareSource::Image> images = {
      {StringView("nvidia/gm20b/gr/sw_nonctx.bin"), view(nonctx)},       {StringView("nvidia/gm20b/gr/sw_ctx.bin"), view(ctx)},
      {StringView("nvidia/gm20b/gr/sw_bundle_init.bin"), view(bundles)}, {StringView("nvidia/gm20b/gr/sw_method_init.bin"), view(methods)},
      {StringView("nvidia/gm20b/gr/gpccs_inst.bin"), view(gpccs_inst)},  {StringView("nvidia/gm20b/gr/gpccs_data.bin"), view(gpccs_data)},
  };
  {
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
    NvTegraGrNetlist netlist(arena);
    // Secure-boot GM20B: GPCCS only.
    CHECK(netlist.load(source, Chip::Gm20b, NvTegraGrNetlist::kGpccsOnly) == 0 && netlist.loaded());
    CHECK(netlist.nonctx().count() == 1 && netlist.ctx().count() == 1 && netlist.ctx().aiv(0).data == 9 && netlist.bundles().av(0).address == 0x1000);
    CHECK(netlist.methods().method(0).method == 0x810);
    CHECK(netlist.image(NvTegraGrFile::GpccsInst).size() == 0x180 && netlist.image(NvTegraGrFile::GpccsData)[0] == 0x44);
    CHECK(netlist.image(NvTegraGrFile::FecsInst).empty());
    CHECK(netlist.image(NvTegraGrFile::SwCtx).empty());   // lists are not images
    // All four falcons: FECS is missing.
    CHECK(netlist.load(source, Chip::Gm20b, NvTegraGrNetlist::kAllFalcons) == E::kEnoent && !netlist.loaded());
    CHECK(netlist.missing() == NvTegraGrFile::FecsInst && netlist.nonctx().count() == 0);
    // Another chip's folder: nothing there.
    CHECK(netlist.load(source, Chip::Gk20a, 0) == E::kEnoent && netlist.missing() == NvTegraGrFile::SwNonctx);
    CHECK(netlist.load(source, Chip::Gv11b, 0) == E::kEnodev);
  }
  {
    // A broken list: the load stops at it and keeps nothing.
    const Bytes bad = av({{0x400501, 0}});
    std::vector<MemoryFirmwareSource::Image> broken = images;
    broken[1].bytes = view(bad);   // sw_ctx: 8 bytes, not 12
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(broken.data(), broken.size()));
    NvTegraGrNetlist netlist(arena);
    CHECK(netlist.load(source, Chip::Gm20b, 0) == E::kEinval && netlist.missing() == NvTegraGrFile::SwCtx && !netlist.loaded());
    CHECK(netlist.nonctx().count() == 0);
  }
  {
    NvTegraGrNetlist netlist(arena);
    ConstByteView files[kGrFileCount] = {view(nonctx), view(ctx), view(bundles), view(methods), view(fecs_inst), view(fecs_data), view(gpccs_inst),
                                         view(gpccs_data)};
    CHECK(netlist.load_from(ArrayView<const ConstByteView>(files, kGrFileCount), NvTegraGrNetlist::kAllFalcons) == 0);
    CHECK(netlist.image(NvTegraGrFile::FecsInst).size() == 0x200 && netlist.image(NvTegraGrFile::FecsData)[0] == 0x22);
    files[5] = ConstByteView();
    CHECK(netlist.load_from(ArrayView<const ConstByteView>(files, kGrFileCount), NvTegraGrNetlist::kAllFalcons) == E::kEnoent);
    CHECK(netlist.missing() == NvTegraGrFile::FecsData && !netlist.loaded());
    CHECK(netlist.load_from(ArrayView<const ConstByteView>(files, kGrFileCount), NvTegraGrNetlist::kGpccsOnly) == 0);
    CHECK(netlist.load_from(ArrayView<const ConstByteView>(files, 4), 0) == E::kEinval);
    // The files are copied: the caller's buffers may go.
    netlist.clear();
    CHECK(!netlist.loaded() && netlist.image(NvTegraGrFile::GpccsInst).empty());
  }
  {
    // Out of memory while copying.
    DmaArena small;
    NvTegraGrNetlist netlist(small);
    small.fail_after(0);
    ConstByteView files[kGrFileCount] = {view(nonctx), view(ctx), view(bundles), view(methods), {}, {}, {}, {}};
    CHECK(netlist.load_from(ArrayView<const ConstByteView>(files, kGrFileCount), 0) == E::kEnomem && !netlist.loaded());
    small.clear_failures();
  }
}

}  // namespace

int main() {
  test_lists();
  test_fuzz();
  test_names();
  test_load();
  if (g_failed) {
    printf("NvTegraGrNetlistTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraGrNetlistTest: all passed\n");
  return 0;
}
