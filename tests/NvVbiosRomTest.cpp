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

// NvVbiosRom and NvVbiosDirectory: the image chain, the relocation rule, checksums, the BIT and BMP directories and the version number
// (docs/Hardware/Nvidia/VideoBios.md sections 1 and 6), against images built by tests/FakeNvVbiosImage.hpp. Every truncated prefix and
// every single-bit flip of the structures is parsed as well.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::Token;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// PC-AT image of 0x8000 bytes at 0, EFI image of 0x2000 at 0x8000, two FWSEC images of 0x1000 each at 0xA000 and 0xB000 (the second
// with an NPDE that marks it last). The BIT sits at 0x100.
VbiosBuilder three_image_rom() {
  VbiosBuilder b(0xC000);
  b.image(0x0000, 0x40, kImageTypePcAt, false);
  b.image(0x8000, 0x10, kImageTypeEfi, false);
  b.image(0xA000, 0x08, kImageTypeFwsec, false);
  b.image(0xB000, 0x20, kImageTypeFwsec, false);   // the PCIR claims 16 KiB ...
  b.npde(0xB000, 0x08, true);                       // ... the NPDE says 4 KiB and last
  b.u8(0xA000 + 0x100, 0x5a);                       // first byte of FWSEC data reached through relocation
  b.u8(0xB000 + 0x10, 0xa5);
  b.bit(0x100, {{'i', 0, 5, 0x200}, {'p', 2, 4, 0x210}, {'N', 0, 0, 0x220}});
  b.bytes(0x200, {0x10, 0x20, 0x04, 0x86, 0x07});   // version 86.04.20.10.07
  b.u32(0x210, 0x8100);                             // a pointer past image 0: relocates to 0xA100
  b.fix_checksum(0, 0x8000, 0x7fff);
  return b;
}

void test_chain() {
  VbiosBuilder b = three_image_rom();
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  CHECK(rom.image_count() == 4);
  CHECK(rom.image0_size() == 0x8000);
  CHECK(rom.fwsec_address() == 0xA000);
  CHECK(rom.image(1)->type == kImageTypeEfi && rom.image(1)->base == 0x8000 && rom.image(1)->size == 0x2000);
  CHECK(rom.image(3)->has_npde && rom.image(3)->size == 0x1000 && rom.image(3)->last && rom.image(3)->complete);
  CHECK(rom.image(0)->vendor_id == 0x10de && rom.image(0)->device_id == 0x1234 && rom.image(0)->pcir == 0x40);
  CHECK(rom.image(0)->class_code == 0x030000 && rom.image(0)->pcir_revision == 3);
  CHECK(rom.image(4) == nullptr);
  CHECK(rom.find_image(kImageTypeFwsec)->base == 0xA000 && rom.find_image(kImageTypeNbsi) == nullptr);
  CHECK(rom.image_checksum_ok(0));
  // Relocation: an address at or past image 0's end is rebased onto the first FWSEC image.
  CHECK(rom.relocate(0x7fff) == 0x7fff && rom.relocate(0x8000) == 0xA000 && rom.relocate(0x8100) == 0xA100);
  uint8_t v8 = 0;
  CHECK(rom.rd8(0x8100, &v8) && v8 == 0x5a);
  CHECK(rom.raw8(0xA100, &v8) && v8 == 0x5a);
  // The FWSEC section is the concatenation of the two type 0xE0 images (the EFI image left out).
  CHECK(rom.fwsec_section_size() == 0x2000);
  CHECK(rom.fwsec8(0x100, &v8) && v8 == 0x5a);
  CHECK(rom.fwsec8(0x1010, &v8) && v8 == 0xa5);
  CHECK(!rom.fwsec8(0x2000, &v8));
  uint32_t v32 = 0;
  CHECK(!rom.rd32(0x8000 + 0x1ffe, &v32));   // relocates to 0xBFFE: runs past the view
  int8_t s8 = 0;
  CHECK(rom.rds8(0x8100, &s8) && s8 == 0x5a);

  // A checksum that fails.
  b.u8(0x300, 1);
  NvVbiosRom bad;
  CHECK(bad.open(b.view()) == NvVbiosRomStatus::Ok && !bad.image_checksum_ok(0));
}

