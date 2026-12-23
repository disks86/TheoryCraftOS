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

// Flat CCS and the copy engine's blits on DG2 and ATS-M (docs/Hardware/Intel/XeHPG.md 9.7):
//
//  - the encoders of XY_CTRL_SURF_COPY_BLT (5 dwords, the CCS of main-surface pages or raw CCS bytes), XY_FAST_COPY_BLT (10 dwords)
//    and XY_FAST_COLOR_BLT (16 dwords, the full field list of XeHPG.Commands.md), in the 12.55 layouts (the Xe2 layouts differ: never
//    mixed here);
//  - the CCS operations the kernel needs when it moves or hands over local-memory pages (save to system memory, restore, copy local to
//    local, clear), each bracketed by MI_FLUSH_DW with the CCS and LLC flush bits, cut into requests of at most 8 MiB of main surface
//    (one non-preemptible copy stays near 1 ms) and commands of at most 1024 CCS blocks;
//  - the plan of the migrate context's permanent identity mapping of local memory (1 GiB entries from 256 GiB, smaller pages for the
//    end), built in an IntelMemPpgtt.
//
// Every encoder checks its arguments and the room first: on failure nothing of the command is written (BadArgument for a request against
// the document, NoSpace for a full writer).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"

namespace hardware::intel_mem {
class IntelMemPpgtt;
}

