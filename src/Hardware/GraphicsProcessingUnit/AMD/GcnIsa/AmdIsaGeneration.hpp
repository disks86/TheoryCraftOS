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

// Which shader instruction set a GPU has (docs/Hardware/AMD/GcnShaderIsa.md section 1) and the per-generation facts every other part of
// the unit keys on: the opcode column, the encoding family of each format, the register-file limits (3.2), the wave sizes, the LDS and
// scratch granules (6.5, 11.3) and the chip quirks of section 16 that change code or register values.
//
// A target is the GFX level plus, for the GFX9-encoded compute-only CDNA cores, which one, plus the quirk bits of the chip. It is found
// from the GC IP version of the IP discovery table (GFX9 and later) or from the chip (GFX6 to GFX8), as the document says.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOpcodes.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

enum class GfxLevel : uint8_t { Gfx6, Gfx7, Gfx8, Gfx9, Gfx10, Gfx10_3, Gfx11, Gfx11_5, Gfx11_7, Gfx12, Gfx12_5, Gfx13 };
inline constexpr uint32_t kGfxLevelCount = 12;

// The compute-only CDNA cores that share the GFX9 encoding (5.8). None for every graphics chip.
enum class Cdna : uint8_t { None, Gfx908, Gfx90a, Gfx942, Gfx950 };

// The chips of section 1 that are identified by name rather than by GC IP version (GFX6 to GFX8), and the GFX9+ chips whose quirks the
// document names.
enum class Chip : uint8_t {
  Unknown,
  // GFX6
  Tahiti, Pitcairn, CapeVerde, Oland, Hainan,
  // GFX7
  Bonaire, Hawaii, Kaveri, Kabini, Mullins,
  // GFX8
  Tonga, Iceland, Fiji, Carrizo, Stoney, Polaris10, Polaris11, Polaris12, VegaM,
  // GFX11 chips with the 768-VGPR file (3.2)
  Navi31, Navi32, StrixHalo,
};

// Chip quirks (section 16 and 3.2) as bits of IsaTarget::quirks. Set by make_target() from the chip; a caller may add XNACK.
inline constexpr uint32_t kQuirkSgprInitBug = 1u << 0;        // Tonga, Iceland: program the SGPR count as the fixed maximum (96)
inline constexpr uint32_t kQuirkLds16Banks = 1u << 1;         // Kabini, Stoney: 16-bank LDS, the alternative 16-bit interpolation (6.4)
inline constexpr uint32_t kQuirkExportChannel0 = 1u << 2;     // Tahiti, Pitcairn, Cape Verde: MRT/MRTZ exports need channel 0 enabled
inline constexpr uint32_t kQuirkD16Unpacked = 1u << 3;        // GFX8 except Stoney: D16 image data one component per VGPR
inline constexpr uint32_t kQuirkVgprFile768 = 1u << 4;        // Navi 31/32, Strix Halo: 768 VGPRs per SIMD (wave64 units)
inline constexpr uint32_t kQuirkXnack = 1u << 5;              // XNACK (retry on page fault) enabled: SMEM clause rule of section 16
inline constexpr uint32_t kQuirkEightWavesPerSimd = 1u << 6;  // Polaris to VegaM: 8 waves per SIMD instead of 10 (3.2)
inline constexpr uint32_t kQuirkGfx1251 = 1u << 7;            // GFX12.5: the gfx1251 variant (its added VOP3P instructions; 5.9)

struct IsaTarget {
  GfxLevel level = GfxLevel::Gfx6;
  Cdna cdna = Cdna::None;
  Chip chip = Chip::Unknown;
  uint32_t quirks = 0;
};

// The encoding family of each format group. Formats change in large steps; these are the steps of section 5.2.
enum class SmemFamily : uint8_t { Smrd, Gfx8, Gfx10, Gfx12 };               // GFX6/7 SMRD; GFX8/9; GFX10/11; GFX12+
enum class Vop3Family : uint8_t { Gfx6, Gfx8, Gfx10 };                      // VOP3 w0 layout: GFX6/7; GFX8/9; GFX10+
enum class MemFamily : uint8_t { Gfx6, Gfx8, Gfx10, Gfx11, Gfx12 };         // MUBUF/MTBUF/MIMG/FLAT field placement

constexpr bool at_least(const IsaTarget& t, GfxLevel level) { return static_cast<uint8_t>(t.level) >= static_cast<uint8_t>(level); }
constexpr bool below(const IsaTarget& t, GfxLevel level) { return static_cast<uint8_t>(t.level) < static_cast<uint8_t>(level); }

OpcodeColumn opcode_column(GfxLevel level);
SmemFamily smem_family(GfxLevel level);
Vop3Family vop3_family(GfxLevel level);
MemFamily mem_family(GfxLevel level);
const char* level_name(GfxLevel level);   // "GFX10.3"

// A target for the chip (GFX6 to GFX8 and the GFX11 chips named above), with its level and quirks. Unknown: an empty Optional.
[[nodiscard]] Optional<IsaTarget> target_for_chip(Chip chip);
// A target for a GC IP version from the IP discovery table (GFX9 and later; section 1): 9.x GFX9, 10.1 GFX10, 10.3 GFX10.3, 11.0 GFX11,
// 11.5 GFX11.5, 11.7 GFX11.7, 12.0 GFX12, 12.1 GFX12.5, 13.x GFX13. Empty for a version the document does not map (including the CDNA
// GC IP versions, which the document does not give: construct those targets with `cdna` directly).
[[nodiscard]] Optional<IsaTarget> target_for_gc_ip(uint32_t major, uint32_t minor, uint32_t revision);
// A CDNA target (GFX9 encoding plus the matrix instructions).
IsaTarget cdna_target(Cdna cdna);

// Register-file and memory limits of section 3.2 and of 6.5 / 11.3 / 5.9.1.
struct IsaLimits {
  uint8_t max_waves_per_simd;
  uint16_t physical_sgprs;          // per SIMD; 0 from GFX10 on (108 per wave slot, fixed)
  uint8_t max_sgprs_per_wave;       // the most a wave can allocate (Tonga/Iceland: 96 by the SGPR init bug)
  uint8_t sgpr_granule;             // 0: fixed allocation (GFX10+)
  uint16_t vgprs_per_simd;          // in wave64 units
  uint8_t vgpr_alloc_granule;       // wave64 allocation granule
  uint16_t max_vgprs;               // addressable per lane (1024 on GFX12.5 through the VGPR MSBs; 512 on CDNA gfx90a+ with AGPRs)
  uint32_t lds_bytes;               // per workgroup
  uint16_t lds_alloc_granule;       // bytes (11.3)
  uint16_t lds_size_unit;           // bytes counted by RSRC2.LDS_SIZE (pixel shaders on GFX11+: see lds_size_unit_ps)
  uint16_t lds_size_unit_ps;
  uint16_t scratch_wave_granule;    // bytes of WAVESIZE (6.5, 11.4)
  bool wave32;                      // a stage may run in wave32
  bool wave64;                      // a stage may run in wave64
};
IsaLimits limits(const IsaTarget& target);

}  // namespace hardware::amd_isa
