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

// The falcon firmware containers of docs/Hardware/Nvidia/Falcon.md section 8.2 and the signature selection and patching of 8.3. Every
// parser takes the whole file as a view, checks every offset and size against it, and returns views into it (no copy, no allocation):
// the file must outlive what was parsed from it. Firmware files are untrusted input: a parser never reads outside the file, and a
// field that points outside answers BadImage.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_falcon {

inline constexpr uint32_t kBinMagicIndirect = 0x000010de;   // patch_loc / patch_sig (and num_sig) are file offsets of u32 values
inline constexpr uint32_t kBinMagicDirect = 0x3b1d14f0;     // the fields are the values (HS v1 only)
inline constexpr uint32_t kFwsecSignatureBytes = 384;       // RSA-3K (8.3)
inline constexpr uint32_t kFuseRegistersPerEngine = 16;

// A piece of an image: offset and size, both in bytes.
struct NvFalconRange {
  uint32_t offset = 0;
  uint32_t size = 0;
};

// --- nvfw_bin_hdr (24 bytes).
struct NvFalconBinHeader {
  uint32_t magic = 0, version = 0, size = 0, header_offset = 0, data_offset = 0, data_size = 0;
  ConstByteView data;   // the image: data_size bytes at data_offset
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_bin_header(ConstByteView file, NvFalconBinHeader* out);

// --- HS images, v1 (nvfw_hs_header + nvfw_hs_load_header) and v2 (nvfw_hs_header_v2 + metadata + nvfw_hs_load_header_v2).
struct NvFalconHsImage {
  uint8_t version = 0;                // 1 or 2
  NvFalconBinHeader bin;
  ConstByteView image;                // == bin.data
  NvFalconRange non_secure;           // image offset; IMEM offset is the same
  NvFalconRange secure;               // image offset (app 0)
  uint32_t secure_imem_offset = 0;    // v1: ALIGN(apps[0], 256); v2: app 0 offset
  NvFalconRange data;                 // image offset; DMEM offset 0
  uint32_t patch_location = 0;        // image offset where the signature goes
  uint32_t signature_dmem_offset = 0; // patch_location - data.offset
  uint32_t signature_size = 0;
  uint32_t signature_count = 0;       // v1: 1 production (+ 1 debug); v2: num_sig
  ConstByteView production;           // signature_count * signature_size bytes
  ConstByteView debug;                // v1 only (signature_size bytes)
  uint32_t fuse_version = 0, engine_id = 0, ucode_id = 0;   // v2 metadata
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_hs_v1(ConstByteView file, NvFalconHsImage* out);
[[nodiscard]] NvFalconStatus nv_falcon_parse_hs_v2(ConstByteView file, NvFalconHsImage* out);

// --- The HS bootloader (nvfw_bin_hdr + nvfw_bl_desc): the code is code_size bytes at data_offset + code_off; it boots at start_tag << 8.
struct NvFalconHsBootloader {
  uint32_t start_tag = 0, dmem_load_offset = 0, boot_address = 0;
  ConstByteView code;
  ConstByteView data;
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_hs_bootloader(ConstByteView file, NvFalconHsBootloader* out);

// --- The GA102 net bootloader file: 20-byte header {magic, version, size, header_offset, header_size}; the code is header_size bytes at
// header_offset. (The IMEM offset is the falcon's bl_entry, not a field of the file.)
[[nodiscard]] NvFalconStatus nv_falcon_parse_net_bootloader(ConstByteView file, ConstByteView* code);

// --- LS descriptor images (nvfw_ls_desc v0 / v1 / v2) with the derived sizes of 8.2.
struct NvFalconLsDesc {
  uint8_t version = 0;
  uint32_t bootloader_start_offset = 0, bootloader_size = 0, bootloader_imem_offset = 0, bootloader_entry_point = 0;
  uint32_t app_start_offset = 0, app_size = 0, app_imem_offset = 0, app_imem_entry = 0, app_dmem_offset = 0;
  uint32_t app_resident_code_offset = 0, app_resident_code_size = 0, app_resident_data_offset = 0, app_resident_data_size = 0;
  uint32_t secure_bootloader = 0;     // v2
  // Derived.
  uint32_t bootloader_size_aligned = 0, app_size_aligned = 0, ucode_size = 0, data_size = 0;
};
// `image_bytes` is the size of image.bin: the bootloader and the app must lie inside it.
[[nodiscard]] NvFalconStatus nv_falcon_parse_ls_desc(ConstByteView desc, uint8_t version, uint64_t image_bytes, NvFalconLsDesc* out);

// The layout of an LS split image (FECS/GPCCS *_bl, *_inst, *_data): [bootloader][inst][data], each 256-aligned.
struct NvFalconLsSplitLayout {
  uint32_t bootloader_offset = 0, inst_offset = 0, data_offset = 0, total_size = 0;
  NvFalconLsDesc desc;                // the descriptor values the LSB header needs
};
[[nodiscard]] NvFalconStatus nv_falcon_ls_split_layout(uint32_t bootloader_bytes, uint32_t start_tag, uint32_t inst_bytes, uint32_t data_bytes,
                                                       NvFalconLsSplitLayout* out);

// --- lsf_signature (76 bytes), _v1 (192 bytes), _v2 (2248 bytes, kept whole for the LSB header).
struct NvFalconLsfSignature {
  uint8_t version = 0;
  uint32_t falcon_id = 0;
  bool production_present = false, debug_present = false;
  uint32_t lsf_version = 0, depmap_count = 0;   // v1
  ConstByteView bytes;                          // the whole signature, to copy into the LSB header
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_lsf_signature(ConstByteView sig, NvFalconLsfSignature* out);

// --- GA102 SEC2 hs_bl_sig.bin (nvfw_ls_hsbl_bin_hdr + nvfw_ls_hsbl_hdr, same indirection as v2).
struct NvFalconHsblSignature {
  uint32_t patch_location = 0;
  uint32_t signature_size = 0, signature_count = 0;
  ConstByteView production;
  uint32_t fuse_version = 0, engine_id = 0, ucode_id = 0;
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_hsbl_signature(ConstByteView file, NvFalconHsblSignature* out);

// --- VBIOS falcon ucode descriptors V2 (60 bytes) and V3 (44 bytes). `bytes` starts at the descriptor header.
struct NvFalconVbiosUcodeDesc {
  uint8_t version = 0;
  uint32_t descriptor_size = 0;
  uint32_t stored_size = 0;
  uint32_t uncompressed_size = 0, virtual_entry = 0;           // V2
  uint32_t pkc_data_offset = 0;                                // V3
  uint32_t interface_offset = 0, imem_phys_base = 0, imem_load_size = 0, imem_virt_base = 0;
  uint32_t imem_sec_base = 0, imem_sec_size = 0, dmem_offset = 0;   // V2
  uint32_t dmem_phys_base = 0, dmem_load_size = 0;
  uint32_t alt_imem_load_size = 0, alt_dmem_load_size = 0;     // V2
  uint16_t engine_id_mask = 0, signature_versions = 0;         // V3
  uint8_t ucode_id = 0, signature_count = 0;                   // V3
};
[[nodiscard]] NvFalconStatus nv_falcon_parse_vbios_ucode_desc(ConstByteView bytes, NvFalconVbiosUcodeDesc* out);

// --- TLV containers ("NVFW", then {tag, length, payload padded to 4}). VERS is mandatory; a tag may appear once.
class NvFalconTlv {
 public:
  [[nodiscard]] NvFalconStatus parse(ConstByteView file);
  // The payload of a tag ("BLOB"), or false if the file has none.
  [[nodiscard]] bool find(const char (&tag)[5], ConstByteView* payload) const;
  // A tag whose payload is one u32 (DAOF, CDSZ, ...). False if missing or not 4 bytes.
  [[nodiscard]] bool u32(const char (&tag)[5], uint32_t* value) const;

