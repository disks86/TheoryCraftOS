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

// Identification of an Evergreen, Northern Islands or Trinity GPU (docs/Hardware/AMD/EvergreenNorthernIslands.md sections 1, 3.4, 7.3,
// 8.1 and 13.1): the family from the device ID (the table of 1.2, generated into AmdEvergreenTables.hpp), the per-device rules of 1.3,
// the per-chip configuration of `gpu_init` (3.4), the feature predicates of 1.1, the firmware files and their sizes (8.1), the golden
// tables and their order (7.3), and the UVD chip id (13.1).
//
// Pure functions of the device ID: nothing here touches a register. Small and copied freely.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

using amd_radeon::Family;

inline constexpr uint16_t kVendorAti = 0x1002;
inline constexpr uint32_t kFamilyCount = 13;   // Cedar .. Aruba

// 3.4: what `gpu_init` needs to know about a chip. `backends` is the chip total on the Evergreen path and the count per shader engine
// on the Cayman path (Cayman, Aruba), as the document says.
struct ChipConfig {
  uint8_t shader_engines = 0;
  uint8_t max_pipes = 0;
  uint8_t max_tile_pipes = 0;
  uint8_t simds_per_se = 0;
  uint8_t backends = 0;
  uint8_t sx_sets = 0;
  uint8_t hw_contexts = 0;
  uint8_t cf_insts = 0;
  uint8_t tcc_count = 0;            // texture-cache channels on the Cayman path (8 Cayman, 2 Aruba); 0 on Evergreen
  uint16_t gprs = 0;
  uint16_t threads = 0;
  uint16_t gs_threads = 0;
  uint16_t stack_entries = 0;
  uint16_t export_position = 0;
  uint16_t export_smx = 0;
  uint16_t export_colour = 0;
  uint16_t sc_prim_fifo = 0;
  uint16_t sc_hiz_fifo = 0x30;
  uint16_t sc_earlyz_fifo = 0x130;
  uint32_t gb_addr_config = 0;      // the golden GB_ADDR_CONFIG
};

// 8.1: what kind of firmware image.
enum class FirmwareImage : uint8_t { Pfp, Me, Rlc, Mc, Smc };

class AmdEvergreenChip {
 public:
  // The chip of a device ID of 1.2; false for any other ID (including Radeons of other generations).
  [[nodiscard]] static bool identify(uint16_t device_id, AmdEvergreenChip* out);
  AmdEvergreenChip() = default;

  Family family() const { return family_; }
  uint16_t device_id() const { return device_; }
  bool mobility() const { return mobility_; }
  bool igp() const { return igp_; }
  const char* name() const;   // the CHIP_ name in lower case ("cedar")
  // RadeonKmsCore's view of the same chip (the family, the table flags and the bus flag), for the layers of that unit.
  amd_radeon::AmdRadeonChip radeon(bool pcie = true) const;

  // --- 1.1 predicates
  bool is(Family family) const { return family_ == family; }
  bool at_least(Family family) const { return family_ >= family; }
  bool dce41() const { return fusion(); }        // Palm, Sumo, Sumo2 (Aruba is DCE6.1)
  bool dce5() const { return at_least(Family::Barts); }
  bool dce6() const { return at_least(Family::Aruba); }
  bool fusion() const { return is(Family::Palm) || is(Family::Sumo) || is(Family::Sumo2); }   // the Evergreen-path IGPs
  bool btc() const { return is(Family::Barts) || is(Family::Turks) || is(Family::Caicos); }
  bool cayman_path() const { return at_least(Family::Cayman); }
  bool evergreen_discrete() const { return !at_least(Family::Palm); }      // Cedar .. Hemlock
  bool has_vce() const { return is(Family::Aruba); }
  bool has_uvd() const { return true; }
  bool uvd_semaphore_31() const { return cayman_path(); }                  // 13.1: the UVD 3.1 semaphore form
  uint32_t mc_address_bits() const { return cayman_path() ? 40 : 36; }
  bool writeback_always() const { return at_least(Family::Palm); }
  bool has_vertex_cache() const;                                           // not on Cedar, Palm, Sumo, Sumo2, Caicos
  bool has_mc_firmware() const { return dce5() && !igp_; }                 // Barts, Turks, Caicos, Cayman
  bool has_smc_firmware() const { return !igp_; }                          // the discrete chips (DPM through the SMC)
  bool has_second_dma() const { return cayman_path(); }
  uint32_t crtc_count() const;                                             // 1.1: 4, 6, or the default 2 of the DCE4.1 IGPs
  uint32_t afmt_block_count() const { return dce41() ? 2 : 6; }            // Registers companion section 8
  bool devastator() const;                                                 // 1.3: an Aruba with the dvst golden tables
  bool l0s_allowed() const;                                                // 15.5: L0s is broken on Evergreen, Fusion and Aruba

  // --- 3.4 with 1.3 applied
  const ChipConfig& config() const { return config_; }

  // --- 7.3: the golden tables, in the order they are written.
  struct GoldenTables {
    ArrayView<const tables::GoldenEntry> table[3];
    uint32_t count = 0;
  };
  GoldenTables golden_tables() const;

  // --- 8.1: firmware files (relative to the firmware root, "radeon/CEDAR_pfp.bin"); null when the chip has none of that kind.
  const char* firmware_name(FirmwareImage image) const;
  // The size the loader requires: PFP, ME, RLC and MC in dwords; SMC in bytes copied to SRAM (the file is that count rounded up to 4).
  uint32_t firmware_size(FirmwareImage image) const;
  // 8.5: the SMC SRAM size and the vector image (ten dwords for MMIO 0x218..0x23c); empty for chips without an SMC.
  uint32_t smc_sram_bytes() const { return cayman_path() ? 0xC000 : 0x8000; }
  ArrayView<const uint32_t> smc_vectors() const;

  // --- 13.1
  uint32_t uvd_chip_id() const;

 private:
  Family family_ = Family::Cedar;
  uint16_t device_ = 0;
  bool mobility_ = false;
  bool igp_ = false;
  ChipConfig config_;
};

}  // namespace hardware::amd_evergreen
