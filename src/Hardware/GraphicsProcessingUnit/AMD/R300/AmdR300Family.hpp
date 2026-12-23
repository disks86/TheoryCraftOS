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

// Identification of an R300 to R500 Radeon or an RS4xx-RS7xx chipset core (docs/Hardware/AMD/R300.md sections 1, 3.2, 4, 8 and 17.3):
// the device table (generated from R300.PciIds.md), the groups the rest of the document branches on, the capability table, the bus and
// GART form, the firmware file and the safe-register list. Everything here is a pure function of the device ID and of what the PCI probe
// found; no register is touched, except that the pipe count of R420 and later is decoded from a register value the caller read.
//
// The family enumeration is RadeonKmsCore's (amd_radeon::Family), so that an AmdR300Chip hands the same chip to the shared code.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_r300 {

using amd_radeon::Family;

// Mesa's finer split (R300.md 1.2, 3.2): RV370 apart from RV380, R430/R480/R481 apart from R423, RC410 apart from RS400.
enum class MesaFamily : uint8_t {
  R300, R350, RV350, RV370, RV380, R420, R423, R430, R480, R481, RV410, RS400, RC410, RS480, RS600, RS690, RS740, RV515, R520, RV530,
  RV560, RV570, R580,
};
const char* mesa_family_name(MesaFamily family);

// The groups the document's tables branch on (1.1, 7.2). Rs690 covers the RS740, R520 the R520, RV530, RV560, RV570 and R580 (the "R520
// register set" of 5.3).
enum class Group : uint8_t { R300, R400, Rs400, Rs600, Rs690, Rv515, R520 };
const char* group_name(Group group);

// The GART form in use (4, 9.3-9.5). Agp: no table, the window is the bridge's aperture.
enum class GartKind : uint8_t { Agp, Pci, Pcie, Chipset, Rs600 };
// The bus as the driver runs it (4).
enum class BusType : uint8_t { Pci, Agp, Pcie };
// The command-stream whitelist of the family (17.3).
enum class SafeList : uint8_t { R300, R420, Rs600, Rv515 };
// How the memory controller is reached (6.4).
enum class McSpace : uint8_t { Mmio, R420, Rs400, Rs600, Rs690, Rv515 };
// GPU init of 7.5.
enum class GpuInitVariant : uint8_t { R300, R420Pipes, Rv515, R520, IgpR420 };

// One row of the generated device table.
struct DeviceRecord {
  uint16_t device;
  uint8_t family;    // amd_radeon::Family
  uint8_t mesa;      // MesaFamily
  uint8_t flags;     // kRecordMobility | kRecordIgp
  const char* name;  // product name of xf86-video-ati
};
inline constexpr uint8_t kRecordMobility = 1, kRecordIgp = 2;
inline constexpr uint32_t kDeviceCount = 205;

[[nodiscard]] bool find_device(uint16_t device_id, DeviceRecord* out);
[[nodiscard]] bool device_at(uint32_t index, DeviceRecord* out);

// The capability table of 3.2 (from Mesa's chipset table) and the derived properties below it.
struct Capabilities {
  uint8_t vertex_fpus = 0;          // VAP_CNTL FPU count; 0: no vertex engine
  bool cmask = false;               // CMASK RAM present (guessed by Mesa for R300, R350, RV380 and the R420 group: see the status file)
  uint16_t hiz_ram_dwords = 0;      // hierarchical-Z RAM; 0 absent
  uint16_t zmask_ram_dwords = 0;    // Z-mask RAM per pipe; 0 absent
  uint8_t second_pipe_bit = 1;      // SU_REG_DEST bit selecting the second pipe (3 on R300, R350, RV350, RV380 and RV370)
  bool us_format0 = false;          // only R520 has US_FORMAT0_n
  bool two_z_pipes_possible = false;// RV530 may have 2 Z pipes
  bool zcomp_8x8 = false;           // 8x8 Z compression blocks (RV350 and later)
  bool dxtc_swizzle = false;        // DXTC component order of the R400 and R500 groups (TX_FILTER1 bit 21)
  bool ati2n = false;               // R400 class and later
  bool ati1n = false;               // R500 group
  bool half_float_vertex = false;   // RV350 and later
  uint16_t max_render_dim = 2560;   // 2560 R300 class, 4021 R400 class, 4096 R500 group
  uint8_t texture_units = 16;
};

