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

// The copy engines of the 3D pipe (GCSeries.md section 11 "Resolve engine (RS)" and "BLT engine", section 13 "YUV tiler"):
//
//   RS    cores without BLT_ENGINE: copy, tile, untile, downsample (MSAA resolve), clear, fast clear (TS fill) and in-place resolve.
//   BLT   HALTI5 class cores with BLT_ENGINE: clear (with or without tile status), copy with format conversion, in-place resolve and
//         mipmap generation, each bracketed by BLT_ENABLE = 1 ... 0 and triggered by SET_COMMAND / COMMAND / SET_COMMAND.
//   YUV   cores with YUV420_TILER: a linear NV12 image to a YUYV image the sampler reads, through the RS or the BLT.
//
// Every function appends to a VivGcCommandWriter and returns false, having marked the writer failed, when the request does not fit the core
// (a missing engine or feature, a size the engine cannot take, a field out of range); nothing it wrote is then to be submitted. An RS window
// whose width is not a multiple of 16 is always refused: the hardware corrupts memory or hangs on one. Operations that change TS_MEM_CONFIG
// (the RS copy with its source TS, the YUV tiler) leave the framebuffer's tile-status state stale: the caller re-emits it
// (emit_tile_status) before the next draw. Pure functions of their arguments: safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcTileStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kRsKick = 0xBEEBBEEB;          // RS_KICKER: start the RS
inline constexpr uint32_t kRsYuvKick = 0xBADABEEB;       // RS_KICKER: start the YUV tiler
inline constexpr uint32_t kRsNoDither = 0xFFFFFFFF;
inline constexpr uint32_t kRsWidthAlign = 16;
inline constexpr uint32_t kRsHeightAlign = 4;
inline constexpr uint32_t kRsTsFillStride = 0x40;        // the TS buffer seen as a 16-pixel wide 32-bpp tiled image
inline constexpr uint32_t kBltSetCommandValue = 3;
inline constexpr uint32_t kBltFlushAll = 0x00000C23;     // GL_FLUSH_CACHE DEPTH | COLOR | SHADER_L1 | UNK10 | UNK11
inline constexpr uint32_t kBltFlushColor = 0x00000002;   // GL_FLUSH_CACHE COLOR
inline constexpr uint32_t kBltMaxMipLevels = 13;         // BLT_MIP_ADDR / BLT_MIP_STRIDE entries
inline constexpr uint32_t kYuvSourceNv12 = 1;            // YUV_CONFIG.SOURCE_FORMAT of a linear NV12 image

// Whether a core resolves with two pixel pipes at once: more than one pipe and no SINGLE_BUFFER.
bool rs_dual_pipe(const VivGc3dCaps& caps);
// The RS_FORMAT of a format of the table (kFormats index), when the RS handles it on this core.
Optional<uint32_t> rs_format_of(const VivGc3dCaps& caps, uint32_t format);
// The RS_FORMAT an RS clear of `bpp` bytes per pixel uses: S8 (needs S8), A4R4G4B4, A8R8G8B8, or 64BPP_CLEAR (8 bytes, HALTI2+).
Optional<uint32_t> rs_clear_format(const VivGc3dCaps& caps, uint32_t bpp);

// --- The RS.
struct VivGcRsSurface {
  uint32_t address = 0;           // GPU address of the level and layer (pipe 0's base for the split layouts)
  Tiling tiling = Tiling::Linear;
  uint32_t stride = 0;            // bytes of one pixel row of the padded width (LevelLayout::stride); the RS is given 4 x for tiled layouts
  uint32_t padded_height = 0;     // split layouts: the second pipe's half starts at address + stride x padded_height / 2
  uint32_t format = 0;            // RS_FORMAT_*
  TsMode ts_mode = TsMode::Mode128B;   // CACHE128B256BPERLINE cores: the TS mode of the surface
};

