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

// The amdgpu firmware file formats (docs/Hardware/AMD/FirmwarePspSmu.md sections 8.2 to 8.5 and 8.8): the common 32-byte header, the PSP
// container (`_sos`), the TA container (`_ta`), the SMC header with its power-play tables, and the GFX, MES and RLC v1 extensions.
//
// A file is untrusted input. Every parser reads with ByteReader, returns views into the file (never copies), and checks every offset and size
// against the file before it hands a view out; a parse that fails changes nothing in `out`. Little-endian throughout.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class HeaderError : uint8_t {
  None,
  Truncated,            // the file ends inside a header or a descriptor array
  SizeMismatch,         // size_bytes is not the file's size (8.2)
  BadVersion,           // a header major (or minor) the format does not have
  BadOffset,            // an offset/size pair that leaves the file or the payload
  TooManyDescriptors,   // a PSP v2 count of 26 or more (8.4), an auxiliary index past the count
  NotFound,             // the asked-for power-play table is not in the file
};
const char* header_error_name(HeaderError error);

struct CommonHeader {
  uint32_t size_bytes = 0;
  uint32_t header_size_bytes = 0;
  uint16_t header_major = 0, header_minor = 0;
  uint16_t ip_major = 0, ip_minor = 0;
  uint32_t ucode_version = 0;
  uint32_t ucode_size_bytes = 0;
  uint32_t ucode_array_offset_bytes = 0;
  uint32_t crc32 = 0;
};
inline constexpr uint32_t kCommonHeaderBytes = 32;

// 8.2: the header, the file size check, and the payload [ucode_array_offset_bytes, + ucode_size_bytes) inside the file.
[[nodiscard]] HeaderError parse_common(ConstByteView file, CommonHeader* out, ConstByteView* payload);

struct FirmwareImage {
  ConstByteView bytes;
  uint32_t version = 0;
  bool present() const { return !bytes.empty(); }
};

// --- PSP container (8.4)

// What a container may carry: the descriptor types of Enums section 13 (Sos .. SpdmDrv = types 1 .. 12) and the v1.3 auxiliary images.
enum class PspImage : uint8_t { Sos, SysDrv, Kdb, Toc, Spl, Rl, SocDrv, IntfDrv, DbgDrv, RasDrv, IpKeyMgrDrv, SpdmDrv, SysDrvAux, SosAux, Count };
inline constexpr uint32_t kPspImageCount = static_cast<uint32_t>(PspImage::Count);
inline constexpr uint32_t kPspMaxDescriptors = 26;   // "a count of 26 or more is rejected"

struct PspContainerOptions {
  bool use_aux_v1 = false;      // v1.3: the `_aux` system driver and sOS replace the normal ones (13.0.2 without CPU XGMI)
  bool aux_required_v2 = false; // v2.1: walk from the auxiliary index to the end (13.0.6 with PMFW < 0x557300)
};

struct PspContainer {
  CommonHeader header;
  uint32_t feature_version = 0;   // v1.x ucode_feature_version
  FirmwareImage images[kPspImageCount];
  const FirmwareImage& image(PspImage which) const { return images[static_cast<uint32_t>(which)]; }
};
[[nodiscard]] HeaderError parse_psp_container(ConstByteView file, const PspContainerOptions& options, PspContainer* out);

// A bootloader image is copied into the 1 MiB private buffer: 1 byte to 1 MiB (8.4).
inline constexpr uint64_t kPspPrivateBufferBytes = 1u << 20;
inline bool bootloader_image_fits(ConstByteView image) { return !image.empty() && image.size() <= kPspPrivateBufferBytes; }

// --- TA container (8.5)

// The TA descriptor types of Enums section 14 (Asd .. XgmiAux = types 1 .. 8).
enum class TaImage : uint8_t { Asd, Xgmi, Ras, Hdcp, Dtm, Rap, SecureDisplay, XgmiAux, Count };
inline constexpr uint32_t kTaImageCount = static_cast<uint32_t>(TaImage::Count);

struct TaContainer {
  CommonHeader header;
  FirmwareImage images[kTaImageCount];
  const FirmwareImage& image(TaImage which) const { return images[static_cast<uint32_t>(which)]; }
};
[[nodiscard]] HeaderError parse_ta_container(ConstByteView file, TaContainer* out);

// --- SMC (8.3, 8.8)

struct SmcHeader {
  CommonHeader header;
  ConstByteView payload;
  uint32_t ucode_start_addr = 0;
};
[[nodiscard]] HeaderError parse_smc(ConstByteView file, SmcHeader* out);
// The power-play table inside an SMU file: v2.0 has one (any id); v2.1 the entry whose id is `pptable_id`. Other headers carry none
// (BadVersion). ID 0 means "use the VBIOS table" and is the caller's decision, not asked here.
[[nodiscard]] HeaderError smc_pptable(ConstByteView file, uint32_t pptable_id, ConstByteView* out);

// --- Graphics, MES and RLC v1 (8.3)

struct GfxV1 {
  CommonHeader header;
  ConstByteView payload;
  uint32_t feature_version = 0;
  uint32_t jt_offset = 0, jt_size = 0;   // dwords, inside the payload
  ConstByteView jump_table;              // payload + jt_offset * 4, jt_size dwords (empty if jt_size is 0)
};
[[nodiscard]] HeaderError parse_gfx_v1(ConstByteView file, GfxV1* out);

struct GfxV2 {   // RS64
  CommonHeader header;
  uint32_t feature_version = 0;
  ConstByteView ucode, data;   // from the file start
  uint64_t start_address = 0;  // ucode_start_addr_hi:lo as the header gives it
};
inline constexpr uint64_t kRs64DefaultStartAddress = 0x3000;   // 8.3: the RS64 start address default
[[nodiscard]] HeaderError parse_gfx_v2(ConstByteView file, GfxV2* out);

struct MesV1 {
  CommonHeader header;
  uint32_t ucode_version = 0, data_version = 0;
  ConstByteView ucode, data;   // from the file start
  uint64_t start_address = 0;
};
[[nodiscard]] HeaderError parse_mes_v1(ConstByteView file, MesV1* out);

struct RlcV1 {
  CommonHeader header;
  ConstByteView payload;
  uint32_t feature_version = 0, save_and_restore_offset = 0, clear_state_descriptor_offset = 0, avail_scratch_ram_locations = 0,
           master_pkt_description_offset = 0;
};
[[nodiscard]] HeaderError parse_rlc_v1(ConstByteView file, RlcV1* out);

}  // namespace hardware::amd_fw
