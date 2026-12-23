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

// The firmware parsers (GspRm.md 8.1, 8.2.4, 8.3, 8.4.1, 8.7.1, 8.9) on files built here from the document's layouts: every field read back,
// every rule broken once, every truncated prefix and every single-bit flip of each file (run under ASan/UBSan: nothing may read outside the
// file), signature selection by fuse, and both SEC2 load layouts.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFirmware.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using E = NvGspFirmwareError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void p16(Bytes& b, uint64_t at, uint16_t v) { if (b.size() < at + 2) b.resize(at + 2); memcpy(b.data() + at, &v, 2); }
void p32(Bytes& b, uint64_t at, uint32_t v) { if (b.size() < at + 4) b.resize(at + 4); memcpy(b.data() + at, &v, 4); }
void p64(Bytes& b, uint64_t at, uint64_t v) { if (b.size() < at + 8) b.resize(at + 8); memcpy(b.data() + at, &v, 8); }
void put_bytes(Bytes& b, uint64_t at, const Bytes& v) { if (b.size() < at + v.size()) b.resize(at + v.size()); if (!v.empty()) memcpy(b.data() + at, v.data(), v.size()); }
Bytes fill(uint64_t n, uint8_t seed) { Bytes v(n); for (uint64_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 13); return v; }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
bool same(ConstByteView a, const Bytes& b) { return a.size() == b.size() && (b.empty() || memcmp(a.data(), b.data(), b.size()) == 0); }

// Standard CRC-32 (IEEE, reflected, as zlib), written here independently of the unit's.
uint32_t crc(const Bytes& data) {
  uint32_t c = 0xffffffffu;
  for (uint8_t byte : data) {
    c ^= byte;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
  }
  return ~c;
}

// Runs `parse` on every prefix shorter than the file (each must fail) and on every single-bit flip (each must not crash; results not checked
// beyond that, except where the caller's `must_fail_offsets` are flipped).
template <typename Parse>
void stress(const char* what, const Bytes& file, Parse parse) {
  for (uint64_t n = 0; n < file.size(); ++n) {
    const Bytes prefix(file.begin(), file.begin() + n);
    if (parse(view(prefix)) == E::None) {
      printf("FAILED %s: prefix of %llu bytes accepted\n", what, (unsigned long long)n);
      ++g_failed;
      break;
    }
  }
  Bytes flipped = file;
  for (uint64_t bit = 0; bit < file.size() * 8; ++bit) {
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)parse(view(flipped));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
  }
}

// --- nvfw_bin_hdr

Bytes bin(uint32_t header_offset, uint32_t data_offset, const Bytes& data, uint64_t total) {
  Bytes f(total, 0);
  p32(f, 0, 0x10de);
  p32(f, 4, 1);
  p32(f, 8, static_cast<uint32_t>(total));
  p32(f, 12, header_offset);
  p32(f, 16, data_offset);
  p32(f, 20, static_cast<uint32_t>(data.size()));
  put_bytes(f, data_offset, data);
  return f;
}

void test_bin_header() {
  const Bytes data = fill(64, 1);
  Bytes f = bin(24, 40, data, 104);
  NvGspBinHeader h;
  CHECK(nv_gsp_parse_bin_header(view(f), &h) == E::None);
  CHECK(h.version == 1 && h.header_offset == 24 && h.data_offset == 40 && h.data_size == 64);
  CHECK(same(h.data, data) && h.header.size() == 104 - 24);
  Bytes bad = f;
  p32(bad, 0, 0x10df);
  CHECK(nv_gsp_parse_bin_header(view(bad), &h) == E::BadMagic);
  bad = f;
  p32(bad, 12, 20);   // header inside the bin header
  CHECK(nv_gsp_parse_bin_header(view(bad), &h) == E::Truncated);
  bad = f;
  p32(bad, 12, 104);
  CHECK(nv_gsp_parse_bin_header(view(bad), &h) == E::Truncated);
  bad = f;
  p32(bad, 20, 65);   // data past the end
  CHECK(nv_gsp_parse_bin_header(view(bad), &h) == E::Truncated);
  bad = f;
  p32(bad, 16, 0xffffffc0u);   // offset + size wraps in 32 bits
  CHECK(nv_gsp_parse_bin_header(view(bad), &h) == E::Truncated);
  stress("bin header", f, [](ConstByteView v) { NvGspBinHeader x; return nv_gsp_parse_bin_header(v, &x); });
}

// --- the RM image (ELF64)

struct Elf64Section {
  std::string name;
  uint32_t type;
  Bytes bytes;
};