struct VivGcRsOp {
  VivGcRsSurface source, dest;
  uint32_t width = 0, height = 0;          // the window, in destination pixels before downsampling
  bool downsample_x = false, downsample_y = false;
  bool swap_rb = false, flip = false;
  uint32_t aa = 0;                         // RS_EXTRA_CONFIG.AA (MSAA resolve)
  uint32_t endian = 0;                     // RS_EXTRA_CONFIG.ENDIAN
  uint32_t clear_mode = 0;                 // RS_CLEAR_CONTROL.MODE (reg::kRsClearControl_Mode_*)
  uint32_t clear_bits = 0;                 // per-channel write mask, 0xFFFF = all
  uint32_t fill[4] = {0, 0, 0, 0};         // RS_FILL_VALUE(0..3)
  uint32_t dither[2] = {kRsNoDither, kRsNoDither};
  bool downsample_one_sample = false;      // RS_SINGLE_BUFFER.DOWNSAMPLE_ONE_SAMPLE
};

// One RS operation: RS_CONFIG, the strides, the addresses (RS_SOURCE/DEST_ADDR on single-pipe cores without RS_NEW_BASEADDR, else
// RS_PIPE_SOURCE/DEST_ADDR per pipe), RS_PIPE_OFFSET, the window (split between the pipes in dual-pipe mode when the height allows it:
// a multiple of 8, 16 when downsampling vertically), dither, clear control and fill values, RS_EXTRA_CONFIG, RS_SINGLE_BUFFER around the
// kick on SINGLE_BUFFER cores (and for DOWNSAMPLE_ONE_SAMPLE), and RS_KICKER. Refused: a BLT core (no RS), a width that is zero or not a
// multiple of 16, a height that is zero or not a multiple of 4, a window or stride beyond its field, a format code beyond its field, S8
// without the S8 feature, 64BPP_CLEAR before HALTI2 or outside a clear, a split layout on a core that cannot use one (one pipe, or
// SINGLE_BUFFER), a 256B TS mode on a core without CACHE128B256BPERLINE, AA / ENDIAN / clear mode / clear bits beyond their fields.
[[nodiscard]] bool emit_rs(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsOp& op);

// The tile status of an RS source: the states the RS reads to see fast-cleared or compressed blocks of the source.
struct VivGcRsSourceTs {
  uint32_t status_base = 0;        // the TS buffer of the source level
  uint32_t surface_base = 0;       // the source surface
  uint64_t clear_value = 0;        // the upper half goes to TS_COLOR_CLEAR_VALUE_EXT
  bool compressed = false;
  uint32_t compression_format = 0;
  bool bpp64 = false;
};
// TS_FLUSH_CACHE = FLUSH, then TS_MEM_CONFIG = COLOR_FAST_CLEAR (+ compression, 64BPP) and the TS_COLOR_* states for `ts`, or
// TS_MEM_CONFIG = 0 when `ts` is null. Refused: TS on a core without FAST_CLEAR, a compression format code beyond its field.
[[nodiscard]] bool emit_rs_source_ts(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsSourceTs* ts);

// A copy, tile, untile or downsample: the pre-RS flush (GL_FLUSH_CACHE COLOR | DEPTH, SEM + STALL RA->PE), the source's TS state, the
// RS operation. A clear mode in `op` is refused (use emit_rs_clear).
[[nodiscard]] bool emit_rs_copy(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsOp& op, const VivGcRsSourceTs* source_ts);

struct VivGcRsClear {
  uint32_t address = 0;
  Tiling tiling = Tiling::Linear;
  uint32_t stride = 0;                     // bytes of one pixel row
  uint32_t padded_width = 0, padded_height = 0;
  uint32_t bpp = 4;                        // 1, 2, 4 or 8 (an emulated 128-bit format is cleared one 64-bit plane at a time)
  uint64_t value = 0;                      // the packed clear value (both 32-bit halves are used for 8-byte pixels)
  uint32_t bits = 0xFFFF;                  // per-channel write mask
};
// A clear of a whole level: the pre-RS flush, then source = dest format (rs_clear_format), MODE ENABLED1, the window over the padded size,
// the surface's own tiling when the padded size is a multiple of 16 x 4 and linear otherwise, FILL_VALUE = value low, high, low, high.
[[nodiscard]] bool emit_rs_clear(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsClear& clear);

