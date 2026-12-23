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

// Render state of an Xe-LP context that depends on the part (docs/Hardware/Intel/Gen12XeLP.md 11.2, 11.3):
//
//  - L3ALLOC (0xb134): the validated configurations of TGL, RKL, ADL and RPL (URB 32 / ALL 88, the default, and URB 16 / ALL 104), DG1's
//    full-way allocation, and the URB size that follows (ways x 4 KiB x L3 banks, or the device's fixed size with full-way allocation);
//  - the URB layout in 8 KiB chunks for VS, HS, DS and GS (push constants first, a stage starting at chunk 4 or later when they are used,
//    the entry-count limits of 11.2 with Wa_18012660806's GS limit) after the Gen9 allocation algorithm that 11.2 inherits
//    (docs/Hardware/Intel/Gen9Skylake.md 11.1: granularity, minimum, proportional share of the rest), and the four 3DSTATE_URB_ALLOC_*
//    packets with the slice-0 and slice-N fields equal;
//  - 3DSTATE_SF's deref block size;
//  - the pixel-pipe hash tables of 11.3 (3DSTATE_SUBSLICE_HASH_TABLE and 3DSTATE_3D_MODE) from the DSS counts of the fuses.
//
// All of it is pure: the values are computed from the identity and topology and written into a command buffer by the caller's context
// start-up (11.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_xelp {

// ---------------------------------------------------------------- 11.2 L3

inline constexpr uint32_t kL3Alloc = 0xb134;
inline constexpr uint32_t kL3WayBytesPerBank = 4096;

struct XeLpL3Config {
  uint8_t urb = 0, ro = 0, dc = 0, all = 0;   // ways
  bool full_way = false;                      // "L3 full way allocation enable" (DG1)
};
// The validated configurations (11.2): index 0 the default (URB 32, ALL 88), index 1 URB 16, ALL 104. On DG1 (no list) only index 0
// exists and is the full-way allocation. False for an index beyond the list.
[[nodiscard]] bool l3_config(const XeLpFeatures& features, uint32_t index, XeLpL3Config* out);
uint32_t l3_config_count(const XeLpFeatures& features);
// The register value: URB in 7:1, full way in 9, RO in 17:11, DC in 24:18, ALL in 31:25.
uint32_t l3alloc_value(const XeLpL3Config& config);
// The URB size the configuration gives: URB ways x 4 KiB x L3 banks, or the device's fixed URB size with full-way allocation.
uint32_t urb_bytes(const XeLpFeatures& features, const XeLpL3Config& config);

// ---------------------------------------------------------------- 11.2 URB

inline constexpr uint32_t kUrbChunkBytes = 8192;
inline constexpr uint32_t kUrbPushConstantChunks = 4;   // a stage starts at chunk 4 or later when push constants are used

enum class UrbStage : uint8_t { Vs, Hs, Ds, Gs };
inline constexpr uint32_t kUrbStages = 4;

struct XeLpUrbRequest {
  bool active[kUrbStages] = {true, false, false, false};
  uint32_t entry_rows[kUrbStages] = {1, 1, 1, 1};   // entry size in 64-byte rows (1 to 1024)
  bool push_constants = true;                        // the first 4 chunks hold push constants
  bool wa_18012660806 = true;                        // GS at most 1536 entries
};
struct XeLpUrbLayout {
  uint32_t start_chunk[kUrbStages] = {};
  uint32_t entries[kUrbStages] = {};
  uint32_t entry_rows[kUrbStages] = {};
};
// The layout (Gen9 algorithm with the limits of 11.2). BadArgument when VS is not active, DS is active without HS (or HS without DS), an
// entry size is 0 or above 1024 rows, or `urb_size` is not a multiple of 8 KiB; NoSpace when the minimum entries of the active stages do
// not fit.
[[nodiscard]] intel_mem::MemStatus urb_layout(uint32_t urb_size, const XeLpUrbRequest& request, XeLpUrbLayout* out);
// The four 3DSTATE_URB_ALLOC_VS/HS/DS/GS packets (3 dwords each; entry size - 1 in 9:0, start in 17:10 and 28:21, count in 15:0 and
// 31:16). NoSpace when the writer has no room for all 12 dwords (nothing written).
[[nodiscard]] intel_mem::MemStatus emit_urb_alloc(intel_mem::IntelMemCommandWriter& w, const XeLpUrbLayout& layout);

// 3DSTATE_SF dword 2 bits 30:29 (11.2).
enum class DerefBlockSize : uint8_t { Block32 = 0, PerPoly = 1, Block8 = 2 };
DerefBlockSize deref_block_size(bool geometry_shader, bool tessellation, uint32_t vs_entries, uint32_t ds_entries);

// ---------------------------------------------------------------- 11.3 pixel-pipe hashing

inline constexpr uint32_t kSubsliceHashTableHeader = 0x791f000c;
inline constexpr uint32_t kSubsliceHashTableDwords = 14;
inline constexpr uint32_t k3dModeHeader = 0x791e0000;
inline constexpr uint32_t kHashRows = 8, kHashColumns = 16;

struct XeLpPixelHash {
  bool needed = false;       // false: balanced (2, 2, 2) or two pipes empty; nothing is emitted
  uint8_t two_way_period = 0, two_way_special = 0;     // 0: the two-way table is left zero
  uint8_t three_way_period = 0, three_way_special = 0;
};
// The tables for a topology (11.3). Invalid for a fusing that is not legal on these parts (for example two pipes with one DSS).
[[nodiscard]] intel_mem::MemStatus pixel_hash(const XeLpTopology& topology, XeLpPixelHash* out);
// One table entry: k = (row + column) mod P; 2 if k == S, else k & 1.
uint8_t hash_entry(uint32_t period, uint32_t special, uint32_t row, uint32_t column);
// 3DSTATE_SUBSLICE_HASH_TABLE (14 dwords; slice-hash control of element 0 = TABLE_0, single-table mode, the two-way table in dwords 2-5
// as 8 rows of 16 one-bit entries, the three-way table in dwords 6-13 as 8 rows of 16 two-bit entries) and 3DSTATE_3D_MODE with the
// subslice hashing table enable and its mask bit. Nothing when the hash is not needed. NoSpace (nothing written) without room for 16
// dwords.
[[nodiscard]] intel_mem::MemStatus emit_pixel_hash(intel_mem::IntelMemCommandWriter& w, const XeLpPixelHash& hash);

}  // namespace hardware::intel_xelp
