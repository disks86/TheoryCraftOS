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

// The GSP-RM firmware files (docs/Hardware/Nvidia/GspRm.md sections 8.1, 8.3, 8.4.1, 8.5.4, 8.7.1 and 8.9): parsers for the nvfw_bin_hdr
// container, the RM image (ELF64), the GSP RISC-V bootloader, the heavy-secure SEC2 images (booter_load, booter_unload, scrubber), the
// generic falcon DMA bootloader, the FMC (ELF32) and nova's TLV container. Every file is untrusted input: each parser checks every offset
// and size against the file before using it and returns views into the caller's buffer, which must outlive them. Nothing is executed or
// interpreted beyond what the document describes; the RM image itself (.fwimage) and the FMC image are opaque.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_gsp {

enum class NvGspFirmwareError : uint8_t {
  None,
  Truncated,          // a header, table or region does not lie inside the file
  BadMagic,           // not the container the name says
  BadHeader,          // a header field breaks a rule the document gives
  MissingSection,     // a section the document requires is absent
  VersionMismatch,    // the RM image's .fwversion is not the bound version (8.4.1)
  BadCrc,             // an FMC section's CRC-32 does not match (8.7.1)
  NoSignature,        // no signature matches the fuse version
  OutOfMemory,
};
[[nodiscard]] const char* nv_gsp_firmware_error_name(NvGspFirmwareError error);

// --- 8.1 nvfw_bin_hdr: six little-endian u32
struct NvGspBinHeader {
  static constexpr uint32_t kMagic = 0x10de;
  static constexpr uint32_t kBytes = 24;
  uint32_t version = 0, size = 0, header_offset = 0, data_offset = 0, data_size = 0;
  ConstByteView header;   // from header_offset to the end of the file (the format-specific header starts here)
  ConstByteView data;     // data_size bytes at data_offset
};
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_bin_header(ConstByteView file, NvGspBinHeader* out);

// --- 8.4.1 gsp-<ver>.bin
struct NvGspRmImage {
  ConstByteView image;         // .fwimage: what the radix-3 table maps
  ConstByteView signature;     // .fwsignature_<family> of the chip
  ConstByteView cc_signature;  // .fwsignature_cc_<family>, empty when absent (confidential computing only)
  ConstByteView build_id;      // the 20-byte GNU build ID of 570.144 images, empty when absent
};
// Checks the ELF64 wrapper (little-endian, relocatable, RISC-V, section table inside the file) and that .fwversion is exactly the bound
// version's text with its terminator, then finds the sections.
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_rm_image(ConstByteView file, const NvGspChip& chip, NvGspVersion version, NvGspRmImage* out);

// --- 8.1 bootloader-<ver>.bin: nvfw_bin_hdr, RM_RISCV_UCODE_DESC at header_offset, the image at data_offset
struct NvGspBootloader {
  ConstByteView image;
  uint32_t app_version = 0;               // written to GSP OS before RM starts (7.2 step 6)
  uint32_t manifest_offset = 0, manifest_size = 0;
  uint32_t monitor_code_offset = 0, monitor_code_size = 0;
  uint32_t monitor_data_offset = 0, monitor_data_size = 0;
};
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_bootloader(ConstByteView file, NvGspBootloader* out);

// --- 8.3 heavy-secure SEC2 images (booter_load, booter_unload, scrubber): nvfw_bin_hdr, hs_header_v2, hs_load_header_v2, metadata
struct NvGspHsImage {
  ConstByteView image;                    // the ucode image (data_size at data_offset)
  uint32_t patch_location = 0;            // image offset where the signature goes (the u32 at patch_loc)
  ConstByteView signatures;               // all signatures (count chunks of signature_bytes)
  uint32_t signature_count = 0, signature_bytes = 0;
  uint32_t os_code_offset = 0, os_code_size = 0, os_data_offset = 0, os_data_size = 0;
  uint32_t app_count = 0;
  uint32_t app0_offset = 0, app0_size = 0, app0_data_offset = 0, app0_data_size = 0;
  bool has_metadata = false;              // GA10x and later images carry {fuse version, engine mask, ucode ID}
  uint32_t fuse_version = 0, engine_mask = 0, ucode_id = 0;

  ConstByteView signature(uint32_t index) const { return signatures.subview(uint64_t{index} * signature_bytes, signature_bytes); }
};
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_hs_image(ConstByteView file, NvGspHsImage* out);

