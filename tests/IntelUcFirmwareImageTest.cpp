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

// The GuC/HuC/GSC image parsers (GuCHuC/IntelUcFirmwareImage) and the file tables (IntelUcFirmwareTable): fields of well-formed images built
// from the document's layouts, every bound of 8.2 and 8.3 broken on purpose, every truncated prefix and every single-bit flip of each format,
// the candidates of 8.1 and the version rules of 1.2.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// What an accepted CSS image promises: everything the loader will copy or read lies inside the file.
bool css_consistent(const UcCssImage& css, uint64_t file_size) {
  return uint64_t{css.css_offset} + kCssHeaderBytes + css.ucode_size + css.rsa_size <= file_size && css.rsa_size >= 256 && css.ucode_size > 0;
}

void test_css_fields() {
  CssSpec spec;
  spec.ucode_dwords = 100;
  const std::vector<uint8_t> file = make_css(spec);
  UcCssImage css;
  CHECK(uc_parse_css(view(file), 0, true, &css) == UcImageError::None);
  CHECK(css.ucode_size == 400);
  CHECK(css.rsa_size == 256);
  CHECK(css.modulus_size == 256 && css.exponent_size == 4);
  CHECK(css.upload_size() == 528);
  CHECK(css.signature_offset() == 528);
  CHECK(css.release == (UcVersion{70, 44, 1, 0}));
  CHECK(css.submission == (UcVersion{1, 14, 0, 0}));
  CHECK(css.private_data_size == 0x8000);
  CHECK(css.header_info == 0x80000003 && css.ukernel_info == 0x7D550001);
  CHECK(css.module_type == 6 && css.module_vendor == 0x8086);
  CHECK(css.date == 0x20261222 && css.time == 0x00121530);
  // The signature bytes really are where signature_offset() says.
  CHECK(file[css.signature_offset()] == 0xA0 && file[css.signature_offset() + 255] == static_cast<uint8_t>(0xA0 + 255));

  // A "truncated" image without modulus and exponent is valid (rule 4).
  spec.include_modulus_and_exponent = false;
  const std::vector<uint8_t> cut = make_css(spec);
  CHECK(uc_parse_css(view(cut), 0, false, &css) == UcImageError::None);
  CHECK(cut.size() == 128 + 400 + 256);
  // One byte less: the signature is cut.
  std::vector<uint8_t> shorter(cut.begin(), cut.end() - 1);
  CHECK(uc_parse_css(view(shorter), 0, false, &css) == UcImageError::Truncated);

  // A 3072-bit signature (96 dwords): passed by address later.
  spec.key_dwords = 96;
  spec.modulus_dwords = 96;
  const std::vector<uint8_t> big = make_css(spec);
  CHECK(uc_parse_css(view(big), 0, false, &css) == UcImageError::None && css.rsa_size == 384);
}

