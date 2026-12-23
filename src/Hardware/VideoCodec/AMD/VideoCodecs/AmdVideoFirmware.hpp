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

// The firmware of the AMD video engines (docs/Hardware/AMD/VideoCodecs.md section 8): the amdgpu common header, the part of the file that
// goes into the VCPU buffer, the version words of UVD, VCE and VCN with everything the driver derives from them, the UVD 3.1 key select and
// the VCE 1.0 signature table. Images are untrusted input: everything is read with ByteReader and bounds-checked; nothing here allocates
// except load_firmware(), which reads through the IFirmwareSource the unit was lent.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_video {

// The amdgpu common firmware header (8.2), little-endian, 32 bytes.
struct FirmwareHeader {
  uint32_t size_bytes = 0;
  uint32_t header_size_bytes = 0;
  uint16_t header_version_major = 0, header_version_minor = 0;
  uint16_t ip_version_major = 0, ip_version_minor = 0;
  uint32_t ucode_version = 0;
  uint32_t ucode_size_bytes = 0;
  uint32_t ucode_array_offset_bytes = 0;
  uint32_t crc32 = 0;
};
inline constexpr uint32_t kFirmwareHeaderBytes = 32;
inline constexpr uint32_t kFirmwareOffset = 256;   // AMDGPU_{UVD,VCE,VCN}_FIRMWARE_OFFSET: cache window 0 starts here

enum class FirmwareError : uint8_t { None, NoSource, NotFound, Truncated, SizeMismatch, HeaderSize, UcodeOutside, NoChipEntry, TooLarge, BadTable };
const char* firmware_error_name(FirmwareError error);

// Checks the header against the file: the file holds the whole header, header_size_bytes covers it and lies inside, size_bytes equals the
// file's size, and the microcode range lies inside the file (no wrap-around).
[[nodiscard]] FirmwareError parse_firmware_header(ConstByteView file, FirmwareHeader* out);

// The bytes that are copied to offset 0 of the VCPU buffer (or handed to the PSP): UVD and VCN take ucode_size_bytes at the array offset;
// VCE takes everything from the array offset to the end of the file (8.2).
[[nodiscard]] bool firmware_image(ConstByteView file, const FirmwareHeader& header, EngineKind engine, ConstByteView* out);

// Reads the first of `names` the source has and checks its header. NoSource when there is no source (images without a file system).
[[nodiscard]] FirmwareError load_firmware(driver::IFirmwareSource* source, ArrayView<const StringView> names, ByteBuffer& out,
                                          FirmwareHeader* header, uint32_t* used = nullptr);

// --- Version words (8.3)

struct UvdFirmwareVersion {
  bool split_format = false;            // Vega 20 and later
  uint8_t family = 0, minor = 0, major = 0;
  uint8_t dec_minor = 0, enc_minor = 0, enc_major = 0;   // split format
  uint32_t stored = 0;                  // (major << 24) | (minor << 16) | (family << 8), or the raw word in the split format
  uint32_t max_sessions = 0;            // 10 or 40 (AMDGPU_MAX_UVD_HANDLES)
};
// `split_format`: Vega 20 and later.
UvdFirmwareVersion decode_uvd_version(uint32_t ucode_version, bool split_format);
constexpr uint32_t uvd_stored(uint32_t major, uint32_t minor, uint32_t family) { return (major << 24) | (minor << 16) | (family << 8); }

struct UvdFirmwareFeatures {
  uint32_t max_sessions = 0;
  bool too_old = false;         // Polaris 10/11 below 1.66.16: the driver logs it and goes on
  bool context_buffer = false;  // H.264 perf context in a separate buffer
  bool encode = false;          // UVD-ENC rings
};
UvdFirmwareFeatures uvd_features(Chip chip, const UvdFirmwareVersion& version);

struct VceFirmwareVersion {
  uint16_t major = 0, minor = 0;
  uint8_t binary_id = 0;
  uint32_t stored = 0;          // (major << 24) | (minor << 16) | (binary_id << 8)
};
VceFirmwareVersion decode_vce_version(uint32_t ucode_version);
constexpr uint32_t vce_stored(uint32_t major, uint32_t minor, uint32_t binary_id) { return (major << 24) | (minor << 16) | (binary_id << 8); }

struct VceFirmwareFeatures {
  bool create_preencode = false;   // firmware major >= 52: the create packet carries the pre-encode dwords
  uint32_t create_bytes = 0;       // the kernel-built create packet length: 0x40 or 0x30
  uint32_t rings = 0;              // VCE 1.0/2.0: 2; VCE 3: 3 with firmware >= 52.8.3, else 2; VCE 4: 3
  bool vm_40bit = false;           // firmware older than 53.45: the GPU VM is capped at 1 << 40 bytes
  bool vm_mode = false;            // IB_VM ring commands (chip property: Stoney, Polaris, VegaM, Vega)
};
VceFirmwareFeatures vce_features(Chip chip, const VceFirmwareVersion& version);

struct VcnFirmwareVersion {
  bool new_format = false;               // fw_check (bits 23:20) non-zero
  uint16_t revision = 0;                 // bits 11:0
  uint8_t enc_minor = 0, enc_major = 0, dec = 0, vep = 0;
  UvdFirmwareVersion old;                // the UVD format, when !new_format
};
VcnFirmwareVersion decode_vcn_version(uint32_t ucode_version);

// The encoder interface version a driver may send in session_info (8.3): (1 << 16) | min(firmware enc_minor, the emitter's own minor), the
// own minor being 9 (VCN 1), 20 (VCN 2), 30 (VCN 3), 15 (VCN 4) and 10 (VCN 5). Empty for firmware in the old format, which reports no
// encoder version (never claim more than the firmware says), and for a version without an encoder.
Optional<uint32_t> encoder_interface_version(IpVersion vcn, const VcnFirmwareVersion& firmware);

// --- UVD 3.1 key select (8.2): the dword at 208 of the copied image is a length L, the key select is the dword at 208 + L.
[[nodiscard]] bool uvd31_key_select(ConstByteView image, uint32_t* key_select);

// --- VCE 1.0 signature table (8.2)

struct VceSignatureEntry {
  uint32_t chip_id = 0, keyselect = 0;
  uint8_t nonce[16] = {}, sigval[16] = {};
};
inline constexpr uint32_t kVceSignatureTableBytes = 332;
inline constexpr uint32_t kVceSignatureEntries = 8;
inline constexpr uint32_t kVce1FirmwareMax = 256 * 1024 - 256;
// Chip ids: Tahiti 0x01000014, Verde 0x01000015, Pitcairn 0x01000016, Aruba 0x01000017 (radeon only). Empty for other chips.
Optional<uint32_t> vce1_chip_id(Chip chip);

struct Vce1Image {
  VceSignatureEntry entry;
  uint32_t length = 0;             // the table's length field
  ConstByteView firmware;          // the bytes after the table
};
// Finds this chip's entry (only the `number` entries in use; number in 0..8) and the firmware after the table.
[[nodiscard]] FirmwareError parse_vce1_image(ConstByteView image, uint32_t chip_id, Vce1Image* out);
// Writes the VCPU buffer as the driver does: clears all of it, then the nonce at 192, length + 64 at 208, the
// firmware at 256, the sigval at 192 + length + 64. False if anything does not fit `buffer` or the firmware exceeds 256 KiB - 256.
// Decision (status file): the firmware proper is copied exactly (the radeon driver's length), not amdgpu's ucode_size_bytes - 8, which runs
// past the image.
[[nodiscard]] bool write_vce1_buffer(const Vce1Image& image, ByteView buffer);

}  // namespace hardware::amd_video
