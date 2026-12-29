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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

constexpr uint32_t kCgDiscrete = cg::kGfxMgcg | cg::kGfxCgcg | cg::kIhCg | cg::kHdpMgcg | cg::kHdpLs | cg::kSdmaMgcg | cg::kSdmaLs | cg::kMcMgcg |
                                 cg::kMcLs | cg::kAthubMgcg | cg::kAthubLs | cg::kVcnMgcg | cg::kJpegMgcg;
constexpr uint32_t kPgVideo = pg::kVcn | pg::kVcnDpg | pg::kJpeg;

constexpr GcInfo kGcNavi10{true, 2, 10, 2, 8, 16, 1024, 32, 32, 1792, 1024, 1, 32, 20, 32, 64, 1, 2};
constexpr GcInfo kGcNavi12{true, 2, 10, 2, 8, 16, 1024, 32, 32, 1792, 1024, 1, 32, 20, 32, 64, 1, 2};
constexpr GcInfo kGcNavi14{true, 1, 12, 2, 8, 8, 1024, 32, 32, 1792, 512, 1, 32, 20, 32, 64, 1, 2};

// Indexed by Chip.
constexpr ChipInfo kChips[] = {
    {Chip::kNavi10, "Navi 10", "navi10", false,
     v(10, 1, 10), v(5, 0, 0), v(2, 0, 0), v(2, 0, 0), v(5, 0, 0), v(5, 0, 0), v(2, 3, 0), v(11, 0, 0), v(11, 0, 0), v(11, 0, 0), v(2, 0, 0),
     v(2, 0, 0),
     0x01, 0x0A, 1024, false, false, false,
     kCgDiscrete | cg::kBifMgcg | cg::kBifLs, kPgVideo | pg::kAthub,
     {6, 6, 6, 6, 6, 7, 6, 6, 6, 1, 16}, 100100, "gfx1010", kGcNavi10},
    {Chip::kNavi14, "Navi 14", "navi14", false,
     v(10, 1, 1), v(5, 0, 2), v(2, 0, 2), v(2, 0, 2), v(5, 0, 2), v(5, 0, 2), v(2, 3, 0), v(11, 0, 5), v(11, 0, 0), v(11, 0, 0), v(2, 0, 2),
     v(2, 0, 0),
     0x14, 0x28, 512, false, true, true,
     kCgDiscrete | cg::kBifMgcg | cg::kBifLs, kPgVideo,
     {5, 5, 5, 5, 5, 6, 5, 5, 5, 1, 16}, 100102, "gfx1012", kGcNavi14},
    {Chip::kNavi12, "Navi 12", "navi12", false,
     v(10, 1, 2), v(5, 0, 5), v(2, 0, 0), v(2, 0, 0), v(5, 0, 0), v(5, 0, 0), v(2, 3, 0), v(11, 0, 9), v(11, 0, 0), v(11, 0, 0), v(2, 0, 2),
     v(2, 0, 0),
     0x0A, 0x14, 1024, false, true, true,
     kCgDiscrete | cg::kGfxMgls | cg::kCpLs | cg::kRlcLs, kPgVideo | pg::kAthub,
     {6, 6, 6, 6, 6, 7, 6, 6, 6, 1, 16}, 100101, "gfx1011", kGcNavi12},
    {Chip::kCyanSkillfish, "Cyan Skillfish", "cyan_skillfish2", true,
     v(10, 1, 3), v(5, 0, 1), v(2, 0, 3), v(2, 0, 3), v(5, 0, 1), v(5, 0, 1), v(2, 1, 1), v(11, 0, 8), v(11, 0, 1), v(11, 0, 8), v(2, 0, 3),
     v(2, 0, 3),
     0x82, 0x86, 1024, true, false, false,
     0, 0,
     {4, 2, 2, 4, 2, 2, 2, 2, 0, 0, 0}, 100103, "gfx1013", GcInfo{}},
};
static_assert(sizeof(kChips) / sizeof(kChips[0]) == 4);

