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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr AmdNavi2xGoldenTable kGolden1030{kGc1030Golden, kGc1030GoldenCount, kGc1030GoldenName, kGc1030Part2Golden, kGc1030Part2GoldenCount,
                                           kGc1030Part2GoldenName};
constexpr AmdNavi2xGoldenTable kGolden1031{kGc1031Golden, kGc1031GoldenCount, kGc1031GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1032{kGc1032Golden, kGc1032GoldenCount, kGc1032GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1033{kGc1033Golden, kGc1033GoldenCount, kGc1033GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1034{kGc1034Golden, kGc1034GoldenCount, kGc1034GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1035{kGc1035Golden, kGc1035GoldenCount, kGc1035GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1036{kGc1036Golden, kGc1036GoldenCount, kGc1036GoldenName, nullptr, 0, nullptr};
constexpr AmdNavi2xGoldenTable kGolden1037{kGc1037Golden, kGc1037GoldenCount, kGc1037GoldenName, nullptr, 0, nullptr};

// 15.3.
constexpr uint32_t kCgDiscrete = kCgGfxMgcg | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgMcMgcg | kCgMcLs | kCgVcnMgcg | kCgJpegMgcg |
                                 kCgHdpMgcg | kCgHdpLs | kCgIh;
constexpr uint32_t kPgDiscrete = kPgVcn | kPgVcnDpg | kPgJpeg | kPgAthub | kPgMmhub;
constexpr uint32_t kCgNavi24 = kCgGfxMgcg | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgMcMgcg | kCgMcLs | kCgHdpMgcg | kCgHdpLs | kCgIh |
                               kCgVcnMgcg;
constexpr uint32_t kPgNavi24 = kPgVcn | kPgVcnDpg | kPgAthub | kPgMmhub;
constexpr uint32_t kCgVanGogh = kCgGfxMgcg | kCgGfxMgls | kCgGfxCpLs | kCgGfxRlcLs | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgGfx3dCgls |
                                kCgGfxFgcg | kCgMcMgcg | kCgMcLs | kCgVcnMgcg | kCgSdmaMgcg | kCgSdmaLs | kCgJpegMgcg;
constexpr uint32_t kCgRembrandt = kCgGfxMgcg | kCgGfxMgls | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxRlcLs | kCgGfxCpLs |
                                  kCgGfxFgcg | kCgMcMgcg | kCgMcLs | kCgSdmaMgcg | kCgSdmaLs | kCgHdpMgcg | kCgHdpLs | kCgAthubMgcg |
                                  kCgAthubLs | kCgIh | kCgVcnMgcg | kCgJpegMgcg;
constexpr uint32_t kPgApu = kPgGfx | kPgVcn | kPgVcnDpg | kPgJpeg;

// 15.2: offsets inside SMUIO segment 1. The discrete chips' MMIO 0x5AC08 / 0x5AC0C is dword 0x16B02 / 0x16B03 = base 0x16A00 + 0x102 / 0x103.
constexpr ClockCounterLocation kClockDiscrete{0x102, 0x103};
constexpr ClockCounterLocation kClockApu{0x25, 0x26};
constexpr ClockCounterLocation kClockGc1036{0x2D, 0x2E};

constexpr ChipInfo kChips[] = {
    {Chip::kNavi21, "Navi 21", "Sienna Cichlid", ip_version(10, 3, 0), kFamilyNv, false, 4, ip_version(5, 2, 0), 128, 1024, 256, 0x28,
     ip_version(3, 0, 0), 6, 512, "sienna_cichlid", "sienna_cichlid_sdma.bin", "sienna_cichlid_sos.bin", nullptr, "sienna_cichlid_ta.bin",
     nullptr, "sienna_cichlid_cap.bin", "sienna_cichlid_smc.bin", "sienna_cichlid_dmcub.bin", &kGolden1030, kCgDiscrete, kPgDiscrete,
     kClockDiscrete, false, false},
    {Chip::kNavi22, "Navi 22", "Navy Flounder", ip_version(10, 3, 2), kFamilyNv, false, 2, ip_version(5, 2, 2), 96, 1024, 256, 0x32,
     ip_version(3, 0, 0), 6, 512, "navy_flounder", "navy_flounder_sdma.bin", "navy_flounder_sos.bin", nullptr, "navy_flounder_ta.bin",
     nullptr, nullptr, "navy_flounder_smc.bin", "navy_flounder_dmcub.bin", &kGolden1032, kCgDiscrete, kPgDiscrete, kClockDiscrete, false,
     false},
    {Chip::kNavi23, "Navi 23", "Dimgrey Cavefish", ip_version(10, 3, 4), kFamilyNv, false, 2, ip_version(5, 2, 4), 32, 1024, 256, 0x3C,
     ip_version(3, 0, 2), 5, 512, "dimgrey_cavefish", "dimgrey_cavefish_sdma.bin", "dimgrey_cavefish_sos.bin", nullptr,
     "dimgrey_cavefish_ta.bin", nullptr, nullptr, "dimgrey_cavefish_smc.bin", "dimgrey_cavefish_dmcub.bin", &kGolden1034, kCgDiscrete,
     kPgDiscrete, kClockDiscrete, false, false},
    {Chip::kNavi24, "Navi 24", "Beige Goby", ip_version(10, 3, 5), kFamilyNv, false, 1, ip_version(5, 2, 5), 16, 512, 256, 0x46,
     ip_version(3, 0, 3), 2, 512, "beige_goby", "beige_goby_sdma.bin", "beige_goby_sos.bin", nullptr, "beige_goby_ta.bin", nullptr, nullptr,
     "beige_goby_smc.bin", "beige_goby_dmcub.bin", &kGolden1035, kCgNavi24, kPgNavi24, kClockDiscrete, false, false},
    {Chip::kVanGogh, "Van Gogh", "Van Gogh", ip_version(10, 3, 1), kFamilyVgh, true, 1, ip_version(5, 2, 1), 0, 256, 256, 0x01,
     ip_version(3, 0, 1), 4, 1024, "vangogh", "vangogh_sdma.bin", nullptr, "vangogh_toc.bin", nullptr, "vangogh_asd.bin", nullptr, nullptr,
     "vangogh_dmcub.bin", &kGolden1031, kCgVanGogh, kPgApu, kClockApu, false, false},
    {Chip::kRembrandt, "Rembrandt", "Yellow Carp", ip_version(10, 3, 3), kFamilyYc, true, 1, ip_version(5, 2, 3), 0, 256, 512, 0x01,
     ip_version(3, 1, 2), 4, 1024, "yellow_carp", "yellow_carp_sdma.bin", nullptr, "yellow_carp_toc.bin", "yellow_carp_ta.bin", nullptr,
     nullptr, nullptr, "yellow_carp_dmcub.bin", &kGolden1033, kCgRembrandt, kPgApu, kClockApu, false, false},
    {Chip::kRaphael, "Raphael", "GC 10.3.6", ip_version(10, 3, 6), kFamilyGc1036, true, 1, ip_version(5, 2, 6), 0, 256, 128, 0x01,
     ip_version(3, 1, 5), 4, 1024, "gc_10_3_6", "sdma_5_2_6.bin", nullptr, "psp_13_0_5_toc.bin", "psp_13_0_5_ta.bin", nullptr, nullptr,
     nullptr, "dcn_3_1_5_dmcub.bin", &kGolden1036, kCgRembrandt & ~uint32_t{kCgSdmaMgcg}, kPgApu, kClockGc1036, true, true},
    {Chip::kMendocino, "Mendocino", "GC 10.3.7", ip_version(10, 3, 7), kFamilyGc1037, true, 1, ip_version(5, 2, 7), 0, 256, 128, 0x01,
     ip_version(3, 1, 6), 4, 1024, "gc_10_3_7", "sdma_5_2_7.bin", nullptr, "psp_13_0_8_toc.bin", "psp_13_0_8_ta.bin", nullptr, nullptr,
     nullptr, "dcn_3_1_6_dmcub.bin", &kGolden1037, kCgRembrandt, kPgApu, kClockApu, true, true},
};

constexpr uint32_t base_of(uint32_t major, uint32_t minor, uint32_t revision) { return ip_version(major, minor, revision); }

bool one_of(Chip chip, const Chip* list, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    if (list[i] == chip) return true;
  }
  return false;
}

// 13.
constexpr VideoCap kDecode300[] = {
    {VideoCodec::kMpeg2, 1920, 1088, 3},  {VideoCodec::kMpeg4, 1920, 1088, 5}, {VideoCodec::kH264, 4096, 4096, 52},
    {VideoCodec::kVc1, 1920, 1088, 4},    {VideoCodec::kHevc, 8192, 4352, 186}, {VideoCodec::kJpeg, 16384, 16384, 0},
    {VideoCodec::kVp9, 8192, 4352, 0},    {VideoCodec::kAv1, 8192, 4352, 0},
};
constexpr uint32_t kDecode300WithoutAv1 = 7;   // the instance-1 list: the same without AV1 (the last entry)
constexpr VideoCap kEncode300[] = {{VideoCodec::kH264, 4096, 4096, 0}, {VideoCodec::kHevc, 8192, 4352, 0}};
constexpr VideoCap kDecode3033[] = {
    {VideoCodec::kH264, 4096, 4096, 52}, {VideoCodec::kHevc, 8192, 4352, 186}, {VideoCodec::kVp9, 8192, 4352, 0}};
constexpr VideoCap kDecode31[] = {
    {VideoCodec::kH264, 4096, 4096, 52}, {VideoCodec::kHevc, 8192, 4352, 186}, {VideoCodec::kVp9, 8192, 4352, 0},
    {VideoCodec::kJpeg, 16384, 16384, 0}, {VideoCodec::kAv1, 8192, 4352, 0},
};

}  // namespace

const ChipInfo* chip_info(Chip chip) {
  for (const ChipInfo& info : kChips) {
    if (info.chip == chip) return &info;
  }
  return nullptr;
}

const char* chip_name(Chip chip) {
  const ChipInfo* info = chip_info(chip);
  return info ? info->name : "unknown";
}

Chip chip_from_gc(IpVersion gc) {
  const uint32_t base = gc.base();
  for (const ChipInfo& info : kChips) {
    if (info.gc == base) return info.chip;
  }
  return Chip::kUnknown;
}

bool pci_id_listed(uint16_t device) {
  uint32_t low = 0, high = kPciIdCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t value = kPciIds[middle].device;
    if (value == device) return true;
    if (value < device) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return false;
}

Chip chip_from_pci(uint16_t device) {
  for (const PciId& id : kPciIds) {
    if (id.device == device) return id.chip;
  }
  for (const PciId& id : kSeenPciIds) {
    if (id.device == device) return id.chip;
  }
  return Chip::kUnknown;
}

uint32_t revision_strap_mmio(IpVersion nbio) {
  Nbio72Variant variant;
  if (nbio72_variant(nbio, &variant) && variant.yc_locations) return 0x034D4;
  return 0x034C4;   // RCC_DEV0_EPF0_STRAP0 on NBIO 2.3/3.3 and NBIO 7.2.0/7.5.1
}

uint32_t external_revision(Chip chip, uint32_t strap_revision_value, uint16_t device) {
  const ChipInfo* info = chip_info(chip);
  if (!info) [[unlikely]] return 0;
  if (chip == Chip::kRembrandt && device == 0x1681) return 0x20;
  return (strap_revision_value & 0xF) + info->external_revision_offset;
}

bool external_revision_range(Chip chip, uint32_t* low, uint32_t* high) {
  const ChipInfo* info = chip_info(chip);
  if (!info || info->apu) return false;
  *low = info->external_revision_offset;
  *high = info->external_revision_offset + 0x0A;   // 0x28-0x32, 0x32-0x3C, 0x3C-0x46, 0x46-0x50
  return true;
}

bool vcn1_harvest_quirk(Chip chip, uint8_t pci_revision, IpVersion vcn1) {
  static constexpr uint8_t kRevisions[] = {0xC1, 0xC2, 0xC3, 0xC5, 0xC7, 0xCF, 0xDF};
  if (chip != Chip::kNavi22 || vcn1.base() != base_of(3, 0, 1)) return false;
  for (const uint8_t revision : kRevisions) {
    if (revision == pci_revision) return true;
  }
  return false;
}

const char* product_name(uint16_t device, uint8_t revision) {
  for (const ProductName& entry : kProductNames) {
    if (entry.device == device && entry.revision == revision) return entry.name;
  }
  return nullptr;
}

HdpSequences hdp_sequences(IpVersion hdp) {
  if (hdp.major == 5 && hdp.minor == 0) return HdpSequences::kHdp50;
  if (hdp.major == 5 && hdp.minor == 2) {
    if (hdp.revision == 0) return HdpSequences::kHdp50;
    if (hdp.revision == 1) return HdpSequences::kHdp52;
  }
  return HdpSequences::kUnknown;
}

MmhubSequences mmhub_sequences(IpVersion mmhub) {
  const uint32_t base = mmhub.base();
  if (base == base_of(2, 3, 0) || base == base_of(2, 4, 0) || base == base_of(2, 4, 1)) return MmhubSequences::kMmhub23;
  if (mmhub.major == 2 && (mmhub.minor == 0 || mmhub.minor == 1)) return MmhubSequences::kMmhub21;
  return MmhubSequences::kUnknown;
}

MmhubClients mmhub_clients(IpVersion mmhub) {
  const uint32_t base = mmhub.base();
  if (base == base_of(2, 1, 0) || base == base_of(2, 1, 1)) return MmhubClients::kMmhub21;
  if (base == base_of(2, 1, 2)) return MmhubClients::kMmhub212;
  if (base == base_of(2, 3, 0) || base == base_of(2, 4, 0) || base == base_of(2, 4, 1)) return MmhubClients::kMmhubApu;
  return MmhubClients::kUnknown;
}

NbioSequences nbio_sequences(IpVersion nbio) {
  if (nbio.major == 2 && nbio.minor == 3) return NbioSequences::kNbio23;
  if (nbio.major == 3 && nbio.minor == 3 && nbio.revision <= 3) return NbioSequences::kNbio23;
  Nbio72Variant variant;
  if (nbio72_variant(nbio, &variant)) return NbioSequences::kNbio72;
  return NbioSequences::kUnknown;
}

bool nbio72_variant(IpVersion nbio, Nbio72Variant* out) {
  const uint32_t base = nbio.base();
  Nbio72Variant variant;
  if (base == base_of(7, 2, 0)) {
  } else if (base == base_of(7, 2, 1) || base == base_of(7, 5, 0)) {
    variant.yc_locations = true;
  } else if (base == base_of(7, 3, 0)) {
    variant.yc_locations = true;
    variant.clear_no_soft_reset = true;
  } else if (base == base_of(7, 5, 1)) {
    variant.clear_no_soft_reset = true;
  } else {
    return false;
  }
  if (out) *out = variant;
  return true;
}

SmuioSequences smuio_sequences(IpVersion smuio) {
  const uint32_t base = smuio.base();
  if (base == base_of(11, 0, 6) || base == base_of(11, 5, 0) || base == base_of(13, 0, 1)) return SmuioSequences::kSmuio1106;
  if (base == base_of(13, 0, 3)) return SmuioSequences::kSmuio1303;
  if (smuio.major == 11 && smuio.minor == 0) return SmuioSequences::kSmuio110;
  return SmuioSequences::kUnknown;
}

bool osssys_supported(IpVersion oss) { return oss.major == 5 && (oss.minor == 0 || oss.minor == 2); }

bool ih_needs_gpa_chicken(IpVersion oss) {
  const uint32_t base = oss.base();
  return base == base_of(5, 0, 3) || base == base_of(5, 2, 0) || base == base_of(5, 2, 1);
}

ResetMethod reset_method(IpVersion mp1) {
  static constexpr uint32_t kMode1[] = {base_of(11, 0, 7), base_of(11, 0, 11), base_of(11, 0, 12), base_of(11, 0, 13)};
  static constexpr uint32_t kMode2[] = {base_of(11, 5, 0), base_of(11, 5, 2), base_of(13, 0, 1),
                                        base_of(13, 0, 3), base_of(13, 0, 5), base_of(13, 0, 8)};
  const uint32_t base = mp1.base();
  for (const uint32_t version : kMode1) {
    if (version == base) return ResetMethod::kMode1;
  }
  for (const uint32_t version : kMode2) {
    if (version == base) return ResetMethod::kMode2;
  }
  return ResetMethod::kBacoOrMode1;
}

const char* reset_method_name(ResetMethod method) {
  switch (method) {
    case ResetMethod::kMode1: return "mode 1";
    case ResetMethod::kMode2: return "mode 2";
    case ResetMethod::kBacoOrMode1: return "BACO or mode 1";
  }
  return "unknown";
}

void clock_counter_words(const ChipInfo& chip, uint32_t smuio_segment1_base, uint32_t* upper, uint32_t* lower) {
  *upper = smuio_segment1_base + chip.clock_counter.upper_offset;
  *lower = smuio_segment1_base + chip.clock_counter.lower_offset;
}

bool firmware_path(const char* file, FixedString<64>* out) {
  if (!file) [[unlikely]] return false;
  out->clear();
  return out->append("amdgpu/") && out->append(file);
}

bool graphics_firmware_name(const ChipInfo& chip, GfxImage image, FixedString<64>* out) {
  static constexpr const char* kSuffix[] = {"_pfp.bin", "_me.bin", "_ce.bin", "_mec.bin", "_mec2.bin", "_rlc.bin"};
  const uint32_t index = static_cast<uint32_t>(image);
  if (index >= 6) [[unlikely]] return false;
  out->clear();
  return out->append("amdgpu/") && out->append(chip.firmware_prefix) && out->append(kSuffix[index]);
}

const char* vcn_firmware(Chip chip, IpVersion vcn) {
  switch (chip) {
    case Chip::kNavi21: return "sienna_cichlid_vcn.bin";
    case Chip::kNavi22: return "navy_flounder_vcn.bin";
    case Chip::kNavi23: return "dimgrey_cavefish_vcn.bin";
    case Chip::kNavi24: return "beige_goby_vcn.bin";
    case Chip::kVanGogh: return "vangogh_vcn.bin";
    case Chip::kRembrandt: return "yellow_carp_vcn.bin";
    case Chip::kRaphael: return "vcn_3_1_2.bin";
    case Chip::kMendocino:
      if (vcn.base() == base_of(3, 1, 2)) return "vcn_3_1_2.bin";
      if (vcn.base() == base_of(3, 1, 1)) return "yellow_carp_vcn.bin";
      return nullptr;
    case Chip::kUnknown: break;
  }
  return nullptr;
}

const char* dmcub_firmware(IpVersion dcn, IpVersion gc) {
  const uint32_t base = dcn.base();
  if (base == base_of(3, 0, 0)) return gc.base() == base_of(10, 3, 0) ? "sienna_cichlid_dmcub.bin" : "navy_flounder_dmcub.bin";
  if (base == base_of(3, 0, 1)) return "vangogh_dmcub.bin";
  if (base == base_of(3, 0, 2)) return "dimgrey_cavefish_dmcub.bin";
  if (base == base_of(3, 0, 3)) return "beige_goby_dmcub.bin";
  if (base == base_of(3, 1, 2) || base == base_of(3, 1, 3)) return "yellow_carp_dmcub.bin";
  if (base == base_of(3, 1, 5)) return "dcn_3_1_5_dmcub.bin";
  if (base == base_of(3, 1, 6)) return "dcn_3_1_6_dmcub.bin";
  return nullptr;
}

uint32_t display_pipes(IpVersion dcn) {
  const uint32_t base = dcn.base();
  if (base == base_of(3, 0, 0)) return 6;
  if (base == base_of(3, 0, 2)) return 5;
  if (base == base_of(3, 0, 3)) return 2;
  if (base == base_of(3, 0, 1) || base == base_of(3, 1, 2) || base == base_of(3, 1, 3) || base == base_of(3, 1, 5) ||
      base == base_of(3, 1, 6)) {
    return 4;
  }
  return 0;
}

bool cleaner_shader_supported(Chip chip, const CpFirmwareVersions& versions) {
  uint32_t me = 0, pfp = 0, mec = 0;
  switch (chip) {
    case Chip::kNavi21: case Chip::kNavi22: case Chip::kNavi23: case Chip::kNavi24: case Chip::kVanGogh: case Chip::kRembrandt:
      me = 64; pfp = 100; mec = 122;
      break;
    case Chip::kRaphael: me = 14; pfp = 17; mec = 24; break;
    case Chip::kMendocino: me = 4; pfp = 9; mec = 12; break;
    case Chip::kUnknown: return false;
  }
  return versions.me >= me && versions.pfp >= pfp && versions.mec >= mec;
}

bool sdma_mgcg_allowed(IpVersion sdma, uint32_t sdma_firmware_version) {
  const uint32_t base = sdma.base();
  if (base == base_of(5, 2, 1)) return sdma_firmware_version >= 70;
  if (base == base_of(5, 2, 3)) return sdma_firmware_version >= 47;
  if (base == base_of(5, 2, 7)) return sdma_firmware_version >= 9;
  return true;
}

bool sdma_ls_allowed(IpVersion sdma, uint32_t sdma_firmware_version) {
  if (sdma.base() == base_of(5, 2, 1)) return sdma_firmware_version >= 70;
  return true;
}

bool predication_32bit_supported(const CpFirmwareVersions& versions) { return versions.me_feature >= 32; }

bool taskmesh_zero_count_safe(Chip chip, uint32_t mec_version) {
  const uint32_t minimum = (chip == Chip::kRaphael || chip == Chip::kMendocino) ? 18 : 100;
  return mec_version >= minimum;
}

bool video_caps(IpVersion vcn, bool instance0_harvested, VideoCaps* out) {
  const uint32_t base = vcn.base();
  if (base == base_of(3, 0, 0)) {
    out->decode = ArrayView<const VideoCap>(kDecode300, instance0_harvested ? kDecode300WithoutAv1 : 8);
    out->encode = ArrayView<const VideoCap>(kEncode300, 2);
    return true;
  }
  if (base == base_of(3, 0, 16) || base == base_of(3, 0, 2)) {
    out->decode = ArrayView<const VideoCap>(kDecode300, 8);
    out->encode = ArrayView<const VideoCap>(kEncode300, 2);
    return true;
  }
  if (base == base_of(3, 0, 33)) {
    out->decode = ArrayView<const VideoCap>(kDecode3033, 3);
    out->encode = ArrayView<const VideoCap>();
    return true;
  }
  if (base == base_of(3, 1, 1) || base == base_of(3, 1, 2)) {
    out->decode = ArrayView<const VideoCap>(kDecode31, 5);
    out->encode = ArrayView<const VideoCap>(kEncode300, 2);
    return true;
  }
  return false;
}

bool has_jpeg(Chip chip) { return chip != Chip::kNavi24 && chip != Chip::kUnknown; }

bool cam_probe_needed(Chip chip) {
  const ChipInfo* info = chip_info(chip);
  return info && !info->apu;
}

bool rb_map_skips_disabled_sa(Chip chip) { return chip == Chip::kNavi21 || chip == Chip::kRembrandt || chip == Chip::kRaphael; }

bool wgp_map_skips_disabled_sa(Chip chip) { return rb_map_skips_disabled_sa(chip) || chip == Chip::kMendocino; }

bool utcl2_harvest_needed(Chip chip) { return chip == Chip::kVanGogh || chip == Chip::kRembrandt; }

bool ngg_passthrough_no_msg(Chip chip) {
  static constexpr Chip kChipsList[] = {Chip::kNavi23, Chip::kNavi24, Chip::kRembrandt, Chip::kRaphael, Chip::kMendocino};
  return one_of(chip, kChipsList, 5);
}

bool vrs_coarse_depth_bug(Chip chip) { return chip == Chip::kNavi21 || chip == Chip::kNavi22 || chip == Chip::kVanGogh; }

bool vrs_ds_export_bug(Chip chip) { return vrs_coarse_depth_bug(chip); }

bool dcc_write_compress_read_bug(Chip chip) { return chip == Chip::kNavi23 || chip == Chip::kVanGogh || chip == Chip::kRembrandt; }

bool sqtt_idle_wait_instead_of_finish(Chip chip, bool rbs_harvested) {
  if (chip == Chip::kNavi23 || chip == Chip::kNavi24 || chip == Chip::kRembrandt) return true;
  return chip == Chip::kVanGogh && rbs_harvested;
}

bool displayable_dcc_allowed(Chip chip, uint32_t cu_count) { return chip != Chip::kUnknown && cu_count > 4; }

uint32_t user_mode_l3_mib_fallback(Chip chip, uint32_t num_tcc) {
  const uint32_t per_tcc = (chip == Chip::kNavi21 || chip == Chip::kNavi22) ? 8 : 4;
  return num_tcc * per_tcc;
}

}  // namespace hardware::amd_navi2x
