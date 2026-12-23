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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"

namespace hardware::amd_navi3x {
namespace {

using reg::GcHeader;

// 15.3, by GC version.
constexpr uint32_t kCgNavi31 = kCgGfxCgcg | kCgGfxCgls | kCgGfxMgcg | kCgGfxRfgcg | kCgGfxFgcg | kCgGfxPerf | kCgVcnMgcg | kCgJpegMgcg |
                               kCgAthubMgcg | kCgAthubLs | kCgMcMgcg | kCgMcLs | kCgIh | kCgHdpSd;
constexpr uint32_t kCgNavi33 = kCgNavi31 & ~(kCgMcMgcg | kCgMcLs);
constexpr uint32_t kCgNavi32 = kCgGfxCgcg | kCgGfxCgls | kCgGfxRfgcg | kCgGfxMgcg | kCgVcnMgcg | kCgJpegMgcg | kCgHdpSd | kCgAthubMgcg |
                               kCgAthubLs;
constexpr uint32_t kCgPhoenix = kCgGfxCgcg | kCgGfxCgls | kCgGfxMgcg | kCgGfxFgcg | kCgGfxRfgcg | kCgGfxPerf | kCgMcMgcg | kCgMcLs |
                                kCgHdpMgcg | kCgHdpLs | kCgAthubMgcg | kCgAthubLs | kCgIh | kCgBifMgcg | kCgBifLs | kCgVcnMgcg | kCgJpegMgcg;
constexpr uint32_t kCgStrix = kCgGfxCgcg | kCgGfxCgls | kCgGfxMgcg | kCgGfxFgcg | kCgGfxRfgcg | kCgGfxPerf | kCgGfx3dCgcg | kCgGfx3dCgls |
                              kCgMcMgcg | kCgMcLs | kCgHdpLs | kCgHdpDs | kCgHdpSd | kCgAthubMgcg | kCgAthubLs | kCgIh | kCgBifMgcg |
                              kCgBifLs | kCgVcnMgcg | kCgJpegMgcg;
constexpr uint32_t kCg1156 = kCgStrix & ~(kCgVcnMgcg | kCgJpegMgcg);
constexpr uint32_t kPgDiscrete = kPgVcn | kPgVcnDpg | kPgJpeg | kPgAthub | kPgMmhub;
constexpr uint32_t kPgNavi32 = kPgVcn | kPgVcnDpg | kPgJpeg;
constexpr uint32_t kPgPhoenix = kPgGfx | kPgVcn | kPgVcnDpg | kPgJpeg;
constexpr uint32_t kPgStrix = kPgGfx | kPgVcn | kPgVcnDpg | kPgJpeg | kPgJpegDpg;

// Section 1.1 and 3. Discrete: 2 gfx pipes x 2 queues, 4 compute pipes x 4 queues; APUs: 1 x 1 and 4 x 8; MES 2 pipes.
constexpr ChipInfo kChips[kChipCount] = {
    {ip_version(11, 0, 0), Chip::kNavi31, "NAVI31", Level::kGfx11, false, 145, 145, 1100, 110000, GcHeader::Gc1100, 768, true, 2, 2, 4, 4, 2, kCgNavi31, kPgDiscrete},
    {ip_version(11, 0, 1), Chip::kPhoenix1, "PHOENIX", Level::kGfx11, true, 148, 148, 1103, 110003, GcHeader::Gc1100, 512, false, 1, 1, 4, 8, 2, kCgPhoenix, kPgPhoenix},
    {ip_version(11, 0, 2), Chip::kNavi33, "NAVI33", Level::kGfx11, false, 145, 145, 1102, 110002, GcHeader::Gc1100, 512, false, 2, 2, 4, 4, 2, kCgNavi33, kPgDiscrete},
    {ip_version(11, 0, 3), Chip::kNavi32, "NAVI32", Level::kGfx11, false, 145, 145, 1101, 110001, GcHeader::Gc1103, 768, true, 2, 2, 4, 4, 2, kCgNavi32, kPgNavi32},
    {ip_version(11, 0, 4), Chip::kPhoenix2, "PHOENIX2", Level::kGfx11, true, 148, 148, 1103, 110003, GcHeader::Gc1100, 512, false, 1, 1, 4, 8, 2, kCgPhoenix, kPgPhoenix},
    {ip_version(11, 5, 0), Chip::kStrixPoint, "STRIX1", Level::kGfx11_5, true, 150, 150, 1150, 110500, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgStrix},
    {ip_version(11, 5, 1), Chip::kStrixHalo, "STRIX_HALO", Level::kGfx11_5, true, 150, 150, 1151, 110501, GcHeader::Gc1150, 768, true, 1, 1, 4, 8, 2, kCgStrix, kPgPhoenix},
    {ip_version(11, 5, 2), Chip::kKrackan, "KRACKAN1", Level::kGfx11_5, true, 150, 150, 1152, 110502, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgStrix},
    {ip_version(11, 5, 3), Chip::kGfx1153, "GFX1153", Level::kGfx11_5, true, 150, 150, 1153, 110503, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgStrix},
    // GC 11.5.4: Mesa has no range for it and compiles for gfx1150; the compute driver reports 11.5.4; the display core is told 154.
    {ip_version(11, 5, 4), Chip::kGc1154, "GC_11_5_4", Level::kGfx11_5, true, 150, 154, 1150, 110504, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgStrix},
    {ip_version(11, 5, 6), Chip::kGfx1156, "GFX1156", Level::kGfx11_5, true, 150, 150, 1153, 110504, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCg1156, kPgGfx},
    {ip_version(11, 7, 0), Chip::kGfx1170, "GFX1170", Level::kGfx11_7, true, 154, 154, 1170, 110700, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgPhoenix},
    {ip_version(11, 7, 1), Chip::kGfx1171, "GFX1171", Level::kGfx11_7, true, 154, 154, 1171, 110701, GcHeader::Gc1150, 512, false, 1, 1, 4, 8, 2, kCgStrix, kPgPhoenix},
};
static_assert(sizeof(kChips) / sizeof(kChips[0]) == kChipCount);

// The offset added to the silicon revision, per chip (1.1; GC 11.5.0 is handled in external_revision()).
constexpr uint8_t kRevisionOffset[kChipCount] = {0x01, 0x01, 0x10, 0x20, 0x80, 0x01, 0xC1, 0x40, 0x50, 0x01, 0xD0, 0x0F, 0x40};

// Mesa's ranges per family (1.1), first match wins; ranges do not overlap inside a family.
struct MesaRange {
  uint8_t family, first, last;
  Chip chip;
  bool hawk_point;
};
constexpr MesaRange kMesaRanges[] = {
    {145, 0x01, 0x0F, Chip::kNavi31, false},     {145, 0x10, 0x1F, Chip::kNavi33, false},    {145, 0x20, 0xFE, Chip::kNavi32, false},
    {148, 0x01, 0x7F, Chip::kPhoenix1, false},   {148, 0x80, 0xBF, Chip::kPhoenix2, false},  {148, 0xC0, 0xEF, Chip::kPhoenix1, true},
    {148, 0xF0, 0xFE, Chip::kPhoenix2, true},    {150, 0x01, 0x3F, Chip::kStrixPoint, false}, {150, 0x40, 0x4F, Chip::kKrackan, false},
    {150, 0x50, 0xBF, Chip::kGfx1153, false},    {150, 0xC0, 0xCF, Chip::kStrixHalo, false}, {150, 0xD0, 0xFE, Chip::kGfx1156, false},
    {154, 0x01, 0x3F, Chip::kGfx1170, false},    {154, 0x40, 0x7F, Chip::kGfx1171, false},
};

}  // namespace

const ChipInfo* chip_info(IpVersion gc) {
  const uint32_t wanted = gc.base();
  for (const ChipInfo& chip : kChips) {
    if (chip.gc == wanted) return &chip;
  }
  return nullptr;
}

const ChipInfo& chip_info(Chip chip) { return kChips[static_cast<uint32_t>(chip) % kChipCount]; }

const char* chip_name(Chip chip) { return static_cast<uint32_t>(chip) < kChipCount ? kChips[static_cast<uint32_t>(chip)].name : "unknown"; }

bool external_revision(const ChipInfo& chip, uint32_t silicon_revision, uint8_t* out) {
  if (silicon_revision > 0xF) [[unlikely]] return false;
  uint32_t offset = kRevisionOffset[static_cast<uint32_t>(chip.chip) % kChipCount];
  if (chip.chip == Chip::kStrixPoint) offset = silicon_revision == 0 ? 0x01 : 0x10;
  *out = static_cast<uint8_t>(silicon_revision + offset);
  return true;
}

bool mesa_identify(uint8_t family, uint8_t external_rev, MesaIdentity* out) {
  for (const MesaRange& range : kMesaRanges) {
    if (range.family == family && external_rev >= range.first && external_rev <= range.last) {
      *out = MesaIdentity{range.chip, range.hawk_point};
      return true;
    }
  }
  return false;
}

DcnModel dcn_model(uint8_t display_family, uint8_t external_rev) {
  switch (display_family) {
    case 145: return external_rev >= 0x10 && external_rev <= 0x1F ? DcnModel::kDcn321 : DcnModel::kDcn32;
    case 148: return DcnModel::kDcn314;
    case 150:
      if (external_rev >= 0xC0 && external_rev <= 0xCF) return DcnModel::kDcn351;
      if (external_rev >= 0x50 && external_rev <= 0xBF) return DcnModel::kDcn36;
      if (external_rev >= 0xD0 && external_rev <= 0xDF) return DcnModel::kDcn42B;
      return DcnModel::kDcn35;
    case 154: return DcnModel::kDcn42;
    default: return DcnModel::kUnknown;
  }
}

const char* dcn_model_name(DcnModel model) {
  switch (model) {
    case DcnModel::kDcn314: return "DCN 3.1.4";
    case DcnModel::kDcn32: return "DCN 3.2";
    case DcnModel::kDcn321: return "DCN 3.2.1";
    case DcnModel::kDcn35: return "DCN 3.5";
    case DcnModel::kDcn351: return "DCN 3.5.1";
    case DcnModel::kDcn36: return "DCN 3.6";
    case DcnModel::kDcn42: return "DCN 4.2";
    case DcnModel::kDcn42B: return "DCN 4.2B";
    case DcnModel::kUnknown: break;
  }
  return "unknown";
}

NbioModel nbio_model(IpVersion nbio) {
  if (nbio.major == 4 && nbio.minor == 3) return NbioModel::kNbio43;
  if (nbio.major == 7 && nbio.minor == 7) return NbioModel::kNbio77;
  if (nbio.major == 7 && nbio.minor == 11) {
    if (nbio.revision <= 3) return NbioModel::kNbio711;
    if (nbio.revision == 4) return NbioModel::kNbif631;
    if (nbio.revision == 5) return NbioModel::kNbio7115;
  }
  return NbioModel::kUnknown;
}

const char* nbio_model_name(NbioModel model) {
  switch (model) {
    case NbioModel::kNbio43: return "NBIO 4.3";
    case NbioModel::kNbio77: return "NBIO 7.7";
    case NbioModel::kNbio711: return "NBIO 7.11";
    case NbioModel::kNbif631: return "NBIO 7.11.4 (NBIF 6.3.1)";
    case NbioModel::kNbio7115: return "NBIO 7.11.5";
    case NbioModel::kUnknown: break;
  }
  return "unknown";
}

bool strap_location(NbioModel model, StrapLocation* out) {
  switch (model) {
    case NbioModel::kNbio43: *out = {2, 0x16, "RCC_STRAP0_RCC_DEV0_EPF0_STRAP0"}; return true;
    case NbioModel::kNbio77: *out = {2, 0x15, "RCC_STRAP0_RCC_DEV0_EPF0_STRAP0"}; return true;
    case NbioModel::kNbio711: *out = {2, 0x15, "RCC_STRAP1_RCC_DEV0_EPF0_STRAP0"}; return true;
    case NbioModel::kNbif631: *out = {2, 0x21, "RCC_STRAP0_RCC_DEV0_EPF0_STRAP0"}; return true;
    case NbioModel::kNbio7115: *out = {2, 0x21, "RCC_STRAP1_RCC_DEV0_EPF0_STRAP0"}; return true;
    case NbioModel::kUnknown: break;
  }
  return false;
}

IndirectPair indirect_pair(NbioModel model) {
  switch (model) {
    case NbioModel::kNbio77: return IndirectPair::kPcieIndex2Bx0;
    case NbioModel::kNbio711: return IndirectPair::kPcieIndex2Bx1;
    case NbioModel::kNbif631: return IndirectPair::kPcieIndexBx0;
    case NbioModel::kNbio7115: return IndirectPair::kRsmuPf1;
    case NbioModel::kNbio43:
    case NbioModel::kUnknown: break;
  }
  return IndirectPair::kRsmuPf0;
}

const char* indirect_pair_name(IndirectPair pair) {
  switch (pair) {
    case IndirectPair::kRsmuPf0: return "BIF_BX_PF0_RSMU_INDEX/DATA";
    case IndirectPair::kPcieIndex2Bx0: return "BIF_BX0_PCIE_INDEX2/DATA2";
    case IndirectPair::kPcieIndex2Bx1: return "BIF_BX1_PCIE_INDEX2/DATA2";
    case IndirectPair::kPcieIndexBx0: return "BIF_BX0_PCIE_INDEX/DATA";
    case IndirectPair::kRsmuPf1: return "BIF_BX_PF1_RSMU_INDEX/DATA";
  }
  return "unknown";
}

bool uses_s2a_routing(NbioModel model) {
  return model == NbioModel::kNbio43 || model == NbioModel::kNbif631 || model == NbioModel::kNbio7115;
}

uint32_t ih_doorbell_range_size(NbioModel model) { return model == NbioModel::kNbio43 || model == NbioModel::kNbif631 ? 8 : 2; }

ResetMethod default_reset_method(IpVersion mp1, bool baco_supported) {
  const uint32_t v = mp1.base();
  if (v == ip_version(13, 0, 0) || v == ip_version(13, 0, 7) || v == ip_version(13, 0, 10)) return ResetMethod::kMode1;
  constexpr uint32_t kMode2Versions[] = {ip_version(13, 0, 4), ip_version(13, 0, 11), ip_version(14, 0, 0), ip_version(14, 0, 1),
                                         ip_version(14, 0, 4), ip_version(14, 0, 5), ip_version(15, 0, 0), ip_version(15, 0, 5),
                                         ip_version(15, 0, 9)};
  for (const uint32_t mode2 : kMode2Versions) {
    if (v == mode2) return ResetMethod::kMode2;
  }
  return baco_supported ? ResetMethod::kBaco : ResetMethod::kMode1;
}

}  // namespace hardware::amd_navi3x
