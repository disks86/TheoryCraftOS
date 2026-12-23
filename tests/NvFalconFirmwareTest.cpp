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

// The firmware containers and signature selection of the NvFalcon unit (Falcon.md 8.2, 8.3). The files are built here from the document's
// layouts (no real NVIDIA firmware is available to the tests); every parser is also run over every truncation and every single-bit flip of
// its file, which must never read outside it (ASan) and must answer Ok or a failure, never crash.
#include <stdio.h>
#include <string.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"

using namespace hardware::nv_falcon;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct File {
  std::vector<uint8_t> bytes;
  void put32(size_t at, uint32_t v) {
    if (bytes.size() < at + 4) bytes.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void put16(size_t at, uint16_t v) {
    if (bytes.size() < at + 2) bytes.resize(at + 2, 0);
    bytes[at] = static_cast<uint8_t>(v);
    bytes[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

// Runs `parse` over every prefix of the file and over every single-bit flip. Returns how many prefixes parsed Ok (the full file only, for
// a well-formed file whose last byte is needed).
void fuzz(const File& file, const std::function<NvFalconStatus(ConstByteView)>& parse, bool last_byte_needed = true) {
  size_t ok_prefixes = 0;
  for (size_t n = 0; n < file.bytes.size(); ++n) {
    // A heap copy of exactly n bytes, so that ASan sees any read past the end.
    std::vector<uint8_t> prefix(file.bytes.begin(), file.bytes.begin() + n);
    prefix.shrink_to_fit();
    ok_prefixes += parse(ConstByteView(prefix.data(), prefix.size())) == NvFalconStatus::Ok;
  }
  if (last_byte_needed) CHECK(ok_prefixes == 0);
  std::vector<uint8_t> copy = file.bytes;
  for (size_t i = 0; i < copy.size(); ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      copy[i] ^= static_cast<uint8_t>(1u << bit);
      const NvFalconStatus status = parse(ConstByteView(copy.data(), copy.size()));
      CHECK(status == NvFalconStatus::Ok || status == NvFalconStatus::BadImage || status == NvFalconStatus::Unsupported);
      copy[i] ^= static_cast<uint8_t>(1u << bit);
    }
  }
}

// An HS v1 file: bin header at 0, HS header at 0x20, load header at 0x40 (2 apps), signatures at 0x80 (dbg) / 0x90 (prod), image at 0x100.
// Image: non-secure code 0..0x100, app 0 at 0x100 size 0x200, app 1 at 0x300, data at 0x400 size 0x100; signature location 0x410.
File hs_v1(uint32_t magic) {
  File f;
  const bool indirect = magic == kBinMagicIndirect;
  f.put32(0x00, magic);
  f.put32(0x04, 1);
  f.put32(0x08, 0x600);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x100);
  f.put32(0x14, 0x500);
  f.put32(0x20, 0x80);    // sig_dbg_offset
  f.put32(0x24, 0x10);
  f.put32(0x28, 0x90);    // sig_prod_offset
  f.put32(0x2c, 0x10);
  f.put32(0x30, indirect ? 0xa0 : 0x410);   // patch_loc
  f.put32(0x34, indirect ? 0xa4 : 0);       // patch_sig
  f.put32(0x38, 0x40);    // load header: 5 words + 2 offsets + 2 sizes
  f.put32(0x3c, 0x24);
  f.put32(0x40, 0);       // non_sec_code_off
  f.put32(0x44, 0x100);
  f.put32(0x48, 0x400);   // data_dma_base
  f.put32(0x4c, 0x100);
  f.put32(0x50, 2);       // num_apps
  f.put32(0x54, 0x100);   // apps[0]
  f.put32(0x58, 0x300);   // apps[1]
  f.put32(0x5c, 0x200);   // apps[2] = size of app 0
  f.put32(0x60, 0x100);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  if (indirect) {
    f.put32(0xa0, 0x410);
    f.put32(0xa4, 0);
  }
  f.fill(0x100, 0x500, 0x01);
  return f;
}

// An HS v2 file with three 0x20-byte signatures, metadata {fuse 5, engine SEC2, ucode 3}.
File hs_v2() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 2);
  f.put32(0x08, 0x500);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x200);
  f.put32(0x14, 0x300);
  f.put32(0x20, 0x100);   // sig_prod_offset
  f.put32(0x24, 0x60);    // sig_prod_size
  f.put32(0x28, 0xc0);    // patch_loc -> 0x210
  f.put32(0x2c, 0xc4);    // patch_sig -> 0
  f.put32(0x30, 0xd0);    // metadata
  f.put32(0x34, 12);
  f.put32(0x38, 0xc8);    // num_sig -> 3
  f.put32(0x3c, 0x60);    // load header
  f.put32(0x40, 0x24);
  f.put32(0x60, 0);       // os code
  f.put32(0x64, 0x100);
  f.put32(0x68, 0x200);   // os data
  f.put32(0x6c, 0x100);
  f.put32(0x70, 1);
  f.put32(0x74, 0x100);   // app 0
  f.put32(0x78, 0x100);
  f.put32(0x7c, 0);
  f.put32(0x80, 0);
  f.put32(0xc0, 0x210);
  f.put32(0xc4, 0);
  f.put32(0xc8, 3);
  f.put32(0xd0, 5);
  f.put32(0xd4, 1);
  f.put32(0xd8, 3);
  f.fill(0x100, 0x20, 0x10);
  f.fill(0x120, 0x20, 0x30);
  f.fill(0x140, 0x20, 0x50);
  f.fill(0x200, 0x300, 0x80);
  return f;
}