Bytes elf64(const std::vector<Elf64Section>& sections, uint16_t type = 1, uint16_t machine = 243) {
  // Layout: header, section contents, string table, section table (last, so that every prefix loses something).
  Bytes f(64, 0);
  const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
  memcpy(f.data(), ident, 16);
  p16(f, 16, type);
  p16(f, 18, machine);
  p32(f, 20, 1);
  Bytes strings(1, 0);
  std::vector<uint32_t> names, offsets;
  for (const Elf64Section& s : sections) {
    names.push_back(static_cast<uint32_t>(strings.size()));
    strings.insert(strings.end(), s.name.begin(), s.name.end());
    strings.push_back(0);
    offsets.push_back(static_cast<uint32_t>(f.size()));
    f.insert(f.end(), s.bytes.begin(), s.bytes.end());
  }
  const uint32_t shstr_name = static_cast<uint32_t>(strings.size());
  const std::string shstrtab = ".shstrtab";
  strings.insert(strings.end(), shstrtab.begin(), shstrtab.end());
  strings.push_back(0);
  const uint64_t strings_offset = f.size();
  f.insert(f.end(), strings.begin(), strings.end());
  while (f.size() % 8) f.push_back(0);
  const uint64_t shoff = f.size();
  const uint16_t shnum = static_cast<uint16_t>(sections.size() + 2);
  p64(f, 40, shoff);
  p16(f, 52, 64);
  p16(f, 58, 64);
  p16(f, 60, shnum);
  p16(f, 62, static_cast<uint16_t>(shnum - 1));
  f.resize(shoff + uint64_t{shnum} * 64, 0);
  for (uint32_t i = 0; i < sections.size(); ++i) {
    const uint64_t e = shoff + (i + 1) * 64;
    p32(f, e, names[i]);
    p32(f, e + 4, sections[i].type);
    p64(f, e + 24, offsets[i]);
    p64(f, e + 32, sections[i].bytes.size());
  }
  const uint64_t e = shoff + (uint64_t{shnum} - 1) * 64;
  p32(f, e, shstr_name);
  p32(f, e + 4, 3);
  p64(f, e + 24, strings_offset);
  p64(f, e + 32, strings.size());
  return f;
}

Bytes text(const char* s, bool nul = true) {
  Bytes b(s, s + strlen(s));
  if (nul) b.push_back(0);
  return b;
}

Bytes build_id_note(uint32_t type = 3) {
  Bytes n;
  p32(n, 0, 4);
  p32(n, 4, 20);
  p32(n, 8, type);
  put_bytes(n, 12, text("GNU"));
  put_bytes(n, 16, fill(20, 0x40));
  return n;
}