// What the PCI probe found (4).
struct BusFacts {
  bool agp_capability = false;   // the function lists an AGP capability
  bool pcie_capability = false;  // the function lists a PCI Express capability
  bool agp_requested = false;    // the "agpmode" option asks for AGP (default -1: off)
  bool multifunction = false;    // PCI header-type byte bit 7 (9.1 step 1, R300/R350)
  uint16_t subsystem_vendor = 0; // the card's subsystem IDs (AGP quirks, PowerAgp 7.3; COMBIOS DYN_CLK_1 boards, Combios 3)
  uint16_t subsystem_device = 0;
};

class AmdR300Chip {
 public:
  // The chip for a device ID of the table; false for any other ID.
  [[nodiscard]] static bool identify(uint16_t device_id, const BusFacts& bus, AmdR300Chip* out);
  AmdR300Chip() = default;

  uint16_t device_id() const { return device_; }
  Family family() const { return family_; }
  MesaFamily mesa_family() const { return mesa_; }
  Group group() const { return group_; }
  const char* name() const { return name_; }
  bool mobility() const { return mobility_; }
  bool igp() const { return igp_; }
  bool is(Family f) const { return family_ == f; }
  bool at_least(Family f) const { return family_ >= f; }
  bool before(Family f) const { return family_ < f; }
  const BusFacts& bus_facts() const { return bus_; }

  // The RadeonKmsCore view of the same chip (family, flags with the bus flag as run, device ID).
  const amd_radeon::AmdRadeonChip& radeon() const { return radeon_; }
  const Capabilities& capabilities() const { return caps_; }

  // --- Groups and blocks (1.1, 3.1)
  bool r500_group() const { return group_ == Group::Rv515 || group_ == Group::R520; }
  bool avivo() const { return at_least(Family::RS600); }                  // AVIVO display, AVIVO interrupts (14.2)
  bool legacy_display() const { return !avivo(); }
  bool has_vertex_engine() const { return caps_.vertex_fpus != 0; }
  // The pixel side: RS400/RS480 are R300 class, RS600/RS690/RS740 R400 class (11).
  bool r300_class_pixels() const { return group_ == Group::R300 || group_ == Group::Rs400; }
  bool r400_class_pixels() const { return group_ == Group::R400 || group_ == Group::Rs600 || group_ == Group::Rs690; }
  // Two CRTCs on every chip here (the legacy single-CRTC parts are older).
  uint32_t crtc_count() const { return radeon_.crtc_count(); }
  // SC coordinates carry the 1440 offset on every family before RV515 (11.6, 17.3).
  uint32_t scissor_offset() const { return before(Family::RV515) ? 1440u : 0u; }

  // --- Bus (4)
  BusType bus_type() const { return bus_type_; }
  GartKind gart_kind() const { return gart_; }
  uint32_t dma_address_bits() const { return (bus_type_ == BusType::Pcie || igp_) ? 40u : 32u; }
  // BUS_CNTL bus-master disable bit: 6 on legacy parts, 14 on RS600/RS690/RS740.
  uint32_t bus_master_disable_bit() const { return group_ == Group::Rs600 || group_ == Group::Rs690 ? 1u << 14 : 1u << 6; }
  // Chipset-GART parts must align the GART window to its size (9.2).
  bool chipset_gart() const { return gart_ == GartKind::Chipset; }

  // --- Access (6)
  McSpace mc_space() const;
  // The PCIE index mask (6.3): 0xFF before RV515, 0x7FF from RV515.
  uint32_t pcie_index_mask() const { return before(Family::RV515) ? 0xFFu : 0x7FFu; }
  // MC status register and idle bit (5.3), in the chip's MC space (or MMIO for McSpace::Mmio and the R420 group).
  uint32_t mc_status_register() const;
  uint32_t mc_idle_mask() const;
  bool mc_status_in_mmio() const { return group_ == Group::R300 || group_ == Group::R400 || group_ == Group::Rs400; }

