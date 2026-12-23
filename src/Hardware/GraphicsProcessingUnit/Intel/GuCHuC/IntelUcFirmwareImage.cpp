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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

const char* uc_image_error_name(UcImageError error) {
  switch (error) {
    case UcImageError::None: return "ok";
    case UcImageError::Truncated: return "truncated";
    case UcImageError::BadHeaderSize: return "bad CSS header size";
    case UcImageError::BadCodeSize: return "bad CSS code size";
    case UcImageError::BadSignatureSize: return "bad CSS signature size";
    case UcImageError::BadModuleType: return "bad CSS module type";
    case UcImageError::BadVendor: return "bad CSS vendor";
    case UcImageError::BadCpd: return "bad code partition directory";
    case UcImageError::MissingEntry: return "missing directory entry";
    case UcImageError::CompressedEntry: return "compressed directory entry";
    case UcImageError::BadManifest: return "bad manifest";
    case UcImageError::BadLayout: return "bad GSC layout";
    case UcImageError::MissingPartition: return "no GSC_RBE partition";
  }
  return "unknown";
}

UcImageError uc_parse_css(ConstByteView file, uint32_t css_offset, bool strict, UcCssImage* out) {
  if (css_offset > file.size()) [[unlikely]] return UcImageError::Truncated;
  const ConstByteView image = file.subview(css_offset);
  ByteReader header(image);
  UcCssImage css;
  css.css_offset = css_offset;
  css.module_type = header.le32();                    // 0x00
  const uint32_t header_size_dw = header.le32();      // 0x04
  css.header_version = header.le32();                 // 0x08
  (void)header.le32();                                // 0x0C reserved
  css.module_vendor = header.le32();                  // 0x10
  css.date = header.le32();                           // 0x14
  const uint32_t size_dw = header.le32();             // 0x18
  const uint32_t key_size_dw = header.le32();         // 0x1C
  const uint32_t modulus_size_dw = header.le32();     // 0x20
  const uint32_t exponent_size_dw = header.le32();    // 0x24
  css.time = header.le32();                           // 0x28
  (void)header.skip(5 * 4);                           // 0x2C reserved
  css.release = uc_version_from_css(header.le32());   // 0x40
  css.submission = uc_version_from_css(header.le32());   // 0x44
  (void)header.skip(11 * 4);                          // 0x48 reserved
  css.header_info = header.le32();                    // 0x74
  css.private_data_size = header.le32();              // 0x78
  css.ukernel_info = header.le32();                   // 0x7C
  if (!header.ok()) [[unlikely]] return UcImageError::Truncated;   // rule 1: at least 128 bytes

  // Rule 2: the non-code part is the 128-byte header plus signature, modulus and exponent. (64-bit sums: no field can wrap them.)
  const uint64_t extras = uint64_t{key_size_dw} + modulus_size_dw + exponent_size_dw;
  if (header_size_dw < extras || (uint64_t{header_size_dw} - extras) * 4 != kCssHeaderBytes) [[unlikely]] return UcImageError::BadHeaderSize;
  // Rule 3: code and signature sizes. An image with no code, or whose upload does not fit the 32-bit DMA size register, cannot be loaded.
  if (size_dw <= header_size_dw) [[unlikely]] return UcImageError::BadCodeSize;
  const uint64_t ucode_size = (uint64_t{size_dw} - header_size_dw) * 4;
  if (ucode_size > UINT32_MAX - kCssHeaderBytes) [[unlikely]] return UcImageError::BadCodeSize;
  const uint64_t rsa_size = uint64_t{key_size_dw} * 4;
  if (rsa_size < kRsaScratchBytes) [[unlikely]] return UcImageError::BadSignatureSize;
  // Rule 4: header, code and signature are in the file; modulus and exponent may be cut off. The signature offset must stay a 32-bit offset.
  if (kCssHeaderBytes + ucode_size + rsa_size > image.size() || uint64_t{css_offset} + kCssHeaderBytes + ucode_size + rsa_size > UINT32_MAX) [[unlikely]] {
    return UcImageError::Truncated;
  }
  // Rule 5 (strict): the CSS inside a HuC CPD.
  if (strict && css.module_type != kCssModuleType) [[unlikely]] return UcImageError::BadModuleType;
  if (strict && css.module_vendor != kCssModuleVendor) [[unlikely]] return UcImageError::BadVendor;

  css.ucode_size = static_cast<uint32_t>(ucode_size);
  css.rsa_size = static_cast<uint32_t>(rsa_size);
  css.modulus_size = modulus_size_dw * 4;
  css.exponent_size = exponent_size_dw * 4;
  *out = css;
  return UcImageError::None;
}

// --- CPD

