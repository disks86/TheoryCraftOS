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

// The three firmware image formats of the GT microcontrollers (docs/Hardware/Intel/GuCHuC.md 8.2, 8.3): the CSS image (every GuC, HuC up to
// DG1, and the code inside newer HuC files), the code partition directory (CPD) with its manifests (new-style HuC files, inside GSC files),
// and the GSC file with its layout pointers and boot partition descriptor table. A file is untrusted input: every offset and size is checked
// against the bytes that are really there, with no wrap-around, before anything is used, and a parse either fills its result completely or
// fails with the rule that was broken.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_uc {

// A release or compatibility version. GuC and CSS-style HuC files carry major.minor.patch (build 0); GSC manifests carry all four.
struct UcVersion {
  uint16_t major = 0, minor = 0, patch = 0, build = 0;
};
constexpr bool operator==(const UcVersion& a, const UcVersion& b) {
  return a.major == b.major && a.minor == b.minor && a.patch == b.patch && a.build == b.build;
}
// Ordering by major, minor, patch, then build.
constexpr int uc_version_compare(const UcVersion& a, const UcVersion& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  if (a.build != b.build) return a.build < b.build ? -1 : 1;
  return 0;
}
constexpr bool uc_version_at_least(const UcVersion& a, uint16_t major, uint16_t minor, uint16_t patch = 0) {
  return uc_version_compare(a, UcVersion{major, minor, patch, 0}) >= 0;
}
// The CSS packing: 23:16 major, 15:8 minor, 7:0 patch.
constexpr UcVersion uc_version_from_css(uint32_t packed) {
  return UcVersion{static_cast<uint16_t>((packed >> 16) & 0xFF), static_cast<uint16_t>((packed >> 8) & 0xFF), static_cast<uint16_t>(packed & 0xFF), 0};
}

enum class UcImageError : uint8_t {
  None,
  Truncated,          // a header, table or section ends beyond the file
  BadHeaderSize,      // CSS: header_size_dw minus key, modulus and exponent is not 32 dwords
  BadCodeSize,        // CSS: size_dw below header_size_dw, no code, or an upload larger than 32 bits
  BadSignatureSize,   // CSS: the RSA signature is shorter than 256 bytes
  BadModuleType,      // CSS inside a HuC CPD: module_type is not 6
  BadVendor,          // CSS inside a HuC CPD: module_vendor is not 0x8086
  BadCpd,             // CPD: marker, header length or an entry
  MissingEntry,       // CPD: a required entry ("HUCP.man", "huc_fw", "RBEP.man") is not there
  CompressedEntry,    // CPD: a required entry is Huffman-compressed
  BadManifest,        // manifest: header type is not 4, or its length runs past its entry
  BadLayout,          // GSC: layout pointers, the BPDT signature or its descriptor count
  MissingPartition,   // GSC: no GSC_RBE (type 1) sub-partition
};
const char* uc_image_error_name(UcImageError error);

inline constexpr uint32_t kCssHeaderBytes = 128;
inline constexpr uint32_t kCssModuleType = 0x6;
inline constexpr uint32_t kCssModuleVendor = 0x8086;
inline constexpr uint32_t kRsaScratchBytes = 256;   // a signature this long goes to UOS_RSA_SCRATCH; a longer one is passed by address

// A parsed CSS image. Offsets are from the start of the file the image was found in.
struct UcCssImage {
  uint32_t css_offset = 0;          // where the 128-byte header starts
  uint32_t ucode_size = 0;          // bytes of code after the header
  uint32_t rsa_size = 0;            // bytes of the RSA signature after the code
  uint32_t modulus_size = 0, exponent_size = 0;   // bytes (may be absent from a "truncated" image)
  uint32_t header_version = 0, date = 0, time = 0;
  uint32_t header_info = 0, ukernel_info = 0;
  uint32_t private_data_size = 0;   // bytes of private memory the GuC needs appended to the ADS
  uint32_t module_type = 0, module_vendor = 0;
  UcVersion release;                // sw_version
  UcVersion submission;             // submission_version as found in the header (0.0.0 in files before 70.6.0: see uc_guc_submission_version)
  // What is copied into the WOPCM: header plus code.
  uint32_t upload_size() const { return kCssHeaderBytes + ucode_size; }
  // Where the signature starts.
  uint32_t signature_offset() const { return css_offset + kCssHeaderBytes + ucode_size; }
};

