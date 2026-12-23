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

// Identification of a Navi 4x (GC 12.0.x) device and the facts that follow from it (docs/Hardware/AMD/Navi4x.md sections 1, 3, 8.1, 17):
// the chip from the GC version of the IP discovery table, the external revision, the marketing name, the kicker-firmware rule, the
// firmware file names of every engine, and the minimum firmware versions of the optional features.
//
// The chip is never taken from the PCI device id: the kernel matches every AMD display function and identifies it through IP discovery;
// the device ids only name the product.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_navi4x {

using amd_core::IpVersion;

enum class Chip : uint8_t { kNavi44, kNavi48 };

// Section 1: GC 12.0.0 is Navi 44, GC 12.0.1 is Navi 48. Anything else (GC 12.1.0 included) is not one of these two chips.
[[nodiscard]] Optional<Chip> chip_for_gc(IpVersion gc);
const char* chip_name(Chip chip);   // "Navi 44", "Navi 48"

// The external revision user space sees: silicon revision + 0x40 (Navi 44) or + 0x50 (Navi 48), in 8 bits.
uint8_t external_revision(Chip chip, uint8_t silicon_revision);
// How user space tells the chips apart: 0x40..0x4F Navi 44, 0x50..0xFE Navi 48; nothing otherwise.
[[nodiscard]] Optional<Chip> chip_for_external_revision(uint8_t external);
// The silicon revision is STRAP_ATI_REV_ID_DEV0_F0 of RCC_STRAP0_RCC_DEV0_EPF0_STRAP0 (NBIF).
uint8_t silicon_revision_from_strap(uint32_t rcc_dev0_epf0_strap0);

// Section 1: the marketing name of (device id, PCI revision), or "AMD Unknown" as Mesa reports a pair the table lacks. `chip` is set
// to the chip the table names when the pair is known.
const char* product_name(uint16_t device, uint8_t pci_revision, Chip* chip = nullptr);

// Section 3: sizes the kernel fixes for GC 12.0.x.
struct GcLimits {
  uint32_t gfx_me = 1, gfx_pipes_used = 1, gfx_queues_per_pipe = 8, kernel_gfx_rings = 1;
  uint32_t mec = 1, mec_pipes = 2, mec_queues_per_pipe = 4;
  uint32_t hw_contexts = 8;                 // CP_MAX_CONTEXT is written with hw_contexts - 1
  uint32_t vmids = 16;
  uint32_t eop_bytes = 2048;                // per compute and MES queue
  uint32_t va_bits = 48;
  uint32_t dma_bits = 44;
  uint32_t sc_prim_fifo_front = 0x20, sc_prim_fifo_back = 0x100, sc_hiz_tile_fifo = 0, sc_earlyz_tile_fifo = 0x4C0;
};
inline constexpr GcLimits kGcLimits{};
// Kernel compute rings: min(requested, mec_pipes * queues / 2).
uint32_t kernel_compute_rings(uint32_t requested);

// --- Firmware (8.1)

enum class Image : uint8_t {
  kPfp, kMe, kMec, kRlc, kImu, kToc, kMes, kMes1, kUniMes,   // graphics core
  kSdma,                                                      // both engines
  kPspSos, kPspTa, kPspToc,                                   // MP0 (kPspToc only on 14.0.5)
  kSmu,                                                       // MP1
  kVcn, kDmcub,
};

using amd_core::FirmwareName;   // FixedString<64>

// What the names depend on: the IP versions from discovery and the PCI function (for the kicker rule).
struct FirmwareTarget {
  Chip chip = Chip::kNavi48;
  IpVersion sdma;   // 7.0.0 or 7.0.1
  IpVersion mp0;    // 14.0.2, 14.0.3 or 14.0.5
  IpVersion mp1;    // 14.0.2 or 14.0.3
  IpVersion vcn;    // 5.0.0
  IpVersion dcn;    // 4.0.1
  uint16_t device = 0;
  uint8_t pci_revision = 0;
};

// 8.1 "Kicker images": the fixed (device, revision) list. Includes the Navi 31 board 0x744B/0x00 of the list, which never reaches this unit.
bool kicker_board(uint16_t device, uint8_t pci_revision);
// The file name of `image` (without the signing-variant suffix, which amd_core::firmware_name_with_variant adds). False when the image does
// not exist for this target: a version with no file (an SDMA, MP or VCN version other than those of 8.1), kPspToc on MP0 other than 14.0.5,
// kPspSos on 14.0.5 (it uses the TOC image instead).
[[nodiscard]] bool firmware_name(const FirmwareTarget& target, Image image, FirmwareName* out);
// Whether the image is loaded at all: a virtual function never loads an RLC image; the TOC only for RLC backdoor autoload; the separate MES
// images without unified MES, the unified image with it.
bool image_needed(Image image, bool virtual_function, bool backdoor_autoload, bool unified_mes);

// 8.1 "Minimum firmware versions for optional features". `mes` is the scheduler version word: its low 12 bits are compared.
struct FirmwareVersions {
  uint32_t me = 0, pfp = 0, mec = 0, mes = 0, sdma = 0;
  bool unified_mes = false;
  bool virtual_function = false;
};
struct FeatureGates {
  bool user_queues_gfx_compute = false;   // ME >= 3090, PFP >= 3190, MEC >= 3450, MES >= 147
  bool user_queues_sdma = false;          // SDMA >= 7966358
  bool cleaner_shader = false;            // ME >= 2480, PFP >= 2530, MEC >= 2680, MES >= 100
  bool kernel_queue_reset = false;        // ME >= 2660, MEC >= 2920, not a VF
  bool mes_queue_reset = false;           // MES >= 0x8D
  bool suspend_all_gangs = true;          // always on GC 12
  bool mes_pasid_tlb_flush = false;       // unified MES and MES >= 0x84
  bool remove_queue_after_reset = false;  // MES >= 0x5A
  bool db_summarizer_timeout = false;     // PFP >= 2680 (UPDATE_DB_SUMMARIZER_TIMEOUT)
  bool set_hw_rsrc_1 = false;             // MES >= 0x4B on the scheduler pipe (7.4 step 3)
  uint32_t oversubscription_timer = 0;    // 50, or 0 for MES below 0x8B (7.4)
};
FeatureGates feature_gates(const FirmwareVersions& versions);
inline uint32_t mes_version_low(uint32_t mes) { return mes & 0xFFFu; }

}  // namespace hardware::amd_navi4x