void test_chain_rules() {
  {  // Without a type 0xE0 image, addresses are used unchanged.
    VbiosBuilder b(0x1000);
    b.image(0, 8, kImageTypePcAt, true);
    NvVbiosRom rom;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && rom.image_count() == 1 && rom.fwsec_address() == 0);
    CHECK(rom.relocate(0x2000) == 0x2000);
  }
  {  // A type 0x70 image is the last whatever its flag says; nothing after it is read.
    VbiosBuilder b(0x2000);
    b.image(0, 2, kImageTypePcAt, false);
    b.image(0x400, 2, kImageTypeNbsi, false);
    b.image(0x800, 2, kImageTypeEfi, true);
    NvVbiosRom rom;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && rom.image_count() == 2 && rom.image(1)->last);
  }
  {  // The next image starts at the end aligned to 512 bytes; the walk stops at a position that is not an image.
    VbiosBuilder b(0x2000);
    b.image(0, 3, kImageTypePcAt, false);
    NvVbiosRom rom;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && rom.image_count() == 1);
    b.image(0x600, 1, kImageTypeEfi, true);
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && rom.image_count() == 2 && rom.image(1)->base == 0x600);
  }
  {  // An image that runs past the view is recorded as incomplete and ends the chain.
    VbiosBuilder b(0x800);
    b.image(0, 8, kImageTypePcAt, false);
    NvVbiosRom rom;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && rom.image_count() == 1 && !rom.image(0)->complete && !rom.image_checksum_ok(0));
  }
  {  // Alternative signatures.
    VbiosBuilder b(0x400);
    b.image(0, 2, kImageTypePcAt, true);
    b.u16(0, kRomSignatureAlt);
    b.u32(0x40, kNpdsSignature);
    NvVbiosRom rom;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
    b.u16(0, kRomSignatureNv);
    b.u32(0x40, kRgisSignature);
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  }
  {  // Failures of the first image.
    NvVbiosRom rom;
    CHECK(rom.open(ConstByteView()) == NvVbiosRomStatus::Empty);
    VbiosBuilder b(0x400);
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::NoSignature);
    b.image(0, 2, kImageTypePcAt, true);
    b.u32(0x40, 0x12345678);
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::NoPcir);
    b.image(0, 0, kImageTypePcAt, true);
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::ZeroLength);
    b.image(0, 2, kImageTypePcAt, true);
    b.u16(0x18, 0x3f0);   // PCIR pointer near the end: the structure does not fit
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::NoPcir);
    CHECK(rom_status_name(NvVbiosRomStatus::ZeroLength)[0] != 0);
  }
}

void test_locate() {
  VbiosBuilder b(0x1000);
  b.bytes(0x200, {0x55, 0xAA});        // a signature without a PCIR is passed over
  b.image(0x400, 4, kImageTypePcAt, true);
  uint32_t at = 0;
  CHECK(NvVbiosRom::locate_expansion_rom(b.view(), &at) && at == 0x400);
  VbiosBuilder empty(0x800);
  CHECK(!NvVbiosRom::locate_expansion_rom(empty.view(), &at));
}