// Parses the CSS image at `css_offset` of `file` (8.2). `strict` adds the module type and vendor checks i915 makes for the CSS inside a HuC
// CPD. The image may end anywhere after its signature.
[[nodiscard]] UcImageError uc_parse_css(ConstByteView file, uint32_t css_offset, bool strict, UcCssImage* out);

// --- Code partition directory (8.3)
inline constexpr uint32_t kCpdMarker = 0x44504324;   // "$CPD"
inline constexpr uint32_t kCpdHeaderBytes = 20;
inline constexpr uint32_t kCpdEntryBytes = 24;
inline constexpr uint32_t kManifestBytes = 128;
inline constexpr uint32_t kManifestHeaderType = 4;

struct UcCpdEntry {
  uint32_t offset = 0;   // from the start of the CPD
  uint32_t length = 0;
  bool compressed = false;
};

// A CPD that lies at `cpd_offset` of `region` and may not reach past its end.
class UcCpd {
 public:
  [[nodiscard]] UcImageError open(ConstByteView region, uint32_t cpd_offset);
  uint32_t entry_count() const { return entries_; }
  uint32_t partition_name() const { return partition_name_; }
  // The entry called `name`; MissingEntry if there is none, CompressedEntry if it is compressed, Truncated if it runs past the region.
  [[nodiscard]] UcImageError find(StringView name, UcCpdEntry* out) const;
  // The entry's bytes as a view of the region.
  [[nodiscard]] bool entry_bytes(const UcCpdEntry& entry, ConstByteView* out) const;
  uint32_t offset() const { return offset_; }

 private:
  ConstByteView region_;
  uint32_t offset_ = 0, entries_ = 0, header_length_ = 0, partition_name_ = 0;
};

struct UcManifest {
  uint32_t header_length_dw = 0, header_version = 0, flags = 0, vendor = 0, date = 0, size_dw = 0, header_id = 0;
  UcVersion version;              // fw_version: major, minor, hotfix, build
  uint32_t security_version = 0;
  uint32_t modulus_size_dw = 0, exponent_size_dw = 0;
};
// Parses the manifest behind a CPD entry.
[[nodiscard]] UcImageError uc_parse_manifest(const UcCpd& cpd, const UcCpdEntry& entry, UcManifest* out);

// --- HuC files (8.3)
enum class UcHucFormat : uint8_t {
  Css,           // a plain CSS image (Gen9 .. DG1)
  CpdWithCss,    // a CPD whose "huc_fw" entry is a CSS image (Meteor Lake and later): loaded by DMA
  CpdCodeOnly,   // a CPD whose "huc_fw" entry is bare code (DG2): only the GSC can load it
};
struct UcHucImage {
  UcHucFormat format = UcHucFormat::Css;
  UcVersion release;
  UcCssImage css;                  // Css and CpdWithCss
  uint32_t code_offset = 0, code_size = 0;   // the "huc_fw" entry (CPD formats), from the start of the file
};
// `css_inside` says how a CPD's "huc_fw" entry is read: a CSS image (Meteor Lake and later) or bare code (DG2).
[[nodiscard]] UcImageError uc_parse_huc(ConstByteView file, bool css_inside, UcHucImage* out);

// --- GSC files (8.3)
inline constexpr uint32_t kGscLayoutBytes = 80;
inline constexpr uint32_t kBpdtSignature = 0x000055AA;
inline constexpr uint32_t kBpdtHeaderBytes = 24;
inline constexpr uint32_t kBpdtEntryBytes = 12;
inline constexpr uint32_t kBpdtTypeGscRbe = 1;

struct UcGscImage {
  UcVersion release;            // RBEP.man fw_version: major.minor.hotfix.build
  uint32_t security_version = 0;
  uint32_t boot1_offset = 0, boot1_size = 0;
  uint32_t rbe_offset = 0, rbe_size = 0;   // the GSC_RBE sub-partition, from the start of the file
  bool has_backup = false;      // layout flags bit 0
};
[[nodiscard]] UcImageError uc_parse_gsc(ConstByteView file, UcGscImage* out);

}  // namespace hardware::intel_uc
