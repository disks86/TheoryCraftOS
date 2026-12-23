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

// NvTuringFirmware against docs/Hardware/Nvidia/TuringAndLater.md section 8 (the file names per chip and path, written here as literals
// from the table) and 7.3 (NET_img.bin), with the register-list formats of MaxwellPascal.md 8.1: every list rule, NET_img.bin images
// built here with every region, every truncated prefix and every single-bit flip, loading through a MemoryFirmwareSource with missing and
// malformed files, and memory running out at every allocation.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFirmware.hpp"

using namespace hardware::nv_turing;
using hardware::driver::MemoryFirmwareSource;
using drivertest::DmaArena;
using S = NvTuringFirmwareStatus;
using R = NvTuringFirmwareRole;
using L = NvTuringListLayout;
using U = NvTuringListUse;
using V = hardware::nv_gsp::NvGspVersion;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

std::vector<std::string> names(const NvTuringFirmwareList& list) {
  std::vector<std::string> out;
  for (uint32_t i = 0; i < list.count; ++i) out.emplace_back(list.files[i].name.view().data(), list.files[i].name.view().size());
  return out;
}

void file_names() {
  NvTuringFirmwareList list;
  CHECK(nv_turing_firmware_files(chip(0x162), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok);
  CHECK((names(list) == std::vector<std::string>{"nvidia/tu102/gsp/booter_load-570.144.bin", "nvidia/tu102/gsp/booter_unload-570.144.bin",
                                                   "nvidia/tu102/gsp/bootloader-570.144.bin", "nvidia/tu102/gsp/gsp-570.144.bin"}));
  CHECK(list.find(R::GspImage) == &list.files[3] && list.find(R::GspFmc) == nullptr);
  CHECK(nv_turing_firmware_files(chip(0x174), NvTuringFirmwarePath::Gsp, V::R535, &list) == S::Ok);
  CHECK((names(list) == std::vector<std::string>{"nvidia/ga104/gsp/booter_load-535.113.01.bin", "nvidia/ga104/gsp/booter_unload-535.113.01.bin",
                                                   "nvidia/ga104/gsp/bootloader-535.113.01.bin", "nvidia/ga104/gsp/gsp-535.113.01.bin"}));
  CHECK(nv_turing_firmware_files(chip(0x170), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok && list.count == 4);
  CHECK(nv_turing_firmware_files(chip(0x197), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok);
  CHECK(names(list)[0] == "nvidia/ad107/gsp/booter_load-570.144.bin");
  // Hopper and Blackwell: fmc, bootloader, gsp, 570.144 only.
  CHECK(nv_turing_firmware_files(chip(0x180), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok);
  CHECK((names(list) == std::vector<std::string>{"nvidia/gh100/gsp/fmc-570.144.bin", "nvidia/gh100/gsp/bootloader-570.144.bin",
                                                   "nvidia/gh100/gsp/gsp-570.144.bin"}));
  CHECK(nv_turing_firmware_files(chip(0x1b2), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok);
  CHECK(names(list)[0] == "nvidia/gb202/gsp/fmc-570.144.bin");
  CHECK(nv_turing_firmware_files(chip(0x1a0), NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok && names(list)[2] == "nvidia/gb100/gsp/gsp-570.144.bin");
  CHECK(nv_turing_firmware_files(chip(0x180), NvTuringFirmwarePath::Gsp, V::R535, &list) == S::Unsupported);
  CHECK(nv_turing_firmware_files(chip(0x1b2), NvTuringFirmwarePath::Gsp, V::R535, &list) == S::Unsupported);

  // TU10x/TU11x without GSP-RM.
  CHECK(nv_turing_firmware_files(chip(0x164), NvTuringFirmwarePath::NonGsp, V::R570, &list) == S::Ok);
  const std::vector<std::string> tu104 = {
      "nvidia/tu104/sec2/desc.bin", "nvidia/tu104/sec2/image.bin", "nvidia/tu104/sec2/sig.bin", "nvidia/tu104/acr/bl.bin",
      "nvidia/tu104/acr/ucode_ahesasc.bin", "nvidia/tu104/acr/ucode_asb.bin", "nvidia/tu104/acr/unload_bl.bin",
      "nvidia/tu104/acr/ucode_unload.bin", "nvidia/tu104/gr/fecs_bl.bin", "nvidia/tu104/gr/fecs_inst.bin", "nvidia/tu104/gr/fecs_data.bin",
      "nvidia/tu104/gr/fecs_sig.bin", "nvidia/tu104/gr/gpccs_bl.bin", "nvidia/tu104/gr/gpccs_inst.bin", "nvidia/tu104/gr/gpccs_data.bin",
      "nvidia/tu104/gr/gpccs_sig.bin", "nvidia/tu104/gr/sw_ctx.bin", "nvidia/tu104/gr/sw_nonctx.bin", "nvidia/tu104/gr/sw_bundle_init.bin",
      "nvidia/tu104/gr/sw_method_init.bin", "nvidia/tu104/gr/sw_veid_bundle_init.bin", "nvidia/tu104/nvdec/scrubber.bin"};
  CHECK(names(list) == tu104);
  CHECK(list.find(R::Scrubber) != nullptr && list.find(R::Scrubber)->optional && !list.find(R::SwCtx)->optional);
  // TU117 has no scrubber (8).
  CHECK(nv_turing_firmware_files(chip(0x167), NvTuringFirmwarePath::NonGsp, V::R570, &list) == S::Ok);
  CHECK(list.count == 21 && list.find(R::Scrubber) == nullptr && names(list)[0] == "nvidia/tu117/sec2/desc.bin");
  CHECK(nv_turing_firmware_files(chip(0x168), NvTuringFirmwarePath::NonGsp, V::R570, &list) == S::Ok && list.find(R::Scrubber) != nullptr);
  // GA102 to GA107.
  CHECK(nv_turing_firmware_files(chip(0x172), NvTuringFirmwarePath::NonGsp, V::R570, &list) == S::Ok);
  CHECK((names(list) == std::vector<std::string>{
             "nvidia/ga102/sec2/desc.bin", "nvidia/ga102/sec2/image.bin", "nvidia/ga102/sec2/sig.bin", "nvidia/ga102/sec2/hs_bl_sig.bin",
             "nvidia/ga102/acr/ucode_ahesasc.bin", "nvidia/ga102/acr/ucode_asb.bin", "nvidia/ga102/acr/ucode_unload.bin",
             "nvidia/ga102/gr/fecs_bl.bin", "nvidia/ga102/gr/fecs_sig.bin", "nvidia/ga102/gr/gpccs_bl.bin", "nvidia/ga102/gr/gpccs_sig.bin",
             "nvidia/ga102/gr/NET_img.bin", "nvidia/ga102/nvdec/scrubber.bin"}));
  for (uint16_t gsp_only : {0x170, 0x192, 0x180, 0x1a0, 0x1b2}) {
    CHECK(nv_turing_firmware_files(chip(gsp_only), NvTuringFirmwarePath::NonGsp, V::R570, &list) == S::Unsupported);
  }
  CHECK(nv_turing_firmware_files(chip(0x162), NvTuringFirmwarePath::Gsp, V::R570, nullptr) == S::Unsupported);
  // Every chip has a GSP-RM set, with names inside the 64-character field.
  for (const NvTuringChip& c : nv_turing_chips()) {
    CHECK(nv_turing_firmware_files(c, NvTuringFirmwarePath::Gsp, V::R570, &list) == S::Ok && list.count >= 3);
  }
  for (int r = 0; r <= static_cast<int>(R::Scrubber); ++r) CHECK(nv_turing_firmware_role_name(static_cast<R>(r))[0] != '?');
  for (S s : {S::Ok, S::Missing, S::BadImage, S::Unsupported, S::OutOfMemory}) CHECK(nv_turing_firmware_status_name(s)[0] != '?');
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
std::vector<uint8_t> pairs(const std::vector<std::pair<uint32_t, uint32_t>>& entries) {
  std::vector<uint8_t> out;
  for (const auto& e : entries) {
    put32(out, e.first);
    put32(out, e.second);
  }
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void lists() {
  NvTuringRegisterList list;
  const std::vector<uint8_t> regs = pairs({{0x400500, 0x00010001}, {0x418880, 0}, {0xfffffc, 7}});
  CHECK(NvTuringRegisterList::parse(view(regs), L::AddressValue, U::Registers, &list) == S::Ok);
  CHECK(list.count() == 3 && list.at(0).address == 0x400500 && list.at(0).value == 0x00010001 && list.at(2).value == 7);
  CHECK(list.at(3).address == 0 && list.at(3).value == 0);   // past the end: empty
  // A register outside BAR0 or not 4-byte aligned is refused: such a list would write anywhere.
  CHECK(NvTuringRegisterList::parse(view(pairs({{0x1000000, 0}})), L::AddressValue, U::Registers, &list) == S::BadImage);
  CHECK(list.count() == 0);
  CHECK(NvTuringRegisterList::parse(view(pairs({{0x400502, 0}})), L::AddressValue, U::Registers, &list) == S::BadImage);
  // The same entries are fine as bundles.
  CHECK(NvTuringRegisterList::parse(view(pairs({{0x1000000, 0}, {0x400502, 1}})), L::AddressValue, U::Bundles, &list) == S::Ok && list.count() == 2);
  // Sizes that are not a whole number of entries.
  std::vector<uint8_t> odd = regs;
  odd.pop_back();
  CHECK(NvTuringRegisterList::parse(view(odd), L::AddressValue, U::Registers, &list) == S::BadImage);
  CHECK(NvTuringRegisterList::parse(view(odd), L::AddressIndexValue, U::Registers, &list) == S::BadImage);
  std::vector<uint8_t> ctx;
  put32(ctx, 0x419f78);
  put32(ctx, 0);
  put32(ctx, 0x10beb);
  CHECK(NvTuringRegisterList::parse(view(ctx), L::AddressIndexValue, U::Registers, &list) == S::Ok);
  CHECK(list.count() == 1 && list.at(0).address == 0x419f78 && list.at(0).index == 0 && list.at(0).value == 0x10beb);
  std::vector<uint8_t> b64;
  put32(b64, 0x5bc0);
  put32(b64, 0x12345678);
  put32(b64, 0x9abcdef0);
  CHECK(NvTuringRegisterList::parse(view(b64), L::AddressValue64, U::Bundles, &list) == S::Ok && list.at(0).value == 0x123456789abcdef0ull);
  // Method defaults: class in 15:0 (not 0), method index in 31:16 below 0x1000.
  CHECK(NvTuringRegisterList::parse(view(pairs({{(0x0fffu << 16) | 0xc597, 1}})), L::AddressValue, U::Methods, &list) == S::Ok);
  CHECK(NvTuringRegisterList::parse(view(pairs({{(0x1000u << 16) | 0xc597, 1}})), L::AddressValue, U::Methods, &list) == S::BadImage);
  CHECK(NvTuringRegisterList::parse(view(pairs({{0x01230000, 1}})), L::AddressValue, U::Methods, &list) == S::BadImage);
  // An empty list is valid.
  CHECK(NvTuringRegisterList::parse(ConstByteView(), L::AddressValue, U::Registers, &list) == S::Ok && list.empty());
  CHECK(NvTuringRegisterList::parse(view(regs), L::AddressValue, U::Registers, nullptr) == S::BadImage);
  CHECK(nv_turing_list_entry_bytes(L::AddressValue) == 8 && nv_turing_list_entry_bytes(L::AddressIndexValue) == 12 &&
        nv_turing_list_entry_bytes(L::AddressValue64) == 12);
}

// A NET_img.bin with every region 7.3 names (descriptor order deliberately not by ID).
std::vector<uint8_t> net_image() {
  struct Region {
    uint32_t id;
    std::vector<uint8_t> bytes;
  };
  std::vector<uint8_t> b64;
  put32(b64, 0x5bc0);
  put32(b64, 1);
  put32(b64, 2);
  std::vector<uint8_t> ctx;
  for (uint32_t v : {0x419f78u, 0u, 0x10bebu, 0x418800u, 0u, 5u}) put32(ctx, v);
  const std::vector<Region> regions = {
      {48, pairs({{0x400500, 1}, {0x400504, 2}})},
      {1, std::vector<uint8_t>(64, 0xc1)},
      {0, std::vector<uint8_t>(32, 0xd0)},
      {3, std::vector<uint8_t>(48, 0xc3)},
      {2, std::vector<uint8_t>(16, 0xd2)},
      {4, pairs({{0xe100, 0}, {0x5bd0, 3}})},
      {5, ctx},
      {7, pairs({{(0x0123u << 16) | 0xc797, 9}})},
      {28, pairs({{0x6000, 1}})},
      {34, b64},
      {49, pairs({{0x418000, 3}})},
      {50, pairs({})},
      {51, pairs({{0x41a000, 4}, {0x41a004, 5}, {0x41a008, 6}})},
  };
  std::vector<uint8_t> out;
  put32(out, 0x0001);
  put32(out, static_cast<uint32_t>(regions.size()));
  uint32_t offset = 8 + 12 * static_cast<uint32_t>(regions.size());
  for (const Region& r : regions) {
    put32(out, r.id);
    put32(out, static_cast<uint32_t>(r.bytes.size()));
    put32(out, offset);
    offset += static_cast<uint32_t>(r.bytes.size());
  }
  for (const Region& r : regions) out.insert(out.end(), r.bytes.begin(), r.bytes.end());
  return out;
}

void net_images() {
  const std::vector<uint8_t> file = net_image();
  NvTuringNetImage image;
  CHECK(image.parse(view(file)) == S::Ok);
  CHECK(image.version() == 1 && image.region_count() == 13);
  ConstByteView r;
  CHECK(image.region(1, &r) && r.size() == 64 && r[0] == 0xc1);
  CHECK(!image.region(6, &r));

  DmaArena arena;
  NvTuringGrFirmware gr(arena);
  CHECK(gr.load_net_image(view(file)) == S::Ok && gr.loaded());
  CHECK(gr.nonctx_count() == 4);
  CHECK(gr.nonctx(0).count() == 2 && gr.nonctx(0).at(1).address == 0x400504);
  CHECK(gr.nonctx(1).count() == 1 && gr.nonctx(2).empty() && gr.nonctx(3).count() == 3 && gr.nonctx(3).at(2).value == 6);
  CHECK(gr.ctx().count() == 2 && gr.ctx().at(1).value == 5);
  CHECK(gr.bundles().count() == 2 && gr.bundles().at(0).address == 0xe100);
  CHECK(gr.methods().count() == 1 && gr.methods().at(0).value == 9);
  CHECK(gr.veid_bundles().count() == 1);
  CHECK(gr.bundles64().count() == 1 && gr.bundles64().at(0).value == 0x100000002ull);
  CHECK(gr.fecs_data().size() == 32 && gr.fecs_code().size() == 64 && gr.gpccs_data().size() == 16 && gr.gpccs_code().size() == 48);
  CHECK(gr.fecs_code()[63] == 0xc1 && gr.gpccs_code()[0] == 0xc3);

  // Every truncated prefix: the last region runs past the end (or the header is short), so every one is refused.
  for (size_t n = 0; n < file.size(); ++n) {
    CHECK(image.parse(ConstByteView(file.data(), n)) == S::BadImage);
    CHECK(gr.load_net_image(ConstByteView(file.data(), n)) == S::BadImage);
    CHECK(!gr.loaded());
  }
  // Every single-bit flip: never a crash or a read outside; a flip in the region count or a region ID is always refused (a region
  // goes missing, appears twice or the table outgrows the file), and whatever is accepted obeys the list rules.
  const size_t header_end = 8 + 12 * 13;
  uint32_t accepted = 0;
  for (size_t byte = 0; byte < file.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = file;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const S s = gr.load_net_image(view(flipped));
      CHECK(s == S::Ok || s == S::BadImage);
      const bool count_word = byte >= 4 && byte < 8;
      const bool id_word = byte >= 8 && byte < header_end && ((byte - 8) % 12) < 4;
      if (count_word || id_word) CHECK(s == S::BadImage);
      if (s == S::Ok) {
        ++accepted;
        for (uint32_t i = 0; i < gr.nonctx_count(); ++i) {
          for (uint32_t e = 0; e < gr.nonctx(i).count(); ++e) CHECK(gr.nonctx(i).at(e).address < 0x1000000 && (gr.nonctx(i).at(e).address & 3) == 0);
        }
      }
    }
  }
  CHECK(accepted > 0);   // flips in the payload bytes of code or values are valid images
  // Two descriptors with one ID.
  std::vector<uint8_t> dup = file;
  dup[8 + 12] = 48;   // the second descriptor (ID 1) becomes a second 48
  CHECK(image.parse(view(dup)) == S::BadImage);
  // More regions than the parser keeps.
  std::vector<uint8_t> many;
  put32(many, 1);
  put32(many, NvTuringNetImage::kMaxRegions + 1);
  CHECK(image.parse(view(many)) == S::BadImage);
  // A region offset that wraps.
  std::vector<uint8_t> wrap;
  put32(wrap, 1);
  put32(wrap, 1);
  put32(wrap, 0);
  put32(wrap, 0x10);
  put32(wrap, 0xfffffff8u);
  CHECK(image.parse(view(wrap)) == S::BadImage);
  // A list region that breaks its rule: region 48 with a register outside BAR0.
  std::vector<uint8_t> bad = file;
  const uint32_t offset48 = bad[8 + 8] | (bad[8 + 9] << 8) | (bad[8 + 10] << 16) | (uint32_t(bad[8 + 11]) << 24);
  bad[offset48 + 3] = 0x01;
  CHECK(gr.load_net_image(view(bad)) == S::BadImage);
}

void turing_files() {
  DmaArena arena;
  const std::vector<uint8_t> nonctx = pairs({{0x404000, 0xc0000000}, {0x409c24, 0x006e0003}});
  std::vector<uint8_t> ctx;
  for (uint32_t v : {0x419f78u, 0u, 0x10bebu}) put32(ctx, v);
  const std::vector<uint8_t> bundle = pairs({{0xe100, 0}});
  const std::vector<uint8_t> method = pairs({{(0x0040u << 16) | 0xc597, 1}});
  const std::vector<uint8_t> veid = pairs({{0x1000, 2}, {0x1004, 3}});
  const MemoryFirmwareSource::Image images[] = {
      {"nvidia/tu104/gr/sw_nonctx.bin", view(nonctx)},       {"nvidia/tu104/gr/sw_ctx.bin", view(ctx)},
      {"nvidia/tu104/gr/sw_bundle_init.bin", view(bundle)},  {"nvidia/tu104/gr/sw_method_init.bin", view(method)},
      {"nvidia/tu104/gr/sw_veid_bundle_init.bin", view(veid)},
  };
  const uint64_t heap_before = arena.live_heap_allocations();
  {
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 5));
    NvTuringGrFirmware gr(arena);
    FixedString<64> missing;
    CHECK(gr.load(source, chip(0x164), &missing) == S::Ok && missing.empty());
    CHECK(gr.nonctx_count() == 1 && gr.nonctx(0).count() == 2 && gr.nonctx(0).at(1).value == 0x006e0003);
    CHECK(gr.ctx().count() == 1 && gr.methods().at(0).address == ((0x0040u << 16) | 0xc597) && gr.veid_bundles().count() == 2);
    CHECK(gr.bundles64().empty() && gr.fecs_code().empty());
    // The NET_img chip reads NET_img.bin, which this source does not have.
    CHECK(gr.load(source, chip(0x174), &missing) == S::Missing);
    CHECK(missing.view().equals("nvidia/ga104/gr/NET_img.bin") && !gr.loaded());
    CHECK(gr.load(source, chip(0x194), &missing) == S::Unsupported);
    // Each file missing in turn names itself.
    for (uint32_t skip = 0; skip < 5; ++skip) {
      MemoryFirmwareSource::Image some[4];
      uint32_t n = 0;
      for (uint32_t i = 0; i < 5; ++i) {
        if (i != skip) some[n++] = images[i];
      }
      MemoryFirmwareSource partial(ArrayView<const MemoryFirmwareSource::Image>(some, 4));
      CHECK(gr.load(partial, chip(0x164), &missing) == S::Missing);
      CHECK(missing.view().equals(images[skip].name));
    }
    // A malformed file names itself.
    const std::vector<uint8_t> bad_method = pairs({{0x00400000, 1}});   // class 0
    MemoryFirmwareSource::Image with_bad[5] = {images[0], images[1], images[2], {"nvidia/tu104/gr/sw_method_init.bin", view(bad_method)}, images[4]};
    MemoryFirmwareSource bad(ArrayView<const MemoryFirmwareSource::Image>(with_bad, 5));
    CHECK(gr.load(bad, chip(0x164), &missing) == S::BadImage);
    CHECK(missing.view().equals("nvidia/tu104/gr/sw_method_init.bin"));
    // From memory.
    CHECK(gr.load_turing(view(nonctx), view(ctx), view(bundle), view(method), view(veid)) == S::Ok);
    CHECK(gr.load_turing(view(nonctx), view(nonctx), view(bundle), view(method), view(veid)) == S::BadImage);   // 16 bytes as 12-byte entries
  }
  CHECK(arena.live_heap_allocations() == heap_before);
  // Memory running out at every allocation of a load.
  const std::vector<uint8_t> file = net_image();
  for (uint32_t n = 0;; ++n) {
    NvTuringGrFirmware gr(arena);
    arena.fail_after(n);
    const S s = gr.load_net_image(view(file));
    arena.clear_failures();
    if (s == S::Ok) break;
    CHECK(s == S::OutOfMemory && !gr.loaded());
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
  for (uint32_t n = 0;; ++n) {
    NvTuringGrFirmware gr(arena);
    arena.fail_after(n);
    const S s = gr.load_turing(view(nonctx), view(ctx), view(bundle), view(method), view(veid));
    arena.clear_failures();
    if (s == S::Ok) break;
    CHECK(s == S::OutOfMemory && !gr.loaded());
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
  CHECK(arena.live_heap_allocations() == heap_before);
}

}  // namespace

int main() {
  file_names();
  lists();
  net_images();
  turing_files();
  return nvturingtest::report("NvTuringFirmwareTest");
}
