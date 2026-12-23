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

// GFX9 surface addressing (docs/Hardware/AMD/Vega.md 11.3-11.6): the swizzle modes, block dimensions, the surface size, alignment and
// mip layout, the byte address of an element, and the per-surface pipe-bank XOR. The kernel uses it to check the buffers user space
// hands to the display and to the copy engines (a framebuffer's size for its modifier, a scan-out pitch), and to read or write a
// tiled surface from the CPU; user-mode drivers run their own address library on the same rules.
//
// Pure functions of their arguments: no state, no allocation, usable from any context. Every size is computed in 64 bits from inputs
// bounded by kMaxDimension, so no expression can wrap.
//
// Decisions (status file D13-D17): the display pad of 11.5 step 1 follows the mode (D and R modes); the mip tail of 11.5 step 5
// applies only to surfaces with more than one mip; the first tail mip after mip 0 comes from the walk of step 9; the mip-chain size
// is the padding rule of step 7 with the extents of the step 9 positions as a floor (the only rule for a Z-major chain); linear mips share the mip-0 pitch and are stacked vertically (step 4). 256-byte modes with more than one mip are refused: the tail
// offsets of step 5 do not fit a 256-byte block and the document gives no other placement (gap G-256BMIP).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

namespace hardware::amd_gfx9 {

// 11.3.
enum class SwizzleMode : uint8_t {
  kLinear = 0,
  k256B_S = 1, k256B_D = 2, k256B_R = 3,
  k4KB_Z = 4, k4KB_S = 5, k4KB_D = 6, k4KB_R = 7,
  k64KB_Z = 8, k64KB_S = 9, k64KB_D = 10, k64KB_R = 11,
  k64KB_Z_T = 16, k64KB_S_T = 17, k64KB_D_T = 18, k64KB_R_T = 19,
  k4KB_Z_X = 20, k4KB_S_X = 21, k4KB_D_X = 22, k4KB_R_X = 23,
  k64KB_Z_X = 24, k64KB_S_X = 25, k64KB_D_X = 26, k64KB_R_X = 27,
  kLinearGeneral = 32,
};
enum class SwizzleKind : uint8_t { kLinear, kZ, kS, kD, kR };

struct SwizzleModeInfo {
  bool valid;          // false for the reserved values 12-15, 28-31 and above 32
  SwizzleKind kind;
  uint8_t log2_block;  // 8, 12 or 16; 0 for the linear modes
  bool xor_mode;       // _X and _T
  bool prt;            // _T
};
SwizzleModeInfo swizzle_mode_info(uint32_t mode);

// The GB_ADDR_CONFIG fields the address rules take (11.3).
struct AddrConfig {
  uint8_t log2_pipes = 0;
  uint8_t log2_shader_engines = 0;
  uint8_t log2_banks = 0;
  uint8_t log2_rbs_per_se = 0;
  uint8_t log2_max_compressed_frags = 0;
};
AddrConfig addr_config(uint32_t gb_addr_config);

// 11.6: pipeBits(n) = min(n - 8, log2 pipes + log2 SEs), bankBits(n) = min(n - 8 - pipeBits, log2 banks). 0 for n < 8.
uint32_t pipe_xor_bits(const AddrConfig& config, uint32_t log2_block);
uint32_t bank_xor_bits(const AddrConfig& config, uint32_t log2_block);

struct BlockDim {
  uint32_t width, height, depth;   // in elements
};
// 11.4: the 256-byte 2D micro block, the 1 KiB 3D micro block, the 256-byte 3D blocks of the S and Z kinds, and a mode's macro
// block (thin with the MSAA shrink, or thick). Empty for a bad element size or sample count, a linear mode, or a thick request
// for a mode that cannot be thick.
Optional<BlockDim> micro_block_2d(uint32_t log2_bpe);
Optional<BlockDim> micro_block_3d(uint32_t log2_bpe);
Optional<BlockDim> block_256b_3d(SwizzleKind kind, uint32_t log2_bpe);
Optional<BlockDim> macro_block(SwizzleMode mode, uint32_t log2_bpe, uint32_t log2_samples, bool thick);

inline constexpr uint32_t kMaxDimension = 16384;   // width, height, depth or slices (11.9's image limits are smaller)
inline constexpr uint32_t kMaxMipLevels = 15;      // 1 + log2(kMaxDimension)

enum class SurfaceStatus : uint8_t {
  kOk,
  kBadMode,        // a reserved swizzle mode
  kBadArgument,    // zero or too large a size, too many mips, a bad element size or sample count, a coordinate outside the surface
  kUnsupported,    // a combination 11.3-11.5 rule out or leave undefined (see each check)
};

struct SurfaceInput {
  SwizzleMode mode = SwizzleMode::kLinear;
  uint8_t log2_bpe = 2;            // 0..4: 1..16 bytes per element
  uint8_t log2_samples = 0;        // 0..3
  bool volume = false;             // a 3D surface (depth), else 2D with `depth` array slices
  bool with_metadata = false;      // a color, depth or FMASK surface with metadata (base alignment, 11.5 step 3)
  uint32_t width = 1, height = 1, depth = 1;
  uint8_t mip_levels = 1;
};

enum class MipMajor : uint8_t { kX, kY, kZ };

struct MipInfo {
  uint32_t width, height, depth;   // the mip's size in elements (depth 1 per slice for 2D)
  uint32_t x, y, z;                // its position in blocks inside the mip chain (11.5 step 9); 0 for linear
  bool in_tail;
  uint32_t tail_offset;            // bytes inside the tail block (11.5 step 5)
  uint32_t linear_row;             // linear: the first row of the mip in the stacked chain
};

struct SurfaceLayout {
  SurfaceInput input;
  SwizzleModeInfo info;
  bool thick = false;
  BlockDim block = {1, 1, 1};      // linear: {1, 1, 1}
  uint32_t pitch = 0, height = 0, depth = 0;            // mip 0, aligned (elements; depth: slices, aligned to the block depth)
  uint32_t chain_pitch = 0, chain_height = 0, chain_depth = 0;   // the whole mip chain (elements)
  MipMajor major = MipMajor::kX;
  uint32_t first_tail_mip = 0;     // mip_levels when no mip is in the tail
  uint32_t epitch = 0;             // 11.5 step 8
  uint32_t pitch_blocks = 0, height_blocks = 0;          // the mip chain in blocks (tiled; 1 x 1 for linear)
  uint32_t depth_blocks = 0;       // thick: the chain depth in blocks; otherwise the number of slices
  uint64_t slice_bytes = 0;        // 2D: one array slice; thick: one block-deep slab; linear: one slice of the stacked chain
  uint64_t total_bytes = 0;        // slice_bytes x depth_blocks (11.5 step 10)
  uint32_t base_alignment = 0;
  MipInfo mips[kMaxMipLevels] = {};
};

// 11.5: the layout of a surface. kBadArgument and kUnsupported write nothing useful to `out`.
[[nodiscard]] SurfaceStatus compute_layout(const AddrConfig& config, const SurfaceInput& input, SurfaceLayout* out);

struct ElementCoord {
  uint32_t x = 0, y = 0;
  uint32_t z = 0;        // the array slice (2D) or the depth (3D), inside the mip
  uint32_t sample = 0;
  uint32_t mip = 0;
};
// 11.6: the byte address (from the surface base) of an element. `pipe_bank_xor` is the surface's value (ignored for non-XOR modes).
[[nodiscard]] SurfaceStatus element_address(const AddrConfig& config, const SurfaceLayout& layout, const ElementCoord& coord,
                                            uint32_t pipe_bank_xor, uint64_t* address);

// 11.6, per-surface pipe-bank XOR from a surface index, and the value of one slice taken as its own surface. 0 for non-XOR modes.
uint32_t pipe_bank_xor(const AddrConfig& config, SwizzleMode mode, uint32_t log2_bpe, uint32_t surface_index);
uint32_t slice_pipe_bank_xor(const AddrConfig& config, SwizzleMode mode, uint32_t pipe_bank_xor, uint32_t slice);

// The bit helpers of 11.6, exposed for the metadata code and the tests.
namespace swizzle_bits {
uint64_t morton2d(uint64_t a, uint64_t b, uint32_t n);
uint64_t morton3d(uint64_t a, uint64_t b, uint64_t c, uint32_t n);
uint64_t reverse(uint64_t v, uint32_t n);
uint64_t fold_xor_2d(uint64_t v, uint32_t n);
uint64_t de_mort(uint64_t v, uint32_t n);
uint64_t fold_xor_3d(uint64_t v, uint32_t n);
}  // namespace swizzle_bits

}  // namespace hardware::amd_gfx9
