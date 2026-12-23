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

// The Maxwell and Pascal chips as the driver sees them (docs/Hardware/Nvidia/MaxwellPascal.md sections 1.1-1.3, 4, 11.2, 11.6): the chip from
// PMC_BOOT_0, the variant of every block of table 1.3, the engine masks and classes, the GR topology maxima and the per-chip GR constants.
// Every later part of the unit takes its per-chip choices from this description and never compares chipset numbers itself.
//
//   NvMaxwellChip chip;
//   if (!nvmaxwell_describe(bar0.read32(kNvMaxwellPmcBoot0), &chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
//   if (chip.acr == NvMaxwellAcr::Gp102) ...           // SEC2 runs the HS ACR
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

enum class NvMaxwellChipId : uint8_t { Gm107, Gm108, Gm200, Gm204, Gm206, Gm20b, Gp100, Gp102, Gp104, Gp106, Gp107, Gp108, Gp10b };
enum class NvMaxwellFamily : uint8_t { Maxwell1, Maxwell2, Pascal };

// Table 1.3: the variant names are the earliest chip with that programming model.
enum class NvMaxwellMc : uint8_t { Gk20a, Gp100, Gp10b };
enum class NvMaxwellBar : uint8_t { Gm107, Gm20b };            // Gm20b: BAR1 only, instance memory in system memory
enum class NvMaxwellDevinit : uint8_t { Host, Pmu, None };     // Host: GM107 scripts on the host interpreter; Pmu: GM200 PMU devinit
enum class NvMaxwellFb : uint8_t { Gm107, Gm200, Gm20b, Gp100, Gp102, Gp10b };
enum class NvMaxwellLtc : uint8_t { Gm107, Gm200, Gp100, Gp102, Gp10b };
enum class NvMaxwellMmu : uint8_t { Gk104V1, Gm200V1, Gp100V2 };
enum class NvMaxwellFaultBuffer : uint8_t { None, Gp100, Gp10b };
enum class NvMaxwellPrivring : uint8_t { Gk104, Gm200, Gk20a, Gp10b };
enum class NvMaxwellTherm : uint8_t { None, Gm107, Gm200, Gp100 };
enum class NvMaxwellClocks : uint8_t { None, Gk104, Gm20b, Gp10b };
enum class NvMaxwellPmu : uint8_t { Gm107Fuc, Gm200Hs, Gm20bRtos, Gp102HsUnload, Gp10bRtos };
enum class NvMaxwellSec2 : uint8_t { None, Gp102, Gp108 };
enum class NvMaxwellAcr : uint8_t { None, Gm200, Gm20b, Gp102, Gp108, Gp10b };
enum class NvMaxwellFifo : uint8_t { Gm107, Gm200, Gp100 };
enum class NvMaxwellGr : uint8_t { Gm107, Gm200, Gm20b, Gp100, Gp102, Gp104, Gp107, Gp108, Gp10b };
enum class NvMaxwellDisplay : uint8_t { None, Gm107, Gm200, Gp100, Gp102 };
// Section 4: how MSI is re-armed after an interrupt.
enum class NvMaxwellMsiRearm : uint8_t { None, ConfigByte68, ConfigDword704 };

// Engine classes of 1.3.
inline constexpr uint32_t kMaxwellA = 0xb097, kMaxwellB = 0xb197, kPascalA = 0xc097, kPascalB = 0xc197;
inline constexpr uint32_t kMaxwellComputeA = 0xb0c0, kMaxwellComputeB = 0xb1c0, kPascalComputeA = 0xc0c0, kPascalComputeB = 0xc1c0;
inline constexpr uint32_t kFermiTwodA = 0x902d, kKeplerInlineToMemoryB = 0xa140;
inline constexpr uint32_t kKeplerDmaCopyA = 0xa0b5, kMaxwellDmaCopyA = 0xb0b5, kPascalDmaCopyA = 0xc0b5, kPascalDmaCopyB = 0xc1b5;
inline constexpr uint32_t kKeplerChannelGpfifoB = 0xa16f, kMaxwellChannelGpfifoA = 0xb06f, kPascalChannelGpfifoA = 0xc06f;
inline constexpr uint32_t kKeplerChannelGroupA = 0xa06c;
inline constexpr uint32_t kGm107Disp = 0x9470, kGm200Disp = 0x9570, kGp100Disp = 0x9770, kGp102Disp = 0x9870;

// Per-chip GR constants of section 11.2.
struct NvMaxwellGrConstants {
  uint32_t page_pool_bytes = 0;
  uint32_t bundle_cb_bytes = 0;
  uint32_t bundle_min_gpm_fifo_depth = 0;
  uint32_t bundle_token_limit = 0;
  uint32_t attrib_nr_max = 0;
  uint32_t attrib_nr = 0;
  uint32_t alpha_nr_max = 0;
  uint32_t alpha_nr = 0;
  uint32_t gfxp_nr = 0;   // GP102..GP108 only; 0 elsewhere
};