void test_rm_image() {
  const NvGspChip& ga104 = *nv_gsp_chip_by_id(0x174);
  const NvGspChip& gh100 = *nv_gsp_chip_by_id(0x180);
  const Bytes image = fill(5000, 3), sig = fill(4096, 7), sig_tu = fill(4096, 9), cc = fill(512, 11);
  const Bytes f = elf64({{".fwimage", 1, image},
                         {".fwversion", 1, text("570.144")},
                         {".fwsignature_tu10x", 1, sig_tu},
                         {".fwsignature_ga10x", 1, sig},
                         {".fwsignature_gh100", 1, sig},
                         {".fwsignature_cc_gh100", 1, cc},
                         {".note.gnu.build-id", 7, build_id_note()}});
  NvGspRmImage rm;
  CHECK(nv_gsp_parse_rm_image(view(f), ga104, NvGspVersion::R570, &rm) == E::None);
  CHECK(same(rm.image, image) && same(rm.signature, sig) && rm.cc_signature.empty());
  CHECK(same(rm.build_id, fill(20, 0x40)));
  CHECK(nv_gsp_parse_rm_image(view(f), *nv_gsp_chip_by_id(0x162), NvGspVersion::R570, &rm) == E::None && same(rm.signature, sig_tu));
  CHECK(nv_gsp_parse_rm_image(view(f), gh100, NvGspVersion::R570, &rm) == E::None && same(rm.cc_signature, cc));
  // The other version, a missing signature for the family.
  CHECK(nv_gsp_parse_rm_image(view(f), ga104, NvGspVersion::R535, &rm) == E::VersionMismatch);
  CHECK(nv_gsp_parse_rm_image(view(f), *nv_gsp_chip_by_id(0x194), NvGspVersion::R570, &rm) == E::MissingSection);
  CHECK(rm.image.empty());

  // .fwversion must be exactly the text and its terminator.
  for (const Bytes& version : {text("570.144", false), text("570.1440"), text("570.14"), Bytes{'5', '7', '0', '.', '1', '4', '4', 0, 0}}) {
    const Bytes g = elf64({{".fwimage", 1, image}, {".fwversion", 1, version}, {".fwsignature_ga10x", 1, sig}});
    CHECK(nv_gsp_parse_rm_image(view(g), ga104, NvGspVersion::R570, &rm) == E::VersionMismatch);
  }
  // 535 image, no build ID (535 images have none).
  const Bytes old = elf64({{".fwimage", 1, image}, {".fwversion", 1, text("535.113.01")}, {".fwsignature_ga10x", 1, sig}});
  CHECK(nv_gsp_parse_rm_image(view(old), ga104, NvGspVersion::R535, &rm) == E::None && rm.build_id.empty());
  // Missing or empty sections, a NOBITS image.
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwversion", 1, text("570.144")}, {".fwsignature_ga10x", 1, sig}})), ga104, NvGspVersion::R570, &rm) == E::MissingSection);
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, {}}, {".fwversion", 1, text("570.144")}, {".fwsignature_ga10x", 1, sig}})), ga104, NvGspVersion::R570, &rm) ==
        E::MissingSection);
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 8, image}, {".fwversion", 1, text("570.144")}, {".fwsignature_ga10x", 1, sig}})), ga104, NvGspVersion::R570, &rm) ==
        E::MissingSection);
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, image}, {".fwsignature_ga10x", 1, sig}})), ga104, NvGspVersion::R570, &rm) == E::MissingSection);
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, image}, {".fwversion", 1, text("570.144")}, {".fwsignature_ga10x", 1, {}}})), ga104, NvGspVersion::R570, &rm) ==
        E::MissingSection);
  // A malformed build-ID note.
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, image}, {".fwversion", 1, text("570.144")}, {".fwsignature_ga10x", 1, sig}, {".note.gnu.build-id", 7, build_id_note(4)}})),
                              ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  // ELF header rules.
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, image}}, 2)), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  CHECK(nv_gsp_parse_rm_image(view(elf64({{".fwimage", 1, image}}, 1, 62)), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  Bytes bad = f;
  bad[4] = 1;   // ELF32
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::BadMagic);
  bad = f;
  bad[5] = 2;   // big-endian
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::BadMagic);
  bad = f;
  p16(bad, 58, 40);
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  bad = f;
  p16(bad, 60, 65);
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  bad = f;
  p16(bad, 62, 9);   // shstrndx past the table
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  bad = f;
  p64(bad, 40, 0xfffffffffffffff0ull);   // section table offset wraps
  CHECK(nv_gsp_parse_rm_image(view(bad), ga104, NvGspVersion::R570, &rm) == E::Truncated);
  {
    // A section whose size runs past the end of the file.
    Bytes g = f;
    uint64_t shoff;
    memcpy(&shoff, g.data() + 40, 8);
    p64(g, shoff + 64 + 32, 1ull << 40);
    CHECK(nv_gsp_parse_rm_image(view(g), ga104, NvGspVersion::R570, &rm) == E::Truncated);
    // A name offset past the string table.
    g = f;
    p32(g, shoff + 64, 0x7fffffff);
    CHECK(nv_gsp_parse_rm_image(view(g), ga104, NvGspVersion::R570, &rm) == E::BadHeader);
  }
  stress("RM image", f, [&](ConstByteView v) { NvGspRmImage x; return nv_gsp_parse_rm_image(v, ga104, NvGspVersion::R570, &x); });
}

// --- the GSP bootloader

Bytes bootloader_file(uint32_t code_off, uint32_t code_size, uint32_t data_off, uint32_t data_size, uint32_t manifest_off, uint32_t manifest_size) {
  const Bytes image = fill(0x3000, 5);
  Bytes f = bin(24, 24 + 0x54 + 4, image, 24 + 0x58 + image.size());
  const uint32_t d = 24;
  p32(f, d + 0x1c, 0x12345678);   // appVersion
  p32(f, d + 0x20, manifest_off);
  p32(f, d + 0x24, manifest_size);
  p32(f, d + 0x28, data_off);
  p32(f, d + 0x2c, data_size);
  p32(f, d + 0x30, code_off);
  p32(f, d + 0x34, code_size);
  return f;
}