void test_bit() {
  VbiosBuilder b = three_image_rom();
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  NvVbiosBit bit;
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok);
  CHECK(bit.offset() == 0x100 && bit.version() == 0x0100 && bit.header_size() == 12 && bit.token_size() == 6 && bit.token_count() == 3);
  NvVbiosBitToken t;
  CHECK(bit.find('i', &t) && t.version == 0 && t.length == 5 && t.offset == 0x200);
  CHECK(!bit.find('N', &t));                   // a NOP token is never found
  CHECK(bit.token(2, &t) && t.nop());
  CHECK(!bit.token(3, &t));
  CHECK(bit.find('p', 2, &t) && !bit.find('p', 1, &t));
  uint32_t pointer = 0;
  CHECK(bit.find('p', &t) && bit.read32(t, 0, &pointer) && pointer == 0x8100);
  CHECK(!bit.read32(t, 1, &pointer));          // beyond the token's length
  uint8_t byte = 0;
  CHECK(bit.find('i', &t) && bit.read8(t, 4, &byte) && byte == 0x07 && !bit.read8(t, 5, &byte));

  NvVbiosVersion v;
  CHECK(read_version(rom, &bit, nullptr, &v) && v.major == 0x86 && v.chip == 0x04 && v.minor == 0x20 && v.micro == 0x10);
  CHECK(v.has_patch && v.patch == 0x07 && v.source == NvVbiosVersion::Source::Bit);

  // 8-byte tokens carry a u32 data offset.
  VbiosBuilder e(0x20000);
  e.image(0, 0x100, kImageTypePcAt, true);
  e.bit(0x80, {{'p', 2, 4, 0x18000}, {'i', 0, 4, 0}}, 8);
  e.u32(0x18000, 0xdeadbeef);
  NvVbiosRom rom8;
  CHECK(rom8.open(e.view()) == NvVbiosRomStatus::Ok);
  CHECK(bit.open(rom8) == NvVbiosBitStatus::Ok && bit.token_size() == 8);
  CHECK(bit.find('p', &t) && t.offset == 0x18000 && bit.read32(t, 0, &pointer) && pointer == 0xdeadbeef);
  CHECK(!bit.find('i', &t));                   // data offset 0: a NOP token
  CHECK(!read_version(rom8, &bit, nullptr, &v));

  // A BIT whose checksum fails is passed over; a later good one is taken.
  VbiosBuilder c(0x1000);
  c.image(0, 8, kImageTypePcAt, true);
  c.bit(0x100, {{'i', 0, 4, 0x300}});
  c.u8(0x10b, static_cast<uint8_t>(c.rom[0x10b] + 1));
  NvVbiosRom romc;
  CHECK(romc.open(c.view()) == NvVbiosRomStatus::Ok);
  CHECK(bit.open(romc) == NvVbiosBitStatus::BadChecksum);
  c.bit(0x180, {{'i', 0, 4, 0x300}});
  CHECK(bit.open(romc) == NvVbiosBitStatus::Ok && bit.offset() == 0x180);
  // Bad headers.
  VbiosBuilder h(0x1000);
  h.image(0, 8, kImageTypePcAt, true);
  NvVbiosRom romh;
  CHECK(romh.open(h.view()) == NvVbiosRomStatus::Ok && bit.open(romh) == NvVbiosBitStatus::NotFound);
  h.bit(0x100, {{'i', 0, 4, 0x300}}, 7);
  CHECK(bit.open(romh) == NvVbiosBitStatus::BadHeader);
  h.bit(0x100, {{'i', 0, 4, 0x300}});
  h.u8(0x105, 1);
  CHECK(bit.open(romh) == NvVbiosBitStatus::BadHeader);
  h.bit(0xffa, {});
  h.rom.resize(0x1000);
  h.u8(0x100, 0);
  CHECK(romh.open(h.view()) == NvVbiosRomStatus::Ok && bit.open(romh) == NvVbiosBitStatus::Truncated);
  CHECK(bit_status_name(NvVbiosBitStatus::BadChecksum)[0] != 0);
}