struct NvMaxwellChip {
  uint16_t chipset = 0;    // PMC_BOOT_0 bits 28:20
  uint8_t revision = 0;    // PMC_BOOT_0 bits 7:0
  NvMaxwellChipId id = NvMaxwellChipId::Gm107;
  NvMaxwellFamily family = NvMaxwellFamily::Maxwell1;
  const char* name = "";   // "GM107"
  bool tegra = false;      // GM20B, GP10B: platform devices on the SoC
  uint8_t sm_major = 0, sm_minor = 0;

  NvMaxwellMc mc = NvMaxwellMc::Gk20a;
  NvMaxwellBar bar = NvMaxwellBar::Gm107;
  NvMaxwellDevinit devinit = NvMaxwellDevinit::Host;
  NvMaxwellFb fb = NvMaxwellFb::Gm107;
  NvMaxwellLtc ltc = NvMaxwellLtc::Gm107;
  NvMaxwellMmu mmu = NvMaxwellMmu::Gk104V1;
  NvMaxwellFaultBuffer fault_buffer = NvMaxwellFaultBuffer::None;
  NvMaxwellPrivring privring = NvMaxwellPrivring::Gk104;
  NvMaxwellTherm therm = NvMaxwellTherm::None;
  NvMaxwellClocks clocks = NvMaxwellClocks::None;
  NvMaxwellPmu pmu = NvMaxwellPmu::Gm107Fuc;
  NvMaxwellSec2 sec2 = NvMaxwellSec2::None;
  NvMaxwellAcr acr = NvMaxwellAcr::None;
  NvMaxwellFifo fifo = NvMaxwellFifo::Gm107;
  NvMaxwellGr gr = NvMaxwellGr::Gm107;
  NvMaxwellDisplay display = NvMaxwellDisplay::None;
  NvMaxwellMsiRearm msi_rearm = NvMaxwellMsiRearm::None;

  uint8_t ce_mask = 0;      // copy engines (before the fuses of 7.2 are applied)
  uint8_t nvdec_mask = 0;
  uint8_t nvenc_mask = 0;

  uint32_t class_3d = 0, class_compute = 0, class_2d = kFermiTwodA, class_inline_to_memory = kKeplerInlineToMemoryB;
  uint32_t class_copy[2] = {0, 0};   // newest first; class_copy[1] is 0 when the chip has one copy class
  uint32_t class_channel = 0, class_channel_group = kKeplerChannelGroupA;
  uint32_t class_display_core = 0;   // the display class of table 1.3 (GM107_DISP ...); 0 without a display engine
  bool tsg_required = false;         // GP100 and later: every channel in a channel group

  // GR topology of 1.3: 0 = "read from the register" (0x409604 for GPCs, 0x502608 for TPCs per GPC).
  uint8_t gpc_max = 0, tpc_max = 0;
  uint8_t ppc_per_gpc = 0, sm_per_tpc = 1;
  uint32_t shared_memory_bytes = 0;   // compute shared memory per SM (11.6)
  uint8_t tpc_per_gpc = 0;            // bits per GPC in the TPC mask 0x4041c4 (7.8 step 9); 0 before GM200 (no such register)
  NvMaxwellGrConstants gr_constants;

  bool is_pascal() const { return family == NvMaxwellFamily::Pascal; }
  bool has_display() const { return display != NvMaxwellDisplay::None; }
};

// Chip from PMC_BOOT_0. False for anything that is not a chip of table 1.1 (including all-ones).
[[nodiscard]] bool nvmaxwell_describe(uint32_t boot0, NvMaxwellChip* out);
constexpr uint16_t nvmaxwell_chipset(uint32_t boot0) { return static_cast<uint16_t>((boot0 >> 20) & 0x1ff); }
const char* nvmaxwell_chip_name(NvMaxwellChipId id);

// The crystal strap 0x101000 (1.2): the reference frequency in kHz.
inline constexpr uint32_t kNvMaxwellStrap = 0x101000;
uint32_t nvmaxwell_crystal_khz(uint32_t strap);

// The marketing name of a device ID (PciIds companion): NVIDIA's table by subsystem, then by device, then nouveau's tables. nullptr for an ID
// neither table lists. The chip must still come from PMC_BOOT_0.
const char* nvmaxwell_product_name(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device);
// The die the ID belongs to by envytools/pci.ids (informational: a GTX 1060 exists as GP104 and GP106).
Optional<NvMaxwellChipId> nvmaxwell_expected_chip(uint16_t device);

}  // namespace hardware::nv_maxwell