UcImageError UcCpd::open(ConstByteView region, uint32_t cpd_offset) {
  ConstByteView rest;
  if (cpd_offset > region.size() || !region.try_subview(cpd_offset, region.size() - cpd_offset, &rest)) [[unlikely]] return UcImageError::Truncated;
  ByteReader header(rest);
  const uint32_t marker = header.le32();
  const uint32_t entries = header.le32();
  (void)header.u8();                                 // header_version
  (void)header.u8();                                 // entry_version
  const uint32_t header_length = header.u8();
  (void)header.u8();                                 // flags
  const uint32_t partition_name = header.le32();
  (void)header.le32();                               // crc32
  if (!header.ok()) [[unlikely]] return UcImageError::Truncated;
  if (marker != kCpdMarker || header_length < kCpdHeaderBytes) [[unlikely]] return UcImageError::BadCpd;
  // The entry table must lie inside the region.
  if (uint64_t{header_length} + uint64_t{entries} * kCpdEntryBytes > rest.size()) [[unlikely]] return UcImageError::Truncated;
  region_ = region;
  offset_ = cpd_offset;
  entries_ = entries;
  header_length_ = header_length;
  partition_name_ = partition_name;
  return UcImageError::None;
}

UcImageError UcCpd::find(StringView name, UcCpdEntry* out) const {
  if (name.size() == 0 || name.size() >= 12) [[unlikely]] return UcImageError::MissingEntry;
  for (uint32_t i = 0; i < entries_; ++i) {
    // (open() checked the table lies inside the region)
    const ConstByteView raw = region_.subview(uint64_t{offset_} + header_length_ + uint64_t{i} * kCpdEntryBytes, kCpdEntryBytes);
    bool same = raw[name.size()] == 0;
    for (uint64_t c = 0; same && c < name.size(); ++c) same = raw[c] == static_cast<uint8_t>(name[c]);
    if (!same) continue;
    ByteReader entry(raw.subview(12));
    const uint32_t offset_word = entry.le32();
    UcCpdEntry found;
    found.offset = offset_word & 0x01FFFFFF;
    found.compressed = (offset_word >> 25) & 1;
    found.length = entry.le32();
    if (found.compressed) [[unlikely]] return UcImageError::CompressedEntry;
    if (uint64_t{offset_} + found.offset + found.length > region_.size()) [[unlikely]] return UcImageError::Truncated;
    *out = found;
    return UcImageError::None;
  }
  return UcImageError::MissingEntry;
}

bool UcCpd::entry_bytes(const UcCpdEntry& entry, ConstByteView* out) const {
  return region_.try_subview(uint64_t{offset_} + entry.offset, entry.length, out);
}

UcImageError uc_parse_manifest(const UcCpd& cpd, const UcCpdEntry& entry, UcManifest* out) {
  ConstByteView bytes;
  if (!cpd.entry_bytes(entry, &bytes)) [[unlikely]] return UcImageError::Truncated;
  ByteReader reader(bytes);
  UcManifest manifest;
  const uint32_t header_type = reader.le32();     // 0x00
  manifest.header_length_dw = reader.le32();      // 0x04
  manifest.header_version = reader.le32();        // 0x08
  manifest.flags = reader.le32();                 // 0x0C
  manifest.vendor = reader.le32();                // 0x10
  manifest.date = reader.le32();                  // 0x14
  manifest.size_dw = reader.le32();               // 0x18
  manifest.header_id = reader.le32();             // 0x1C
  (void)reader.le32();                            // 0x20 internal_data
  manifest.version.major = reader.le16();         // 0x24
  manifest.version.minor = reader.le16();
  manifest.version.patch = reader.le16();
  manifest.version.build = reader.le16();
  manifest.security_version = reader.le32();      // 0x2C
  (void)reader.skip(0x78 - 0x30);                 // meu kit and manifest versions, general data, reserved
  manifest.modulus_size_dw = reader.le32();       // 0x78
  manifest.exponent_size_dw = reader.le32();      // 0x7C
  if (!reader.ok()) [[unlikely]] return UcImageError::Truncated;
  if (header_type != kManifestHeaderType) [[unlikely]] return UcImageError::BadManifest;
  // The header must cover the fixed part and lie inside its entry.
  if (uint64_t{manifest.header_length_dw} * 4 < kManifestBytes || uint64_t{manifest.header_length_dw} * 4 > bytes.size()) [[unlikely]] {
    return UcImageError::BadManifest;
  }
  *out = manifest;
  return UcImageError::None;
}

// --- HuC