void test_bin_header() {
  File f = hs_v1(kBinMagicDirect);
  NvFalconBinHeader h;
  CHECK(nv_falcon_parse_bin_header(f.view(), &h) == NvFalconStatus::Ok);
  CHECK(h.magic == kBinMagicDirect && h.header_offset == 0x20 && h.data_offset == 0x100 && h.data_size == 0x500 && h.data.size() == 0x500);
  CHECK(h.data[0] == 0x01);
  CHECK(nv_falcon_parse_bin_header(f.view(), nullptr) == NvFalconStatus::BadArgument);
  File bad = f;
  bad.put32(0, 0x12345678);
  CHECK(nv_falcon_parse_bin_header(bad.view(), &h) == NvFalconStatus::BadImage);
  bad = f;
  bad.put32(0x14, 0x501);   // data past the end
  CHECK(nv_falcon_parse_bin_header(bad.view(), &h) == NvFalconStatus::BadImage);
  bad = f;
  bad.put32(0x10, 0xffffff00);
  CHECK(nv_falcon_parse_bin_header(bad.view(), &h) == NvFalconStatus::BadImage);
  fuzz(f, [](ConstByteView v) { NvFalconBinHeader x; return nv_falcon_parse_bin_header(v, &x); });
}

void test_hs_v1() {
  for (uint32_t magic : {kBinMagicDirect, kBinMagicIndirect}) {
    File f = hs_v1(magic);
    NvFalconHsImage image;
    CHECK(nv_falcon_parse_hs_v1(f.view(), &image) == NvFalconStatus::Ok);
    CHECK(image.version == 1 && image.image.size() == 0x500);
    CHECK(image.non_secure.offset == 0 && image.non_secure.size == 0x100);
    CHECK(image.secure.offset == 0x100 && image.secure.size == 0x200 && image.secure_imem_offset == 0x100);
    CHECK(image.data.offset == 0x400 && image.data.size == 0x100);
    CHECK(image.patch_location == 0x410 && image.signature_dmem_offset == 0x10 && image.signature_size == 0x10);
    CHECK(image.production.size() == 0x10 && image.production[0] == 0xa0 && image.debug[0] == 0xd0);
    ConstByteView chosen;
    CHECK(nv_falcon_hs_signature(image, true, 0, &chosen) == NvFalconStatus::Ok && chosen[0] == 0xd0);
    CHECK(nv_falcon_hs_signature(image, false, 0, &chosen) == NvFalconStatus::Ok && chosen[0] == 0xa0);
    CHECK(nv_falcon_hs_signature(image, false, 1, &chosen) == NvFalconStatus::BadArgument);
    // Patch a copy of the image.
    std::vector<uint8_t> copy(image.image.data(), image.image.data() + image.image.size());
    CHECK(nv_falcon_patch_signature(ByteView(copy.data(), copy.size()), image.patch_location, chosen) == NvFalconStatus::Ok);
    CHECK(copy[0x410] == 0xa0 && copy[0x41f] == 0xaf && copy[0x420] == image.image[0x420]);
    CHECK(nv_falcon_patch_signature(ByteView(copy.data(), copy.size()), 0x4f8, chosen) == NvFalconStatus::OutOfRange);
    fuzz(f, [](ConstByteView v) { NvFalconHsImage x; return nv_falcon_parse_hs_v1(v, &x); });
  }
  // The patch_sig shift moves both signature areas; an unaligned app 0 rounds its IMEM offset up.
  File f = hs_v1(kBinMagicIndirect);
  f.put32(0xa4, 4);
  f.put32(0x54, 0x110);
  f.put32(0x5c, 0x1f0);
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_hs_v1(f.view(), &image) == NvFalconStatus::Ok && image.production[0] == 0xa4 && image.debug[0] == 0xd4);
  CHECK(image.secure.offset == 0x110 && image.secure_imem_offset == 0x200);
  // Failures: no apps, too many apps for the load header, signature outside the data, unequal signature sizes.
  File bad = hs_v1(kBinMagicDirect);
  bad.put32(0x50, 0);
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
  bad.put32(0x50, 0x40000000);
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v1(kBinMagicDirect);
  bad.put32(0x30, 0x3f8);
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
  bad.put32(0x30, 0x4f8);
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v1(kBinMagicDirect);
  bad.put32(0x24, 0x8);
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v1(kBinMagicDirect);
  bad.put32(0x5c, 0x500);   // app 0 past the image
  CHECK(nv_falcon_parse_hs_v1(bad.view(), &image) == NvFalconStatus::BadImage);
}