void test_bootloader() {
  const Bytes f = bootloader_file(0x100, 0x1000, 0x1100, 0x800, 0x2000, 0x400);
  NvGspBootloader b;
  CHECK(nv_gsp_parse_bootloader(view(f), &b) == E::None);
  CHECK(b.app_version == 0x12345678 && b.monitor_code_offset == 0x100 && b.monitor_code_size == 0x1000 && b.monitor_data_offset == 0x1100 &&
        b.monitor_data_size == 0x800 && b.manifest_offset == 0x2000 && b.manifest_size == 0x400);
  CHECK(same(b.image, fill(0x3000, 5)));
  CHECK(nv_gsp_parse_bootloader(view(bootloader_file(0x2fff, 2, 0, 1, 0, 1)), &b) == E::BadHeader);
  CHECK(nv_gsp_parse_bootloader(view(bootloader_file(0, 1, 0x3000, 1, 0, 1)), &b) == E::BadHeader);
  CHECK(nv_gsp_parse_bootloader(view(bootloader_file(0, 1, 0, 1, 0xffffffff, 2)), &b) == E::BadHeader);
  Bytes empty = bin(24, 24 + 0x58, {}, 24 + 0x58);
  CHECK(nv_gsp_parse_bootloader(view(empty), &b) == E::BadHeader);
  Bytes short_desc = bin(24, 24, fill(16, 1), 24 + 0x40);
  CHECK(nv_gsp_parse_bootloader(view(short_desc), &b) == E::Truncated);
  stress("bootloader", f, [](ConstByteView v) { NvGspBootloader x; return nv_gsp_parse_bootloader(v, &x); });
}

// --- heavy-secure images (8.3)

struct HsSpec {
  uint32_t count = 3, sig_bytes = 16;
  uint32_t patch = 0x240;
  bool meta = true;
  uint32_t fuse_version = 3, engine_mask = 1, ucode_id = 0x0d;
  uint32_t os_data_size = 0x100;
  uint32_t apps = 1;
};

Bytes hs_file(const HsSpec& s) {
  const Bytes image = fill(0x400, 0x21);
  Bytes f = bin(24, 256, image, 256 + image.size());
  // hs_header_v2 at 24: sig_prod_offset, sig_prod_size, patch_loc, patch_sig, meta_offset, meta_size, num_sig, load_offset, load_size.
  p32(f, 24, 128);
  p32(f, 28, s.count * s.sig_bytes);
  p32(f, 32, 60);
  p32(f, 36, 64);
  p32(f, 40, 72);
  p32(f, 44, s.meta ? 12 : 0);
  p32(f, 48, 68);
  p32(f, 52, 84);
  p32(f, 56, 36);
  p32(f, 60, s.patch);   // *patch_loc
  p32(f, 64, 0);         // *patch_sig
  p32(f, 68, s.count);   // *num_sig
  p32(f, 72, s.fuse_version);
  p32(f, 76, s.engine_mask);
  p32(f, 80, s.ucode_id);
  // hs_load_header_v2 at 84.
  p32(f, 84, 0);       // os code offset
  p32(f, 88, 0x100);   // os code size
  p32(f, 92, 0x200);   // os data offset
  p32(f, 96, s.os_data_size);
  p32(f, 100, s.apps);
  p32(f, 104, 0x100);  // app 0 code offset
  p32(f, 108, 0x100);  // app 0 code size
  p32(f, 112, 0x200);
  p32(f, 116, 0x100);
  for (uint32_t i = 0; i < s.count; ++i) put_bytes(f, 128 + i * s.sig_bytes, fill(s.sig_bytes, static_cast<uint8_t>(0x80 + i)));
  return f;
}

