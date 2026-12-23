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

// The 2D drawing engine (DE) of the GC cores with PIPE_2D (GCSeries.md section 13 "2D engine", states in GCSeries.Registers2D.md):
//
//   clear       the libdrm-tested sequence (section 13 steps 2 to 9): neutral source states, the destination, ROP, clip, the clear value
//               in all three clear states, the neutral PE states, DRAW_2D in runs of at most 256 rectangles, each followed by the three
//               zero writes to state 0.
//   fill        a pattern fill (solid colour, 8x8 monochrome or an 8x8 pattern in memory) through the ROP, with no source.
//   blit        BIT_BLT, BIT_BLT_REVERSED (chosen for an overlapping copy within one surface whose destination lies after its source) and
//               STRETCH_BLT (when the sizes differ; factors in 15.16 as the database documents), with ROP and pattern, alpha blending,
//               colour keys, rotation and mirroring, YUV and monochrome sources, dithering.
//   palette     the INDEX8 colour table (DE_INDEX_COLOR_TABLE on PE 1.0 cores, DE_INDEX_COLOR_TABLE32 with 2DPE20).
//   finish      GL_FLUSH_CACHE = PE2D before the destination is used elsewhere (the ring's 2D return block does the same).
//
// The streams are written for the 2D pipe: the kernel selects it between submissions (exec_state ETNA_PIPE_2D, VivGcRing). Every function
// appends to a VivGcCommandWriter and returns false, having marked the writer failed, when the request does not fit the core (no PIPE_2D, a
// feature the operation needs), a rectangle is empty or lies outside its surface (the DE would read or write past the buffer), a stride
// is shorter than a row or beyond its 18-bit field, or a value is beyond its field; nothing it wrote is then to be submitted. Only the
// clear is a sequence a driver is known to have run (libdrm's etnaviv_2d_test); the others are built from the state map and its number
// formats (see the status file's open gaps). Pure functions of their arguments: safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc2dRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kDeMaxRectanglesPerDraw = 256;   // DRAW_2D COUNT is 8 bits, 0 meaning 256
inline constexpr uint32_t kDeClipMax = 0x7FFF;             // DE_CLIP_* X and Y are 15 bits
inline constexpr uint32_t kDeStrideMax = 0x3FFFF;          // the STRIDE fields are 18 bits
inline constexpr uint32_t kDeNoDither = 0xFFFFFFFF;        // DE_PE_DITHER_LOW/HIGH: dithering off
inline constexpr uint32_t kDeRopCopySource = 0xCC;         // the ternary raster operation codes (pattern P, source S, destination D)
inline constexpr uint32_t kDeRopCopyPattern = 0xF0;
inline constexpr uint32_t kDeFilterTaps = 9;               // a filter-kernel row
inline constexpr uint32_t kDeFilterRows = 17;              // stored rows of the 32 phases (the rest mirror them)
inline constexpr uint32_t kDeFilterCoefficients = kDeFilterTaps * kDeFilterRows;   // 153
inline constexpr uint32_t kDeFilterKernelWords = (kDeFilterCoefficients + 1) / 2;  // 77, the last half padded
inline constexpr uint32_t kDePaletteEntries = 256;

// What the 2D engine of a core offers, from its feature words.
struct VivGc2dCaps {
  bool pipe_2d = false;           // chipFeatures.PIPE_2D: the engine exists
  bool pe20 = false;              // chipMinorFeatures0.2DPE20: the PE 2.0 states (5-bit SOURCE_FORMAT, DE_GLOBAL_*, DE_COLOR_MULTIPLY_MODES,
                                  // DE_PE_TRANSPARENCY, DE_PE_CONTROL, DE_ROT_ANGLE, the colour-key range states, DE_INDEX_COLOR_TABLE32)
  bool a8_target = false;         // chipMinorFeatures0.2D_A8_TARGET: A8 destinations
  bool tiling = false;            // chipMinorFeatures2.2D_TILING: tiled sources and destinations
  bool dither = false;            // chipMinorFeatures1.2D_DITHER
  bool mirror_extension = false;  // chipMinorFeatures4.2D_MIRROR_EXTENSION: DE_ROT_ANGLE SRC_MIRROR / DST_MIRROR
  bool no_index8_brush = false;   // chipMinorFeatures2.2D_NO_INDEX8_BRUSH: no INDEX8 pattern
};
VivGc2dCaps gc2d_caps(const VivGcIdentity& identity);

// One DE_FORMAT code.
struct VivGc2dFormatInfo {
  uint8_t bits_per_pixel = 0;     // of the first plane (1 for MONOCHROME)
  uint8_t planes = 1;             // 3 for YV12, 2 for NV12 and NV16
  bool yuv = false;
  bool rgb = false;               // a colour format the DE writes (A8 included; see a8_target)
  bool pe20_only = false;         // a code beyond the 4-bit PE10_SOURCE_FORMAT field
};
Optional<VivGc2dFormatInfo> de_format_info(uint32_t format);