void test_css_rules() {
  UcCssImage css;
  std::vector<uint8_t> file = make_css();
  // Rule 1: fewer than 128 bytes.
  CHECK(uc_parse_css(ConstByteView(file.data(), 127), 0, false, &css) == UcImageError::Truncated);
  // Rule 2: header_size_dw not 32 + key + modulus + exponent.
  {
    std::vector<uint8_t> f = file;
    f[4] += 1;
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadHeaderSize);
    f = file;
    f[0x20] += 1;   // modulus one dword larger
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadHeaderSize);
    f = file;
    f[4] = 0; f[5] = 0; f[6] = 0; f[7] = 0;   // header_size_dw below key + modulus + exponent: no wrap-around
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadHeaderSize);
    f = file;
    f[0x1C] = 0xFF; f[0x1D] = 0xFF; f[0x1E] = 0xFF; f[0x1F] = 0xFF;   // key size near 4G: the sum must not wrap
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadHeaderSize);
  }
  // Rule 3: size_dw not above header_size_dw.
  {
    CssSpec spec;
    spec.ucode_dwords = 0;
    std::vector<uint8_t> f = make_css(spec);
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadCodeSize);
    f = file;
    f[0x1B] = 0xFF;   // size_dw huge
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadCodeSize || uc_parse_css(view(f), 0, false, &css) == UcImageError::Truncated);
  }
  // A signature shorter than 256 bytes cannot be handed to the boot ROM.
  {
    CssSpec spec;
    spec.key_dwords = 32;
    std::vector<uint8_t> f = make_css(spec);
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::BadSignatureSize);
  }
  // Rule 4: the code runs past the end of the file.
  {
    std::vector<uint8_t> f = file;
    f[0x18] += 4;   // four more dwords of code than there are
    f.resize(128 + 256 + 256 + 4);   // (modulus/exponent space reused: still short of code + signature)
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::Truncated);
  }
  // Rule 5: strict type and vendor.
  {
    CssSpec spec;
    spec.module_type = 7;
    std::vector<uint8_t> f = make_css(spec);
    CHECK(uc_parse_css(view(f), 0, false, &css) == UcImageError::None);
    CHECK(uc_parse_css(view(f), 0, true, &css) == UcImageError::BadModuleType);
    spec = CssSpec();
    spec.vendor = 0x1234;
    f = make_css(spec);
    CHECK(uc_parse_css(view(f), 0, true, &css) == UcImageError::BadVendor);
  }
  // An offset beyond the file.
  CHECK(uc_parse_css(view(file), static_cast<uint32_t>(file.size()) + 1, false, &css) == UcImageError::Truncated);
  CHECK(uc_parse_css(view(file), 0xFFFFFFFF, false, &css) == UcImageError::Truncated);
}

void test_css_fuzz() {
  const std::vector<uint8_t> file = make_css();
  UcCssImage css;
  // Every prefix: only the whole image (or more) is accepted; the minimum is header + code + signature.
  const size_t minimum = 128 + 256 + 256;
  for (size_t n = 0; n <= file.size(); ++n) {
    const UcImageError e = uc_parse_css(ConstByteView(file.data(), n), 0, false, &css);
    CHECK((e == UcImageError::None) == (n >= minimum));
    if (e == UcImageError::None) CHECK(css_consistent(css, n));
  }
  // Every single-bit flip: no crash; whatever is accepted is consistent; a flip in a size field the rules tie together is rejected.
  uint32_t accepted = 0;
  for (size_t byte = 0; byte < file.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = file;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const UcImageError e = uc_parse_css(view(f), 0, true, &css);
      if (e == UcImageError::None) {
        ++accepted;
        CHECK(css_consistent(css, f.size()));
      }
      const bool tied = (byte >= 0x04 && byte < 0x08) || (byte >= 0x1C && byte < 0x28);   // header_size_dw, key, modulus, exponent
      const bool strict = byte < 0x04 || (byte >= 0x10 && byte < 0x14);                    // module_type, vendor
      if (tied || strict) CHECK(e != UcImageError::None);
    }
  }
  CHECK(accepted > 0);   // flips in the code, the signature and unchecked header fields stay acceptable
}