void test_hs_image() {
  const Bytes f = hs_file({});
  NvGspHsImage hs;
  CHECK(nv_gsp_parse_hs_image(view(f), &hs) == E::None);
  CHECK(hs.signature_count == 3 && hs.signature_bytes == 16 && hs.patch_location == 0x240);
  CHECK(same(hs.signature(2), fill(16, 0x82)));
  CHECK(hs.os_code_size == 0x100 && hs.os_data_offset == 0x200 && hs.os_data_size == 0x100 && hs.app_count == 1 && hs.app0_offset == 0x100 && hs.app0_size == 0x100);
  CHECK(hs.has_metadata && hs.fuse_version == 3 && hs.engine_mask == 1 && hs.ucode_id == 0x0d);
  CHECK(same(hs.image, fill(0x400, 0x21)));

  HsSpec s;
  s.meta = false;
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::None && !hs.has_metadata);
  s = {};
  s.count = 0;
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  s = {};
  s.patch = 0x1f0;   // below the DMEM image
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  s = {};
  s.patch = 0x2f8;   // signature runs past the DMEM image
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  s = {};
  s.patch = 0x2f0;   // exactly fits
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::None);
  s = {};
  s.os_data_size = 0x300;   // DMEM image past the end of the image
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  s = {};
  s.apps = 0;
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  s = {};
  s.apps = 2;   // the load header has room for one app only
  CHECK(nv_gsp_parse_hs_image(view(hs_file(s)), &hs) == E::BadHeader);
  Bytes bad = f;
  p32(bad, 28, 47);   // signature bytes not a multiple of the count
  CHECK(nv_gsp_parse_hs_image(view(bad), &hs) == E::BadHeader);
  bad = f;
  p32(bad, 32, 0xfffffffe);   // patch_loc outside the file
  CHECK(nv_gsp_parse_hs_image(view(bad), &hs) == E::Truncated);
  bad = f;
  p32(bad, 64, 0xffffff80);   // sig_prod_offset + *patch_sig past the file (no 32-bit wrap)
  CHECK(nv_gsp_parse_hs_image(view(bad), &hs) == E::Truncated);
  bad = f;
  p32(bad, 44, 8);   // metadata shorter than three u32
  CHECK(nv_gsp_parse_hs_image(view(bad), &hs) == E::Truncated);
  stress("HS image", f, [](ConstByteView v) { NvGspHsImage x; return nv_gsp_parse_hs_image(v, &x); });

  // Fuse registers and versions.
  CHECK_EQ(nv_gsp_fuse_register(1, 0x0d), 0x824170);   // the document's scrubber example
  CHECK_EQ(nv_gsp_fuse_register(1, 1), 0x824140);
  CHECK_EQ(nv_gsp_fuse_register(4, 1), 0x824100);
  CHECK_EQ(nv_gsp_fuse_register(1u << 10, 2), 0x8241c4);
  CHECK_EQ(nv_gsp_fuse_register(1, 16), 0x824140 + 60);
  CHECK_EQ(nv_gsp_fuse_register(0, 1), 0);
  CHECK_EQ(nv_gsp_fuse_register(1, 0), 0);
  CHECK_EQ(nv_gsp_fuse_register(1, 17), 0);
  CHECK_EQ(nv_gsp_fuse_version(0), 0);
  CHECK_EQ(nv_gsp_fuse_version(1), 1);
  CHECK_EQ(nv_gsp_fuse_version(0b100), 3);
  CHECK_EQ(nv_gsp_fuse_version(0x8000), 16);
  CHECK_EQ(nv_gsp_fuse_version(0x10000), 0);   // only bits 15:0 count
  CHECK_EQ(nv_gsp_fuse_version(0xffff0003), 2);

  // Signature selection (image fuse version 3, three signatures).
  CHECK(nv_gsp_parse_hs_image(view(f), &hs) == E::None);
  uint32_t index = 99;
  CHECK(nv_gsp_hs_signature_index(hs, false, 0xffff, &index) && index == 0);
  CHECK(nv_gsp_hs_signature_index(hs, true, 0, &index) && index == 2);
  CHECK(nv_gsp_hs_signature_index(hs, true, 0b100, &index) && index == 0);
  CHECK(nv_gsp_hs_signature_index(hs, true, 0b10, &index) && index == 1);
  CHECK(nv_gsp_hs_signature_index(hs, true, 0b1, &index) && index == 2);
  CHECK(!nv_gsp_hs_signature_index(hs, true, 0b1000, &index));   // fuse newer than the image
  s = {};
  s.count = 2;
  const Bytes two = hs_file(s);
  CHECK(nv_gsp_parse_hs_image(view(two), &hs) == E::None);
  CHECK(!nv_gsp_hs_signature_index(hs, true, 0b1, &index));   // 3 - 1 = 2: past the last signature
}