void test_bmp() {
  VbiosBuilder b(0x1000);
  b.image(0, 8, kImageTypePcAt, true);
  b.bmp(0x200, 5, 0x27);
  b.u8(0x200 + 9, 0x30);
  b.bytes(0x200 + 10, {0x11, 0x22, 0x33, 0x05});
  b.u32(0x200 + 67, 400000);
  b.u32(0x200 + 71, 200000);
  b.u16(0x200 + 89, 0x500);
  b.u16(0x200 + 142, 0x600);
  b.u16(0x200 + 0x94, 0x700);
  b.u16(0x200 + 156, 16500);
  b.u8(0x200 + 54, 2);
  b.u8(0x200 + 58, 0x3f);
  b.u16(0x200 + 18, 0x999);   // not a script pointer from 5.10 on
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  NvVbiosBmp bmp;
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && bmp.offset() == 0x200);
  const NvVbiosBmpInfo& i = bmp.info();
  CHECK(i.major == 5 && i.minor == 0x27 && i.length == 158 && i.feature == 0x30 && !i.old_style_init && i.dcb_pointer_valid);
  CHECK(i.max_vco_khz == 400000 && i.min_vco_khz == 200000 && i.vco_from_table);
  CHECK(i.init_table.present && i.init_table.value == 0x200 + 75);
  CHECK(!i.init_script[0].present);
  CHECK(i.tmds_script_table[0].present && i.tmds_script_table[0].value == 0x500);
  CHECK(i.pll_limits_table.present && i.pll_limits_table.value == 0x600);
  CHECK(i.perf_table.present && i.perf_table.value == 0x700);
  CHECK(i.dual_link_khz == 165000 && i.dual_link_from_table);
  CHECK(i.i2c_crt.present && i.i2c_crt.value == 2 && i.i2c_pair_write[0].value == 0x3f);
  NvVbiosVersion v;
  CHECK(read_version(rom, nullptr, &bmp, &v) && v.major == 0x05 && v.chip == 0x33 && v.minor == 0x22 && v.micro == 0x11 && !v.has_patch);
  CHECK(v.source == NvVbiosVersion::Source::Bmp);

  // 5.25: length 144 has no dual-link field, but the perf pointer is named by the minor version.
  b.bmp(0x200, 5, 0x25);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && bmp.info().length == 144 && bmp.info().perf_table.present && !bmp.info().dual_link_from_table);
  CHECK(bmp.info().dual_link_khz == 90000 && bmp.info().pll_limits_table.present);
  // 5.06: short; defaults stand, scripts at +18/+20, old-style init.
  b.bmp(0x200, 5, 0x06);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && bmp.info().length == 75 && bmp.info().old_style_init);
  CHECK(bmp.info().init_script[0].present && bmp.info().init_script[0].value == 0x999 && !bmp.info().init_table.present);
  CHECK(bmp.info().vco_from_table && !bmp.info().tmds_script_table[0].present && !bmp.info().perf_table.present);
  b.bmp(0x200, 5, 0x05);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && !bmp.info().vco_from_table && bmp.info().max_vco_khz == 256000 && bmp.info().min_vco_khz == 128000);
  // Major 3: I2C indexes at absolute ROM 0x48 - 0x4a; pairs at 0x4c - 0x4f; memory tables present; no DCB pointer.
  b.u8(0x48, 7);
  b.u8(0x4d, 0x3e);
  b.bmp(0x200, 3, 1);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && bmp.info().length == 54 && !bmp.info().dcb_pointer_valid);
  CHECK(bmp.info().i2c_crt.value == 7 && bmp.info().i2c_pair_read[0].value == 0x3e && bmp.info().memory_init_table.present);
  // Major 1: scripts at +14/+16, no memory tables.
  b.bmp(0x200, 1, 1);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok && bmp.info().init_script[0].present && !bmp.info().memory_init_table.present);
  CHECK(!bmp.info().i2c_crt.present);
  // Invalid versions and checksums.
  b.bmp(0x200, 4, 2);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::BadVersion);
  b.bmp(0x200, 6, 0);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::BadVersion);
  b.bmp(0x200, 0, 1);
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::NoData);
  b.bmp(0x200, 5, 0x10);
  b.u8(0x207, static_cast<uint8_t>(b.rom[0x207] + 1));
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::BadChecksum);
  VbiosBuilder s(0x1000);
  s.image(0, 8, kImageTypePcAt, true);
  s.bytes(0xffc, {0xff, 0x7f, 'N', 'V'});
  s.rom.push_back(0);
  NvVbiosRom roms;
  CHECK(roms.open(s.view()) == NvVbiosRomStatus::Ok && bmp.open(roms) == NvVbiosBmpStatus::Truncated);
  CHECK(NvVbiosBmp::usable_length(5, 0x14) == 123 && NvVbiosBmp::usable_length(5, 0x11) == 118 && NvVbiosBmp::usable_length(5, 0x10) == 89);
  CHECK(NvVbiosBmp::usable_length(2, 1) == 48 && NvVbiosBmp::usable_length(4, 1) == 62 && NvVbiosBmp::usable_length(5, 0) == 62);
  CHECK(NvVbiosBmp::usable_length(6, 0) == 0 && bmp_status_name(NvVbiosBmpStatus::NoData)[0] != 0);
}

