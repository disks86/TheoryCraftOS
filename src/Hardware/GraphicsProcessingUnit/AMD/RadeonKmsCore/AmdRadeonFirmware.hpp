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

// Radeon firmware files (docs/Hardware/AMD/RadeonKmsCore.md section 8): the common header of the new-format files and its per-kind
// extensions, the UVD and VCE file choice and version rules, and the legacy microcode sizes the family loaders check a file against.
// Files are untrusted: everything is read through bounds-checked views.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// 8.3: the 32-byte common header and the extensions after it (all little-endian 32-bit words in the order the document lists them).
enum class FirmwareKind : uint8_t { Common, Mc, Smc, Gfx, Rlc, Sdma };

struct FirmwareHeader {
  uint32_t total_bytes = 0;
  uint32_t header_bytes = 0;
  uint16_t header_major = 0, header_minor = 0;
  uint16_t ip_major = 0, ip_minor = 0;
  uint32_t microcode_version = 0;
  uint32_t microcode_bytes = 0;
  uint32_t microcode_offset = 0;
  uint32_t crc32 = 0;
  // Extensions (zero for kinds that do not have them).
  uint32_t io_debug_bytes = 0, io_debug_offset = 0;            // MC
  uint32_t start_address = 0;                                  // SMC
  uint32_t feature_version = 0;                                // graphics CP, RLC, SDMA
  uint32_t jump_table_offset = 0, jump_table_size = 0;         // graphics CP, SDMA
  uint32_t change_version = 0;                                 // SDMA
  uint32_t save_restore_offset = 0, clear_state_offset = 0;    // RLC
  uint32_t scratch_locations = 0, master_packet_offset = 0;    // RLC
};

enum class FirmwareStatus : uint8_t {
  Ok,
  Truncated,          // shorter than the header (with the extension of its kind)
  SizeMismatch,       // total size (offset 0) differs from the file size: the only generic check of 8.3
  OutsideFile,        // a region named by the header (microcode, I/O debug array) lies outside the file
};
const char* firmware_status_name(FirmwareStatus status);

inline constexpr uint32_t kCommonHeaderBytes = 32;
inline constexpr uint32_t kHeaderUnionBytes = 0x100;   // the header area as a union of the variants

[[nodiscard]] FirmwareStatus parse_firmware_header(ConstByteView file, FirmwareKind kind, FirmwareHeader* header);
// The microcode bytes the header names, checked against the file.
[[nodiscard]] bool firmware_microcode(ConstByteView file, const FirmwareHeader& header, ConstByteView* microcode);
// MC files: the I/O debug array as (register index, value) pairs, checked against the file (a whole number of 8-byte pairs).
[[nodiscard]] bool firmware_io_debug_pair(ConstByteView file, const FirmwareHeader& header, uint32_t index, uint32_t* reg, uint32_t* value);
[[nodiscard]] uint32_t firmware_io_debug_count(const FirmwareHeader& header);

// 8.1: the UVD files of a family. `new_format` is null where there is none; both are null for a family without UVD.
struct UvdFirmwareFiles {
  const char* new_format = nullptr;
  const char* legacy = nullptr;
};
UvdFirmwareFiles uvd_firmware_files(Family family);

struct UvdFirmware {
  bool new_format = false;            // the new-format file was taken (with its header)
  ConstByteView image;                // the whole file, header included: copied as is to the firmware buffer
  uint32_t version = 0;               // the header's microcode version (0 for an old file)
  uint8_t version_major = 0, version_minor = 0, family_id = 0;
  uint32_t max_sessions = 10;
};
inline constexpr uint32_t kUvdCacheStart = 0x200;   // the 4.2 cache window starts this far into the image

// Chooses between the new-format file (empty view if missing) and the old one: the new file is taken when its header's total size
// equals its size. False if neither can be used.
[[nodiscard]] bool select_uvd_firmware(Family family, ConstByteView new_file, ConstByteView legacy_file, UvdFirmware* out);

// 8.2.
const char* vce_firmware_file(Family family);   // null for a family without VCE
struct VceVersion {
  uint32_t firmware = 0;   // MM << 24 | mm << 16 | rr << 8
  uint32_t feedback = 0;
};
enum class VceStatus : uint8_t { Ok, NoVersionMarker, NoFeedbackMarker, Malformed, Unsupported };
[[nodiscard]] VceStatus parse_vce_version(ConstByteView image, VceVersion* version);

// 8.4: the sizes of the old-format (raw) microcode files, in bytes. A family loader accepts a file whose size is one of them.
enum class MicrocodeKind : uint8_t { Pfp, Me, Ce, Mec, Rlc, Mc, Sdma, Smc };
struct MicrocodeSizes {
  uint32_t bytes[2] = {0, 0};   // 0: none; MC files of some chips have two accepted sizes
  uint32_t start = 0;           // SMC: the start address in SMC memory
  bool accepts(uint64_t size) const { return size != 0 && (size == bytes[0] || size == bytes[1]); }
  bool exists() const { return bytes[0] != 0; }
};
MicrocodeSizes legacy_microcode_sizes(Family family, MicrocodeKind kind);
inline constexpr uint32_t kSmcVectorsAddress = 0xffc0;   // R7xx/Evergreen/NI SMC: interrupt vectors, 0x40 bytes
inline constexpr uint32_t kSmcVectorsBytes = 0x40;

}  // namespace hardware::amd_radeon