void test_cpd_and_huc() {
  // Meteor Lake style: CPD + CSS.
  const std::vector<uint8_t> file = make_huc_cpd();
  UcHucImage huc;
  CHECK(uc_parse_huc(view(file), true, &huc) == UcImageError::None);
  CHECK(huc.format == UcHucFormat::CpdWithCss);
  CHECK(huc.release == (UcVersion{8, 5, 4, 0}));
  CHECK(huc.css.css_offset == huc.code_offset && huc.code_offset != 0);
  CHECK(huc.css.ucode_size == 256 && huc.css.module_type == 6);
  CHECK(huc.css.signature_offset() == huc.code_offset + 128 + 256);
  // The same file read as DG2 style (bare code).
  CHECK(uc_parse_huc(view(file), false, &huc) == UcImageError::None);
  CHECK(huc.format == UcHucFormat::CpdCodeOnly && huc.code_size == make_css().size());
  // DG2 file.
  const std::vector<uint8_t> dg2 = make_huc_cpd(true);
  CHECK(uc_parse_huc(view(dg2), false, &huc) == UcImageError::None && huc.code_size == 512);
  // ... a DG2 file read as if the code were CSS: rejected (not a CSS image).
  CHECK(uc_parse_huc(view(dg2), true, &huc) != UcImageError::None);
  // A plain CSS HuC (Gen9 .. DG1).
  CssSpec spec;
  spec.release = (7u << 16) | (9u << 8) | 3;
  const std::vector<uint8_t> plain = make_css(spec);
  CHECK(uc_parse_huc(view(plain), true, &huc) == UcImageError::None);
  CHECK(huc.format == UcHucFormat::Css && huc.release == (UcVersion{7, 9, 3, 0}) && huc.css.css_offset == 0);

  // Directory rules.
  {
    std::vector<uint8_t> f = make_cpd({{"huc_fw", make_css()}});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::MissingEntry);   // no manifest
    f = make_cpd({{"HUCP.man", make_manifest(1, 2, 3, 4)}});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::MissingEntry);   // no code
    CpdEntrySpec code{"huc_fw", make_css(), true};
    f = make_cpd({{"HUCP.man", make_manifest(1, 2, 3, 4)}, code});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::CompressedEntry);
    f = make_huc_cpd();
    f[10] = 19;   // header_length below 20
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::BadCpd);
    f = make_huc_cpd();
    f[4] = 200;   // more entries than the file holds
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::Truncated);
    std::vector<uint8_t> manifest = make_manifest(1, 2, 3, 4);
    manifest[0] = 5;   // not a manifest header
    f = make_cpd({{"HUCP.man", manifest}, {"huc_fw", make_css()}});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::BadManifest);
    manifest = make_manifest(1, 2, 3, 4);
    manifest[4] = 40;   // header longer than its entry
    f = make_cpd({{"HUCP.man", manifest}, {"huc_fw", make_css()}});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::BadManifest);
    manifest = make_manifest(1, 2, 3, 4);
    manifest.resize(100);   // entry shorter than a manifest
    f = make_cpd({{"HUCP.man", manifest}, {"huc_fw", make_css()}});
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::Truncated);
    // An entry whose length runs past the file.
    f = make_huc_cpd();
    f[20 + 24 + 16 + 3] = 0x10;   // huc_fw length += 256 MiB
    CHECK(uc_parse_huc(view(f), true, &huc) == UcImageError::Truncated);
    // A name of 12 characters without NUL never matches.
    const std::vector<uint8_t> whole = make_huc_cpd();
    UcCpd cpd;
    CHECK(cpd.open(view(whole), 0) == UcImageError::None);
    UcCpdEntry entry;
    CHECK(cpd.find("abcdefghijkl", &entry) == UcImageError::MissingEntry);
    CHECK(cpd.find("", &entry) == UcImageError::MissingEntry);
    CHECK(cpd.find("huc_fw.met", &entry) == UcImageError::None && entry.length == 16);
    CHECK(cpd.find("huc_f", &entry) == UcImageError::MissingEntry);   // a prefix is not a match
    CHECK(cpd.open(view(whole), 0xFFFFFFF0) == UcImageError::Truncated);
  }

  // Every prefix and every bit flip of the new-style HuC file.
  for (size_t n = 0; n <= file.size(); ++n) {
    const UcImageError e = uc_parse_huc(ConstByteView(file.data(), n), true, &huc);
    if (e == UcImageError::None) {
      CHECK(uint64_t{huc.code_offset} + huc.code_size <= n);
      if (huc.format != UcHucFormat::CpdCodeOnly) CHECK(css_consistent(huc.css, n));
    }
  }
  for (size_t byte = 0; byte < file.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = file;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const UcImageError e = uc_parse_huc(view(f), true, &huc);
      if (e == UcImageError::None) {
        CHECK(uint64_t{huc.code_offset} + huc.code_size <= f.size());
        if (huc.format != UcHucFormat::CpdCodeOnly) CHECK(css_consistent(huc.css, f.size()));
      }
      if (byte < 4) CHECK(e != UcImageError::None);   // a broken marker makes it a "plain CSS" image, which it is not
    }
  }
}