namespace hardware::intel_xehpg {

// --- 9.7 sizes
inline constexpr uint64_t kCcsMainBlockBytes = 64 * 1024;         // one CCS block covers 64 KiB of main surface
inline constexpr uint64_t kCcsBlockBytes = 256;                   // and is 256 bytes (ratio 1/256)
inline constexpr uint32_t kCcsMaxBlocksPerCommand = 1024;         // size field 17:8 holds blocks - 1
inline constexpr uint64_t kCcsChunkBytes = 8ull << 20;            // main surface per request (both drivers)
inline constexpr uint64_t kGpuAddressLimit = 1ull << 48;          // the PPGTT's 48 bits (9.4)

// --- XY_CTRL_SURF_COPY_BLT
inline constexpr uint32_t kCtrlSurfCopyHeader = 0x52000003;       // 2 << 29 | 0x48 << 22 | 3
inline constexpr uint32_t kCtrlSurfCopyDwords = 5;
inline constexpr uint32_t kCtrlSurfSourceDirect = 1u << 21, kCtrlSurfDestinationDirect = 1u << 20;

enum class CcsAccess : uint8_t {
  Indirect,   // the address is that of a main surface in local memory: its CCS is accessed
  Direct,     // the address holds CCS bytes
};

struct CtrlSurfEnd {
  uint64_t address = 0;          // GPU virtual address: 64 KiB aligned when indirect, 256-byte aligned when direct (see the status file)
  CcsAccess access = CcsAccess::Indirect;
  bool protected_access = false; // PXP (13.2)
  uint8_t mocs = 0;              // MOCS index, 0 to 63 (the kernel uses the uncached index of 9.6)
};

struct CtrlSurfCopy {
  CtrlSurfEnd source, destination;
  uint32_t blocks = 0;           // CCS blocks of 256 bytes, 1 to 1024
};

[[nodiscard]] XeHpgStatus emit_ctrl_surf_copy(intel_mem::IntelMemCommandWriter& w, const CtrlSurfCopy& copy);

// --- XY_FAST_COPY_BLT
inline constexpr uint32_t kFastCopyHeader = 0x50800008;           // 2 << 29 | 0x42 << 22 | 8
inline constexpr uint32_t kFastCopyDwords = 10;

enum class BlitTiling : uint8_t { Linear, X, Tile4, Tile64 };     // codes 0, 1, 2, 3
enum class FastCopyDepth : uint8_t { Bpp8, Bpp16, Bpp32, Bpp64, Bpp128 };   // codes 0, 1, 3, 4, 5 (no 96 bpp)

struct FastCopySurface {
  uint64_t address = 0;          // GPU virtual address
  uint32_t pitch = 0;            // bytes; for a tiled surface a multiple of 4 (the field then holds dwords)
  BlitTiling tiling = BlitTiling::Linear;
  bool system_memory = false;
  int16_t x = 0, y = 0;          // top left corner
};

struct FastCopy {
  FastCopySurface source, destination;
  uint16_t width = 0, height = 0;   // pixels; the destination's x2 / y2 (exclusive) must fit a signed 16-bit field
  FastCopyDepth depth = FastCopyDepth::Bpp32;
};

[[nodiscard]] XeHpgStatus emit_fast_copy(intel_mem::IntelMemCommandWriter& w, const FastCopy& copy);

// --- XY_FAST_COLOR_BLT (XeHPG.Commands.md; 9.7 for the MOCS and pitch encoding)
inline constexpr uint32_t kFastColorHeader = 0x5100000e;          // 2 << 29 | 0x44 << 22 | 14
inline constexpr uint32_t kFastColorDwords = 16;

enum class FastColorDepth : uint8_t { Bpp8, Bpp16, Bpp32, Bpp64, Bpp96, Bpp128 };   // codes 0 to 5
enum class FastColorSpecial : uint8_t { None, FastClear1, FastClear0 };             // dword 0 bits 13:12
enum class FastColorAux : uint8_t { None = 0, CcsE = 5 };                           // dword 1 bits 20:18
enum class FastColorSurfaceType : uint8_t { Type1D, Type2D, Type3D, Cube };          // dword 13 bits 31:29

struct FastColorFill {
  uint64_t address = 0;          // GPU virtual address of the destination
  uint32_t pitch = 0;            // bytes, 1 to 2^18 (encoded as pitch - 1)
  BlitTiling tiling = BlitTiling::Linear;
  FastColorDepth depth = FastColorDepth::Bpp32;
  FastColorSpecial special = FastColorSpecial::None;
  uint8_t mocs = 0;              // MOCS index 0 to 63
  bool system_memory = false;    // dword 6 bit 31
  int16_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;     // x2 / y2 exclusive, larger than x1 / y1
  uint16_t x_offset = 0, y_offset = 0;        // 14 bits each
  uint32_t color[4] = {};
  // Compression and the surface description of a tiled destination (all zero for a linear one).
  FastColorAux aux = FastColorAux::None;
  bool control_surface_type = false;          // dword 1 bit 28
  bool compression = false;                   // dword 1 bit 29
  uint8_t compression_format = 0;             // 5 bits
  bool clear_value = false;
  uint64_t clear_address = 0;                 // 64-byte aligned, below 2^48
  uint16_t surface_height = 0, surface_width = 0;   // 14-bit fields, as the command takes them
  FastColorSurfaceType surface_type = FastColorSurfaceType::Type1D;   // 0 for a linear target
  uint8_t lod = 0;                            // 4 bits
  uint16_t qpitch = 0;                        // 15 bits
  uint16_t surface_depth = 0;                 // 11 bits
  uint8_t horizontal_align = 0;               // 0..3: 16, 32, 64, 128
  uint8_t vertical_align = 0;                 // 0 (none given), 1..3: 4, 8, 16
  uint8_t mip_tail_start_lod = 0;             // 4 bits
  bool depth_stencil = false;
  uint16_t array_index = 0;                   // 11 bits
};

[[nodiscard]] XeHpgStatus emit_fast_color(intel_mem::IntelMemCommandWriter& w, const FastColorFill& fill);

// --- MI_FLUSH_DW bits used around the blits (9.7)
inline constexpr uint32_t kFlushDwLlc = 1u << 9, kFlushDwCcs = 1u << 16, kFlushDwInvalidateTlb = 1u << 18;

// --- CCS operations (9.7), on the copy engine in the kernel's address space.
enum class CcsOperation : uint8_t {
  Save,      // main surface (indirect) -> CCS bytes in system memory (direct)
  Restore,   // CCS bytes (direct) -> the buffer's new pages (indirect)
  Copy,      // local to local: both indirect
  Clear,     // CCS bytes of a zero-filled source (direct) -> the buffer (indirect)
};

struct CcsRequest {
  CcsOperation operation = CcsOperation::Save;
  uint64_t main_address = 0;     // the buffer (indirect end): 64 KiB aligned GPU address
  uint64_t other_address = 0;    // Save: the CCS bytes' destination; Restore / Clear: their source; Copy: the destination buffer
  uint64_t main_bytes = 0;       // main surface covered by this request: a multiple of 64 KiB, at most kCcsChunkBytes
  uint8_t mocs = 0;              // the uncached MOCS index (XeHpgFacts::uncached_mocs)
};

// The CCS bytes of `main_bytes` of main surface: ceil(main_bytes / 256).
constexpr uint64_t ccs_bytes(uint64_t main_bytes) { return main_bytes / 256 + ((main_bytes & 255) != 0); }
// How many requests of at most kCcsChunkBytes a buffer of `main_bytes` needs, and the main-surface range of request `index`.
uint64_t ccs_request_count(uint64_t main_bytes);
[[nodiscard]] bool ccs_request_range(uint64_t main_bytes, uint64_t index, uint64_t* offset, uint64_t* bytes);
// Dwords of one request: two MI_FLUSH_DW (4 each) around one XY_CTRL_SURF_COPY_BLT per 1024 blocks.
uint32_t ccs_request_dwords(uint64_t main_bytes);
// One request: MI_FLUSH_DW (CCS + LLC), the control-surface copies, MI_FLUSH_DW (CCS + LLC). Unsupported on a family without flat
// CCS (Meteor Lake, Arrow Lake: 9.9); BadArgument for a size or address against the rules above; NoSpace when it does not fit (nothing
// written).
[[nodiscard]] XeHpgStatus emit_ccs_request(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const CcsRequest& request);

// --- The migrate context's identity mapping of local memory (9.7).
inline constexpr uint64_t kIdentityBase = 256ull << 30;            // virtual address of local-memory offset 0
struct IdentityMapPlan {
  uint64_t gib_pages = 0;        // 1 GiB entries from offset 0
  uint64_t mib2_pages = 0;       // then 2 MiB entries
  uint64_t kib64_pages = 0;      // then 64 KiB pages (PS64) for the 64 KiB-aligned rest
  uint64_t kib4_pages = 0;       // then 4 KiB pages (a size that is not a multiple of 64 KiB)
};
// The plan for `local_bytes` (a multiple of 4 KiB, not 0, the identity window below 2^48). BadArgument otherwise.
[[nodiscard]] XeHpgStatus plan_identity_map(uint64_t local_bytes, IdentityMapPlan* out);
// Maps [kIdentityBase, kIdentityBase + local_bytes) to local-memory offsets [0, local_bytes) in `ppgtt` by the plan, uncached-coherent
// with the default (write-back) PAT index. Unsupported without local memory; the IntelMemPpgtt status otherwise
// (nothing is left mapped after a failure).
[[nodiscard]] XeHpgStatus map_identity(const XeHpgIdentity& identity, intel_mem::IntelMemPpgtt& ppgtt, uint64_t local_bytes);

}  // namespace hardware::intel_xehpg
