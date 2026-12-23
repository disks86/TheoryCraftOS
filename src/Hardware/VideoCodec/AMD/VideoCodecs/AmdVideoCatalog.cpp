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
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"

namespace hardware::amd_video {
namespace {

constexpr IpVersion kNone{};
constexpr IpVersion v(uint8_t major, uint8_t minor, uint8_t revision = 0) { return IpVersion{major, minor, revision}; }
constexpr IpVersion any(uint8_t major, uint8_t minor) { return IpVersion{major, minor, kAnyRevision}; }

// Section 1.1. Versions the document gives only as major.minor for a chip carry kAnyRevision.
constexpr ChipVideo kChips[] = {
    {Chip::Tahiti, Family::SouthernIslands, v(3, 1), 1, v(1, 0), kNone, 0, kNone, false},
    {Chip::Pitcairn, Family::SouthernIslands, v(3, 1), 1, v(1, 0), kNone, 0, kNone, false},
    {Chip::Verde, Family::SouthernIslands, v(3, 1), 1, v(1, 0), kNone, 0, kNone, false},
    {Chip::Oland, Family::SouthernIslands, v(3, 1), 1, kNone, kNone, 0, kNone, false},
    {Chip::Hainan, Family::SouthernIslands, kNone, 0, kNone, kNone, 0, kNone, false},
    {Chip::Aruba, Family::NorthernIslands, v(2, 2), 1, v(1, 0), kNone, 0, kNone, true},
    {Chip::Bonaire, Family::SeaIslands, v(4, 2), 1, v(2, 0), kNone, 0, kNone, false},
    {Chip::Hawaii, Family::SeaIslands, v(4, 2), 1, v(2, 0), kNone, 0, kNone, false},
    {Chip::Kaveri, Family::SeaIslands, v(4, 2), 1, v(2, 0), kNone, 0, kNone, false},
    {Chip::Kabini, Family::SeaIslands, v(4, 2), 1, v(2, 0), kNone, 0, kNone, false},
    {Chip::Mullins, Family::SeaIslands, v(4, 2), 1, v(2, 0), kNone, 0, kNone, false},
    {Chip::Topaz, Family::VolcanicIslands, kNone, 0, kNone, kNone, 0, kNone, false},
    {Chip::Tonga, Family::VolcanicIslands, v(5, 0), 1, v(3, 0), kNone, 0, kNone, false},
    {Chip::Fiji, Family::VolcanicIslands, v(6, 0), 1, v(3, 0), kNone, 0, kNone, false},
    {Chip::Carrizo, Family::VolcanicIslands, v(6, 0), 1, v(3, 1), kNone, 0, kNone, false},
    {Chip::Stoney, Family::VolcanicIslands, v(6, 2), 1, v(3, 4), kNone, 0, kNone, false},
    {Chip::Polaris10, Family::VolcanicIslands, v(6, 3), 1, v(3, 4), kNone, 0, kNone, false},
    {Chip::Polaris11, Family::VolcanicIslands, v(6, 3), 1, v(3, 4), kNone, 0, kNone, false},
    {Chip::Polaris12, Family::VolcanicIslands, v(6, 3), 1, v(3, 4), kNone, 0, kNone, false},
    {Chip::VegaM, Family::VolcanicIslands, v(6, 3), 1, v(3, 4), kNone, 0, kNone, false},
    {Chip::Vega10, Family::Soc15, v(7, 0), 1, v(4, 0), kNone, 0, kNone, false},
    {Chip::Vega12, Family::Soc15, v(7, 0), 1, v(4, 0), kNone, 0, kNone, false},
    {Chip::Vega20, Family::Soc15, v(7, 2), 2, v(4, 1), kNone, 0, kNone, false},
    {Chip::Raven, Family::Soc15, kNone, 0, kNone, any(1, 0), 1, any(1, 0), false},
    {Chip::Picasso, Family::Soc15, kNone, 0, kNone, any(1, 0), 1, any(1, 0), false},
    {Chip::Raven2, Family::Soc15, kNone, 0, kNone, any(1, 0), 1, any(1, 0), false},
    {Chip::Navi10, Family::Navi, kNone, 0, kNone, any(2, 0), 1, any(2, 0), false},
    {Chip::Navi12, Family::Navi, kNone, 0, kNone, any(2, 0), 1, any(2, 0), false},
    {Chip::Navi14, Family::Navi, kNone, 0, kNone, any(2, 0), 1, any(2, 0), false},
    {Chip::Renoir, Family::Soc15, kNone, 0, kNone, v(2, 2, 0), 1, any(2, 0), false},
    {Chip::GreenSardine, Family::Soc15, kNone, 0, kNone, v(2, 2, 0), 1, any(2, 0), false},
    {Chip::CyanSkillfish, Family::Navi, kNone, 0, kNone, v(2, 0, 3), 0, kNone, false},
    {Chip::Arcturus, Family::Soc15, kNone, 0, kNone, v(2, 5, 0), 2, v(2, 5, 0), false},
    {Chip::Aldebaran, Family::Soc15, kNone, 0, kNone, v(2, 6, 0), 2, v(2, 6, 0), false},
    {Chip::SiennaCichlid, Family::Navi, kNone, 0, kNone, v(3, 0, 0), 2, any(3, 0), false},
    {Chip::NavyFlounder, Family::Navi, kNone, 0, kNone, any(3, 0), 2, any(3, 0), false},
    {Chip::DimgreyCavefish, Family::Navi, kNone, 0, kNone, any(3, 0), 1, any(3, 0), false},
    {Chip::BeigeGoby, Family::Navi, kNone, 0, kNone, v(3, 0, 33), 1, kNone, false},
    {Chip::VanGogh, Family::Navi, kNone, 0, kNone, any(3, 0), 1, any(3, 0), false},
    {Chip::YellowCarp, Family::Navi, kNone, 0, kNone, v(3, 1, 1), 1, any(3, 0), false},
    {Chip::Mendocino, Family::Navi, kNone, 0, kNone, v(3, 1, 2), 1, any(3, 0), false},
};
static_assert(sizeof(kChips) / sizeof(kChips[0]) == static_cast<uint32_t>(Chip::Count));

constexpr const char* kChipNames[] = {
    "Tahiti", "Pitcairn", "Verde", "Oland", "Hainan", "Aruba", "Bonaire", "Hawaii", "Kaveri", "Kabini", "Mullins", "Topaz", "Tonga", "Fiji",
    "Carrizo", "Stoney", "Polaris10", "Polaris11", "Polaris12", "VegaM", "Vega10", "Vega12", "Vega20", "Raven", "Picasso", "Raven2", "Navi10",
    "Navi12", "Navi14", "Renoir", "GreenSardine", "CyanSkillfish", "Arcturus", "Aldebaran", "SiennaCichlid", "NavyFlounder", "DimgreyCavefish",
    "BeigeGoby", "VanGogh", "YellowCarp", "Mendocino",
};
static_assert(sizeof(kChipNames) / sizeof(kChipNames[0]) == static_cast<uint32_t>(Chip::Count));

// Firmware base names (section 8.1), indexed by chip; nullptr where the chip has no such image.
constexpr const char* kUvdFirmware[] = {
    "tahiti_uvd", "pitcairn_uvd", "verde_uvd", "oland_uvd", nullptr, nullptr, "bonaire_uvd", "hawaii_uvd", "kaveri_uvd", "kabini_uvd",
    "mullins_uvd", nullptr, "tonga_uvd", "fiji_uvd", "carrizo_uvd", "stoney_uvd", "polaris10_uvd", "polaris11_uvd", "polaris12_uvd",
    "vegam_uvd", "vega10_uvd", "vega12_uvd", "vega20_uvd", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
};
constexpr const char* kVceFirmware[] = {
    "vce_1_0_0", "vce_1_0_0", "vce_1_0_0", nullptr, nullptr, nullptr, "bonaire_vce", "hawaii_vce", "kaveri_vce", "kabini_vce", "mullins_vce",
    nullptr, "tonga_vce", "fiji_vce", "carrizo_vce", "stoney_vce", "polaris10_vce", "polaris11_vce", "polaris12_vce", "vegam_vce",
    "vega10_vce", "vega12_vce", "vega20_vce", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
};
constexpr const char* kVcnFirmware[] = {
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "raven_vcn", "picasso_vcn", "raven2_vcn", "navi10_vcn",
    "navi12_vcn", "navi14_vcn", "renoir_vcn", "green_sardine_vcn", nullptr, "arcturus_vcn", "aldebaran_vcn", "sienna_cichlid_vcn",
    "navy_flounder_vcn", "dimgrey_cavefish_vcn", "beige_goby_vcn", "vangogh_vcn", "yellow_carp_vcn", nullptr,
};
static_assert(sizeof(kUvdFirmware) / sizeof(kUvdFirmware[0]) == static_cast<uint32_t>(Chip::Count));
static_assert(sizeof(kVceFirmware) / sizeof(kVceFirmware[0]) == static_cast<uint32_t>(Chip::Count));
static_assert(sizeof(kVcnFirmware) / sizeof(kVcnFirmware[0]) == static_cast<uint32_t>(Chip::Count));

constexpr bool is(IpVersion version, uint8_t major, uint8_t minor, uint8_t revision) {
  return version.major == major && version.minor == minor && version.revision == revision;
}

// --- Capability tables (section 1.3). Levels as the kernel writes them (41 = 4.1, 186 = HEVC level 6.2 x 30).

struct CapRow {
  CapsCodec codec;
  uint32_t width, height, level;
};
void put(VideoCaps& caps, const CapRow& row) {
  CodecCap& cap = caps.codec[static_cast<uint32_t>(row.codec)];
  cap.valid = true;
  cap.max_width = row.width;
  cap.max_height = row.height;
  cap.max_pixels_per_frame = row.width * row.height;
  cap.max_level = row.level;
}
template <uint32_t N>
void put_all(VideoCaps& caps, const CapRow (&rows)[N]) {
  for (const CapRow& row : rows) put(caps, row);
}
void drop(VideoCaps& caps, CapsCodec codec) { caps.codec[static_cast<uint32_t>(codec)] = CodecCap{}; }

constexpr CapRow kSiCikDecode[] = {{CapsCodec::Mpeg2, 2048, 1152, 3}, {CapsCodec::Mpeg4, 2048, 1152, 5}, {CapsCodec::Avc, 2048, 1152, 41},
                                   {CapsCodec::Vc1, 2048, 1152, 4}};
constexpr CapRow kSiCikEncode[] = {{CapsCodec::Avc, 2048, 1152, 0}};
constexpr CapRow kTongaDecode[] = {{CapsCodec::Mpeg2, 1920, 1088, 3}, {CapsCodec::Mpeg4, 1920, 1088, 5}, {CapsCodec::Avc, 4096, 4096, 52},
                                   {CapsCodec::Vc1, 1920, 1088, 4}};
constexpr CapRow kTongaEncode[] = {{CapsCodec::Avc, 4096, 2304, 0}};
constexpr CapRow kFijiDecodeExtra[] = {{CapsCodec::Hevc, 4096, 4096, 186}, {CapsCodec::Jpeg, 4096, 4096, 0}};
constexpr CapRow kPolarisEncode[] = {{CapsCodec::Avc, 4096, 4096, 0}, {CapsCodec::Hevc, 4096, 4096, 0}};
constexpr CapRow kVegaDecode[] = {{CapsCodec::Mpeg2, 1920, 1088, 3}, {CapsCodec::Mpeg4, 1920, 1088, 5}, {CapsCodec::Vc1, 1920, 1088, 4},
                                  {CapsCodec::Avc, 4096, 4096, 52}, {CapsCodec::Hevc, 4096, 4096, 186}};
constexpr CapRow kRavenDecodeExtra[] = {{CapsCodec::Jpeg, 8192, 8192, 0}, {CapsCodec::Vp9, 4096, 4096, 0}};
constexpr CapRow kRenoirDecodeExtra[] = {{CapsCodec::Hevc, 8192, 4352, 186}, {CapsCodec::Jpeg, 16384, 16384, 0}, {CapsCodec::Vp9, 8192, 4352, 0}};
constexpr CapRow kNaviDecode[] = {{CapsCodec::Mpeg2, 1920, 1088, 3}, {CapsCodec::Mpeg4, 1920, 1088, 5}, {CapsCodec::Avc, 4096, 4096, 52},
                                  {CapsCodec::Vc1, 1920, 1088, 4},   {CapsCodec::Hevc, 8192, 4352, 186}, {CapsCodec::Jpeg, 8192, 8192, 0},
                                  {CapsCodec::Vp9, 8192, 4352, 0}};
constexpr CapRow kNaviEncode[] = {{CapsCodec::Avc, 4096, 4096, 0}, {CapsCodec::Hevc, 4096, 4096, 0}};
constexpr CapRow kScDecodeExtra[] = {{CapsCodec::Jpeg, 16384, 16384, 0}, {CapsCodec::Av1, 8192, 4352, 0}};
constexpr CapRow kScEncode[] = {{CapsCodec::Avc, 4096, 4096, 0}, {CapsCodec::Hevc, 8192, 4352, 0}};
constexpr CapRow kYcDecode[] = {{CapsCodec::Avc, 4096, 4096, 52}, {CapsCodec::Hevc, 8192, 4352, 186}, {CapsCodec::Vp9, 8192, 4352, 0},
                                {CapsCodec::Jpeg, 16384, 16384, 0}, {CapsCodec::Av1, 8192, 4352, 0}};
constexpr CapRow kBgDecode[] = {{CapsCodec::Avc, 4096, 4096, 52}, {CapsCodec::Hevc, 8192, 4352, 186}, {CapsCodec::Vp9, 8192, 4352, 0}};
constexpr CapRow kVcn4Encode[] = {{CapsCodec::Avc, 4096, 4096, 0}, {CapsCodec::Hevc, 8192, 4352, 0}, {CapsCodec::Av1, 8192, 4352, 0}};

CapsPair caps_tonga() {
  CapsPair caps;
  put_all(caps.decode, kTongaDecode);
  put_all(caps.encode, kTongaEncode);
  return caps;
}
CapsPair caps_fiji() {
  CapsPair caps = caps_tonga();
  put_all(caps.decode, kFijiDecodeExtra);
  return caps;
}
CapsPair caps_vega() {
  CapsPair caps;
  put_all(caps.decode, kVegaDecode);
  put_all(caps.encode, kPolarisEncode);
  return caps;
}
CapsPair caps_raven() {
  CapsPair caps = caps_vega();
  put_all(caps.decode, kRavenDecodeExtra);
  return caps;
}
CapsPair caps_renoir() {
  CapsPair caps = caps_vega();
  put_all(caps.decode, kRenoirDecodeExtra);
  return caps;
}
CapsPair caps_navi() {
  CapsPair caps;
  put_all(caps.decode, kNaviDecode);
  put_all(caps.encode, kNaviEncode);
  return caps;
}
CapsPair caps_sc() {
  CapsPair caps;
  put_all(caps.decode, kNaviDecode);
  put_all(caps.decode, kScDecodeExtra);
  put_all(caps.encode, kScEncode);
  return caps;
}
CapsPair caps_vcn4_decode_only() {
  CapsPair caps;
  put_all(caps.decode, kYcDecode);   // AVC, HEVC, VP9, JPEG, AV1 with the same limits as the yc decode table
  return caps;
}

constexpr uint32_t kJpegRingSources[] = {153, 149, 151, 171, 172, 173, 174, 175, 177, 178};

}  // namespace

const char* chip_name(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return index < static_cast<uint32_t>(Chip::Count) ? kChipNames[index] : "unknown";
}

const ChipVideo& chip_video(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kChips[index < static_cast<uint32_t>(Chip::Count) ? index : static_cast<uint32_t>(Chip::Hainan)];
}

UvdModel uvd_model(IpVersion version) {
  switch (version.major) {
    case 2: return version.minor == 2 ? UvdModel::Uvd22 : UvdModel::None;
    case 3: return version.minor == 1 ? UvdModel::Uvd31 : UvdModel::None;
    case 4: return version.minor == 2 ? UvdModel::Uvd42 : UvdModel::None;
    case 5: return version.minor == 0 ? UvdModel::Uvd50 : UvdModel::None;
    case 6: return version.minor <= 3 ? UvdModel::Uvd60 : UvdModel::None;
    case 7: return version.minor <= 2 ? UvdModel::Uvd70 : UvdModel::None;
    default: return UvdModel::None;
  }
}

VceModel vce_model(IpVersion version) {
  switch (version.major) {
    case 1: return version.minor == 0 ? VceModel::Vce10 : VceModel::None;
    case 2: return version.minor == 0 ? VceModel::Vce20 : VceModel::None;
    case 3: return version.minor <= 4 ? VceModel::Vce30 : VceModel::None;
    case 4: return version.minor <= 1 ? VceModel::Vce40 : VceModel::None;
    default: return VceModel::None;
  }
}

VcnModel vcn_model(IpVersion version) {
  const uint8_t r = version.revision;
  switch (version.major) {
    case 1: return version.minor == 0 ? VcnModel::Vcn10 : VcnModel::None;
    case 2:
      if (version.minor == 0) return r == 3 ? VcnModel::None : VcnModel::Vcn20;   // 2.0.3: Cyan Skillfish, no VCN
      if (version.minor == 2) return VcnModel::Vcn20;
      if (version.minor == 5 || version.minor == 6) return VcnModel::Vcn25;
      return VcnModel::None;
    case 3: return version.minor <= 1 ? VcnModel::Vcn30 : VcnModel::None;
    case 4:
      if (version.minor != 0) return VcnModel::None;
      if (r == 3) return VcnModel::Vcn403;
      if (r == 5 || r == 6) return VcnModel::Vcn405;
      return r == 0 || r == 2 || r == 4 || r == kAnyRevision ? VcnModel::Vcn40 : VcnModel::None;
    case 5:
      if (version.minor == 3) return VcnModel::Vcn50;
      if (version.minor != 0) return VcnModel::None;
      if (r == 1) return VcnModel::Vcn501;
      if (r == 2) return VcnModel::Vcn502;
      return VcnModel::Vcn50;
    default: return VcnModel::None;
  }
}

JpegModel jpeg_model(IpVersion version) {
  switch (vcn_model(version)) {
    case VcnModel::Vcn10: return JpegModel::Jpeg10;
    case VcnModel::Vcn20: return JpegModel::Jpeg20;
    case VcnModel::Vcn25: return JpegModel::Jpeg25;
    case VcnModel::Vcn30: return is(version, 3, 0, 33) ? JpegModel::None : JpegModel::Jpeg30;
    case VcnModel::Vcn40: return JpegModel::Jpeg40;
    case VcnModel::Vcn403: return JpegModel::Jpeg403;
    case VcnModel::Vcn405: return JpegModel::Jpeg405;
    case VcnModel::Vcn50: return version.minor == 3 ? JpegModel::Jpeg53 : JpegModel::Jpeg50;
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: return JpegModel::Jpeg501;
    case VcnModel::None: break;
  }
  return JpegModel::None;
}

VcnTraits vcn_traits(IpVersion version) {
  VcnTraits t;
  t.model = vcn_model(version);
  switch (t.model) {
    case VcnModel::None: return t;
    case VcnModel::Vcn10:
      t.max_instances = 1, t.encode_rings = 2, t.decode_ring = true, t.jpeg_rings = 1, t.dpg = true;
      return t;
    case VcnModel::Vcn20:
      t.max_instances = 1, t.encode_rings = 2, t.decode_ring = true, t.jpeg_rings = 1, t.doorbells = true, t.dpg = true;
      t.mmsch = MmschVersion::V2;
      return t;
    case VcnModel::Vcn25:
      t.max_instances = 2, t.encode_rings = 2, t.decode_ring = true, t.jpeg_rings = 1, t.jpeg_per_instance = true, t.doorbells = true;
      t.dpg = true, t.smu_tile_power = true, t.mmsch = MmschVersion::V1_1;
      return t;
    case VcnModel::Vcn30: {
      const bool beige_goby = is(version, 3, 0, 33);   // quirk 11: no encode rings, no JPEG
      t.max_instances = 2, t.encode_rings = beige_goby ? 0 : 2, t.decode_ring = true, t.jpeg_rings = beige_goby ? 0 : 1;
      t.doorbells = true, t.dpg = true, t.mmsch = MmschVersion::V3;
      return t;
    }
    case VcnModel::Vcn40:
      t.max_instances = 2, t.unified_queue = true, t.jpeg_rings = 1, t.doorbells = true, t.dpg = true, t.mmsch = MmschVersion::V4;
      return t;
    case VcnModel::Vcn403:
      t.max_instances = 4, t.unified_queue = true, t.jpeg_rings = 8, t.jpeg_per_instance = true, t.doorbells = true, t.dpg = true;
      t.smu_tile_power = true, t.normalized_offsets = true, t.mmsch = MmschVersion::V4_0_3;
      return t;
    case VcnModel::Vcn405:
      t.max_instances = 2, t.unified_queue = true, t.jpeg_rings = 1, t.jpeg_per_instance = true, t.doorbells = true, t.dpg = true;
      t.ipx_dldo = true;
      return t;
    case VcnModel::Vcn50:
      t.max_instances = 2, t.unified_queue = true, t.jpeg_rings = 1, t.doorbells = true, t.dpg = true, t.ipx_dldo = true;
      return t;
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:
      t.max_instances = 4, t.unified_queue = true, t.jpeg_rings = 10, t.jpeg_per_instance = true, t.doorbells = true, t.dpg = true;
      t.smu_tile_power = true, t.normalized_offsets = true, t.mmsch = MmschVersion::V5;
      return t;
  }
  return t;
}

uint32_t vce_harvest(Chip chip, uint32_t fuse_bits) {
  fuse_bits &= 3u;
  switch (chip) {
    case Chip::Fiji:
    case Chip::Stoney: return kVceHarvestPipe1;
    case Chip::Polaris10:
    case Chip::Polaris11:
    case Chip::Polaris12:
    case Chip::VegaM: return fuse_bits == 0 ? kVceHarvestPipe1 : fuse_bits;
    case Chip::Tonga:
    case Chip::Carrizo: return fuse_bits;
    default: return 0;
  }
}

PolarisUvd polaris_uvd(bool uvd_disable_fuse, uint32_t stored_uvd_firmware_version) {
  constexpr uint32_t kUvdEncodeFirmware = (1u << 24) | (130u << 16) | (16u << 8);   // 1.130.16 in the stored UVD form (8.3)
  PolarisUvd result;
  result.uvd = !uvd_disable_fuse;
  result.encode_rings = result.uvd && (stored_uvd_firmware_version == 0 || stored_uvd_firmware_version >= kUvdEncodeFirmware);
  return result;
}

uint32_t VideoCaps::valid_count() const {
  uint32_t count = 0;
  for (const CodecCap& cap : codec) count += cap.valid ? 1u : 0u;
  return count;
}

CapsPair video_caps(Chip chip) {
  CapsPair caps;
  const ChipVideo& video = chip_video(chip);
  switch (video.family) {
    case Family::SouthernIslands:
    case Family::SeaIslands:
      // The kernel's SI/CIK table; a chip without UVD reports no decode and one without VCE no encode (Hainan, Oland).
      if (video.uvd.present()) put_all(caps.decode, kSiCikDecode);
      if (video.vce.present()) put_all(caps.encode, kSiCikEncode);
      return caps;
    case Family::VolcanicIslands:
      if (chip == Chip::Topaz) return caps;
      if (chip == Chip::Tonga) return caps_tonga();
      if (chip == Chip::Fiji || chip == Chip::Carrizo || chip == Chip::Stoney) return caps_fiji();
      caps = caps_fiji();
      caps.encode = VideoCaps{};
      put_all(caps.encode, kPolarisEncode);
      return caps;
    default: break;
  }
  if (chip == Chip::Vega10 || chip == Chip::Vega12 || chip == Chip::Vega20) return caps_vega();
  if (video.vcn.present()) (void)video_caps(video.vcn, 0, 0, &caps);
  return caps;
}

bool video_caps(IpVersion vcn, uint32_t instance, uint32_t codec_disable_mask, CapsPair* out) {
  CapsPair caps;
  bool av1_only_instance0 = false;
  switch (vcn_model(vcn)) {
    case VcnModel::None: return false;
    case VcnModel::Vcn10: caps = caps_raven(); break;
    case VcnModel::Vcn20: caps = vcn.minor == 2 ? caps_renoir() : caps_navi(); break;
    case VcnModel::Vcn25: caps = caps_renoir(); break;
    case VcnModel::Vcn30:
      if (is(vcn, 3, 0, 33)) {
        put_all(caps.decode, kBgDecode);
      } else if (vcn.minor == 1) {
        put_all(caps.decode, kYcDecode);
        put_all(caps.encode, kScEncode);
      } else {
        caps = caps_sc();
        av1_only_instance0 = true;
      }
      break;
    case VcnModel::Vcn40:
    case VcnModel::Vcn405:   // not in the document's table: taken as the VCN 4.0 tables (status file, open gaps)
      caps = caps_vcn4_decode_only();
      put_all(caps.encode, kVcn4Encode);
      av1_only_instance0 = true;
      break;
    case VcnModel::Vcn50:
      caps = caps_vcn4_decode_only();
      put_all(caps.encode, kVcn4Encode);
      break;
    case VcnModel::Vcn403:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:   // 5.0.2 is not in the table: taken as 5.0.1 (status file, open gaps)
      caps = caps_vcn4_decode_only();
      break;
  }
  if (av1_only_instance0 && instance != 0) {
    drop(caps.decode, CapsCodec::Av1);
    drop(caps.encode, CapsCodec::Av1);
  }
  constexpr struct {
    uint32_t bit;
    CapsCodec codec;
  } kDisable[] = {{kCodecDisableAv1, CapsCodec::Av1}, {kCodecDisableVp9, CapsCodec::Vp9}, {kCodecDisableHevc, CapsCodec::Hevc},
                  {kCodecDisableH264, CapsCodec::Avc}};
  for (const auto& d : kDisable) {
    if ((codec_disable_mask & d.bit) != 0) {
      drop(caps.decode, d.codec);
      drop(caps.encode, d.codec);
    }
  }
  *out = caps;
  return true;
}

Optional<uint32_t> doorbell_index(IpVersion vcn, RingKind kind, uint32_t instance, uint32_t ring, bool sriov, uint32_t base) {
  const VcnTraits t = vcn_traits(vcn);
  if (!t.doorbells || instance >= t.max_instances) [[unlikely]] return {};
  const uint32_t j = instance;
  switch (kind) {
    case RingKind::Decode:
      if (!t.decode_ring || ring != 0) [[unlikely]] return {};
      break;
    case RingKind::Encode: {
      const uint32_t rings = t.model == VcnModel::Vcn20 && sriov ? 1u : t.encode_rings;   // quirk 22
      if (t.unified_queue || ring >= rings) [[unlikely]] return {};
      break;
    }
    case RingKind::Unified:
      if (!t.unified_queue || ring != 0) [[unlikely]] return {};
      break;
    case RingKind::Jpeg:
      if (ring >= t.jpeg_rings) [[unlikely]] return {};
      break;
  }
  const uint32_t nenc = t.unified_queue ? 1u : t.encode_rings;
  switch (t.model) {
    case VcnModel::Vcn20:
      if (kind == RingKind::Decode) return base;
      if (kind == RingKind::Encode) return sriov ? base + 1 + ring : base + 2 + ring;
      if (sriov) return {};   // JPEG 2.0 is not created on a virtual function
      return base + 1;
    case VcnModel::Vcn25:
      if (kind == RingKind::Decode) return sriov ? base + 2 * j : base + 8 * j;
      if (kind == RingKind::Encode) return sriov ? base + 1 + ring + 2 * j : base + 2 + ring + 8 * j;
      return base + 1 + 8 * j;   // JPEG 2.5/2.6 have no SR-IOV branch
    case VcnModel::Vcn30:
      if (kind == RingKind::Decode) return sriov ? base + j * (nenc + 1) : base + 8 * j;
      if (kind == RingKind::Encode) return sriov ? base + j * (nenc + 1) + 1 + ring : base + 2 + ring + 8 * j;
      if (sriov) return {};   // JPEG 3.0 is not created on a virtual function
      return base + 1;
    case VcnModel::Vcn40:
      if (kind == RingKind::Unified) return sriov ? base + j * (nenc + 1) + 1 : base + 2 + 8 * j;
      return sriov ? base + 4 : base + 1;
    case VcnModel::Vcn405:
      if (kind == RingKind::Unified) return base + 2 + 8 * j;
      return base + 1 + 8 * j;
    case VcnModel::Vcn50:
      if (kind == RingKind::Unified) return base + 2 + 8 * j;
      return base + 1;
    case VcnModel::Vcn403:
      if (kind == RingKind::Unified) return sriov ? base + 32 * j : base + 9 * j;
      if (!sriov) return base + 1 + ring + 9 * j;
      return ring < 4 ? base + 4 + ring + 32 * j : base + 8 + ring + 32 * j;
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:
      if (kind == RingKind::Unified) return sriov ? base + 32 * j : base + 11 * j;
      return sriov ? base + 2 + ring + 32 * j : base + 1 + ring + 11 * j;
    case VcnModel::None:
    case VcnModel::Vcn10: break;
  }
  return {};
}

Optional<IhSource> ring_interrupt(EngineKind engine, IpVersion version, RingKind kind, uint32_t instance, uint32_t ring) {
  IhSource s;
  if (engine == EngineKind::Uvd) {
    const UvdModel model = uvd_model(version);
    if (model == UvdModel::None || instance >= (model == UvdModel::Uvd70 ? 2u : 1u)) [[unlikely]] return {};
    s.client = model == UvdModel::Uvd70 ? (instance == 0 ? IhClient::Uvd : IhClient::Uvd1) : IhClient::Legacy;
    if (kind == RingKind::Decode && ring == 0) {
      s.source = 124;
      return s;
    }
    if (kind == RingKind::Encode && ring < 2 && (model == UvdModel::Uvd60 || model == UvdModel::Uvd70)) {
      s.source = 119 + ring;
      return s;
    }
    return {};
  }
  if (engine == EngineKind::Vce) {
    const VceModel model = vce_model(version);
    const uint32_t rings = model == VceModel::Vce10 || model == VceModel::Vce20 ? 2u : 3u;
    if (model == VceModel::None || kind != RingKind::Encode || instance != 0 || ring >= rings) [[unlikely]] return {};
    s.client = model == VceModel::Vce40 ? IhClient::Vce0 : IhClient::Legacy;
    s.source = 167;
    s.src_data = ring;
    return s;
  }
  const VcnTraits t = vcn_traits(version);
  if (t.model == VcnModel::None || instance >= t.max_instances) [[unlikely]] return {};
  const bool node = t.model == VcnModel::Vcn403 || t.model == VcnModel::Vcn501 || t.model == VcnModel::Vcn502;
  s.client = node || instance == 0 ? IhClient::Vcn : IhClient::Vcn1;
  s.instance_from_node = node;
  switch (kind) {
    case RingKind::Decode:
      if (!t.decode_ring || ring != 0) [[unlikely]] return {};
      s.source = 124;
      return s;
    case RingKind::Encode:
      if (t.unified_queue || ring >= t.encode_rings) [[unlikely]] return {};
      s.source = 119 + ring;
      return s;
    case RingKind::Unified:
      if (!t.unified_queue || ring != 0) [[unlikely]] return {};
      s.source = 119;
      return s;
    case RingKind::Jpeg:
      if (ring >= t.jpeg_rings) [[unlikely]] return {};
      if (t.model == VcnModel::Vcn10) s.source = 126;
      else if (!t.unified_queue) s.source = 153;
      else s.source = kJpegRingSources[ring];
      return s;
  }
  return {};
}

bool has_poison_interrupts(IpVersion vcn) {
  const VcnModel model = vcn_model(vcn);
  if (model == VcnModel::Vcn25) return vcn.minor == 6;
  return model == VcnModel::Vcn40 || model == VcnModel::Vcn403 || model == VcnModel::Vcn405 || model == VcnModel::Vcn50 ||
         model == VcnModel::Vcn501 || model == VcnModel::Vcn502;
}

namespace {
bool compose(const char* base, FirmwareName* out) {
  if (base == nullptr) return false;
  out->clear();
  return out->append("amdgpu/") && out->append(base) && out->append(".bin");
}
}  // namespace

bool uvd_firmware_name(Chip chip, FirmwareName* out) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return index < static_cast<uint32_t>(Chip::Count) && compose(kUvdFirmware[index], out);
}

