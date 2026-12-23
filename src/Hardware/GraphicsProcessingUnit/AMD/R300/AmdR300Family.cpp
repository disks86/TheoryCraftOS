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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"

namespace hardware::amd_r300 {
namespace {

constexpr DeviceRecord kDevices[] = {
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300DeviceTable.inc"
};
static_assert(sizeof(kDevices) / sizeof(kDevices[0]) == kDeviceCount);

constexpr const char* kMesaNames[] = {"R300", "R350", "RV350", "RV370", "RV380", "R420", "R423", "R430", "R480", "R481", "RV410", "RS400",
                                      "RC410", "RS480", "RS600", "RS690", "RS740", "RV515", "R520", "RV530", "RV560", "RV570", "R580"};
static_assert(sizeof(kMesaNames) / sizeof(kMesaNames[0]) == static_cast<uint32_t>(MesaFamily::R580) + 1);

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300SafeRegisters.inc"

constexpr const char* kGroupNames[] = {"R300", "R400", "RS400", "RS600", "RS690", "RV515", "R520"};

}  // namespace

const char* mesa_family_name(MesaFamily family) {
  const uint32_t index = static_cast<uint32_t>(family);
  return index < sizeof(kMesaNames) / sizeof(kMesaNames[0]) ? kMesaNames[index] : "unknown";
}

const char* group_name(Group group) {
  const uint32_t index = static_cast<uint32_t>(group);
  return index < sizeof(kGroupNames) / sizeof(kGroupNames[0]) ? kGroupNames[index] : "unknown";
}

bool find_device(uint16_t device_id, DeviceRecord* out) {
  uint32_t low = 0, high = kDeviceCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t here = kDevices[middle].device;
    if (here == device_id) {
      *out = kDevices[middle];
      return true;
    }
    if (here < device_id) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return false;
}

bool device_at(uint32_t index, DeviceRecord* out) {
  if (index >= kDeviceCount) [[unlikely]] return false;
  *out = kDevices[index];
  return true;
}

SafeBitmap safe_bitmap(SafeList list) {
  SafeBitmap bitmap;
  switch (list) {
    case SafeList::R300: bitmap.words = ArrayView<const uint32_t>(kSafeBitmap_r300), bitmap.limit = kSafeLimit_r300, bitmap.safe_count = kSafeCount_r300; break;
    case SafeList::R420: bitmap.words = ArrayView<const uint32_t>(kSafeBitmap_r420), bitmap.limit = kSafeLimit_r420, bitmap.safe_count = kSafeCount_r420; break;
    case SafeList::Rs600: bitmap.words = ArrayView<const uint32_t>(kSafeBitmap_rs600), bitmap.limit = kSafeLimit_rs600, bitmap.safe_count = kSafeCount_rs600; break;
    case SafeList::Rv515: bitmap.words = ArrayView<const uint32_t>(kSafeBitmap_rv515), bitmap.limit = kSafeLimit_rv515, bitmap.safe_count = kSafeCount_rv515; break;
  }
  return bitmap;
}

bool register_is_safe(SafeList list, uint32_t offset) {
  const SafeBitmap bitmap = safe_bitmap(list);
  if ((offset & 3u) != 0 || offset > bitmap.limit) return false;
  const uint32_t index = offset >> 7;
  if (index >= bitmap.words.size()) [[unlikely]] return false;
  return (bitmap.words[index] & (1u << ((offset >> 2) & 31u))) == 0;
}

bool group_of(Family family, Group* out) {
  switch (family) {
    case Family::R300:
    case Family::R350:
    case Family::RV350:
    case Family::RV380: *out = Group::R300; return true;
    case Family::R420:
    case Family::R423:
    case Family::RV410: *out = Group::R400; return true;
    case Family::RS400:
    case Family::RS480: *out = Group::Rs400; return true;
    case Family::RS600: *out = Group::Rs600; return true;
    case Family::RS690:
    case Family::RS740: *out = Group::Rs690; return true;
    case Family::RV515: *out = Group::Rv515; return true;
    case Family::R520:
    case Family::RV530:
    case Family::RV560:
    case Family::RV570:
    case Family::R580: *out = Group::R520; return true;
    default: return false;
  }
}

Capabilities capabilities_of(MesaFamily family, Family kernel) {
  Capabilities caps;
  switch (family) {
    case MesaFamily::R300:
    case MesaFamily::R350: caps.vertex_fpus = 4, caps.cmask = true, caps.hiz_ram_dwords = 10240, caps.zmask_ram_dwords = 4096, caps.second_pipe_bit = 3; break;
    case MesaFamily::RV350:
    case MesaFamily::RV370: caps.vertex_fpus = 2, caps.zmask_ram_dwords = 5120, caps.second_pipe_bit = 3; break;
    case MesaFamily::RV380: caps.vertex_fpus = 2, caps.cmask = true, caps.hiz_ram_dwords = 10240, caps.zmask_ram_dwords = 5120, caps.second_pipe_bit = 3; break;
    case MesaFamily::RS400:
    case MesaFamily::RS600:
    case MesaFamily::RS690:
    case MesaFamily::RS740: break;
    case MesaFamily::RC410:
    case MesaFamily::RS480: caps.zmask_ram_dwords = 5120; break;
    case MesaFamily::R420:
    case MesaFamily::R423:
    case MesaFamily::R430:
    case MesaFamily::R480:
    case MesaFamily::R481:
    case MesaFamily::RV410: caps.vertex_fpus = 6, caps.cmask = true, caps.hiz_ram_dwords = 10240, caps.zmask_ram_dwords = 4096; break;
    case MesaFamily::R520: caps.vertex_fpus = 8, caps.cmask = true, caps.hiz_ram_dwords = 10240, caps.zmask_ram_dwords = 4096, caps.us_format0 = true; break;
    case MesaFamily::RV515: caps.vertex_fpus = 2, caps.cmask = true, caps.hiz_ram_dwords = 10240, caps.zmask_ram_dwords = 4096; break;
    case MesaFamily::RV530:
      caps.vertex_fpus = 5, caps.cmask = true, caps.hiz_ram_dwords = 15360, caps.zmask_ram_dwords = 4096, caps.two_z_pipes_possible = true;
      break;
    case MesaFamily::R580:
    case MesaFamily::RV560:
    case MesaFamily::RV570: caps.vertex_fpus = 8, caps.cmask = true, caps.hiz_ram_dwords = 15360, caps.zmask_ram_dwords = 4096; break;
  }
  // The derived properties below the table: by the kernel family's place in the order and its pixel class.
  Group group = Group::R300;
  (void)group_of(kernel, &group);
  const bool r300_class = group == Group::R300 || group == Group::Rs400;
  const bool r500 = group == Group::Rv515 || group == Group::R520;
  caps.zcomp_8x8 = kernel >= Family::RV350;
  caps.dxtc_swizzle = !r300_class;
  caps.ati2n = !r300_class;
  caps.ati1n = r500;
  caps.half_float_vertex = kernel >= Family::RV350;
  caps.max_render_dim = r500 ? 4096 : r300_class ? 2560 : 4021;
  return caps;
}

bool AmdR300Chip::identify(uint16_t device_id, const BusFacts& bus, AmdR300Chip* out) {
  DeviceRecord record;
  if (!find_device(device_id, &record)) return false;
  AmdR300Chip chip;
  chip.device_ = device_id;
  chip.family_ = static_cast<Family>(record.family);
  chip.mesa_ = static_cast<MesaFamily>(record.mesa);
  if (!group_of(chip.family_, &chip.group_)) [[unlikely]] return false;
  chip.name_ = record.name;
  chip.mobility_ = (record.flags & kRecordMobility) != 0;
  chip.igp_ = (record.flags & kRecordIgp) != 0;
  chip.bus_ = bus;
  chip.caps_ = capabilities_of(chip.mesa_, chip.family_);

  // 4: AGP capability -> AGP (only when asked for; RS400 and later IGPs never), else PCI Express -> PCIE, else PCI. An AGP card run
  // without AGP falls back to the PCIE GART on RV380, RV410, R423 and the R500 group, to the PCI GART otherwise.
  const bool pcie_fallback = chip.is(Family::RV380) || chip.is(Family::RV410) || chip.is(Family::R423) || chip.at_least(Family::RV515);
  if (bus.agp_capability && bus.agp_requested && !chip.igp_) {
    chip.bus_type_ = BusType::Agp;
  } else if (bus.pcie_capability || (bus.agp_capability && pcie_fallback)) {
    chip.bus_type_ = BusType::Pcie;
  } else {
    chip.bus_type_ = BusType::Pci;
  }
  if (chip.is(Family::RS600)) {
    chip.gart_ = GartKind::Rs600;
  } else if (chip.group_ == Group::Rs400 || chip.group_ == Group::Rs690) {
    chip.gart_ = GartKind::Chipset;
  } else if (chip.bus_type_ == BusType::Agp) {
    chip.gart_ = GartKind::Agp;
  } else if (chip.bus_type_ == BusType::Pcie) {
    chip.gart_ = GartKind::Pcie;
  } else {
    chip.gart_ = GartKind::Pci;
  }

  uint32_t flags = 0;
  if (chip.mobility_) flags |= amd_radeon::flag::kMobility;
  if (chip.igp_) flags |= amd_radeon::flag::kIgp;
  if (chip.gart_ == GartKind::Chipset) flags |= amd_radeon::flag::kIgpGart;
  flags |= chip.bus_type_ == BusType::Agp ? amd_radeon::flag::kAgp : chip.bus_type_ == BusType::Pcie ? amd_radeon::flag::kPcie : amd_radeon::flag::kPci;
  chip.radeon_ = amd_radeon::AmdRadeonChip(chip.family_, flags, device_id, bus.subsystem_vendor, bus.subsystem_device);
  *out = chip;
  return true;
}

McSpace AmdR300Chip::mc_space() const {
  switch (group_) {
    case Group::R300: return McSpace::Mmio;
    case Group::R400: return McSpace::R420;
    case Group::Rs400: return McSpace::Rs400;
    case Group::Rs600: return McSpace::Rs600;
    case Group::Rs690: return McSpace::Rs690;
    case Group::Rv515:
    case Group::R520: return McSpace::Rv515;
  }
  return McSpace::Mmio;
}

uint32_t AmdR300Chip::mc_status_register() const {
  // 5.3: MMIO 0x0150 on the R300 group and RS400/RS480 (and the R400 group, whose legacy MC registers are the same MMIO ones: see the
  // status file); MC index 0x08 on the RV515 set, 0x00 on the R520 set and RS600, 0x90 on RS690/RS740.
  switch (group_) {
    case Group::R300:
    case Group::R400:
    case Group::Rs400: return 0x0150;
    case Group::Rv515: return 0x08;
    case Group::R520:
    case Group::Rs600: return 0x00;
    case Group::Rs690: return 0x90;
  }
  return 0x0150;
}

uint32_t AmdR300Chip::mc_idle_mask() const {
  switch (group_) {
    case Group::R300:
    case Group::R400: return 1u << 4;
    case Group::Rs400: return 1u << 2;
    case Group::Rv515: return 1u << 4;
    case Group::R520: return 1u << 1;
    case Group::Rs600: return 1u << 0;
    case Group::Rs690: return 1u << 0;   // MC_SYSTEM_STATUS bit 0, "system idle"
  }
  return 1u << 4;
}

GpuInitVariant AmdR300Chip::gpu_init_variant() const {
  switch (group_) {
    case Group::R300:
    case Group::Rs400: return GpuInitVariant::R300;
    case Group::R400: return GpuInitVariant::R420Pipes;
    case Group::Rv515: return GpuInitVariant::Rv515;
    case Group::R520: return GpuInitVariant::R520;
    case Group::Rs600:
    case Group::Rs690: return GpuInitVariant::IgpR420;
  }
  return GpuInitVariant::R300;
}

uint32_t AmdR300Chip::pipes_from_device_id() const {
  // 1.3: two pipes on R300 except 0x4144, two on R350 except 0x4148, otherwise one.
  if (is(Family::R300)) return device_ == 0x4144 ? 1u : 2u;
  if (is(Family::R350)) return device_ == 0x4148 ? 1u : 2u;
  return 1;
}

uint32_t AmdR300Chip::pipes_from_pipe_select(uint32_t gb_pipe_select) const {
  if (device_ == 0x5E4C || device_ == 0x5E4F) return 1;
  return ((gb_pipe_select >> 12) & 3u) + 1;
}

uint32_t AmdR300Chip::z_pipes_from_pipe_select2(uint32_t value) const { return is(Family::RV530) && (value & 3u) == 3u ? 2u : 1u; }

uint32_t AmdR300Chip::tile_pipe_code(uint32_t pipes) {
  static constexpr uint8_t kCodes[5] = {0, 0, 3, 6, 7};
  return pipes <= 4 ? kCodes[pipes] : 7u;
}

uint32_t AmdR300Chip::sclk_force_bits() const {
  // 7.4, legacy SCLK_CNTL (PLL 0x0D): FORCE_CP bit 16, FORCE_VIP 23, FORCE_VAP 21, FORCE_PX 26, FORCE_TX 27.
  constexpr uint32_t kForceCp = 1u << 16, kForceVip = 1u << 23, kForceVap = 1u << 21, kForcePx = 1u << 26, kForceTx = 1u << 27;
  if (is(Family::RV350) || is(Family::RV380)) return kForceCp | kForceVip | kForceVap;
  if (is(Family::R420)) return kForceCp | kForceVip | kForcePx | kForceTx;
  return kForceCp | kForceVip;   // R300, R350, R423, RV410, RS400, RS480
}

AmdR300Chip::MsiRearm AmdR300Chip::msi_rearm() const {
  if (group_ == Group::Rs400) return MsiRearm::AicCntl;
  if (group_ == Group::Rs600 || group_ == Group::Rs690) return MsiRearm::BusCntl;
  return MsiRearm::MsiRearmEn;
}

StringView AmdR300Chip::firmware_name() const {
  switch (group_) {
    case Group::R300:
    case Group::Rs400: return "radeon/R300_cp.bin";
    case Group::R400: return "radeon/R420_cp.bin";
    case Group::Rs600: return "radeon/RS600_cp.bin";
    case Group::Rs690: return "radeon/RS690_cp.bin";
    case Group::Rv515:
    case Group::R520: return "radeon/R520_cp.bin";
  }
  return "radeon/R300_cp.bin";
}

SafeList AmdR300Chip::safe_list() const {
  switch (group_) {
    case Group::R300:
    case Group::Rs400: return SafeList::R300;
    case Group::R400: return SafeList::R420;
    case Group::Rs600:
    case Group::Rs690: return SafeList::Rs600;
    case Group::Rv515:
    case Group::R520: return SafeList::Rv515;
  }
  return SafeList::R300;
}

}  // namespace hardware::amd_r300