void test_hs_load() {
  NvGspHsImage hs;
  const Bytes f = hs_file({});
  CHECK(nv_gsp_parse_hs_image(view(f), &hs) == E::None);
  DmaArena arena;
  ByteBuffer patched(arena);
  NvGspFalconLoad load;
  // Turing / GA100 layout.
  CHECK(nv_gsp_prepare_hs_load(hs, 1, false, patched, &load) == E::None);
  CHECK(!load.brom && load.imem_count == 2 && load.boot_vector == 0);
  CHECK(load.imem[0].target == 0 && !load.imem[0].secure && same(load.imem[0].bytes, Bytes(f.begin() + 256, f.begin() + 256 + 0x100)));
  CHECK(load.imem[1].target == 0x100 && load.imem[1].secure && load.imem[1].bytes.size() == 0x100);
  CHECK(load.dmem.target == 0 && load.dmem.bytes.size() == 0x100);
  CHECK(same(load.dmem.bytes.subview(0x40, 16), fill(16, 0x81)));   // signature 1 at patch location 0x240 = DMEM 0x40
  CHECK(load.dmem.bytes[0x3f] == f[256 + 0x23f] && load.dmem.bytes[0x50] == f[256 + 0x250]);   // nothing else changed
  // GA10x / AD10x BROM layout.
  CHECK(nv_gsp_prepare_hs_load(hs, 2, true, patched, &load) == E::None);
  CHECK(load.brom && load.imem_count == 1 && load.imem[0].target == 0 && load.imem[0].secure && load.boot_vector == 0x100);
  CHECK(load.pkc_offset == 0x40 && load.engine_mask == 1 && load.ucode_id == 0x0d);
  CHECK(same(load.dmem.bytes.subview(0x40, 16), fill(16, 0x82)));
  CHECK(nv_gsp_prepare_hs_load(hs, 3, true, patched, &load) == E::NoSignature);
  HsSpec s;
  s.meta = false;
  const Bytes plain = hs_file(s);   // (outlives `hs`, which holds views into it)
  CHECK(nv_gsp_parse_hs_image(view(plain), &hs) == E::None);
  CHECK(nv_gsp_prepare_hs_load(hs, 0, true, patched, &load) == E::BadHeader);   // BROM needs the metadata
  CHECK(nv_gsp_prepare_hs_load(hs, 0, false, patched, &load) == E::None);
  DmaArena failing;
  ByteBuffer none(failing);
  failing.fail_after(0);
  CHECK(nv_gsp_prepare_hs_load(hs, 0, false, none, &load) == E::OutOfMemory);
}

// --- the generic falcon bootloader

Bytes gbl_file(uint32_t start_tag, uint32_t code_off, uint32_t code_size, uint32_t data_off, uint32_t data_size, uint32_t payload = 0x300) {
  Bytes f = bin(24, 48, fill(payload, 0x33), 48 + payload);
  p32(f, 24, start_tag);
  p32(f, 28, 0x80);
  p32(f, 32, code_off);
  p32(f, 36, code_size);
  p32(f, 40, data_off);
  p32(f, 44, data_size);
  return f;
}

void test_generic_bootloader() {
  const Bytes f = gbl_file(0xfd, 0, 0x200, 0x200, 0x100);
  NvGspGenericBootloader g;
  CHECK(nv_gsp_parse_generic_bootloader(view(f), &g) == E::None);
  CHECK(g.start_tag == 0xfd && g.dmem_load_offset == 0x80 && g.boot_vector() == 0xfd00 && g.code.size() == 0x200 && g.data.size() == 0x100);
  CHECK(same(g.code, Bytes(f.begin() + 48, f.begin() + 48 + 0x200)));
  CHECK(nv_gsp_parse_generic_bootloader(view(gbl_file(0x100, 0, 0x200, 0x200, 0x100)), &g) == E::BadHeader);
  CHECK(nv_gsp_parse_generic_bootloader(view(gbl_file(1, 0, 0, 0x200, 0x100)), &g) == E::BadHeader);
  CHECK(nv_gsp_parse_generic_bootloader(view(gbl_file(1, 0x200, 0x200, 0, 0x100)), &g) == E::BadHeader);
  CHECK(nv_gsp_parse_generic_bootloader(view(gbl_file(1, 0, 0x10001, 0, 1, 0x10001)), &g) == E::BadHeader);
  CHECK(nv_gsp_parse_generic_bootloader(view(gbl_file(1, 0, 0x10000, 0, 1, 0x10000)), &g) == E::None);
  stress("generic bootloader", f, [](ConstByteView v) { NvGspGenericBootloader x; return nv_gsp_parse_generic_bootloader(v, &x); });
}

// --- the FMC (ELF32, 8.7.1)

struct FmcSection {
  std::string name;
  Bytes bytes;
  bool with_crc = true;
};