// The fuse version encoded in a fuse register: the position of its highest set bit plus one, 0 when none (only bits 15:0 count).
[[nodiscard]] uint32_t nv_gsp_fuse_version(uint32_t fuse_register);
// The register holding the fuse word of an engine and ucode ID (8.2.2, 8.3): 0x824140 / 0x824100 / 0x8241c0 + 4 x (id - 1) for SEC2 / NVDEC /
// GSP. 0 when the ID is outside 1..16 or the mask names none of the three engines.
[[nodiscard]] uint32_t nv_gsp_fuse_register(uint32_t engine_mask, uint32_t ucode_id);

// Which signature of an HS image to use (8.3): index 0 on Turing and GA100 (`by_fuse` false); on GA10x and later the last one when the fuse
// reads 0, otherwise the image's fuse version minus the fuse version. False when the index would be negative or past the last signature.
[[nodiscard]] bool nv_gsp_hs_signature_index(const NvGspHsImage& image, bool by_fuse, uint32_t fuse_register, uint32_t* index);

// Where an HS image is loaded on SEC2 (8.3, "Load layout on SEC2").
struct NvGspFalconLoad {
  struct Segment {
    ConstByteView bytes;
    uint32_t target = 0;   // IMEM or DMEM byte address
    bool secure = false;
  };
  Segment imem[2];
  uint32_t imem_count = 0;
  Segment dmem;
  uint32_t boot_vector = 0;
  bool brom = false;                 // GA10x+: program the BROM registers
  uint32_t pkc_offset = 0, engine_mask = 0, ucode_id = 0;
};

// Copies the image into `patched`, puts signature `index` at the patch location, and describes the load. `brom_layout` selects the GA10x/AD10x
// layout (secure code to IMEM 0, BROM registers) over the Turing/GA100 one. The segments are views into `patched`.
[[nodiscard]] NvGspFirmwareError nv_gsp_prepare_hs_load(const NvGspHsImage& image, uint32_t index, bool brom_layout, ByteBuffer& patched, NvGspFalconLoad* out);

// --- 8.1, 8.2.4 the generic falcon DMA bootloader (acr/bl.bin, gen_bootloader-570.144.bin): nvfw_bin_hdr + nvfw_bl_desc
struct NvGspGenericBootloader {
  uint32_t start_tag = 0, dmem_load_offset = 0;
  ConstByteView code, data;   // views into the payload
  uint32_t boot_vector() const { return start_tag << 8; }
};
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_generic_bootloader(ConstByteView file, NvGspGenericBootloader* out);

// --- 8.7.1 fmc-<ver>.bin
struct NvGspFmcImage {
  uint32_t cot_version = 0;   // 1 GH100 (RSA-3072), 2 GB10x and GB20x (ECDSA P-384)
  ConstByteView image, hash, public_key, signature;
};
// Strict ELF32 validation and the sections by name. The sizes of hash (48), public key and signature (384/384 for COT version 1, 97/96 for
// version 2, the key starting with 0x04) are checked against the chip's COT version.
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_fmc(ConstByteView file, const NvGspChip& chip, NvGspFmcImage* out);

// --- 8.9 nova's TLV container
struct NvGspTlv {
  static constexpr uint32_t kMaxBlocks = 32;
  struct Block {
    uint32_t tag = 0;   // the four ASCII bytes, first byte lowest
    ConstByteView value;
  };
  Block blocks[kMaxBlocks];
  uint32_t count = 0;

  static constexpr uint32_t tag(const char (&text)[5]) {
    return uint32_t(uint8_t(text[0])) | uint32_t(uint8_t(text[1])) << 8 | uint32_t(uint8_t(text[2])) << 16 | uint32_t(uint8_t(text[3])) << 24;
  }
  // The value of the first block with this tag, or an empty view.
  [[nodiscard]] bool find(uint32_t tag, ConstByteView* out) const;
  // A u32 block (exactly four bytes).
  [[nodiscard]] bool u32(uint32_t tag, uint32_t* out) const;
};
// "NVFW", then blocks that exactly fill the file; a VERS block is mandatory.
[[nodiscard]] NvGspFirmwareError nv_gsp_parse_tlv(ConstByteView file, NvGspTlv* out);

}  // namespace hardware::nv_gsp