// DE_ROT_MODE.
enum class VivGc2dRotation : uint8_t { Rot0 = 0x0, FlipX = 0x1, FlipY = 0x2, Rot90 = 0x4, Rot180 = 0x5, Rot270 = 0x6 };

struct VivGc2dSurface {
  uint32_t address = 0;
  uint32_t stride = 0;                       // bytes of one row (of the first plane)
  uint32_t format = reg2d::kDeFormat_A8r8g8b8;
  uint32_t swizzle = reg2d::kDeSwizzle_Argb;
  uint32_t width = 0, height = 0;            // the surface as stored; rectangles are checked against it (rotated: in rotated coordinates)
  bool tiled = false;
  VivGc2dRotation rotation = VivGc2dRotation::Rot0;
  uint32_t mirror = reg2d::kDeMirrorMode_None;   // DE_ROT_ANGLE SRC_MIRROR / DST_MIRROR (2D_MIRROR_EXTENSION)
  // The chroma planes of YV12 (U then V) and NV12 / NV16 (the interleaved UV plane in `u`), sources only.
  uint32_t u_address = 0, u_stride = 0;
  uint32_t v_address = 0, v_stride = 0;
};

struct VivGc2dRop {
  uint8_t foreground = kDeRopCopySource;     // ROP_FG
  uint8_t background = kDeRopCopySource;     // ROP_BG
  uint32_t type = reg2d::kDeRop_Type_Rop4;   // the tested sequence's choice
};

// The brush the pattern operand P of the ROP reads.
struct VivGc2dPattern {
  enum class Kind : uint8_t { None, Solid, Mono8x8, Memory } kind = Kind::None;
  uint32_t foreground = 0;                   // Solid: the colour; Mono8x8: the colour of set bits (DE_PATTERN_FG_COLOR)
  uint32_t background = 0;                   // Mono8x8: the colour of clear bits (DE_PATTERN_BG_COLOR)
  uint64_t bits = 0;                         // Mono8x8: DE_PATTERN_HIGH:LOW
  uint64_t mask = ~uint64_t{0};              // DE_PATTERN_MASK_HIGH:LOW
  uint32_t address = 0;                      // Memory: an 8x8 pattern in `format`
  uint32_t format = reg2d::kDeFormat_A8r8g8b8;
  uint8_t origin_x = 0, origin_y = 0;        // 0..7
  bool color_convert = false;                // DE_PATTERN_CONFIG.COLOR_CONVERT
};

struct VivGc2dBlend {
  bool enable = false;
  uint32_t source_mode = reg2d::kDeBlendmode_One;        // DE_ALPHA_MODES.SRC_BLENDING_MODE (DE_BLENDMODE)
  uint32_t dest_mode = reg2d::kDeBlendmode_Zero;         // DST_BLENDING_MODE
  bool source_alpha_inversed = false, dest_alpha_inversed = false;
  bool source_alpha_factor = false, dest_alpha_factor = false;
  uint32_t global_source_alpha_mode = 0;                 // NORMAL 0, GLOBAL 1, SCALED 2
  uint32_t global_dest_alpha_mode = 0;
  uint32_t global_source_color = 0;                      // DE_COLOR (the alpha byte is the global alpha on PE 1.0 cores)
  uint32_t global_dest_color = 0;
  bool source_premultiply = false, dest_premultiply = false, dest_demultiply = false;
  uint32_t source_global_premultiply = 0;                // DE_COLOR_MULTIPLY_MODES.SRC_GLOBAL_PREMULTIPLY: DISABLE 0, ALPHA 1, COLOR 2
};

struct VivGc2dColorKey {
  bool source = false;                       // source pixels in [source_low, source_high] are transparent
  uint32_t source_low = 0, source_high = 0;
  bool dest = false;                         // only destination pixels in [dest_low, dest_high] are written
  uint32_t dest_low = 0, dest_high = 0;
};

struct VivGc2dClear {
  VivGc2dSurface dest;
  uint32_t color = 0;                        // DE_CLEAR_PIXEL_VALUE32 and both halves of the PE 1.0 value, as the test writes it
  uint32_t byte_mask = 0xFF;                 // DE_CLEAR_BYTE_MASK
  VivGc2dRop rop;
  ArrayView<const VivGcRect> rectangles;     // BOTTOM_RIGHT exclusive
  Optional<VivGcRect> clip;                  // default: the whole surface
};
// The clear of section 13. Refused: no PIPE_2D, a destination format the DE does not write, no rectangle, an empty one or one outside the
// surface, a clip outside the surface or beyond its field.
[[nodiscard]] bool emit_2d_clear(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dClear& clear);