void test_hs_v2() {
  File f = hs_v2();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_hs_v2(f.view(), &image) == NvFalconStatus::Ok);
  CHECK(image.version == 2 && image.signature_count == 3 && image.signature_size == 0x20 && image.production.size() == 0x60);
  CHECK(image.fuse_version == 5 && image.engine_id == 1 && image.ucode_id == 3);
  CHECK(image.non_secure.size == 0x100 && image.secure.offset == 0x100 && image.secure.size == 0x100 && image.secure_imem_offset == 0x100);
  CHECK(image.data.offset == 0x200 && image.patch_location == 0x210 && image.signature_dmem_offset == 0x10);
  ConstByteView chosen;
  CHECK(nv_falcon_hs_signature(image, false, 2, &chosen) == NvFalconStatus::Ok && chosen[0] == 0x50 && chosen.size() == 0x20);
  CHECK(nv_falcon_hs_signature(image, false, 3, &chosen) == NvFalconStatus::NoSignature);
  CHECK(nv_falcon_parse_hs_v1(f.view(), &image) == NvFalconStatus::BadImage || image.version == 1);
  fuzz(f, [](ConstByteView v) { NvFalconHsImage x; return nv_falcon_parse_hs_v2(v, &x); });

  File bad = hs_v2();
  bad.put32(0, kBinMagicDirect);
  CHECK(nv_falcon_parse_hs_v2(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v2();
  bad.put32(0xc8, 0);       // no signatures
  CHECK(nv_falcon_parse_hs_v2(bad.view(), &image) == NvFalconStatus::BadImage);
  bad.put32(0xc8, 7);       // 0x60 is not a multiple of 7
  CHECK(nv_falcon_parse_hs_v2(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v2();
  bad.put32(0x34, 8);       // metadata too small
  CHECK(nv_falcon_parse_hs_v2(bad.view(), &image) == NvFalconStatus::BadImage);
  bad = hs_v2();
  bad.put32(0xc4, 0x1000);  // signatures shifted past the end
  CHECK(nv_falcon_parse_hs_v2(bad.view(), &image) == NvFalconStatus::BadImage);
}

void test_signature_selection() {
  CHECK(nv_falcon_fuse_version(0) == 0 && nv_falcon_fuse_version(1) == 1 && nv_falcon_fuse_version(0x7) == 3 && nv_falcon_fuse_version(0xffff) == 16);
  CHECK(nv_falcon_fuse_version(0xffff0000) == 0);   // only bits 15:0 count
  uint32_t offset = 0, index = 0, version = 0;
  CHECK(nv_falcon_fuse_register(1, 1, &offset) == NvFalconStatus::Ok && offset == 0x824140);
  CHECK(nv_falcon_fuse_register(1u << 2, 16, &offset) == NvFalconStatus::Ok && offset == 0x824100 + 15 * 4);
  CHECK(nv_falcon_fuse_register(1u << 10, 2, &offset) == NvFalconStatus::Ok && offset == 0x8241c4);
  CHECK(nv_falcon_fuse_register(1, 0, &offset) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_fuse_register(1, 17, &offset) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_fuse_register(1u << 3, 1, &offset) == NvFalconStatus::Unsupported);

  drivertest::RegisterModel bar("bar0", 0x1000000);
  bar.poke(0x824148, 0x0003);
  CHECK(nv_falcon_read_fuse_version(bar, 1, 3, &version) == NvFalconStatus::Ok && version == 2);
  bar.poke(0x824148, 0xbadf3000);
  CHECK(nv_falcon_read_fuse_version(bar, 1, 3, &version) == NvFalconStatus::PrivBlocked);
  bar.set_dead(true);
  CHECK(nv_falcon_read_fuse_version(bar, 1, 3, &version) == NvFalconStatus::DeviceLost);

  CHECK(nv_falcon_select_hs_v2_signature(5, 0, 3, &index) == NvFalconStatus::Ok && index == 2);
  CHECK(nv_falcon_select_hs_v2_signature(5, 4, 3, &index) == NvFalconStatus::Ok && index == 1);
  CHECK(nv_falcon_select_hs_v2_signature(5, 5, 3, &index) == NvFalconStatus::Ok && index == 0);
  CHECK(nv_falcon_select_hs_v2_signature(5, 6, 3, &index) == NvFalconStatus::NoSignature);   // image older than the fuse
  CHECK(nv_falcon_select_hs_v2_signature(5, 1, 3, &index) == NvFalconStatus::NoSignature);   // index 4 of 3
  CHECK(nv_falcon_select_hs_v2_signature(5, 1, 0, &index) == NvFalconStatus::BadArgument);

  CHECK(nv_falcon_select_fwsec_signature(0b1011, 0, &index) == NvFalconStatus::Ok && index == 0);
  CHECK(nv_falcon_select_fwsec_signature(0b1011, 1, &index) == NvFalconStatus::Ok && index == 1);
  CHECK(nv_falcon_select_fwsec_signature(0b1011, 3, &index) == NvFalconStatus::Ok && index == 2);
  CHECK(nv_falcon_select_fwsec_signature(0b1011, 2, &index) == NvFalconStatus::NoSignature);
  CHECK(nv_falcon_select_fwsec_signature(0xffff, 16, &index) == NvFalconStatus::NoSignature);
  CHECK(nv_falcon_select_fwsec_signature(0x8000, 15, &index) == NvFalconStatus::Ok && index == 0);
}

void test_bootloaders() {
  File f;
  f.put32(0x00, kBinMagicDirect);
  f.put32(0x0c, 0x18);
  f.put32(0x10, 0x40);
  f.put32(0x14, 0x140);
  f.put32(0x18, 0xfd);    // start_tag
  f.put32(0x1c, 0x0);     // dmem_load_off
  f.put32(0x20, 0x0);     // code_off
  f.put32(0x24, 0x100);   // code_size
  f.put32(0x28, 0x100);   // data_off
  f.put32(0x2c, 0x40);    // data_size
  f.fill(0x40, 0x140, 0x22);
  NvFalconHsBootloader bl;
  CHECK(nv_falcon_parse_hs_bootloader(f.view(), &bl) == NvFalconStatus::Ok);
  CHECK(bl.start_tag == 0xfd && bl.boot_address == 0xfd00 && bl.code.size() == 0x100 && bl.code[0] == 0x22 && bl.data.size() == 0x40);
  fuzz(f, [](ConstByteView v) { NvFalconHsBootloader x; return nv_falcon_parse_hs_bootloader(v, &x); });
  File bad = f;
  bad.put32(0x24, 0x141);
  CHECK(nv_falcon_parse_hs_bootloader(bad.view(), &bl) == NvFalconStatus::BadImage);
  bad = f;
  bad.put32(0x18, 0x10000);
  CHECK(nv_falcon_parse_hs_bootloader(bad.view(), &bl) == NvFalconStatus::BadImage);

  File net;
  net.put32(0, 0x10de);
  net.put32(4, 1);
  net.put32(8, 0x60);
  net.put32(12, 0x20);
  net.put32(16, 0x40);
  net.fill(0x20, 0x40, 0x9);
  ConstByteView code;
  CHECK(nv_falcon_parse_net_bootloader(net.view(), &code) == NvFalconStatus::Ok && code.size() == 0x40 && code[0] == 0x9);
  fuzz(net, [](ConstByteView v) { ConstByteView x; return nv_falcon_parse_net_bootloader(v, &x); });
  net.put32(16, 0);
  CHECK(nv_falcon_parse_net_bootloader(net.view(), &code) == NvFalconStatus::BadImage);
}

File ls_desc(uint8_t version) {
  File f;
  const uint32_t size = version == 0 ? 652 : 656;
  f.bytes.assign(size, 0);
  const uint32_t s = version == 2 ? 4 : 0;
  f.put32(0x00, size);
  if (version == 2) f.put32(0x50, 1);
  f.put32(0x50 + s, 0x0);      // bootloader start
  f.put32(0x54 + s, 0x1c0);    // bootloader size
  f.put32(0x58 + s, 0xfd00);
  f.put32(0x5c + s, 0xfd00);
  f.put32(0x60 + s, 0x200);    // app start
  f.put32(0x64 + s, 0x1f00);   // app size
  f.put32(0x74 + s, 0);        // resident code offset
  f.put32(0x78 + s, 0x1800);
  f.put32(0x7c + s, 0x1800);   // resident data offset
  f.put32(0x80 + s, 0x700);
  return f;
}

void test_ls_desc() {
  for (uint8_t version = 0; version <= 2; ++version) {
    File f = ls_desc(version);
    NvFalconLsDesc d;
    CHECK(nv_falcon_parse_ls_desc(f.view(), version, 0x2100, &d) == NvFalconStatus::Ok);
    CHECK(d.bootloader_size == 0x1c0 && d.bootloader_imem_offset == 0xfd00 && d.app_start_offset == 0x200 && d.app_size == 0x1f00);
    CHECK(d.bootloader_size_aligned == 0x200 && d.app_size_aligned == 0x1f00);
    CHECK(d.ucode_size == 0x1800 + 0x200 && d.data_size == 0x1f00 + 0x200 - 0x1a00);
    CHECK(d.secure_bootloader == (version == 2 ? 1u : 0u));
    CHECK(nv_falcon_parse_ls_desc(f.view(), version, 0x20ff, &d) == NvFalconStatus::BadImage);   // the app ends past image.bin
    fuzz(f, [version](ConstByteView v) { NvFalconLsDesc x; return nv_falcon_parse_ls_desc(v, version, 0x2100, &x); }, false);
  }
  NvFalconLsDesc d;
  CHECK(nv_falcon_parse_ls_desc(ls_desc(0).view(), 3, 0x2100, &d) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_parse_ls_desc(ls_desc(0).view(), 1, 0x2100, &d) == NvFalconStatus::BadImage);   // 652 bytes is too short for v1
  File bad = ls_desc(1);
  bad.put32(0x7c, 0x3000);   // resident data beyond app + bootloader: negative data size
  CHECK(nv_falcon_parse_ls_desc(bad.view(), 1, 0x2100, &d) == NvFalconStatus::BadImage);
  bad.put32(0x7c, 0xffffff80);
  CHECK(nv_falcon_parse_ls_desc(bad.view(), 1, 0x2100, &d) == NvFalconStatus::BadImage);

  NvFalconLsSplitLayout l;
  CHECK(nv_falcon_ls_split_layout(0x1c0, 0xfd, 0x3010, 0x700, &l) == NvFalconStatus::Ok);
  CHECK(l.inst_offset == 0x200 && l.data_offset == 0x3300 && l.total_size == 0x3a00);
  CHECK(l.desc.bootloader_imem_offset == 0xfd00 && l.desc.app_start_offset == 0x200 && l.desc.app_resident_code_size == 0x3100);
  CHECK(l.desc.app_resident_data_offset == 0x3100 && l.desc.app_resident_data_size == 0x700);
  CHECK(l.desc.ucode_size == 0x3300 && l.desc.data_size == 0x700);
  CHECK(nv_falcon_ls_split_layout(0, 0, 1, 1, &l) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_ls_split_layout(1, 0, 0xffffff00u, 0x200, &l) == NvFalconStatus::BadArgument);
}

void test_lsf_and_hsbl_signatures() {
  File v0;
  v0.bytes.assign(76, 0);
  v0.put32(0x40, 1);
  v0.put32(0x48, 7);
  NvFalconLsfSignature s;
  CHECK(nv_falcon_parse_lsf_signature(v0.view(), &s) == NvFalconStatus::Ok && s.version == 0 && s.falcon_id == 7 && s.production_present &&
        !s.debug_present && s.bytes.size() == 76);
  File v1;
  v1.bytes.assign(192, 0);
  v1.put32(0x44, 1);
  v1.put32(0x48, 2);
  v1.put32(0x50, 3);
  v1.put32(0x54, 2);
  CHECK(nv_falcon_parse_lsf_signature(v1.view(), &s) == NvFalconStatus::Ok && s.version == 1 && s.lsf_version == 3 && s.depmap_count == 2 &&
        s.debug_present);
  v1.put32(0x54, 12);
  CHECK(nv_falcon_parse_lsf_signature(v1.view(), &s) == NvFalconStatus::BadImage);
  std::vector<uint8_t> v2(2248, 0);
  CHECK(nv_falcon_parse_lsf_signature(ConstByteView(v2.data(), v2.size()), &s) == NvFalconStatus::Ok && s.version == 2 && s.bytes.size() == 2248);
  // lsf_signature_v2 = lsb_header_v2's signature member (LSB offsets less 8): falcon_id 0x08, prd 0x0c, dbg 0x0d, depmap_count 0x878,
  // ls_ucode_version 0x880.
  v2[0x08] = 7;
  v2[0x0c] = 1;
  v2[0x878] = 3;
  v2[0x880] = 0x22;
  CHECK(nv_falcon_parse_lsf_signature(ConstByteView(v2.data(), v2.size()), &s) == NvFalconStatus::Ok && s.falcon_id == 7 && s.production_present &&
        !s.debug_present && s.depmap_count == 3 && s.lsf_version == 0x22);
  v2[0x878] = 12;   // more dependencies than the 88-byte map holds
  CHECK(nv_falcon_parse_lsf_signature(ConstByteView(v2.data(), v2.size()), &s) == NvFalconStatus::BadImage);
  v2[0x878] = 0;
  CHECK(nv_falcon_parse_lsf_signature(ConstByteView(v2.data(), 100), &s) == NvFalconStatus::BadImage);

  File h;
  h.put32(0x00, kBinMagicIndirect);
  h.put32(0x0c, 0x10);
  h.put32(0x10, 0x80);   // sig_prod_offset
  h.put32(0x14, 0x40);   // 2 x 0x20
  h.put32(0x18, 0x30);   // patch_loc -> 0x100
  h.put32(0x1c, 0x34);   // patch_sig -> 0
  h.put32(0x20, 0x40);   // metadata
  h.put32(0x24, 12);
  h.put32(0x28, 0x38);   // num_sig -> 2
  h.put32(0x30, 0x100);
  h.put32(0x34, 0);
  h.put32(0x38, 2);
  h.put32(0x40, 1);
  h.put32(0x44, 1);
  h.put32(0x48, 1);
  h.fill(0x80, 0x40, 0x60);
  NvFalconHsblSignature hs;
  CHECK(nv_falcon_parse_hsbl_signature(h.view(), &hs) == NvFalconStatus::Ok);
  CHECK(hs.patch_location == 0x100 && hs.signature_count == 2 && hs.signature_size == 0x20 && hs.production[0x20] == 0x80 && hs.ucode_id == 1);
  fuzz(h, [](ConstByteView v) { NvFalconHsblSignature x; return nv_falcon_parse_hsbl_signature(v, &x); });
}

void test_vbios_desc() {
  File v3;
  v3.put32(0x00, (44u << 16) | (3u << 8) | 1);
  v3.put32(0x04, 0x5000);
  v3.put32(0x08, 0x800);    // pkc_data_offset
  v3.put32(0x0c, 0x900);
  v3.put32(0x10, 0);
  v3.put32(0x14, 0x4000);   // imem_load_size
  v3.put32(0x18, 0);
  v3.put32(0x1c, 0);
  v3.put32(0x20, 0x1000);
  v3.put16(0x24, 0x0400);
  v3.bytes.resize(44, 0);
  v3.bytes[0x26] = 2;
  v3.bytes[0x27] = 3;
  v3.put16(0x28, 0b1101);
  NvFalconVbiosUcodeDesc d;
  CHECK(nv_falcon_parse_vbios_ucode_desc(v3.view(), &d) == NvFalconStatus::Ok);
  CHECK(d.version == 3 && d.descriptor_size == 44 && d.pkc_data_offset == 0x800 && d.imem_load_size == 0x4000 && d.dmem_load_size == 0x1000);
  CHECK(d.engine_id_mask == 0x400 && d.ucode_id == 2 && d.signature_count == 3 && d.signature_versions == 0b1101);
  fuzz(v3, [](ConstByteView v) { NvFalconVbiosUcodeDesc x; return nv_falcon_parse_vbios_ucode_desc(v, &x); });

  File v2;
  v2.put32(0x00, (60u << 16) | (2u << 8) | 1);
  for (uint32_t i = 1; i < 15; ++i) v2.put32(i * 4, 0x100 * i);
  CHECK(nv_falcon_parse_vbios_ucode_desc(v2.view(), &d) == NvFalconStatus::Ok);
  CHECK(d.version == 2 && d.stored_size == 0x100 && d.virtual_entry == 0x300 && d.imem_sec_size == 0x900 && d.alt_dmem_load_size == 0xe00);
  fuzz(v2, [](ConstByteView v) { NvFalconVbiosUcodeDesc x; return nv_falcon_parse_vbios_ucode_desc(v, &x); });
  v2.put32(0, (60u << 16) | (4u << 8) | 1);
  CHECK(nv_falcon_parse_vbios_ucode_desc(v2.view(), &d) == NvFalconStatus::Unsupported);
  v2.put32(0, (40u << 16) | (2u << 8) | 1);
  CHECK(nv_falcon_parse_vbios_ucode_desc(v2.view(), &d) == NvFalconStatus::BadImage);
  v2.put32(0, (60u << 16) | (2u << 8));   // the valid flag (bit 0) clear
  CHECK(nv_falcon_parse_vbios_ucode_desc(v2.view(), &d) == NvFalconStatus::BadImage);
}

File tlv() {
  File f;
  f.bytes = {'N', 'V', 'F', 'W'};
  auto block = [&f](const char* tag, std::vector<uint8_t> payload) {
    for (int i = 0; i < 4; ++i) f.bytes.push_back(static_cast<uint8_t>(tag[i]));
    const uint32_t n = static_cast<uint32_t>(payload.size());
    for (int i = 0; i < 4; ++i) f.bytes.push_back(static_cast<uint8_t>(n >> (8 * i)));
    f.bytes.insert(f.bytes.end(), payload.begin(), payload.end());
    while (f.bytes.size() % 4) f.bytes.push_back(0);
  };
  block("VERS", {1, 0, 0, 0});
  block("DAOF", {0x00, 0x10, 0, 0});
  block("SIGN", {1, 2, 3, 4, 5, 6});
  block("BLOB", {9, 9, 9});
  return f;
}

void test_tlv() {
  File f = tlv();
  NvFalconTlv t;
  CHECK(t.parse(f.view()) == NvFalconStatus::Ok);
  uint32_t value = 0;
  CHECK(t.u32("DAOF", &value) && value == 0x1000);
  CHECK(!t.u32("SIGN", &value));   // six bytes is not a u32
  CHECK(!t.u32("PLOC", &value));
  ConstByteView payload;
  CHECK(t.find("SIGN", &payload) && payload.size() == 6 && payload[5] == 6);
  CHECK(t.find("BLOB", &payload) && payload.size() == 3);
  // The last block may end without its padding.
  File unpadded = f;
  unpadded.bytes.pop_back();
  CHECK(t.parse(unpadded.view()) == NvFalconStatus::Ok && t.find("BLOB", &payload) && payload.size() == 3);
  // Failures: no magic, no VERS, a duplicate tag, a length past the end.
  File bad = f;
  bad.bytes[0] = 'X';
  CHECK(t.parse(bad.view()) == NvFalconStatus::BadImage && !t.find("BLOB", &payload));
  bad = f;
  bad.bytes[4] = 'W';
  CHECK(t.parse(bad.view()) == NvFalconStatus::BadImage);
  bad = f;
  memcpy(&bad.bytes[16], "VERS", 4);
  CHECK(t.parse(bad.view()) == NvFalconStatus::BadImage);
  bad = f;
  bad.put32(8, 0x1000);
  CHECK(t.parse(bad.view()) == NvFalconStatus::BadImage);
  // Truncations may end on a block boundary and still parse; the fuzz only requires that nothing breaks.
  fuzz(f, [](ConstByteView v) { NvFalconTlv x; return x.parse(v); }, false);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_bin_header();
  test_hs_v1();
  test_hs_v2();
  test_signature_selection();
  test_bootloaders();
  test_ls_desc();
  test_lsf_and_hsbl_signatures();
  test_vbios_desc();
  test_tlv();
  if (g_failed) {
    printf("NvFalconFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconFirmwareTest: all passed\n");
  return 0;
}