struct DeviceRow {
  uint16_t device;
  Chip chip;
};
constexpr DeviceRow kDevices[] = {
    {0x13DB, Chip::kCyanSkillfish}, {0x13F9, Chip::kCyanSkillfish}, {0x13FA, Chip::kCyanSkillfish}, {0x13FB, Chip::kCyanSkillfish},
    {0x13FC, Chip::kCyanSkillfish}, {0x13FE, Chip::kCyanSkillfish}, {0x143F, Chip::kCyanSkillfish},
    {0x7310, Chip::kNavi10}, {0x7312, Chip::kNavi10}, {0x7318, Chip::kNavi10}, {0x7319, Chip::kNavi10},
    {0x731A, Chip::kNavi10}, {0x731B, Chip::kNavi10}, {0x731E, Chip::kNavi10}, {0x731F, Chip::kNavi10},
    {0x7340, Chip::kNavi14}, {0x7341, Chip::kNavi14}, {0x7347, Chip::kNavi14}, {0x734F, Chip::kNavi14},
    {0x7360, Chip::kNavi12}, {0x7362, Chip::kNavi12},
};

bool is_cyan_skillfish_2(uint16_t device) { return device == 0x13FE || device == 0x143F; }

// Appends `text` to `out`; false when it would not fit (with room for the terminating zero).
bool append(FirmwareName* out, const char* text) {
  for (const char* p = text; *p != 0; ++p) {
    if (out->length + 1 >= sizeof(out->text)) [[unlikely]] return false;
    out->text[out->length++] = *p;
  }
  out->text[out->length] = 0;
  return true;
}

}  // namespace

static_assert(sizeof(kDevices) / sizeof(kDevices[0]) == kPciDeviceCount);

uint16_t pci_device_id(uint32_t index) { return index < kPciDeviceCount ? kDevices[index].device : uint16_t{0}; }

const ChipInfo& chip_info(Chip chip) { return kChips[static_cast<uint8_t>(chip)]; }

const ChipInfo* chip_for_device(uint16_t device) {
  for (const DeviceRow& row : kDevices) {
    if (row.device == device) return &chip_info(row.chip);
  }
  return nullptr;
}

bool has_discovery_table(uint16_t device) {
  const ChipInfo* chip = chip_for_device(device);
  if (chip == nullptr) [[unlikely]] return false;
  return chip->chip != Chip::kCyanSkillfish || is_cyan_skillfish_2(device);
}

bool firmware_through_psp(uint16_t device) { return has_discovery_table(device); }

uint8_t strap_revision(uint32_t strap0, bool virtual_function) {
  const uint8_t revision = static_cast<uint8_t>((strap0 >> 24) & 0xFu);
  return virtual_function ? uint8_t{0} : revision;
}

uint8_t external_revision(const ChipInfo& chip, uint8_t strap_revision) {
  return static_cast<uint8_t>(chip.external_revision_base + (strap_revision & 0xFu));
}

const ChipInfo* chip_for_external_revision(uint8_t external) {
  for (const ChipInfo& chip : kChips) {
    if (external >= chip.external_revision_base && external < chip.external_revision_end) return &chip;
  }
  return nullptr;
}

bool gfxoff_allowed(const ChipInfo& chip, uint8_t pci_revision) {
  switch (chip.chip) {
    case Chip::kNavi10:
      return pci_revision == 0xC2 || pci_revision == 0xC3;
    case Chip::kNavi14:
    case Chip::kNavi12:
      return true;
    case Chip::kCyanSkillfish:
      return false;
  }
  return false;
}

bool uses_wks_firmware(const ChipInfo& chip, uint16_t device, uint8_t pci_revision) {
  if (chip.chip != Chip::kNavi14) return false;
  return !(device == 0x7340 && pci_revision != 0x00);
}