// Parses everything the unit can from one image; must never read outside it.
void parse_all(ConstByteView bytes) {
  NvVbiosRom rom;
  if (rom.open(bytes) != NvVbiosRomStatus::Ok) return;
  NvVbiosBit bit;
  NvVbiosBmp bmp;
  const bool has_bit = bit.open(rom) == NvVbiosBitStatus::Ok;
  const bool has_bmp = bmp.open(rom) == NvVbiosBmpStatus::Ok;
  NvVbiosVersion v;
  (void)read_version(rom, has_bit ? &bit : nullptr, has_bmp ? &bmp : nullptr, &v);
  for (uint32_t i = 0; has_bit && i < bit.token_count(); ++i) {
    NvVbiosBitToken t;
    uint32_t word = 0;
    if (bit.token(i, &t)) (void)bit.read32(t, 0, &word);
  }
  for (uint32_t i = 0; i < rom.image_count(); ++i) (void)rom.image_checksum_ok(i);
  uint8_t byte = 0;
  for (uint64_t at = 0; at < rom.fwsec_section_size(); at += 0x101) (void)rom.fwsec8(at, &byte);
  CHECK(rom.image_count() <= NvVbiosRom::kMaxImages);
  for (uint32_t i = 0; i < rom.image_count(); ++i) CHECK(rom.image(i)->size != 0);
}

void test_truncation_and_flips() {
  VbiosBuilder b = three_image_rom();
  b.bmp(0x400, 5, 0x27);
  const std::vector<uint8_t> good = b.rom;
  // Every prefix that ends inside one of the structures.
  for (size_t length = 0; length <= good.size(); length += (length < 0x500 || (length > 0x9f00 && length < 0xB100)) ? 1 : 0x100)
    parse_all(ConstByteView(good.data(), length));
  // Every single-bit flip of the headers, the PCIRs, the NPDE, the BIT and the BMP.
  const size_t regions[][2] = {{0, 0x60}, {0x100, 0x130}, {0x200, 0x215}, {0x400, 0x4a0}, {0x8000, 0x8060}, {0xA000, 0xA060}, {0xB000, 0xB070}};
  std::vector<uint8_t> copy = good;
  for (const auto& region : regions) {
    for (size_t at = region[0]; at < region[1]; ++at) {
      for (int bitno = 0; bitno < 8; ++bitno) {
        copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
        parse_all(ConstByteView(copy.data(), copy.size()));
        copy[at] = good[at];
      }
    }
  }
  // A flip in the BIT header breaks its checksum: the BIT is refused.
  copy[0x100 + 9] ^= 0x10;
  NvVbiosRom rom;
  NvVbiosBit bit;
  CHECK(rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok && bit.open(rom) != NvVbiosBitStatus::Ok);
}

}  // namespace

int main() {
  test_chain();
  test_chain_rules();
  test_locate();
  test_bit();
  test_bmp();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosRomTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosRomTest: all passed\n");
  return 0;
}