void test_gsc() {
  GscLayout where;
  const std::vector<uint8_t> file = make_gsc(&where);
  UcGscImage gsc;
  CHECK(uc_parse_gsc(view(file), &gsc) == UcImageError::None);
  CHECK(gsc.release == (UcVersion{102, 0, 10, 1878}));
  CHECK(gsc.security_version == 7);
  CHECK(gsc.boot1_offset == where.boot1_offset && gsc.boot1_size == where.boot1_size);
  CHECK(gsc.rbe_offset == where.rbe_offset && gsc.rbe_size == where.rbe_size);
  CHECK(gsc.has_backup);

  // Bounds of 8.3.
  {
    CHECK(uc_parse_gsc(ConstByteView(file.data(), 79), &gsc) == UcImageError::Truncated);   // file < 80 bytes
    std::vector<uint8_t> f = file;
    f[0x24] = 0xFF; f[0x25] = 0xFF;   // boot1 runs past the file
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::Truncated);
    f = file;
    f[0x20] = 0xFF; f[0x21] = 0xFF; f[0x22] = 0xFF; f[0x23] = 0xFF;   // boot1 offset near 4G: no wrap
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::Truncated);
    f = file;
    f[where.boot1_offset] = 0xAB;   // BPDT signature
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::BadLayout);
    f = file;
    f[where.boot1_offset + 4] = 0xFF;   // more descriptors than boot1 holds
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::Truncated);
    f = file;
    f[where.boot1_offset + 36] = 2;   // no GSC_RBE entry
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::MissingPartition);
    f = file;
    f[where.boot1_offset + 36 + 2] = 0x05;   // type bits above 15 do not matter (bit 18 = code sub-partition is already set)
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::None);
    f = file;
    f[where.boot1_offset + 40] = 0xF0;   // RBE offset outside boot1
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::Truncated);
    f = file;
    f[where.rbe_offset] ^= 1;   // RBE is not a CPD
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::BadCpd);
    f = file;
    f[where.rbe_offset + 20] = 'X';   // "RBEP.man" renamed
    CHECK(uc_parse_gsc(view(f), &gsc) == UcImageError::MissingEntry);
  }

  for (size_t n = 0; n <= file.size(); ++n) {
    const UcImageError e = uc_parse_gsc(ConstByteView(file.data(), n), &gsc);
    CHECK((e == UcImageError::None) == (n >= where.boot1_offset + where.boot1_size));
    if (e == UcImageError::None) CHECK(uint64_t{gsc.rbe_offset} + gsc.rbe_size <= n);
  }
  for (size_t byte = 0; byte < file.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = file;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const UcImageError e = uc_parse_gsc(view(f), &gsc);
      if (e == UcImageError::None) {
        CHECK(uint64_t{gsc.rbe_offset} + gsc.rbe_size <= f.size());
        CHECK(uint64_t{gsc.boot1_offset} + gsc.boot1_size <= f.size());
        CHECK(gsc.rbe_offset >= gsc.boot1_offset && uint64_t{gsc.rbe_offset} + gsc.rbe_size <= uint64_t{gsc.boot1_offset} + gsc.boot1_size);
      }
      if (byte >= where.boot1_offset && byte < where.boot1_offset + 4) CHECK(e == UcImageError::BadLayout);
    }
  }
}

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt = false, bool discrete = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  p.discrete = discrete;
  return p;
}

bool same(const char* a, const char* b) { return a && b && strcmp(a, b) == 0; }