// A fast clear: the TS buffer (`ts_size` bytes of one layer at `ts_address`) filled with `pattern` (ts_clear_pattern): A8R8G8B8 both
// sides, tiled, stride 0x40, width 16, height align(ts_size / 0x40, 4), MODE ENABLED1, BITS 0xFFFF. Refused without FAST_CLEAR, or when
// the height does not fit the window field.
[[nodiscard]] bool emit_rs_ts_fill(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t ts_address, uint64_t ts_size, uint32_t pattern);

struct VivGcRsInplace {
  VivGcRsSurface surface;                  // super-tiled, the same buffer in and out
  uint32_t tile_count = 0;                 // padded width x padded height / 16
  bool ts_valid = false;                   // the TS buffer holds a valid fast clear
  bool compressed = false;                 // a compressed surface cannot be resolved in place
};
// An in-place resolve on SINGLE_BUFFER cores: RS_EXTRA_CONFIG (TS_MODE on CACHE128B256BPERLINE cores), RS_SOURCE_STRIDE,
// RS_KICKER_INPLACE = tile count. Nothing is written (and true returned) when the TS is not valid: there are no cleared tiles to fill.
// Refused: a core without SINGLE_BUFFER, a surface that is not super-tiled, a compressed surface, no tiles.
[[nodiscard]] bool emit_rs_inplace(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsInplace& op);

// --- The BLT engine.
struct VivGcBltImage {
  uint32_t address = 0;
  Tiling tiling = Tiling::Linear;          // linear, tiled or super-tiled (the BLT has no split layouts)
  uint32_t stride = 0;                     // bytes of one pixel row
  uint32_t format = 0;                     // BLT_FORMAT_*
  uint32_t bpp = 4;                        // bytes per pixel: 8 sets 64BPP_FORMAT
  bool downsample_x = false, downsample_y = false;
  bool srgb = false;
  uint8_t swizzle[4] = {0, 1, 2, 3};       // R, G, B, A sources: 0..3 the channels, 4 zero, 5 one
  uint32_t endian = 0;                     // BLT_CONFIG.SRC_ / DEST_ENDIAN
  // Tile status.
  bool ts = false;
  uint32_t ts_address = 0;
  uint64_t ts_clear_value = 0;
  TsMode ts_mode = TsMode::Mode128B;
  bool compressed = false;
  uint32_t compression_format = 0;         // COMPRESSION_FORMAT_* when compressed
};
// BLT_*_STRIDE and BLT_*_CONFIG of an image (exposed for the tests and the mipmap path).
Optional<uint32_t> blt_stride_word(const VivGcBltImage& image, bool dest);
Optional<uint32_t> blt_config_word(const VivGcBltImage& image, bool dest);

// The BLT format of a format of the table, when the BLT handles it on this core.
Optional<uint32_t> blt_format_of(const VivGc3dCaps& caps, uint32_t format);
// Whether the BLT converts between two BLT formats (A8R8G8B8, X8R8G8B8, A1R5G5B5, A4R4G4B4, R5G6B5, R8G8, R8, A2R10G10B10); any format
// copies to itself.
bool blt_converts(uint32_t source_format, uint32_t dest_format);

// GL_FLUSH_CACHE = 0xC23 and TS_FLUSH_CACHE = FLUSH: before a BLT reads or writes what the PE or the TS cache hold.
[[nodiscard]] bool emit_blt_prepare(VivGcCommandWriter& w, const VivGc3dCaps& caps);

struct VivGcBltClear {
  VivGcBltImage dest;                      // with ts set this is a fast clear: SRC_TS and DEST_TS both point at the TS buffer
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint64_t value = 0;                      // BLT_CLEAR_COLOR0/1
  uint64_t bits = ~uint64_t{0};            // BLT_CLEAR_BITS0/1 write mask
};
// One clear: BLT_CONFIG.CLEAR_BPP = bpp - 1, the destination description as source and destination, position, size, clear colour and
// bits, the TS pair with both clear values when the image has TS, CLEAR_IMAGE. Refused: a core without BLT_ENGINE, bpp other than 1, 2, 4
// or 8, an empty rectangle or one beyond the 16-bit fields, a split tiling, a field out of range, TS on a core without FAST_CLEAR.
[[nodiscard]] bool emit_blt_clear(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltClear& clear);
// After BLT clears: SEM + STALL RA->BLT, then GL_FLUSH_CACHE 0xC23 when colour and depth were both cleared, else 0x2.
[[nodiscard]] bool emit_blt_clear_finish(VivGcCommandWriter& w, const VivGc3dCaps& caps, bool color_and_depth);