UcImageError uc_parse_huc(ConstByteView file, bool css_inside, UcHucImage* out) {
  ByteReader peek(file);
  const uint32_t marker = peek.le32();
  if (!peek.ok() || marker != kCpdMarker) {
    // Not a CPD: a plain CSS image (8.3: "a file that does not start with the CPD marker is parsed as a plain CSS image").
    UcHucImage huc;
    huc.format = UcHucFormat::Css;
    const UcImageError error = uc_parse_css(file, 0, false, &huc.css);
    if (error != UcImageError::None) [[unlikely]] return error;
    huc.release = huc.css.release;
    huc.code_offset = 0;
    huc.code_size = huc.css.upload_size();
    *out = huc;
    return UcImageError::None;
  }
  UcCpd cpd;
  UcImageError error = cpd.open(file, 0);
  if (error != UcImageError::None) [[unlikely]] return error;
  UcCpdEntry manifest_entry, code_entry;
  error = cpd.find("HUCP.man", &manifest_entry);
  if (error != UcImageError::None) [[unlikely]] return error;
  UcManifest manifest;
  error = uc_parse_manifest(cpd, manifest_entry, &manifest);
  if (error != UcImageError::None) [[unlikely]] return error;
  error = cpd.find("huc_fw", &code_entry);
  if (error != UcImageError::None) [[unlikely]] return error;
  if (code_entry.length == 0) [[unlikely]] return UcImageError::Truncated;

  UcHucImage huc;
  huc.release = UcVersion{manifest.version.major, manifest.version.minor, manifest.version.patch, 0};   // major.minor.hotfix
  huc.code_offset = code_entry.offset;   // (the CPD is at offset 0 of the file)
  huc.code_size = code_entry.length;
  if (css_inside) {
    huc.format = UcHucFormat::CpdWithCss;
    error = uc_parse_css(file, code_entry.offset, true, &huc.css);
    if (error != UcImageError::None) [[unlikely]] return error;
  } else {
    huc.format = UcHucFormat::CpdCodeOnly;
  }
  *out = huc;
  return UcImageError::None;
}

// --- GSC

UcImageError uc_parse_gsc(ConstByteView file, UcGscImage* out) {
  ByteReader layout(file);
  (void)layout.skip(16);                         // rom_bypass_vector
  const uint32_t layout_size = layout.le16();    // 0x10
  const uint32_t flags = layout.u8();            // 0x12
  (void)layout.u8();                             // 0x13
  (void)layout.le32();                           // 0x14 crc32
  (void)layout.le32();                           // 0x18 datap.offset
  (void)layout.le32();                           // 0x1C datap.size
  const uint32_t boot1_offset = layout.le32();   // 0x20
  const uint32_t boot1_size = layout.le32();     // 0x24
  (void)layout.skip(kGscLayoutBytes - 0x28);     // boot2 .. boot5, temp_pages
  if (!layout.ok()) [[unlikely]] return UcImageError::Truncated;
  (void)layout_size;   // (the size of the pointer block is not a bound the document asks to check)

  ConstByteView boot1;
  if (!file.try_subview(boot1_offset, boot1_size, &boot1)) [[unlikely]] return UcImageError::Truncated;
  ByteReader bpdt(boot1);
  const uint32_t signature = bpdt.le32();
  const uint32_t descriptors = bpdt.le16();
  (void)bpdt.u8();                               // version
  (void)bpdt.u8();                               // configuration
  (void)bpdt.le32();                             // crc32
  (void)bpdt.le32();                             // build_version
  (void)bpdt.skip(8);                            // tool_version
  if (!bpdt.ok()) [[unlikely]] return UcImageError::Truncated;
  if (signature != kBpdtSignature) [[unlikely]] return UcImageError::BadLayout;
  if (uint64_t{kBpdtHeaderBytes} + uint64_t{descriptors} * kBpdtEntryBytes > boot1.size()) [[unlikely]] return UcImageError::Truncated;

  for (uint32_t i = 0; i < descriptors; ++i) {
    const uint32_t type = bpdt.le32();
    const uint32_t sub_offset = bpdt.le32();
    const uint32_t sub_size = bpdt.le32();
    if ((type & 0xFFFF) != kBpdtTypeGscRbe) continue;
    // The RBE partition lies inside boot1 (offsets are from the BPDT header, which is boot1's start).
    ConstByteView rbe;
    if (!boot1.try_subview(sub_offset, sub_size, &rbe)) [[unlikely]] return UcImageError::Truncated;
    UcCpd cpd;
    UcImageError error = cpd.open(rbe, 0);
    if (error != UcImageError::None) [[unlikely]] return error;
    UcCpdEntry entry;
    error = cpd.find("RBEP.man", &entry);
    if (error != UcImageError::None) [[unlikely]] return error;
    UcManifest manifest;
    error = uc_parse_manifest(cpd, entry, &manifest);
    if (error != UcImageError::None) [[unlikely]] return error;
    UcGscImage gsc;
    gsc.release = manifest.version;
    gsc.security_version = manifest.security_version;
    gsc.boot1_offset = boot1_offset;
    gsc.boot1_size = boot1_size;
    gsc.rbe_offset = boot1_offset + sub_offset;   // (both inside the file: no wrap)
    gsc.rbe_size = sub_size;
    gsc.has_backup = (flags & 1) != 0;
    *out = gsc;
    return UcImageError::None;
  }
  return UcImageError::MissingPartition;
}

}  // namespace hardware::intel_uc
