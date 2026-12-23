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

// What the common code adds to the firmware handling of docs/Hardware/AMD/FirmwarePspSmu.md (AmdgpuCore.md section 8): the file names of
// the GPU-info image and of the MES images (scheduler pipe, KIQ pipe, unified), the signing variants of 8.1 and the suffix they add to every
// file name, the load method chosen once per device, the MES version word, and the MES image header (the 32-byte common header of
// FirmwarePspSmu.md 8.2 and the MES v1.0 extension of 8.3).
//
// Everything here is a pure function of its arguments except read_running_mes_version(), which selects ME 3 through the GFX block's
// GRBM select and reads CP_MES_GP3_LO.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_core {

using FirmwareName = FixedString<64>;

// --- 8.1 signing variants ------------------------------------------------------------------------------------------------------------------
enum class FirmwareVariant : uint8_t {
  kPlain,
  kAlternative,     // "_l"
  kPreproduction,   // "_p"
  kUnknown,         // both bits set: every firmware request is refused
};
inline constexpr uint32_t kMpaspC2pmsg63 = 0x007F;   // MP0 segment 0
inline constexpr uint32_t kVariantAlternativeBit = 1u << 6;
inline constexpr uint32_t kVariantPreproductionBit = 1u << 28;
// Only MP0 15.0.0 and 15.0.9, only when the PSP loads firmware, never on a VF; 0xFFFFFFFF (unreachable) keeps the plain names.
bool firmware_variant_applies(IpVersion mp0, bool psp_loads, bool virtual_function);
FirmwareVariant firmware_variant(IpVersion mp0, bool psp_loads, bool virtual_function, uint32_t c2pmsg63);
// "", "_l", "_p"; nullptr for kUnknown.
const char* firmware_variant_suffix(FirmwareVariant variant);
// `name` with the variant's suffix before ".bin". False for kUnknown (the request is refused), a name without ".bin" at its end, or one that
// does not fit.
[[nodiscard]] bool firmware_name_with_variant(StringView name, FirmwareVariant variant, FirmwareName* out);
// GC 11.7.0 and 11.7.1 with the PSP loading firmware: a missing IMU image (plain or "_l") is not an error (8.1).
bool imu_image_optional(IpVersion gc, bool psp_loads);

// --- 8 file names -------------------------------------------------------------------------------------------------------------------------
// "amdgpu/<chip>_gpu_info.bin" for the chips that take their GC configuration from it: Vega 10/12, the Raven family (Raven, Raven2,
// Picasso, Renoir), Arcturus, Navi 12. False for every other chip.
[[nodiscard]] bool gpu_info_firmware_name(Chip chip, const PciIdentity& identity, FirmwareName* out);

// Whether the MES runs as one unified image: always on GC 12.1, on GC 12.0 when enabled (`unified_option`), never on GC 11.
bool mes_unified(IpVersion gc, bool unified_option);
// The names to try for the MES scheduler pipe, newest first: GC 11 "gc_11_<min>_<rev>_mes_2.bin" then "..._mes.bin"; GC 12 without the
// unified MES "gc_12_<min>_<rev>_mes.bin"; the unified image "gc_12_0_0_uni_mes.bin", "gc_12_0_1_uni_mes.bin" or "gc_12_1_0_uni_mes.bin".
// False before GC 11 and for a unified GC 12 version without an image.
struct MesFirmwareNames {
  FirmwareName names[2];
  uint32_t count = 0;
};
[[nodiscard]] bool mes_scheduler_firmware_names(IpVersion gc, bool unified, MesFirmwareNames* out);
// "amdgpu/gc_<maj>_<min>_<rev>_mes1.bin" (the KIQ pipe). False with the unified MES or before GC 11.
[[nodiscard]] bool mes_kiq_firmware_name(IpVersion gc, bool unified, FirmwareName* out);

// --- load method --------------------------------------------------------------------------------------------------------------------------
enum class FirmwareLoadMethod : uint8_t {
  kDirect,     // the driver writes the micro-code through registers
  kPsp,        // default from Vega 10 on
  kSmu,        // Carrizo, Stoney, Topaz, Tonga, Fiji, Polaris (and VegaM): the SMU loads the rest
  kRlcBackdoorAuto,   // the RLC loads the CP engines from an image the driver places in memory (by request only)
};
// The default for a chip (SI and CIK direct, VI through the SMU, Vega 10 and later and every IP-discovery chip through the PSP).
FirmwareLoadMethod default_load_method(Chip chip);
// A requested method where the part can use it, the default otherwise: direct on any chip; PSP from Vega 10 on; SMU on VI; RLC back-door
// auto from GC 11 on.
FirmwareLoadMethod choose_load_method(Chip chip, IpVersion gc, Optional<FirmwareLoadMethod> requested);

// --- MES version word (8) -----------------------------------------------------------------------------------------------------------------
struct MesVersion {
  uint16_t scheduler = 0;     // bits 11:0
  uint16_t api = 0;           // bits 23:12
  uint8_t feature_level = 0;  // bits 31:24
};
constexpr MesVersion decode_mes_version(uint32_t word) {
  return MesVersion{static_cast<uint16_t>(word & 0xFFF), static_cast<uint16_t>((word >> 12) & 0xFFF), static_cast<uint8_t>(word >> 24)};
}
// The GFX block's GRBM_GFX_CNTL select (its field layout is per generation: Navi3x.md, Navi4x.md).
class IGrbmSelect {
 public:
  virtual void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) = 0;

 protected:
  constexpr IGrbmSelect() = default;
  ~IGrbmSelect() = default;
};
enum class MesPipe : uint8_t { kScheduler = 0, kKiq = 1 };
// After the MES pipe has started: select ME 3, the pipe, queue 0; read CP_MES_GP3_LO (`gp3_lo_word`, resolved by the caller); select ME 0.
uint32_t read_running_mes_version(AmdCoreMmio& mmio, IGrbmSelect& grbm, uint32_t gp3_lo_word, MesPipe pipe);

// --- MES image (FirmwarePspSmu.md 8.2, 8.3) -----------------------------------------------------------------------------------------------
struct CommonFirmwareHeader {
  uint32_t size_bytes = 0, header_size_bytes = 0;
  uint16_t header_major = 0, header_minor = 0, ip_major = 0, ip_minor = 0;
  uint32_t ucode_version = 0, ucode_size_bytes = 0, ucode_array_offset_bytes = 0, crc32 = 0;
};
inline constexpr uint32_t kCommonHeaderBytes = 32;
inline constexpr uint32_t kMesHeaderBytes = 72;
struct MesImage {
  CommonFirmwareHeader common;
  uint32_t ucode_version = 0, data_version = 0;
  ConstByteView ucode;   // the instruction image
  ConstByteView data;    // the data image
  uint64_t ucode_start_address = 0, data_start_address = 0;
  uint32_t image_version = 0;   // dword 24 of the payload at ucode_array_offset_bytes, low 12 bits
};
enum class FirmwareImageError : uint8_t { kNone, kTruncated, kSizeMismatch, kBadHeader, kBadSection };
// Reads the 32-byte common header and checks size_bytes against the file's size.
[[nodiscard]] FirmwareImageError parse_common_header(ConstByteView file, CommonFirmwareHeader* out);
// The MES v1.x image: common header, the extension's ucode and data sections (both inside the file), their start addresses, and the
// image's own version. The views point into `file`.
[[nodiscard]] FirmwareImageError parse_mes_image(ConstByteView file, MesImage* out);

}  // namespace hardware::amd_core
