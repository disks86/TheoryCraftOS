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

// What the GuC, HuC and GSC code needs to know about the GT it runs on (docs/Hardware/Intel/GuCHuC.md 1.2, 16.2). There is no GuC id register:
// the family unit that found the GPU (by PCI id and GMD_ID, in the per-generation documents) fills a UcPlatform and hands it to every part of
// this unit. Everything else (file names, WOPCM size, boot flags, which register carries the MMIO transport, which workaround applies) is
// derived from it here.
//
// IP versions are "version x 100 + release" as xe writes them (12.70 = 1270, 20.04 = 2004). Steppings are (letter << 4) | digit: A0 = 0x00,
// A1 = 0x01, B0 = 0x10, C0 = 0x20; kSteppingUnknown sorts after every real stepping.
//
// Where the two Linux drivers differ (GuCHuC.md 1.3), this unit follows xe on every platform xe drives (graphics IP 12.00 and later) and i915
// below that (Gen9, Gen11, which only i915 drives). The places where that choice changes a value are listed in the status file.
#pragma once
#include <stdint.h>

namespace hardware::intel_uc {

enum class UcPlatformId : uint8_t {
  Skylake,
  Broxton,
  KabyLake,
  CoffeeLake,
  CometLake,
  GeminiLake,
  IceLake,
  ElkhartLake,
  JasperLake,
  TigerLake,
  RocketLake,
  AlderLakeS,
  AlderLakeP,
  AlderLakeN,
  Dg1,
  Dg2,
  Pvc,
  MeteorLake,
  ArrowLake,
  LunarLake,
  Battlemage,
  PantherLake,
  WildcatLake,
  NovaLakeS,
  NovaLakeP,
  CrescentIsland,
};

inline constexpr uint8_t kSteppingA0 = 0x00, kSteppingB0 = 0x10, kSteppingC0 = 0x20, kSteppingUnknown = 0xFF;

struct UcPlatform {
  UcPlatformId platform = UcPlatformId::TigerLake;
  uint16_t graphics_ip = 1200;          // graphics version x 100 + release
  uint16_t media_ip = 1200;             // media version x 100 + release (equal to the graphics IP before Meteor Lake)
  uint8_t graphics_stepping = kSteppingUnknown;
  uint8_t media_stepping = kSteppingUnknown;
  uint16_t pci_device = 0;
  uint8_t pci_revision = 0;
  bool media_gt = false;                // this GT is the standalone media GT (Meteor Lake and later, MMIO base + 0x380000)
  bool discrete = false;
  bool virtual_function = false;        // an SR-IOV virtual function (GuCHuC.SrIov.md)
  bool has_render = true;               // the GT has a render engine
  uint8_t compute_engines = 0;          // compute engines present on this GT
  bool dg2_g11 = false;                 // DG2 sub-platform G11 (Wa_22012727170, Wa_22012727685)
  bool bmg_g21 = false;                 // Battlemage G21 (Wa_14022085890)
  bool psmi_enabled = false;            // the administrator turned on PSMI (Wa_16023683509, Wa_14020001231)
  uint8_t gmd_sub_ip_flag = 0;          // GMD_ID (0xd8c) bits 13:6 of a media GT of media version 35 (GuCHuC.md 7.1 step 6.2)
  uint8_t uc_mocs_index = 0;            // the uncached-for-microcontroller MOCS entry (Xe2+ and PVC: GUC_SHIM_CONTROL.MOCS_INDEX)
};

// --- Generations
constexpr bool uc_is_gen9(const UcPlatform& p) { return p.graphics_ip < 1100; }
constexpr bool uc_is_gen9_lp(const UcPlatform& p) { return p.platform == UcPlatformId::Broxton || p.platform == UcPlatformId::GeminiLake; }
// The platforms only i915 drives; xe's behaviour is followed on all the others.
constexpr bool uc_follows_i915(const UcPlatform& p) { return p.graphics_ip < 1200; }
// A platform with a second ("media") GT and its own GuC (media IP 13.00 and later).
constexpr bool uc_has_standalone_media(const UcPlatform& p) { return p.media_ip >= 1300; }
// The IP version of this GT: graphics on the primary GT, media on the media GT.
constexpr uint16_t uc_gt_ip(const UcPlatform& p) { return p.media_gt ? p.media_ip : p.graphics_ip; }
// Xe2 and later, and PVC (MOCS index in the shim, PVC-style GuC TLB invalidation).
constexpr bool uc_is_xe2_or_pvc(const UcPlatform& p) { return p.graphics_ip >= 2000 || p.platform == UcPlatformId::Pvc; }

// The device identity passed to the GuC at boot (GuCHuC.md 1.2, boot parameter 5).
constexpr uint32_t uc_device_identity(const UcPlatform& p) { return (uint32_t{p.pci_device} << 16) | p.pci_revision; }

// --- Workaround applicability (GuCHuC.md 16.2). A graphics row matches the primary GT, a media row the media GT; on a platform without a
// standalone media GT both match the one GT. Ranges are inclusive, steppings half-open (A0..B0 means A0 up to but not including B0).
bool uc_graphics_in(const UcPlatform& p, uint16_t first, uint16_t last);
bool uc_media_in(const UcPlatform& p, uint16_t first, uint16_t last);
bool uc_graphics_stepping_in(const UcPlatform& p, uint16_t ip, uint8_t first, uint8_t before);
bool uc_media_stepping_in(const UcPlatform& p, uint16_t ip, uint8_t first, uint8_t before);

bool uc_wa_22012773006(const UcPlatform& p);   // POLLCS boot flag
bool uc_wa_14014475959(const UcPlatform& p);   // HOLD_CCS_SWITCHOUT
bool uc_wa_22011391025(const UcPlatform& p);   // DUAL_QUEUE
bool uc_wa_22012727170(const UcPlatform& p);   // CONTEXT_ISOLATION (with 22012727685)
bool uc_wa_18020744125(const UcPlatform& p);   // RCS_REGS_IN_CCS_REGS_LIST
bool uc_wa_14018913170(const UcPlatform& p);   // ENABLE_TSC_CHECK_ON_RC6 (xe rows)
bool uc_wa_16023683509(const UcPlatform& p);   // SAVE_RESTORE_MCFG_REG_AT_MC6
bool uc_wa_14025883347(const UcPlatform& p);   // idle-flow disable before a GuC reset
bool uc_wa_14025515070(const UcPlatform& p);   // indirect ring state gate
bool uc_wa_22016122933(const UcPlatform& p);   // uncached CPU mappings of the media GuC's buffers
bool uc_wa_14018094691(const UcPlatform& p);   // GSC load lock bit (tested on the primary GT's graphics IP)
bool uc_wa_14015076503(const UcPlatform& p);   // GSC engine reset handshake

}  // namespace hardware::intel_uc
