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

// The memory the GPU has, as the BIOS describes it (docs/Hardware/AMD/AtomBios.md 9.2 memory type and width, 9.3 ECC, 9.4 APU UMA carve-out
// options).
//
// Which table describes the memory is the chip unit's choice (amdgpu: IntegratedSystemInfo on APUs; on discrete atomfirmware boards vram_info,
// or umc_info 4.0 on the parts that carry it; SI-Polaris discrete boards: the memory controller registers, not the BIOS), so each source has its
// own reader. All of them check every field and every module of the VRAM_Info walk against the table's declared size.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

// Memory type codes (9.2).
enum class AtomMemoryCodes : uint8_t {
  Dmi17,   // APU tables: DMI type 17 codes (atom_dmi_t17_mem_type_def)
  Dgpu,    // discrete tables: atom_dgpu_vram_type
};

struct AtomMemoryInfo {
  uint32_t width_bits = 0;
  uint8_t type = 0;           // the table's code, unchanged
  AtomMemoryCodes codes = AtomMemoryCodes::Dgpu;
  uint8_t vendor = 0;         // 4-bit vendor id (0 when the source has none)
  uint8_t channels = 0;
  uint8_t module_index = 0;   // vram_info 2.x: the module used (after the reset to 0)
};

// The memory type as the generic kinds amdgpu maps it to (9.2): DDR2/LPDDR2 -> Ddr2, DDR3/LPDDR3 -> Ddr3, and so on. Unknown for LPDDR5x (no
// mapping) and for codes the document does not list.
enum class AtomMemoryKind : uint8_t { Unknown, Ddr2, Ddr3, Ddr4, Lpddr4, Ddr5, Lpddr5, Gddr5, Gddr6, Hbm2, Hbm2e, Hbm3, Hbm3e };
AtomMemoryKind memory_kind(const AtomMemoryInfo& info);

// Legacy APUs: IntegratedSystemInfo 1.8 / 1.9, width = ucUMAChannelNumber x 64. BadRevision for other revisions.
[[nodiscard]] AtomError memory_from_legacy_integrated_info(const AmdAtomImage& image, AtomMemoryInfo* info);
// atomfirmware APUs: integratedsysteminfo 1.11, 1.12, 2.1, 2.2, 2.3; channels = umachannelnumber (0 means 1), channel width 32 bits for
// LPDDR5 (35), else 64.
[[nodiscard]] AtomError memory_from_integrated_info(const AmdAtomImage& image, AtomMemoryInfo* info);
// umc_info 4.0: width = channel_num x (1 << channel_width), type vram_type, vendor = BIOS_SCRATCH_4 bits 3:0.
[[nodiscard]] AtomError memory_from_umc_info(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMemoryInfo* info);
// vram_info 2.3-2.6 (module id = BIOS_SCRATCH_4 bits 23:16, 0 when greater than vram_module_num; modules walked by vram_module_size) and 3.0
// (first module; width = channel_num x 16).
[[nodiscard]] AtomError memory_from_vram_info(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMemoryInfo* info);

// 9.3 ECC from umc_info 3.1, 3.2, 3.3 and 4.0. On 3.1/3.2 the BIOS only says whether ECC is on by default; such a board is taken as capable.
struct AtomEccInfo {
  bool capable = false;
  bool default_on = false;
};
[[nodiscard]] AtomError ecc_from_umc_info(const AmdAtomImage& image, AtomEccInfo* ecc);

// 9.4: integratedsysteminfo 2.3's carve-out options.
inline constexpr uint32_t kMaxUmaOptions = 20;   // UMASizeControlOption holds 20 options of 32 bytes
struct AtomUmaOption {
  char name[30] = {};           // optionName (29 bytes), NUL-terminated
  uint64_t bytes = 0;           // memoryCarvedGb: 0 means 512 MB
  uint8_t remaining_gb = 0;
  uint8_t flags = 0;            // bit 0 Auto, bit 1 Custom
};
struct AtomUmaOptions {
  uint8_t version = 0;
  uint8_t count = 0;            // UMACarveoutIndexMax
  uint8_t current_index = 0, current_type = 0;
  uint8_t default_index = 0, default_type = 0;
  AtomUmaOption options[kMaxUmaOptions];
};
// BadRevision unless the table is integratedsysteminfo 2.3; BadArgument when UMACarveoutIndexMax is larger than the table holds (9.4).
[[nodiscard]] AtomError read_uma_options(const AmdAtomImage& image, AtomUmaOptions* options);

}  // namespace hardware::amd_atom
