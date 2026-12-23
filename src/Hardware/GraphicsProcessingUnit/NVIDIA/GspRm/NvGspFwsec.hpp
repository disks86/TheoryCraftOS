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

// FWSEC out of the VBIOS (docs/Hardware/Nvidia/GspRm.md sections 8.2.1 to 8.2.3, docs/Hardware/Nvidia/VideoBios.md section 8 "PMU lookup
// table" and "FWSEC ucode descriptor"): the falcon application table entry 0x85, the v2 (Turing) and v3 (GA10x, AD10x) ucode descriptors, the
// v3 signature chosen by the GSP fuse, the application-interface table, the DMEM mapper (version 3) and the FRTS and SB commands patched into
// a private copy of the image.
//
// Input: the VBIOS's FWSEC section (the bytes of every image of code type 0xE0, concatenated, the EFI image skipped), the length of the
// PC-AT image, and BIT token 'p' (0x70) +0. Walking the image chain and the BIT table is the VideoBios unit's work (integration request R2);
// everything after it is here. The ROM is untrusted: every pointer and size is checked against what it points into.
#pragma once
#include <stdint.h>
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_gsp {

enum class NvGspFwsecStatus : uint8_t {
  Ok,
  NoTable,        // the 'p' pointer lies outside the section, or the table does not fit
  NoEntry,        // no application 0x85
  BadDescriptor,  // Hdr bit 0 clear, unknown version, size too small, image outside the section, sizes inconsistent
  Encrypted,      // Hdr bit 2: an encrypted image cannot be patched
  NoSignature,    // v3: no signature for the GSP fuse version
  BadInterface,   // the application-interface table is missing or malformed
  NoDmemMapper,   // no DMEMMAPPER (id 4) entry
  BadMapper,      // the DMEM mapper is not version 3, or its command buffer does not hold the command
  OutOfMemory,
};
[[nodiscard]] const char* nv_gsp_fwsec_status_name(NvGspFwsecStatus status);

inline constexpr uint8_t kFwsecApplicationProduction = 0x85;
inline constexpr uint32_t kFwsecSignatureBytes = 384;   // RSA-3K
inline constexpr uint32_t kFwsecCommandFrts = 0x15;
inline constexpr uint32_t kFwsecCommandSb = 0x19;
inline constexpr uint32_t kFwsecAppIfDmemMapper = 4;

// The parsed descriptor. Offsets of `image` and `signatures` are into the section passed to nv_gsp_fwsec_find.
struct NvGspFwsecDescriptor {
  uint8_t version = 0;            // 2 or 3
  uint32_t descriptor_offset = 0; // in the section
  uint32_t descriptor_size = 0;
  uint32_t stored_size = 0;
  uint32_t interface_offset = 0;  // DMEM offset of the application-interface table
  uint32_t imem_phys_base = 0, imem_load_size = 0, imem_virt_base = 0;
  uint32_t imem_sec_base = 0, imem_sec_size = 0;   // v2
  uint32_t dmem_offset = 0;       // the DMEM image's offset inside the ucode image (v2: DMEMOffset; v3: IMEMLoadSize)
  uint32_t dmem_phys_base = 0, dmem_load_size = 0;
  uint32_t pkc_data_offset = 0;   // v3
  uint16_t engine_id_mask = 0;    // v3
  uint8_t ucode_id = 0;           // v3, 1..16
  uint8_t signature_count = 0;    // v3
  uint16_t signature_versions = 0;// v3
  uint32_t image_offset = 0;      // in the section: descriptor + size
  uint32_t image_bytes = 0;       // IMEM part + DMEM part
  uint32_t signatures_offset = 0; // v3: descriptor + 0x2c
};

// Finds and checks the FWSEC descriptor (8.2.1, 8.2.2). `table_pointer` is BIT 'p' +0; `pcat_length` the PC-AT image's length.
[[nodiscard]] NvGspFwsecStatus nv_gsp_fwsec_find(ConstByteView section, uint64_t pcat_length, uint32_t table_pointer, NvGspFwsecDescriptor* out);

// The index of the v3 signature for a GSP fuse register value (8.2.2): f = highest set bit + 1 (0 for 0); the signature for fuse version f
// must exist in `versions`; its index is the number of versions below f. False when none matches or the index is not below `count`.
[[nodiscard]] bool nv_gsp_fwsec_signature_index(uint16_t versions, uint8_t count, uint32_t fuse, uint32_t* index);

// The patched image, ready to load: the IMEM part, then the DMEM part (v3: padded to ALIGN(DMEMLoadSize, 256)).
class NvGspFwsecImage {
 public:
  explicit NvGspFwsecImage(allocators::IAllocator& allocator) : image_(allocator) {}

  // Copies the image out of `section`, patches the signature (v3, chosen by `gsp_fuse`, the value of
  // NV_FUSE_OPT_FPF_GSP_UCODE1_VERSION(ucode_id - 1)), sets the DMEM mapper's init_cmd and writes the command into its input buffer. For
  // FRTS, `frts_address` and `frts_size` are the FRTS region in VRAM (8.5.2), 4 KiB aligned; SB takes neither.
  [[nodiscard]] NvGspFwsecStatus prepare(ConstByteView section, const NvGspFwsecDescriptor& descriptor, uint32_t command, uint64_t frts_address,
                                         uint64_t frts_size, uint32_t gsp_fuse);

  ConstByteView image() const { return image_.view(); }
  ConstByteView imem() const { return image_.view().first(imem_bytes_); }
  ConstByteView dmem() const { return image_.view().subview(dmem_offset_, dmem_bytes_); }
  uint32_t dmem_offset() const { return dmem_offset_; }   // where the DMEM part starts in image()
  uint32_t signature_index() const { return signature_index_; }
  uint32_t command_offset() const { return command_offset_; }   // DMEM offset of the command (cmd_in_buffer_offset)

 private:
  ByteBuffer image_;
  uint32_t imem_bytes_ = 0;
  uint32_t dmem_offset_ = 0;
  uint32_t dmem_bytes_ = 0;
  uint32_t signature_index_ = 0;
  uint32_t command_offset_ = 0;
};

}  // namespace hardware::nv_gsp