bool vce_firmware_name(Chip chip, FirmwareName* out) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return index < static_cast<uint32_t>(Chip::Count) && compose(kVceFirmware[index], out);
}

bool vcn_firmware_name_for_chip(Chip chip, FirmwareName* out) {
  const uint32_t index = static_cast<uint32_t>(chip);
  if (index >= static_cast<uint32_t>(Chip::Count)) [[unlikely]] return false;
  if (chip == Chip::Mendocino) return vcn_firmware_name(v(3, 1, 2), 0, false, SigningVariant::Production, out);
  return compose(kVcnFirmware[index], out);
}

bool vcn_firmware_name(IpVersion vcn, uint32_t instance, bool per_instance, SigningVariant signing, FirmwareName* out) {
  // The images named by IP version (8.1). Older parts name theirs by chip (vcn_firmware_name_for_chip).
  constexpr IpVersion kByVersion[] = {v(3, 1, 2), v(4, 0, 0), v(4, 0, 2), v(4, 0, 3), v(4, 0, 4), v(4, 0, 5),
                                      v(4, 0, 6), v(5, 0, 0), v(5, 0, 1), v(5, 0, 2), v(5, 3, 0)};
  bool known = false;
  for (const IpVersion& candidate : kByVersion) known |= candidate == vcn;
  if (!known || signing == SigningVariant::Both) [[unlikely]] return false;
  const bool vcn53 = vcn == v(5, 3, 0);
  if (!vcn53 && signing != SigningVariant::Production) [[unlikely]] return false;
  if (vcn.major >= 10 || vcn.minor >= 10 || vcn.revision >= 10) [[unlikely]] return false;
  out->clear();
  bool ok = out->append("amdgpu/vcn_") && out->append_uint(vcn.major) && out->push_back('_') && out->append_uint(vcn.minor) &&
            out->push_back('_') && out->append_uint(vcn.revision);
  // Per-instance images: instance 0 keeps the plain name (the firmware list has vcn_4_0_6.bin and vcn_4_0_6_1.bin, no _0).
  if (per_instance && instance != 0) ok = ok && out->push_back('_') && out->append_uint(instance);
  if (signing == SigningVariant::PreProduction) ok = ok && out->append("_p");
  if (signing == SigningVariant::AlternateKey) ok = ok && out->append("_l");
  return ok && out->append(".bin");
}

}  // namespace hardware::amd_video