struct VivGcBltCopy {
  VivGcBltImage source, dest;
  uint32_t source_x = 0, source_y = 0, dest_x = 0, dest_y = 0, width = 0, height = 0;
  bool flip_y = false;
  bool downsample_one_sample = false;
  bool pure_integer = false;               // an integer format: copied unchanged only
};
// One copy: BLT_CONFIG (endians, DOWNSAMPLE_ONE_SAMPLE), the source description and its TS, BLT_SWIZZLE (source in bits 11:0, destination
// from bit 12), UNK140A0 = 0x00040004, UNK1409C = 0x00400040, the destination with UNK22 and FLIP_Y, positions, size, UNK14058/1405C =
// ~0, COPY_IMAGE. Refused: no BLT engine, a destination with TS (no source shows the BLT keeping a destination TS coherent), a format pair
// the BLT does not convert (or any conversion of an integer format), an empty rectangle or one beyond its fields, a swizzle above 5.
[[nodiscard]] bool emit_blt_copy(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltCopy& copy);

struct VivGcBltInplace {
  uint32_t address = 0;
  uint32_t ts_address = 0;
  uint64_t ts_clear_value = 0;
  TsMode ts_mode = TsMode::Mode128B;
  uint32_t bpp = 4;                        // 1, 2, 4, 8 or 16
  uint32_t tile_count = 0;
};
// An in-place resolve: BLT_CONFIG = INPLACE_TS_MODE | INPLACE_BOTH | INPLACE_BPP(log2 bpp), the clear value, the addresses, the tile count
// in 0x14068, INPLACE. Refused: no BLT engine, a bpp that is not a power of two up to 16, no tiles.
[[nodiscard]] bool emit_blt_inplace(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltInplace& op);

struct VivGcBltMipLevel {
  uint32_t address = 0;
  uint32_t stride = 0;
};
struct VivGcBltMipmaps {
  VivGcBltImage base;                      // level 0 (identity swizzle is used whatever `base.swizzle` holds); TS when valid
  uint32_t width = 0, height = 0;          // of level 0
  ArrayView<const VivGcBltMipLevel> levels;   // levels 1 .. n
};
// GEN_MIPMAPS (section 11, steps 1 to 8): the flushes, the base level as source and destination description, the size, identity swizzles,
// BLT_MIP_ADDR / BLT_MIP_STRIDE per generated level, BLT_MIPMAP_CONFIG = NUM(n + 1) | UNK5, BLT_CONFIG = 0, the command, and SEM + STALL
// RA->BLT. The generated levels have no valid TS afterwards. Refused: no BLT engine, no level or more than 13, a size beyond its field.
[[nodiscard]] bool emit_blt_gen_mipmaps(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltMipmaps& op);

// --- The YUV tiler.
struct VivGcYuvPlane {
  uint32_t address = 0;
  uint32_t stride = 0;
};
struct VivGcYuvTile {
  uint32_t width = 0, height = 0;
  VivGcYuvPlane y, uv, v;                  // NV12: the Y plane and the interleaved UV plane; `v` is not used by NV12 (written as given)
  VivGcYuvPlane dest;                      // the YUYV image
};
// Section 13's sequence: the prepare step (GL_FLUSH_CACHE COLOR | DEPTH, SEM + STALL RA->PE, TS_FLUSH_CACHE, TS_MEM_CONFIG = 0), then the
// RS form (YUV_* states, RS_CONFIG / SOURCE_STRIDE / CLEAR_CONTROL = 0, RS_KICKER = 0xBADABEEB, YUV_CONFIG = 0) or, on BLT cores, the BLT
// form (BLT_YUV_* states, YUV_TILE, SEM + STALL RA->BLT). Refused: a core without YUV420_TILER, an empty size or one beyond the fields.
[[nodiscard]] bool emit_yuv_tile(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcYuvTile& op);

}  // namespace hardware::viv_gc