Bytes fmc_file(const std::vector<FmcSection>& data_sections) {
  // Header (52), section table (6 x 40) right after it, then the string table and the four data sections.
  Bytes f(52 + 6 * 40, 0);
  const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 1, 1, 1};
  memcpy(f.data(), ident, 16);
  p32(f, 20, 1);
  p32(f, 32, 52);
  p16(f, 40, 52);
  p16(f, 46, 40);
  p16(f, 48, 6);
  p16(f, 50, 1);
  Bytes strings(1, 0);
  std::vector<uint32_t> names;
  for (const FmcSection& s : data_sections) {
    names.push_back(static_cast<uint32_t>(strings.size()));
    strings.insert(strings.end(), s.name.begin(), s.name.end());
    strings.push_back(0);
  }
  auto section = [&](uint32_t index, uint32_t name, uint32_t type, uint32_t flags, const Bytes& bytes, bool with_crc) {
    const uint64_t e = 52 + uint64_t{index} * 40;
    const uint32_t offset = static_cast<uint32_t>(f.size());
    f.insert(f.end(), bytes.begin(), bytes.end());
    p32(f, e, name);
    p32(f, e + 4, type);
    p32(f, e + 8, flags);
    p32(f, e + 16, offset);
    p32(f, e + 20, static_cast<uint32_t>(bytes.size()));
    p32(f, e + 28, with_crc ? crc(bytes) : 0);
  };
  section(1, 0, 3, 0x20, strings, true);
  for (uint32_t i = 0; i < data_sections.size() && i < 4; ++i) section(2 + i, names[i], 1, 0xfff00102, data_sections[i].bytes, data_sections[i].with_crc);
  return f;
}

Bytes p384_key() {
  Bytes k = fill(97, 0x51);
  k[0] = 0x04;
  return k;
}

void test_fmc() {
  const NvGspChip& gh100 = *nv_gsp_chip_by_id(0x180);
  const NvGspChip& gb202 = *nv_gsp_chip_by_id(0x1b2);
  const Bytes image = fill(3000, 0x61), hash = fill(48, 0x62);
  const Bytes f2 = fmc_file({{"hash", hash}, {"signature", fill(96, 0x63)}, {"publickey", p384_key()}, {"image", image}});
  NvGspFmcImage fmc;
  CHECK(nv_gsp_parse_fmc(view(f2), gb202, &fmc) == E::None);
  CHECK(fmc.cot_version == 2 && same(fmc.image, image) && same(fmc.hash, hash) && same(fmc.public_key, p384_key()) && same(fmc.signature, fill(96, 0x63)));
  CHECK(nv_gsp_parse_fmc(view(f2), gh100, &fmc) == E::BadHeader);   // COT 1 wants RSA-3072 sizes
  const Bytes f1 = fmc_file({{"image", image}, {"hash", hash}, {"publickey", fill(384, 1)}, {"signature", fill(384, 2), false}});
  CHECK(nv_gsp_parse_fmc(view(f1), gh100, &fmc) == E::None && fmc.cot_version == 1 && same(fmc.image, image));
  // A P-384 key that is not an uncompressed point.
  Bytes key = p384_key();
  key[0] = 0x02;
  CHECK(nv_gsp_parse_fmc(view(fmc_file({{"hash", hash}, {"signature", fill(96, 0x63)}, {"publickey", key}, {"image", image}})), gb202, &fmc) == E::BadHeader);
  // Wrong hash size, a missing section, a section named twice.
  CHECK(nv_gsp_parse_fmc(view(fmc_file({{"hash", fill(32, 1)}, {"signature", fill(96, 0x63)}, {"publickey", p384_key()}, {"image", image}})), gb202, &fmc) == E::BadHeader);
  CHECK(nv_gsp_parse_fmc(view(fmc_file({{"hash", hash}, {"signature", fill(96, 0x63)}, {"publickey", p384_key()}, {"other", image}})), gb202, &fmc) == E::MissingSection);
  CHECK(nv_gsp_parse_fmc(view(fmc_file({{"hash", hash}, {"hash", hash}, {"publickey", p384_key()}, {"image", image}})), gb202, &fmc) == E::BadHeader);
  // CRC.
  Bytes bad = f2;
  bad[bad.size() - 1] ^= 1;   // the image's last byte
  CHECK(nv_gsp_parse_fmc(view(bad), gb202, &fmc) == E::BadCrc);
  // Header and section rules.
  struct Patch {
    uint64_t at;
    uint32_t value;
    uint8_t width;
  };
  for (const Patch p : {Patch{16, 2, 2}, Patch{18, 243, 2}, Patch{20, 2, 4}, Patch{32, 56, 4}, Patch{40, 64, 2}, Patch{46, 64, 2}, Patch{48, 7, 2}, Patch{50, 2, 2},
                        Patch{52 + 40 + 4, 1, 4}, Patch{52 + 40 + 8, 0, 4}, Patch{52 + 80 + 4, 8, 4}, Patch{52 + 80 + 8, 0x102, 4}}) {
    Bytes g = f2;
    if (p.width == 2) p16(g, p.at, static_cast<uint16_t>(p.value)); else p32(g, p.at, p.value);
    CHECK(nv_gsp_parse_fmc(view(g), gb202, &fmc) == E::BadHeader);
  }
  bad = f2;
  p32(bad, 52 + 80 + 16, 100);   // a section inside the header and table
  CHECK(nv_gsp_parse_fmc(view(bad), gb202, &fmc) == E::Truncated);
  bad = f2;
  p32(bad, 52 + 80 + 20, 0xffffffff);
  CHECK(nv_gsp_parse_fmc(view(bad), gb202, &fmc) == E::Truncated);
  bad = f2;
  bad[4] = 2;
  CHECK(nv_gsp_parse_fmc(view(bad), gb202, &fmc) == E::BadMagic);
  stress("FMC", f2, [&](ConstByteView v) { NvGspFmcImage x; return nv_gsp_parse_fmc(v, gb202, &x); });
}