 private:
  ConstByteView file_;
};

// --- Signature selection and patching (8.3).
// fls of the fuse value (bits 15:0, a thermometer code): the 1-based position of its highest set bit, 0 if none.
constexpr uint32_t nv_falcon_fuse_version(uint32_t fuse_value) {
  const uint32_t bits = fuse_value & 0xffffu;
  return bits ? 32u - static_cast<uint32_t>(__builtin_clz(bits)) : 0u;
}
// The fuse register of an engine (engine_id bit 0 SEC2, bit 2 NVDEC, bit 10 GSP) and ucode ID (1..16).
[[nodiscard]] NvFalconStatus nv_falcon_fuse_register(uint32_t engine_id, uint32_t ucode_id, uint32_t* offset);
// Reads that register from BAR0 and returns its fuse version. PrivBlocked / DeviceLost when the read fails.
[[nodiscard]] NvFalconStatus nv_falcon_read_fuse_version(driver::IRegisterSpace& bar0, uint32_t engine_id, uint32_t ucode_id, uint32_t* version);
// HS v2: fuse version nonzero -> image fuse_ver - fuse version (an image older than the fuse is refused); zero -> the last signature.
[[nodiscard]] NvFalconStatus nv_falcon_select_hs_v2_signature(uint32_t image_fuse_version, uint32_t fuse_version, uint32_t count, uint32_t* index);
// FWSEC v3: bit = 1 << fuse version must be in signature_versions; the index is the number of set bits below it.
[[nodiscard]] NvFalconStatus nv_falcon_select_fwsec_signature(uint16_t signature_versions, uint32_t fuse_version, uint32_t* index);
// The signature an HS image should be patched with: v1 by the debug bit, v2 by index.
[[nodiscard]] NvFalconStatus nv_falcon_hs_signature(const NvFalconHsImage& image, bool debug_mode, uint32_t index, ConstByteView* out);
// Copies `signature` into `image` at `location`. OutOfRange if it does not fit (nothing is written).
[[nodiscard]] NvFalconStatus nv_falcon_patch_signature(ByteView image, uint32_t location, ConstByteView signature);

}  // namespace hardware::nv_falcon