struct VivGc2dFill {
  VivGc2dSurface dest;
  VivGc2dPattern pattern;                    // Solid, Mono8x8 or Memory
  VivGc2dRop rop{kDeRopCopyPattern, kDeRopCopyPattern, reg2d::kDeRop_Type_Rop2Pattern};
  ArrayView<const VivGcRect> rectangles;
  Optional<VivGcRect> clip;
};
// A pattern fill: COMMAND BIT_BLT with no source (neutral source states), the pattern states, the ROP. Refused as the clear, and: no
// pattern, a ROP that reads the source, an INDEX8 memory pattern on a 2D_NO_INDEX8_BRUSH core, a memory pattern format that is planar,
// monochrome or beyond the 4-bit field, an origin above 7.
[[nodiscard]] bool emit_2d_fill(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dFill& fill);

struct VivGc2dBlit {
  VivGc2dSurface source, dest;
  VivGcRect source_rect{0, 0, 0, 0};
  VivGcRect dest_rect{0, 0, 0, 0};           // a size other than source_rect's makes a STRETCH_BLT
  Optional<VivGcRect> clip;                  // default: the whole destination
  VivGc2dRop rop;
  VivGc2dPattern pattern;
  VivGc2dBlend blend;
  VivGc2dColorKey key;
  // Monochrome sources (format MONOCHROME): the colours of set and clear bits, the row packing, and which bits are transparent.
  uint32_t mono_foreground = 0, mono_background = 0;
  uint32_t mono_pack = reg2d::kDeSrcConfig_Pack_Packed8;
  bool mono_transparent_background = false;  // with the source colour key, the background is transparent (MONO_TRANSPARENCY)
  // YUV sources: DE_PE_CONTROL.YUV (601 0, 709 1) and the UV order of NV12 / NV16.
  uint32_t yuv_standard = 0;
  bool uv_swap = false;
  // Dithering (2D_DITHER): the 4x4 threshold matrix, 4 bits per pixel, row y in bits 16y..16y+15 (DE_PE_DITHER_HIGH:LOW).
  bool dither = false;
  uint64_t dither_matrix = 0;
  // DE_CONFIG mirror blit.
  uint32_t mirror_blt = reg2d::kDeConfig_MirrorBltMode_Normal;
  bool mirror_blt_enable = false;
};
// One blit (one rectangle). Refused as the clear, and: a source format the DE cannot read on this core (a 5-bit code without 2DPE20), a
// source rectangle empty or outside the source, a planar YUV source whose chroma planes have short strides or run past 4 GiB, a stretch
// within one buffer, a ROP that reads the pattern with no pattern given, a rotation other than ROT0 / ROT90 without 2DPE20, a mirror
// without 2D_MIRROR_EXTENSION, colour keys, mono transparency, BT.709 or swapped UV without 2DPE20 (their states are PE 2.0 states),
// destination demultiply or global premultiply without 2DPE20, a source colour key on a monochrome source (DE_SRC_COLOR_BG then holds the
// background colour), YUV controls on a non-YUV source, dithering without 2D_DITHER, tiling without 2D_TILING, a field out of range.
[[nodiscard]] bool emit_2d_blit(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dBlit& blit);

// Whether a blit inside one surface must run backwards: source and destination share the buffer and the destination starts after the
// source in memory order (lower row, or the same row further right), with the rectangles overlapping.
bool blit_needs_reverse(const VivGc2dBlit& blit);

// The 15.16 stretch factor of one direction: ((source - 1) << 16) / (destination - 1); 0 when the destination is one pixel.
uint32_t de_stretch_factor(uint32_t source_size, uint32_t dest_size);

// The INDEX8 colour table: `colors` (at most 256, DE_COLOR words) from entry 0. Refused: no PIPE_2D, no colour, more than 256.
[[nodiscard]] bool emit_2d_palette(VivGcCommandWriter& w, const VivGc2dCaps& caps, ArrayView<const uint32_t> colors);

// Packs 153 filter coefficients (17 rows of 9 taps, each a 16-bit sign plus 1.14 fixed-point value in two's complement) into the 77-word
// layout of DE_FILTER_KERNEL / DE_HORI_FILTER_KERNEL / DE_VERTI_FILTER_KERNEL (COEFFICIENT0 in bits 15:0, COEFFICIENT1 in 31:16, the last
// word's upper half zero). False when the views have other sizes.
[[nodiscard]] bool pack_filter_kernel(ArrayView<const int16_t> coefficients, ArrayView<uint32_t> words);

// GL_FLUSH_CACHE = PE2D: after the operations, before the destination is read by another engine or the CPU.
[[nodiscard]] bool emit_2d_finish(VivGcCommandWriter& w, const VivGc2dCaps& caps);

}  // namespace hardware::viv_gc
