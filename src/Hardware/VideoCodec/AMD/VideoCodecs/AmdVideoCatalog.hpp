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

// Which AMD video engines a GPU has and how each is driven (docs/Hardware/AMD/VideoCodecs.md sections 1, 4.2, 4.3, 8.1, 17):
//
// - the engine lineup of every chip from Southern Islands to Aldebaran that has a name in the document (SI, CIK and VI parts have no IP
//   discovery table, so the chip decides), and the programming model of every UVD, VCE, VCN and JPEG IP version (SOC15 and later read the
//   version from IP discovery, and the version decides);
// - harvesting: CC_UVD_HARVESTING, the VCE 3 pipe fuse rules, the discovery queue-disable bits and the per-instance codec-disable mask;
// - the codec capability tables the kernel reports (AMDGPU_INFO_VIDEO_CAPS), per instance;
// - doorbell indices and interrupt sources of every ring;
// - firmware file names (linux-firmware names under amdgpu/, as IFirmwareSource takes them).
//
// Everything here is a pure function of its arguments: no register is read. The family unit reads the fuses and the discovery table and
// passes the raw values in.
#pragma once
#include <stdint.h>
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_video {

// An IP version as IP discovery lists it (major.minor.revision). A revision of kAnyRevision in a chip row means "the document gives only
// major.minor for this chip; take the revision from discovery".
struct IpVersion {
  uint8_t major = 0, minor = 0, revision = 0;
  constexpr bool present() const { return major != 0 || minor != 0 || revision != 0; }
  constexpr bool operator==(const IpVersion&) const = default;
};
inline constexpr uint8_t kAnyRevision = 0xFF;

enum class Family : uint8_t { None, NorthernIslands, SouthernIslands, SeaIslands, VolcanicIslands, Soc15, Navi, Soc21, Soc24 };

// The chips the document names. SOC15 and later chips are listed only for their firmware names and defaults; their versions come from IP
// discovery (vcn_model() and friends below take the version).
enum class Chip : uint8_t {
  Tahiti, Pitcairn, Verde, Oland, Hainan, Aruba,
  Bonaire, Hawaii, Kaveri, Kabini, Mullins,
  Topaz, Tonga, Fiji, Carrizo, Stoney, Polaris10, Polaris11, Polaris12, VegaM,
  Vega10, Vega12, Vega20,
  Raven, Picasso, Raven2,
  Navi10, Navi12, Navi14, Renoir, GreenSardine, CyanSkillfish, Arcturus, Aldebaran,
  SiennaCichlid, NavyFlounder, DimgreyCavefish, BeigeGoby, VanGogh, YellowCarp, Mendocino,
  Count,
};
const char* chip_name(Chip chip);

// The video engines of one chip (section 1.1). Absent engines have a zero version.
struct ChipVideo {
  Chip chip;
  Family family;
  IpVersion uvd;            // UVD 3.1 to 7.2 (Aruba: the Northern Islands UVD, reported as 2.2, brought up like UVD 2.2 by radeon)
  uint8_t uvd_instances;    // 2 on Vega 20
  IpVersion vce;            // VCE 1.0 to 4.1
  IpVersion vcn;            // VCN 1.0 to 3.1.2 (newer chips come only through discovery)
  uint8_t vcn_instances;    // the most the chip has before harvesting
  IpVersion jpeg;
  bool radeon_only;         // driven only by the radeon kernel driver's model (Aruba)
};
const ChipVideo& chip_video(Chip chip);

// --- Programming models: which sequences of the document an IP version uses.

enum class UvdModel : uint8_t { None, Uvd22, Uvd31, Uvd42, Uvd50, Uvd60, Uvd70 };
enum class VceModel : uint8_t { None, Vce10, Vce20, Vce30, Vce40 };
enum class VcnModel : uint8_t {
  None,
  Vcn10,     // 1.0.x
  Vcn20,     // 2.0.0, 2.0.2, 2.2.0 (2.0.3 has no VCN: None)
  Vcn25,     // 2.5.0, 2.6.0
  Vcn30,     // 3.0.x, 3.1.x
  Vcn40,     // 4.0.0, 4.0.2, 4.0.4
  Vcn403,    // 4.0.3
  Vcn405,    // 4.0.5, 4.0.6
  Vcn50,     // 5.0.0 and 5.3.0 (5.3 differs only in its JPEG)
  Vcn501,    // 5.0.1
  Vcn502,    // 5.0.2
};
enum class JpegModel : uint8_t { None, Jpeg10, Jpeg20, Jpeg25, Jpeg30, Jpeg40, Jpeg403, Jpeg405, Jpeg50, Jpeg501, Jpeg53 };
enum class MmschVersion : uint8_t { None, V1_0, V1_1, V2, V3, V4, V4_0_3, V5 };

UvdModel uvd_model(IpVersion version);
VceModel vce_model(IpVersion version);
VcnModel vcn_model(IpVersion version);
// The JPEG block that comes with a VCN version (old discovery tables list no JPEG entry; the JPEG version then equals the VCN version).
JpegModel jpeg_model(IpVersion version);

// What a VCN version has per instance (sections 1.1, 3.4, 3.5, 4.2, 7.10).
struct VcnTraits {
  VcnModel model = VcnModel::None;
  uint8_t max_instances = 0;      // the driver's array bound for the version (harvesting may remove some)
  uint8_t encode_rings = 0;       // VCN 1-3: encode rings per instance (0 on 3.0.33)
  bool unified_queue = false;     // VCN 4+: one ring for decode and encode
  bool decode_ring = false;       // VCN 1-3: the RBC decode ring
  uint8_t jpeg_rings = 0;         // JPEG rings per instance (0: no JPEG block)
  bool jpeg_per_instance = false; // each VCN instance has its own JPEG block (2.5, 2.6, 4.0.3, 4.0.5, 5.0.1, 5.0.2)
  bool doorbells = false;         // rings use doorbells (VCN 2.0 on)
  bool dpg = false;               // dynamic power gating exists (VCN 1.0 on)
  bool smu_tile_power = false;    // tile power belongs to the SMU (2.5, 2.6, 4.0.3, 5.0.1, 5.0.2)
  bool ipx_dldo = false;          // UVD_IPX_DLDO islands instead of the PGFSM (4.0.5, 5.0.0, 5.3)
  bool normalized_offsets = false;// AID-local register offsets in rings and SRAM (4.0.3, 5.0.1, 5.0.2)
  MmschVersion mmsch = MmschVersion::None;
};
VcnTraits vcn_traits(IpVersion version);
// MMSCH header version for UVD 7 and VCE 4 (both v1.0) is fixed; this answers for VCN.

// --- Harvesting (section 1.2)

// CC_UVD_HARVESTING (VCN 2.5 and later, and UVD_PG0_CC_UVD_HARVESTING on UVD 7.2): bit 1 UVD_DISABLE.
constexpr bool instance_harvested(uint32_t cc_uvd_harvesting) { return (cc_uvd_harvesting & 0x2u) != 0; }

// The VCE 3 pipe fuse as two bits: 1 = VCE0 off, 2 = VCE1 off, 3 = both. On APUs the bits are 28:27 of the SMC register 0xC0014074; on
// dGPUs CC_HARVEST_FUSES.VCE_DISABLE (the family unit reads it).
constexpr uint32_t vce_fuse_from_apu_macro(uint32_t vce_harvest_fuse_macro) { return (vce_harvest_fuse_macro >> 27) & 3u; }
inline constexpr uint32_t kVceHarvestPipe0 = 1, kVceHarvestPipe1 = 2;
// The pipes the driver runs without: Fiji and Stoney always without pipe 1; Polaris 10/11/12 and VegaM without pipe 1 when the fuse reads 0;
// otherwise what the fuse says. Only meaningful for VCE 3.x chips (0 for the others).
uint32_t vce_harvest(Chip chip, uint32_t fuse_bits);

// Bits 7:6 of the VCN entry's revision byte in IP discovery.
struct VcnQueueDisable {
  bool encode = false, decode = false;
  constexpr bool unified() const { return encode && decode; }
};
constexpr VcnQueueDisable vcn_queue_disable(uint8_t discovery_revision_byte) {
  return VcnQueueDisable{(discovery_revision_byte & 0x80u) != 0, (discovery_revision_byte & 0x40u) != 0};
}
// The per-instance codec-disable mask of the discovery VCN_INFO table.
inline constexpr uint32_t kCodecDisableAv1 = 1u << 0, kCodecDisableVp9 = 1u << 1, kCodecDisableHevc = 1u << 2, kCodecDisableH264 = 1u << 3;

// Polaris UVD (quirk 4): CC_HARVEST_FUSES.UVD_DISABLE removes the whole block; otherwise the two encode rings exist with firmware
// >= 1.130.16, a version of 0 (image not parsed yet) counting as supported.
struct PolarisUvd {
  bool uvd = false;
  bool encode_rings = false;
};
PolarisUvd polaris_uvd(bool uvd_disable_fuse, uint32_t stored_uvd_firmware_version);

// --- Codec capabilities (sections 1.3 and 17: AMDGPU_INFO_VIDEO_CAPS)

enum class CapsCodec : uint8_t { Mpeg2 = 0, Mpeg4 = 1, Vc1 = 2, Avc = 3, Hevc = 4, Jpeg = 5, Vp9 = 6, Av1 = 7 };
inline constexpr uint32_t kCapsCodecCount = 8;
struct CodecCap {
  bool valid = false;
  uint32_t max_width = 0, max_height = 0, max_pixels_per_frame = 0, max_level = 0;
};
struct VideoCaps {
  CodecCap codec[kCapsCodecCount];
  const CodecCap& operator[](CapsCodec c) const { return codec[static_cast<uint32_t>(c)]; }
  uint32_t valid_count() const;
};
struct CapsPair {
  VideoCaps decode, encode;
};
// Pre-SOC15 chips and Vega/Raven: by chip. Instance has no effect there.
CapsPair video_caps(Chip chip);
// SOC15 and later: by the VCN version and instance, then the instance's codec-disable mask applied. Returns false for a version the kernel
// tables do not cover (the caller then reports nothing).
[[nodiscard]] bool video_caps(IpVersion vcn, uint32_t instance, uint32_t codec_disable_mask, CapsPair* out);

// --- Doorbells (section 4.2). `base` is D: the chip's vcn_ring0_1 index shifted left by one (32-bit doorbell units). Empty: the ring uses
// its write-pointer register (UVD, VCE, VCN 1.0), or does not exist on that version or under SR-IOV.

enum class RingKind : uint8_t { Decode, Encode, Unified, Jpeg };
Optional<uint32_t> doorbell_index(IpVersion vcn, RingKind kind, uint32_t instance, uint32_t ring, bool sriov, uint32_t base);

// --- Interrupt sources (section 4.3)

enum class IhClient : uint8_t { Legacy, Uvd, Uvd1, Vce0, Vcn, Vcn1 };
struct IhSource {
  IhClient client = IhClient::Legacy;
  uint32_t source = 0;
  uint32_t src_data = 0;           // VCE 1-3: the ring in src_data[0]; VCE 4: the context id
  bool instance_from_node = false; // VCN 4.0.3 / 5.0.1: the instance comes from the IH entry's node_id/ring_id
};
// The source that a ring's TRAP raises. Engine selects UVD/VCE/VCN; for UVD and VCE `version` is the UVD or VCE version.
enum class EngineKind : uint8_t { Uvd, Vce, Vcn };
Optional<IhSource> ring_interrupt(EngineKind engine, IpVersion version, RingKind kind, uint32_t instance, uint32_t ring);
inline constexpr uint32_t kSourcePoisonVcn = 160, kSourcePoisonJpegDecode = 161, kSourcePoisonJpegEncode = 162;
// VCN 2.6, 4.x and 5.x report poisoned reads (RAS).
bool has_poison_interrupts(IpVersion vcn);

// --- Firmware file names (section 8.1), as "amdgpu/<file>.bin".

using FirmwareName = FixedString<48>;
enum class SigningVariant : uint8_t { Production, PreProduction, AlternateKey, Both };
[[nodiscard]] bool uvd_firmware_name(Chip chip, FirmwareName* out);
[[nodiscard]] bool vce_firmware_name(Chip chip, FirmwareName* out);
// VCN by chip for the named images (Raven to Mendocino); by IP version for vcn_x_y_z.bin. `instance` and `per_instance` select
// "<prefix>_<i>.bin". `signing` applies to VCN 5.3 only (PSP 15.0 report); Both is refused.
[[nodiscard]] bool vcn_firmware_name_for_chip(Chip chip, FirmwareName* out);
[[nodiscard]] bool vcn_firmware_name(IpVersion vcn, uint32_t instance, bool per_instance, SigningVariant signing, FirmwareName* out);

// --- User interface constants (section 17)

enum class HwIp : uint8_t { Uvd = 3, Vce = 4, UvdEnc = 5, VcnDec = 6, VcnEnc = 7, VcnJpeg = 8, Vpe = 9 };
struct IbAlignment {
  uint32_t start_bytes, size_bytes;
};
constexpr IbAlignment ib_alignment(HwIp ip) {
  return ip == HwIp::Uvd || ip == HwIp::VcnDec || ip == HwIp::VcnJpeg ? IbAlignment{256, 64} : IbAlignment{256, 4};
}

}  // namespace hardware::amd_video
