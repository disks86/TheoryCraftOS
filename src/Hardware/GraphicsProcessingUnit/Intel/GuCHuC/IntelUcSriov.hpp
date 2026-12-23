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

// What the PF and the VF sides of SR-IOV share (docs/Hardware/Intel/GuCHuC.SrIov.md 1, 1.1, 2, 4.4): the platforms that have it, VF
// detection, the VF ABI versions xe asks for, the registers named in the text of the companion (not in its tables), and the run-time register
// list for a graphics IP. Header only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriovTables.hpp"

namespace hardware::intel_uc {

// --- 1 Model
inline constexpr uint32_t kUcMaxVfs = 63;   // VF numbers 1..63; VFID 0 is the PF itself in the provisioning messages

// xe's `has_sriov` platforms (1).
constexpr bool uc_has_sriov(const UcPlatform& p) {
  switch (p.platform) {
    case UcPlatformId::TigerLake:
    case UcPlatformId::RocketLake:
    case UcPlatformId::AlderLakeS:
    case UcPlatformId::AlderLakeP:
    case UcPlatformId::AlderLakeN:
    case UcPlatformId::LunarLake:
    case UcPlatformId::Battlemage:
    case UcPlatformId::PantherLake:
    case UcPlatformId::NovaLakeS:
    case UcPlatformId::NovaLakeP:
    case UcPlatformId::CrescentIsland:
      return true;
    case UcPlatformId::Dg2:
      // Only ATS-M, the DG2 server part. The document names it but not its PCI ids; 0x56C0/0x56C2 (M150) and 0x56C1 (M75) are the ids
      // Linux lists for it (status file, open gaps).
      return p.pci_device == 0x56C0 || p.pci_device == 0x56C1 || p.pci_device == 0x56C2;
    default:
      return false;
  }
}

// --- 1.1 Detecting a VF
inline constexpr uint32_t kVfCapReg = 0x1901F8;
inline constexpr uint32_t kVfCapBit = 1u << 0;
// Bit 0 reads 1 inside a VF. (xe also uses this register as a posting read after MMIO writes in a VF.)
inline bool uc_detect_vf(driver::IRegisterSpace& gt) { return (gt.read32(kVfCapReg) & kVfCapBit) != 0; }

// --- 2 VF ABI version (VF2GUC_MATCH_VERSION)
struct UcVfAbiVersion {
  uint8_t branch = 0, major = 0, minor = 0, patch = 0;
};
constexpr bool operator==(const UcVfAbiVersion& a, const UcVfAbiVersion& b) {
  return a.branch == b.branch && a.major == b.major && a.minor == b.minor && a.patch == b.patch;
}
// Order without the branch (xe compares major, minor, patch).
constexpr int uc_vf_abi_compare(const UcVfAbiVersion& a, const UcVfAbiVersion& b) {
  const uint32_t x = uint32_t{a.major} << 16 | uint32_t{a.minor} << 8 | a.patch;
  const uint32_t y = uint32_t{b.major} << 16 | uint32_t{b.minor} << 8 | b.patch;
  return x < y ? -1 : (x > y ? 1 : 0);
}
constexpr bool uc_vf_abi_at_least(const UcVfAbiVersion& v, uint8_t major, uint8_t minor, uint8_t patch = 0) {
  return uc_vf_abi_compare(v, UcVfAbiVersion{0, major, minor, patch}) >= 0;
}
// The version xe asks for, which is also the lowest it accepts: 1.1 on Tiger Lake through PVC, 1.2 (which adds the GMD_ID query) later.
constexpr UcVfAbiVersion uc_vf_abi_wanted(const UcPlatform& p) {
  return p.graphics_ip < 1270 ? UcVfAbiVersion{0, 1, 1, 0} : UcVfAbiVersion{0, 1, 2, 0};
}
// MATCH_VERSION dword 1: branch 31:24, major 23:16, minor 15:8, patch 7:0 (zero in the request).
constexpr uint32_t uc_vf_abi_pack(const UcVfAbiVersion& v) {
  return uint32_t{v.branch} << 24 | uint32_t{v.major} << 16 | uint32_t{v.minor} << 8 | v.patch;
}
constexpr UcVfAbiVersion uc_vf_abi_unpack(uint32_t dword) {
  return UcVfAbiVersion{static_cast<uint8_t>(dword >> 24), static_cast<uint8_t>(dword >> 16), static_cast<uint8_t>(dword >> 8),
                        static_cast<uint8_t>(dword)};
}

// The platform has a GMD_ID register (the VF reads its value with the 0x3000 KLV in place of the register: graphics IP 12.70 and later).
constexpr bool uc_has_gmd_id(const UcPlatform& p) { return p.graphics_ip >= 1270; }

// --- 3.2 GGTT alignment of a VF's range: 64 KiB on the discrete parts whose local memory needs 64 KiB pages (DG2/ATS-M and PVC: Linux's
// NEED64K parts; the document does not list them, status file), 4 KiB elsewhere.
constexpr bool uc_needs_64k_ggtt(const UcPlatform& p) { return p.discrete && (p.platform == UcPlatformId::Dg2 || p.platform == UcPlatformId::Pvc); }

// --- 3.4 VIRTUAL_CTRL_REG (graphics IP 12.00): VFs may write their own GGTT entries.
inline constexpr uint32_t kVirtualCtrlReg = 0x10108C;
inline constexpr uint32_t kGuestGttUpdateEn = 1u << 8;

// --- 4.4 Run-time registers. On a standalone media GT, offsets inside the GT's 256 KiB window are reported with the media GT's base added
// (xe's "adjusted" addresses), so that a VF can tell the two GTs' copies apart.
inline constexpr uint32_t kMediaGtGsiOffset = 0x380000;
inline constexpr uint32_t kMediaGtGsiLength = 0x40000;
constexpr uint32_t uc_adjusted_offset(const UcPlatform& p, uint32_t offset) {
  return p.media_gt && offset < kMediaGtGsiLength ? offset + kMediaGtGsiOffset : offset;
}
// The list for the platform's graphics IP, or null where 4.4 has none (the PF then cannot serve VFs).
constexpr const sriov::UcRuntimeList* uc_runtime_list(const UcPlatform& p) {
  for (const sriov::UcRuntimeList& list : sriov::kUcRuntimeLists) {
    if (p.graphics_ip >= list.first_ip && p.graphics_ip <= list.last_ip) return &list;
  }
  return nullptr;
}

// --- 4.2 Relay timing and size
inline constexpr uint64_t kRelayTimeoutUs = 2'500'000;   // a VF (or PF) request waits this long for its reply; BUSY starts a new wait
inline constexpr uint64_t kRelayPollUs = 100;
// The document sets no limit on RETRY answers (xe resends for ever); the unit gives up after this many (status file).
inline constexpr uint32_t kRelayMaxRetries = 50;
// A relay message is at most the CT maximum (255 HXG dwords) minus the three dwords before it in GUC2PF_RELAY_FROM_VF.
inline constexpr uint32_t kRelayMaxDwords = 255 - 3;
// The relay protocol version (4.2): base and latest 1.0.
inline constexpr uint16_t kRelayVersionMajor = 1, kRelayVersionMinor = 0;

}  // namespace hardware::intel_uc