void test_tables() {
  // xe platforms: one major-only name each.
  UcFirmwareCandidates c = uc_firmware_candidates(platform(UcPlatformId::LunarLake, 2004, 2000), UcFirmwareKind::Guc);
  CHECK(c.count == 1 && same(c.entries[0].path, "xe/lnl_guc_70.bin") && c.entries[0].wanted == (UcVersion{70, 53, 0, 0}) && !c.entries[0].exact);
  // The primary GT of Lunar Lake has no HuC or GSC; the media GT has both.
  CHECK(uc_firmware_candidates(platform(UcPlatformId::LunarLake, 2004, 2000), UcFirmwareKind::Huc).count == 0);
  c = uc_firmware_candidates(platform(UcPlatformId::LunarLake, 2004, 2000, true), UcFirmwareKind::Huc);
  CHECK(c.count == 1 && same(c.entries[0].path, "xe/lnl_huc.bin") && c.huc_css_inside_cpd);
  c = uc_firmware_candidates(platform(UcPlatformId::LunarLake, 2004, 2000, true), UcFirmwareKind::Gsc);
  CHECK(c.count == 1 && same(c.entries[0].path, "xe/lnl_gsc_1.bin") && c.gsc_project_major == 104 && c.gsc_compat_major == 1);
  c = uc_firmware_candidates(platform(UcPlatformId::MeteorLake, 1270, 1300, true), UcFirmwareKind::Gsc);
  CHECK(same(c.entries[0].path, "i915/mtl_gsc_1.bin") && c.gsc_project_major == 102);
  c = uc_firmware_candidates(platform(UcPlatformId::NovaLakeS, 3000, 3500, true), UcFirmwareKind::Gsc);
  CHECK(same(c.entries[0].path, "xe/nvl_gsc_1.bin") && c.gsc_project_major == 108);
  CHECK(uc_firmware_candidates(platform(UcPlatformId::NovaLakeS, 3000, 3500, true), UcFirmwareKind::Huc).count == 0);
  c = uc_firmware_candidates(platform(UcPlatformId::Battlemage, 2001, 1301, true, true), UcFirmwareKind::Gsc);
  CHECK(c.count == 0 && c.from_flash);
  c = uc_firmware_candidates(platform(UcPlatformId::PantherLake, 3000, 3000), UcFirmwareKind::Guc);
  CHECK(same(c.entries[0].path, "xe/ptl_guc_70.bin") && c.entries[0].wanted == (UcVersion{70, 54, 0, 0}));
  // Alder Lake-P: xe's file, then i915's exact fallbacks (70.1.1, then the v69 file).
  c = uc_firmware_candidates(platform(UcPlatformId::AlderLakeP, 1200, 1200), UcFirmwareKind::Guc);
  CHECK(c.count == 3 && same(c.entries[0].path, "i915/adlp_guc_70.bin") && same(c.entries[1].path, "i915/adlp_guc_70.1.1.bin") &&
        same(c.entries[2].path, "i915/adlp_guc_69.0.3.bin") && c.entries[2].exact && c.entries[2].wanted == (UcVersion{69, 0, 3, 0}));
  c = uc_firmware_candidates(platform(UcPlatformId::AlderLakeP, 1200, 1200), UcFirmwareKind::Huc);
  CHECK(c.count == 2 && same(c.entries[0].path, "i915/tgl_huc.bin") && same(c.entries[1].path, "i915/tgl_huc_7.9.3.bin"));
  CHECK(uc_firmware_candidates(platform(UcPlatformId::AlderLakeN, 1200, 1200), UcFirmwareKind::Huc).count == 0);
  c = uc_firmware_candidates(platform(UcPlatformId::Dg2, 1255, 1255, false, true), UcFirmwareKind::Huc);
  CHECK(c.count == 1 && c.huc_loaded_by_gsc && same(c.entries[0].path, "i915/dg2_huc_gsc.bin"));
  // Comet Lake picks its files by PCI revision.
  UcPlatform cml = platform(UcPlatformId::CometLake, 900, 900);
  cml.pci_revision = 5;
  CHECK(same(uc_firmware_candidates(cml, UcFirmwareKind::Guc).entries[0].path, "i915/cml_guc_70.1.1.bin"));
  CHECK(same(uc_firmware_candidates(cml, UcFirmwareKind::Huc).entries[0].path, "i915/cml_huc_4.0.0.bin"));
  cml.pci_revision = 4;
  CHECK(same(uc_firmware_candidates(cml, UcFirmwareKind::Guc).entries[0].path, "i915/kbl_guc_70.1.1.bin"));
  c = uc_firmware_candidates(platform(UcPlatformId::Skylake, 900, 900), UcFirmwareKind::Guc);
  CHECK(same(c.entries[0].path, "i915/skl_guc_70.1.1.bin") && c.entries[0].exact && c.i915_table);
  CHECK(uc_firmware_candidates(platform(UcPlatformId::Pvc, 1260, 1260, false, true), UcFirmwareKind::Guc).count == 0);
  // Every listed path is a relative name.
  for (int id = 0; id <= static_cast<int>(UcPlatformId::CrescentIsland); ++id) {
    for (bool media : {false, true}) {
      const UcPlatform p = platform(static_cast<UcPlatformId>(id), 1200, media ? 1300 : 1200, media);
      for (UcFirmwareKind kind : {UcFirmwareKind::Guc, UcFirmwareKind::Huc, UcFirmwareKind::Gsc}) {
        const UcFirmwareCandidates list = uc_firmware_candidates(p, kind);
        CHECK(list.count <= kMaxFirmwareCandidates);
        for (const UcFirmwareCandidate& e : list.view()) CHECK(e.path && e.path[0] != '/' && strstr(e.path, "..") == nullptr);
      }
    }
  }

  // Version rules.
  const UcFirmwareCandidate major_only{"x", UcVersion{70, 44, 1, 0}, false};
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{70, 44, 1, 0}) == UcVersionVerdict::Accepted);
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{70, 50, 0, 0}) == UcVersionVerdict::Accepted);
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{70, 44, 0, 0}) == UcVersionVerdict::BelowRecommended);
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{70, 29, 2, 0}) == UcVersionVerdict::BelowRecommended);
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{70, 29, 1, 0}) == UcVersionVerdict::TooOld);
  CHECK(uc_check_version(UcFirmwareKind::Guc, major_only, UcVersion{71, 0, 0, 0}) == UcVersionVerdict::WrongMajor);
  const UcFirmwareCandidate exact_name{"x", UcVersion{70, 1, 1, 0}, true};
  CHECK(uc_check_version(UcFirmwareKind::Guc, exact_name, UcVersion{70, 1, 1, 0}) == UcVersionVerdict::Accepted);
  CHECK(uc_check_version(UcFirmwareKind::Guc, exact_name, UcVersion{70, 1, 2, 0}) == UcVersionVerdict::NotExact);
  const UcFirmwareCandidate any_name{"x", UcVersion{}, false};
  CHECK(uc_check_version(UcFirmwareKind::Huc, any_name, UcVersion{8, 5, 4, 0}) == UcVersionVerdict::Accepted);

  // Submission version derivation (1.2).
  UcCssImage css;
  css.submission = UcVersion{1, 14, 0, 0};
  css.release = UcVersion{70, 6, 0, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{1, 14, 0, 0}));
  css.release = UcVersion{70, 5, 9, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{1, 1, 0, 0}));
  css.release = UcVersion{70, 3, 0, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{1, 1, 0, 0}));
  css.release = UcVersion{70, 2, 0, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{1, 0, 0, 0}));
  css.release = UcVersion{69, 0, 3, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{0, 10, 0, 0}) && uc_submission_is_v69(uc_guc_submission_version(css)));
  css.release = UcVersion{62, 0, 0, 0};
  CHECK(uc_guc_submission_version(css) == (UcVersion{0, 1, 0, 0}));
  css.release = UcVersion{70, 1, 1, 0};
  CHECK(!uc_submission_is_v69(uc_guc_submission_version(css)));
  CHECK(uc_version_compare(UcVersion{102, 0, 10, 1878}, UcVersion{102, 0, 10, 1877}) > 0);
  CHECK(uc_version_from_css(0x00462C01) == (UcVersion{70, 44, 1, 0}));
}

}  // namespace

int main() {
  test_css_fields();
  test_css_rules();
  test_css_fuzz();
  test_cpd_and_huc();
  test_gsc();
  test_tables();
  if (g_failed) {
    printf("IntelUcFirmwareImageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcFirmwareImageTest: all passed\n");
  return 0;
}