// --- the TLV container (8.9)

void tlv_block(Bytes& f, const char* tag, const Bytes& value) {
  f.insert(f.end(), tag, tag + 4);
  const uint32_t length = static_cast<uint32_t>(value.size());
  const uint8_t l[4] = {uint8_t(length), uint8_t(length >> 8), uint8_t(length >> 16), uint8_t(length >> 24)};
  f.insert(f.end(), l, l + 4);
  f.insert(f.end(), value.begin(), value.end());
  while (f.size() % 4) f.push_back(0);
}

void test_tlv() {
  Bytes f = {'N', 'V', 'F', 'W'};
  tlv_block(f, "BLOB", fill(13, 0x70));
  tlv_block(f, "PLOC", {0x40, 0x02, 0, 0});
  tlv_block(f, "FILE", text("gsp.bin"));
  tlv_block(f, "VERS", text("570.144"));   // last: every prefix that ends between blocks still lacks it
  NvGspTlv tlv;
  CHECK(nv_gsp_parse_tlv(view(f), &tlv) == E::None);
  CHECK_EQ(tlv.count, 4);
  ConstByteView value;
  CHECK(tlv.find(NvGspTlv::tag("BLOB"), &value) && same(value, fill(13, 0x70)));
  uint32_t ploc = 0;
  CHECK(tlv.u32(NvGspTlv::tag("PLOC"), &ploc) && ploc == 0x240);
  CHECK(!tlv.u32(NvGspTlv::tag("BLOB"), &ploc));   // not four bytes
  CHECK(!tlv.find(NvGspTlv::tag("SIGN"), &value) && value.empty());
  CHECK(tlv.find(NvGspTlv::tag("VERS"), &value) && same(value, text("570.144")));

  Bytes bad = f;
  bad[0] = 'X';
  CHECK(nv_gsp_parse_tlv(view(bad), &tlv) == E::BadMagic);
  Bytes no_version = {'N', 'V', 'F', 'W'};
  tlv_block(no_version, "BLOB", fill(4, 1));
  CHECK(nv_gsp_parse_tlv(view(no_version), &tlv) == E::MissingSection);
  bad = f;
  bad.push_back(0);   // trailing byte: blocks must fill the file exactly
  CHECK(nv_gsp_parse_tlv(view(bad), &tlv) == E::Truncated);
  bad = f;
  p32(bad, 8, 0xfffffff0u);   // a length past the end
  CHECK(nv_gsp_parse_tlv(view(bad), &tlv) == E::Truncated);
  Bytes many = {'N', 'V', 'F', 'W'};
  for (uint32_t i = 0; i < 33; ++i) tlv_block(many, "PAD_", {});
  tlv_block(many, "VERS", text("1"));
  CHECK(nv_gsp_parse_tlv(view(many), &tlv) == E::BadHeader);
  stress("TLV", f, [](ConstByteView v) { NvGspTlv x; return nv_gsp_parse_tlv(v, &x); });
}

void test_error_names() {
  for (uint32_t e = 0; e <= static_cast<uint32_t>(E::OutOfMemory); ++e) CHECK(strcmp(nv_gsp_firmware_error_name(static_cast<E>(e)), "unknown") != 0);
}

}  // namespace

int main() {
  test_bin_header();
  test_rm_image();
  test_bootloader();
  test_hs_image();
  test_hs_load();
  test_generic_bootloader();
  test_fmc();
  test_tlv();
  test_error_names();
  if (g_failed) {
    printf("NvGspFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspFirmwareTest: all passed\n");
  return 0;
}