  // --- Start-up (7)
  GpuInitVariant gpu_init_variant() const;
  // Pixel pipes from the device ID (1.3, R300 variant of 7.5).
  uint32_t pipes_from_device_id() const;
  // Pixel pipes from a GB_PIPE_SELECT value (R420 pipes variant of 7.5): bits 13:12 + 1, forced to 1 on 0x5E4C and 0x5E4F.
  uint32_t pipes_from_pipe_select(uint32_t gb_pipe_select) const;
  // Z pipes from an RV530_GB_PIPE_SELECT2 value: 2 when bits 1:0 are 3 on RV530, else 1.
  uint32_t z_pipes_from_pipe_select2(uint32_t value) const;
  // The GB_TILE_CONFIG pipe code (7.5 step 2) for a pipe count; 0 for one, 3 two, 6 three, 7 four.
  static uint32_t tile_pipe_code(uint32_t pipes);
  // The clock force-on of 7.4: the PLL SCLK_CNTL bits to set (legacy) or the three DYN_CNTL registers (RV515 and later, RS6xx/7xx).
  uint32_t sclk_force_bits() const;
  bool uses_dyn_cntl_clock_force() const { return at_least(Family::RS600); }
  // 7.2 step 1 (common register clear) runs on legacy display parts.
  bool needs_common_register_clear() const { return legacy_display(); }
  // 7.2 step 11 / 16: the CP resynchronisation of the R420 group.
  bool needs_cp_resync() const { return group_ == Group::R400; }
  // 7.2 step 12: the HDMI audio block of RS600, RS690, RS740.
  bool has_hdmi_block() const { return group_ == Group::Rs600 || group_ == Group::Rs690; }
  // 14: style and MSI re-arm form.
  bool avivo_interrupts() const { return avivo(); }
  enum class MsiRearm : uint8_t { AicCntl, BusCntl, MsiRearmEn };
  MsiRearm msi_rearm() const;

  // --- Firmware and checker (8, 17.3)
  StringView firmware_name() const;
  SafeList safe_list() const;

  // --- Memory (9)
  // 9.1 step 1: RV350 and later double the aperture with HDP_APER_CNTL; R300 and R350 decide from the header type and the BIOS's bit.
  bool first_generation_host_interface() const { return is(Family::R300) || is(Family::R350); }
  // The MC register set of 9.1 / 9.2 (bus width, FB location).
  bool rv515_register_set() const { return group_ == Group::Rv515; }
  bool r520_register_set() const { return group_ == Group::R520; }

  // --- PVS memory (11.8)
  uint32_t pvs_code_start() const { return 0; }
  uint32_t pvs_constant_start() const { return r500_group() ? 1024u : 512u; }
  uint32_t pvs_clip_plane_start() const { return r500_group() ? 1536u : 1024u; }
  uint32_t pvs_max_instructions() const { return r500_group() ? 1024u : 256u; }
  uint32_t pvs_vector_memory() const { return r500_group() ? 128u : 72u; }

 private:
  uint16_t device_ = 0;
  Family family_ = Family::R300;
  MesaFamily mesa_ = MesaFamily::R300;
  Group group_ = Group::R300;
  const char* name_ = "";
  bool mobility_ = false, igp_ = false;
  BusFacts bus_;
  BusType bus_type_ = BusType::Pci;
  GartKind gart_ = GartKind::Pci;
  Capabilities caps_;
  amd_radeon::AmdRadeonChip radeon_;
};

// The group of a kernel family of this range; false outside R300..R580.
[[nodiscard]] bool group_of(Family family, Group* out);
// The whitelist of 17.3 as generated from R300.SafeRegisters.md: one bit per register (word offset >> 7, bit (offset >> 2) & 31), set
// = must be checked, clear = safe; `limit` the highest offset the bitmap covers (anything above is rejected).
struct SafeBitmap {
  ArrayView<const uint32_t> words;
  uint32_t limit = 0;
  uint32_t safe_count = 0;   // registers the companion lists
};
SafeBitmap safe_bitmap(SafeList list);
// True if a type-0 write to `offset` may be copied without a check: listed, inside the limit, dword aligned.
bool register_is_safe(SafeList list, uint32_t offset);

// The capability row of a Mesa family.
Capabilities capabilities_of(MesaFamily family, Family kernel_family);

}  // namespace hardware::amd_r300