bool needs_gpu_info(const ChipInfo& chip, uint16_t device) {
  if (chip.chip == Chip::kNavi12) return true;
  return chip.chip == Chip::kCyanSkillfish && !is_cyan_skillfish_2(device);
}

bool firmware_name(const ChipInfo& chip, Image image, uint16_t device, uint8_t pci_revision, FirmwareName* out) {
  *out = FirmwareName{};
  const bool discrete = chip.chip != Chip::kCyanSkillfish;
  const char* suffix = nullptr;
  bool cp_image = false;
  switch (image) {
    case Image::kSos: suffix = "sos"; break;
    case Image::kAsd: suffix = "asd"; break;
    case Image::kTa: suffix = "ta"; break;
    case Image::kSmc: suffix = "smc"; break;
    case Image::kVcn: suffix = "vcn"; break;
    case Image::kCap: suffix = "cap"; break;
    case Image::kDmcu: suffix = "dmcu"; break;
    case Image::kGpuInfo: suffix = "gpu_info"; break;
    case Image::kPfp: suffix = "pfp"; cp_image = true; break;
    case Image::kMe: suffix = "me"; cp_image = true; break;
    case Image::kCe: suffix = "ce"; cp_image = true; break;
    case Image::kMec: suffix = "mec"; cp_image = true; break;
    case Image::kMec2: suffix = "mec2"; cp_image = true; break;
    case Image::kRlc: suffix = "rlc"; break;
    case Image::kSdma: suffix = "sdma"; break;
    case Image::kSdma1: suffix = "sdma1"; break;
  }
  if (suffix == nullptr) [[unlikely]] return false;
  switch (image) {
    case Image::kSos: case Image::kAsd: case Image::kTa: case Image::kSmc: case Image::kVcn:
      if (!discrete) return false;   // section 8 names no Cyan Skillfish PSP, SMC or VCN image (and VCN 2.0.3 is not driven)
      break;
    case Image::kCap: case Image::kDmcu:
      if (chip.chip != Chip::kNavi12) return false;
      break;
    default:
      break;
  }
  const char* prefix = chip.family_name;
  if (image == Image::kGpuInfo && chip.chip == Chip::kCyanSkillfish) prefix = "cyan_skillfish";   // the gpu_info name has no "2"
  if (!append(out, "amdgpu/") || !append(out, prefix) || !append(out, "_") || !append(out, suffix)) [[unlikely]] return false;
  if (cp_image && uses_wks_firmware(chip, device, pci_revision) && !append(out, "_wks")) [[unlikely]] return false;
  if (!append(out, ".bin")) [[unlikely]] return false;
  return true;
}

uint32_t peak_gfx_clock_mhz(const ChipInfo& chip, uint8_t pci_revision) {
  switch (chip.chip) {
    case Chip::kNavi10:
      if (pci_revision == 0xF0 || pci_revision == 0xC0) return 1830;   // XTX
      if (pci_revision == 0xF1 || pci_revision == 0xC1) return 1755;   // XT
      return 1625;                                                     // XL
    case Chip::kNavi14:
      if (pci_revision == 0xC7 || pci_revision == 0xF4) return 1670;   // XT
      if (pci_revision == 0xC1 || pci_revision == 0xF2) return 1448;   // XTM
      // XLM, and XTX, which the reference maps to the XLM value (15.6).
      if (pci_revision == 0xC3 || pci_revision == 0xF3 || pci_revision == 0xC5 || pci_revision == 0xF6) return 1181;
      return 1448;                                                     // XL
    case Chip::kNavi12:
      return 1100;
    case Chip::kCyanSkillfish:
      return 0;
  }
  return 0;
}

uint32_t expected_driver_if_version(const ChipInfo& chip) {
  switch (chip.chip) {
    case Chip::kNavi10: return 0x37;
    case Chip::kNavi14: case Chip::kNavi12: return 0x38;
    case Chip::kCyanSkillfish: return 0;
  }
  return 0;
}

}  // namespace hardware::amd_navi1x
