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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"

namespace hardware::amd_navi4x {
namespace {

struct Product {
  uint16_t device;
  uint8_t revision;
  Chip chip;
  const char* name;
};
// Section 1, the libdrm marketing-name table.
constexpr Product kProducts[] = {
    {0x7550, 0xC0, Chip::kNavi48, "Radeon RX 9070 XT"},
    {0x7550, 0xC2, Chip::kNavi48, "Radeon RX 9070 GRE"},
    {0x7550, 0xC3, Chip::kNavi48, "Radeon RX 9070"},
    {0x7551, 0xC0, Chip::kNavi48, "Radeon AI PRO R9700"},
    {0x7551, 0xC1, Chip::kNavi48, "Radeon AI PRO R9700S"},
    {0x7551, 0xC8, Chip::kNavi48, "Radeon AI PRO R9600D"},
    {0x7590, 0xC0, Chip::kNavi44, "Radeon RX 9060 XT"},
    {0x7590, 0xC1, Chip::kNavi44, "Radeon RX 9060 XT LP"},
    {0x7590, 0xC7, Chip::kNavi44, "Radeon RX 9060"},
    {0x7590, 0xCF, Chip::kNavi44, "Radeon RX 9050"},
    {0x7590, 0xDF, Chip::kNavi44, "Radeon RX 9050 4GB"},
};

struct KickerBoard {
  uint16_t device;
  uint8_t revision;
};
constexpr KickerBoard kKickerBoards[] = {{0x7551, 0xC8}, {0x744B, 0x00}};

bool is(IpVersion version, uint32_t major, uint32_t minor, uint32_t revision) {
  return version.base() == amd_core::ip_version(major, minor, revision);
}

// "<prefix><major>_<minor>_<revision>"
[[nodiscard]] bool append_version(FirmwareName& out, IpVersion version) {
  return out.append_uint(version.major) && out.append("_") && out.append_uint(version.minor) && out.append("_") &&
         out.append_uint(version.revision);
}

}  // namespace

Optional<Chip> chip_for_gc(IpVersion gc) {
  if (is(gc, 12, 0, 0)) return Chip::kNavi44;
  if (is(gc, 12, 0, 1)) return Chip::kNavi48;
  return Optional<Chip>();
}

const char* chip_name(Chip chip) { return chip == Chip::kNavi44 ? "Navi 44" : "Navi 48"; }

uint8_t external_revision(Chip chip, uint8_t silicon_revision) {
  const uint8_t offset = chip == Chip::kNavi44 ? 0x40 : 0x50;
  return static_cast<uint8_t>(silicon_revision + offset);
}

Optional<Chip> chip_for_external_revision(uint8_t external) {
  if (uint32_t(external - 0x40u) < 0x10u) return Chip::kNavi44;
  if (uint32_t(external - 0x50u) < 0xAFu) return Chip::kNavi48;   // 0x50..0xFE
  return Optional<Chip>();
}

uint8_t silicon_revision_from_strap(uint32_t strap0) { return static_cast<uint8_t>((strap0 >> 24) & 0xF); }

const char* product_name(uint16_t device, uint8_t pci_revision, Chip* chip) {
  for (const Product& product : kProducts) {
    if (product.device == device && product.revision == pci_revision) {
      if (chip) *chip = product.chip;
      return product.name;
    }
  }
  return "AMD Unknown";
}

uint32_t kernel_compute_rings(uint32_t requested) {
  const uint32_t limit = kGcLimits.mec_pipes * kGcLimits.mec_queues_per_pipe / 2;
  return requested < limit ? requested : limit;
}

bool kicker_board(uint16_t device, uint8_t pci_revision) {
  for (const KickerBoard& board : kKickerBoards) {
    if (board.device == device && board.revision == pci_revision) return true;
  }
  return false;
}

bool firmware_name(const FirmwareTarget& target, Image image, FirmwareName* out) {
  FirmwareName name;
  const bool kicker = kicker_board(target.device, target.pci_revision);
  const char* gc = target.chip == Chip::kNavi44 ? "amdgpu/gc_12_0_0_" : "amdgpu/gc_12_0_1_";
  bool ok = true;
  switch (image) {
    case Image::kPfp: ok = name.assign(gc) && name.append("pfp"); break;
    case Image::kMe: ok = name.assign(gc) && name.append("me"); break;
    case Image::kMec: ok = name.assign(gc) && name.append("mec"); break;
    case Image::kRlc: ok = name.assign(gc) && name.append(kicker ? "rlc_kicker" : "rlc"); break;
    case Image::kImu: ok = name.assign(gc) && name.append(kicker ? "imu_kicker" : "imu"); break;
    case Image::kToc: ok = name.assign(gc) && name.append("toc"); break;
    case Image::kMes: ok = name.assign(gc) && name.append("mes"); break;
    case Image::kMes1: ok = name.assign(gc) && name.append("mes1"); break;
    case Image::kUniMes: ok = name.assign(gc) && name.append("uni_mes"); break;
    case Image::kSdma:
      if (!is(target.sdma, 7, 0, 0) && !is(target.sdma, 7, 0, 1)) [[unlikely]] return false;
      ok = name.assign("amdgpu/sdma_") && append_version(name, target.sdma);
      break;
    case Image::kPspSos:
    case Image::kPspTa:
    case Image::kPspToc: {
      const bool v5 = is(target.mp0, 14, 0, 5);
      if (!v5 && !is(target.mp0, 14, 0, 2) && !is(target.mp0, 14, 0, 3)) [[unlikely]] return false;
      if ((image == Image::kPspToc) != v5 && image != Image::kPspTa) [[unlikely]] return false;
      const char* part = image == Image::kPspSos ? "_sos" : image == Image::kPspTa ? "_ta" : "_toc";
      ok = name.assign("amdgpu/psp_") && append_version(name, target.mp0) && name.append(part);
      // The kicker list names 14.0.3 images only (8.1); linux-firmware has no other kicker PSP files.
      if (ok && kicker && image != Image::kPspToc && is(target.mp0, 14, 0, 3)) ok = name.append("_kicker");
      break;
    }
    case Image::kSmu:
      if (!is(target.mp1, 14, 0, 2) && !is(target.mp1, 14, 0, 3)) [[unlikely]] return false;
      ok = name.assign("amdgpu/smu_") && append_version(name, target.mp1);
      if (ok && kicker && is(target.mp1, 14, 0, 3)) ok = name.append("_kicker");
      break;
    case Image::kVcn:
      if (!is(target.vcn, 5, 0, 0)) [[unlikely]] return false;
      ok = name.assign("amdgpu/vcn_5_0_0");
      break;
    case Image::kDmcub:
      if (!is(target.dcn, 4, 0, 1)) [[unlikely]] return false;
      ok = name.assign("amdgpu/dcn_4_0_1_dmcub");
      break;
  }
  if (!ok || !name.append(".bin")) [[unlikely]] return false;
  *out = name;
  return true;
}

bool image_needed(Image image, bool virtual_function, bool backdoor_autoload, bool unified_mes) {
  switch (image) {
    case Image::kRlc: return !virtual_function;
    case Image::kToc: return backdoor_autoload;
    case Image::kMes:
    case Image::kMes1: return !unified_mes;
    case Image::kUniMes: return unified_mes;
    default: return true;
  }
}

FeatureGates feature_gates(const FirmwareVersions& v) {
  FeatureGates g;
  const uint32_t mes = mes_version_low(v.mes);
  g.user_queues_gfx_compute = v.me >= 3090 && v.pfp >= 3190 && v.mec >= 3450 && mes >= 147;
  g.user_queues_sdma = v.sdma >= 7966358;
  g.cleaner_shader = v.me >= 2480 && v.pfp >= 2530 && v.mec >= 2680 && mes >= 100;
  g.kernel_queue_reset = v.me >= 2660 && v.mec >= 2920 && !v.virtual_function;
  g.mes_queue_reset = mes >= 0x8D;
  g.suspend_all_gangs = true;
  g.mes_pasid_tlb_flush = v.unified_mes && mes >= 0x84;
  g.remove_queue_after_reset = mes >= 0x5A;
  g.db_summarizer_timeout = v.pfp >= 2680;
  g.set_hw_rsrc_1 = mes >= 0x4B;
  g.oversubscription_timer = mes >= 0x8B ? 50 : 0;
  return g;
}

}  // namespace hardware::amd_navi4x
