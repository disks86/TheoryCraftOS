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

// Framebuffer and rasterizer state of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.2 - 11.5: colour targets (surfaces and
// RAT/UAV buffers), CB_TARGET_MASK / CB_SHADER_MASK, the depth/stencil target with HTILE, DB_RENDER_CONTROL / DB_COUNT_CONTROL /
// DB_RENDER_OVERRIDE, the polygon-offset depth format, the multisample state of both paths (sample locations, line and AA config,
// DB_EQAA), CB_COLOR_CONTROL and the blend words, alpha-to-mask, point and line size, point sprites, PA_SU_VTX_CNTL, and the
// scissor and Cayman 1x1 cliprect workarounds.
//
// Every builder appends register writes to a `StateWrites` list (AmdEvergreenStartState.hpp), which `emit_state_writes` packs
// into SET_CONTEXT_REG packets. Builders validate everything first and write nothing on failure. Integer only (the kernel is
// built without floating point): clear values come as IEEE bit patterns, sizes in 1/16 pixel.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSurface.hpp"

namespace hardware::amd_evergreen::framebuffer {

inline constexpr uint32_t kColorTargets = 12;        // 0-7 full, 8-11 BASE..DIM only
inline constexpr uint32_t kFullColorTargets = 8;
inline constexpr uint32_t kFullTargetStride = 0x3C;  // 15 registers
inline constexpr uint32_t kShortTargetStride = 0x1C; // 7 registers
inline constexpr uint32_t kViewports = 16;
inline constexpr uint32_t kScissorLimit = 16384;

enum class FbError : uint8_t {
  Ok,
  BadIndex,         // a target, viewport or level index out of range
  BadArgument,      // a zero size, a layer range outside the surface, an unknown format or number type
  Misaligned,       // a base address not 256-byte aligned, or above the 40-bit MC space
  FieldOverflow,    // a value that does not fit its register field
  NoMetadata,       // CMASK/FMASK asked for on target 8-11, which have no such registers
  LinearDepth,      // depth surfaces are 1D or 2D tiled only
  BadSamples,       // a sample count the path does not support (Evergreen 1/2/4/8, Cayman also 16)
  Overflow,         // the StateWrites list is full
};
const char* fb_error_name(FbError error);

// --- 11.2 colour targets -----------------------------------------------------------------------------------------------------

// The colour format of a target: CB_COLORn_INFO FORMAT, NUMBER_TYPE, COMP_SWAP and ENDIAN codes (StateRegisters companion).
struct ColorFormat {
  uint32_t format = 0;        // CB_COLOR0_INFO FORMAT code (0 = INVALID)
  uint32_t number_type = 0;   // UNORM .. FLOAT
  uint32_t comp_swap = 0;     // STD, ALT, STD_REV, ALT_REV
  uint32_t endian = 0;        // ENDIAN_NONE on a little-endian host
  bool has_alpha = true;      // false: Cayman sets FORCE_DST_ALPHA_1
};

// The widest channel of a FORMAT code in bits; 0 for INVALID or a code the companion does not list.
uint32_t format_channel_bits(uint32_t format);
// 8_24, 8_24_FLOAT, 24_8, 24_8_FLOAT and X24_8_32_FLOAT: the depth-like formats that bypass blending.
bool format_is_depth_like(uint32_t format);

// CB_COLORn_INFO for a format (11.2): BLEND_CLAMP, BLEND_BYPASS, SIMPLE_FLOAT, SOURCE_FORMAT, COMPRESSION with an FMASK, RAT.
// False for an unknown FORMAT code or number type.
[[nodiscard]] bool color_info(const ColorFormat& format, surface::ArrayMode mode, bool fmask, bool rat, uint32_t* out);
// True when the pixel shader must export 16-bit values for the format (SOURCE_FORMAT = EXPORT_4C_16BPC).
bool exports_16bpc(const ColorFormat& format);

struct ColorMetadata {
  bool present = false;
  uint64_t address = 0;           // GPU address, 256-byte aligned
  uint32_t slice_tile_max = 0;    // CMASK_SLICE TILE_MAX / FMASK_SLICE TILE_MAX
  uint32_t bank_height = 1;       // FMASK only: the FMASK surface's bank height (1, 2, 4, 8)
};

struct ColorTarget {
  const surface::SurfaceLayout* layout = nullptr;   // the colour surface (non-null)
  uint64_t base = 0;              // GPU address of the surface (256-byte aligned)
  uint32_t level = 0;
  uint32_t first_layer = 0, last_layer = 0;
  uint32_t samples = 1;           // 1, 2, 4, 8 (MSAA colour; Cayman writes it into ATTRIB)
  bool non_displayable = true;    // NON_DISP_TILING_ORDER for a tiled surface (the surface's choice)
  ColorFormat format;
  ColorMetadata cmask;            // targets 0-7 only
  ColorMetadata fmask;            // targets 0-7 only; sets COMPRESSION
  uint32_t clear_word[4] = {0, 0, 0, 0};   // CLEAR_WORD0..3 (targets 0-7)
};

// The registers of colour target `index` (BASE..DIM, and CMASK..CLEAR_WORD3 on 0-7). Without CMASK the CMASK base is the colour
// base and its slice 0; without FMASK the FMASK base is the colour base and its slice the colour SLICE_TILE_MAX.
[[nodiscard]] FbError build_color_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, uint32_t index,
                                         const ColorTarget& target, StateWrites* out);
// An unused target: CB_COLORn_INFO = 0 (format INVALID).
[[nodiscard]] FbError build_unused_color_target(uint32_t index, StateWrites* out);

// A buffer bound as a colour target (RAT/UAV, 11.2): linear aligned, the pitch aligned to max(64, pipe_interleave / element bytes)
// elements, DIM = elements - 1, NON_DISP_TILING_ORDER, BLEND_BYPASS and RAT set, the FMASK base the colour base; and the immediate
// buffer register CB_IMMEDn_BASE.
struct RatTarget {
  uint64_t base = 0;              // 256-byte aligned
  uint64_t immediate_base = 0;    // the immediate buffer, 256-byte aligned
  uint32_t elements = 0;          // > 0
  uint32_t element_bytes = 4;     // 1, 2, 4, 8 or 16
  ColorFormat format;
};
// The pitch in elements the RAT layout uses.
uint32_t rat_pitch_elements(const surface::TilingConfig& config, uint32_t elements, uint32_t element_bytes);
[[nodiscard]] FbError build_rat_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, uint32_t index,
                                       const RatTarget& target, StateWrites* out);

// CB_TARGET_MASK: (blend colour-write mask AND a nibble per bound target) OR the RAT mask shifted past the `colour_targets` bound
// colour targets. `write_mask` holds 4 bits per target, `bound` one bit per target, `rat_mask` 4 bits per RAT.
uint32_t target_mask(uint32_t write_mask, uint32_t bound, uint32_t colour_targets, uint32_t rat_mask);
// CB_SHADER_MASK: a nibble for every target the pixel shader exports (one bit per target in `exported`). It must match the
// shader exactly, so it is computed from the shader's export list only.
uint32_t shader_mask(uint32_t exported);
[[nodiscard]] FbError build_target_masks(uint32_t target_mask_value, uint32_t shader_mask_value, StateWrites* out);

// --- 11.3 depth and stencil --------------------------------------------------------------------------------------------------

enum class DepthFormat : uint8_t { Z16 = 1, Z24 = 2, Z32Float = 3 };

struct DepthTarget {
  const surface::SurfaceLayout* layout = nullptr;   // the depth surface; its stencil plane when `stencil`
  uint64_t base = 0;              // GPU address of the surface (256-byte aligned)
  uint32_t level = 0;
  uint32_t first_layer = 0, last_layer = 0;
  uint32_t samples = 1;           // 1..8, Cayman 16
  DepthFormat format = DepthFormat::Z24;
  bool stencil = false;           // STENCIL_8 plane (the layout must have one)
  bool htile = false;
  uint64_t htile_base = 0;        // 256-byte aligned
  uint32_t depth_clear = 0;       // DB_DEPTH_CLEAR, the IEEE bits of the float clear value
};
// DB_Z_INFO .. DB_DEPTH_SLICE, DB_DEPTH_VIEW, DB_HTILE_DATA_BASE, DB_HTILE_SURFACE, DB_PRELOAD_CONTROL and DB_DEPTH_CLEAR.
[[nodiscard]] FbError build_depth_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, const DepthTarget& target,
                                         StateWrites* out);
// No depth buffer: Z and stencil formats INVALID, HTILE surface and preload control 0.
[[nodiscard]] FbError build_null_depth_target(StateWrites* out);

struct DbControlState {
  bool occlusion_query = false;   // PERFECT_ZPASS_COUNTS, NOOP_CULL_DISABLE (else ZPASS_INCREMENT_DISABLE)
  uint32_t samples = 1;           // Cayman SAMPLE_RATE = log2 samples (with occlusion queries)
  bool alpha_test = false;        // FORCE_SHADER_Z_ORDER
  bool depth_copy = false, stencil_copy = false;   // decompression through CB
  uint32_t copy_sample = 0;       // COPY_SAMPLE with a copy (0..7)
  bool copy_centroid = false;
  bool in_place_decompress = false;   // DEPTH/STENCIL_COMPRESS_DISABLE and DISABLE_PIXEL_RATE_TILES
  bool depth_clear = false, stencil_clear = false; // fast clear
};
struct DbControlWords {
  uint32_t render_control = 0, count_control = 0, render_override = 0;
};
[[nodiscard]] bool db_control_words(const AmdEvergreenChip& chip, const DbControlState& state, DbControlWords* out);
[[nodiscard]] FbError build_db_control(const AmdEvergreenChip& chip, const DbControlState& state, StateWrites* out);

// Polygon offset (11.3): the scale of the units (2 for 24-bit, 4 for 16-bit, 1 for float depth) and PA_SU_POLY_OFFSET_DB_FMT_CNTL.
uint32_t poly_offset_units_scale(DepthFormat format);
uint32_t poly_offset_db_fmt_cntl(DepthFormat format);

// --- 11.4 multisampling ------------------------------------------------------------------------------------------------------

// The packed sample-location dwords of the pattern of `samples` (2, 4, 8, 16) on the path of `cayman`: 1 dword for 2x/4x, 2 for 8x,
// 4 for 16x. False for a count the path does not have (16 on Evergreen, or not a power of two from 2).
[[nodiscard]] bool sample_pattern(uint32_t samples, bool cayman, uint32_t out[4], uint32_t* dwords);
// MAX_SAMPLE_DIST of the pattern (0 for one sample).
uint32_t max_sample_distance(uint32_t samples, bool cayman);
// One packed (x, y) pair decoded back: x and y in 1/16 pixel from -8 to 7.
struct SampleLocation {
  int32_t x = 0, y = 0;
};
SampleLocation decode_sample(uint32_t dword, uint32_t sample_in_dword);

struct MsaaState {
  uint32_t samples = 1;            // 1, 2, 4, 8; Cayman also 16
  uint32_t ps_iter_samples = 1;    // samples the pixel shader runs per pixel (1 = pixel rate, up to `samples`)
  uint32_t overrasterization = 0;  // Cayman OVERRASTERIZATION_AMOUNT (0..7)
};
// Sample locations, PA_SC_LINE_CNTL, PA_SC_AA_CONFIG, PA_SC_MODE_CNTL_1 and, on Cayman, DB_EQAA.
[[nodiscard]] FbError build_msaa_state(const AmdEvergreenChip& chip, const MsaaState& state, StateWrites* out);

// --- 11.5 blend, rasterizer, viewport ----------------------------------------------------------------------------------------

enum class CbMode : uint8_t { Disable = 0, Normal = 1, EliminateFastClear = 2, Resolve = 3, Decompress = 4, FmaskDecompress = 5 };
inline constexpr uint32_t kRop3Copy = 0xCC;
// CB_COLOR_CONTROL: `rop3` the logic op (kRop3Copy when logic ops are off), the mode.
uint32_t cb_color_control(CbMode mode, uint32_t rop3);

struct BlendTarget {
  bool enable = false;
  uint32_t color_src = 1, color_dst = 0, color_func = 0;   // BLEND_* and COMB_* codes
  uint32_t alpha_src = 1, alpha_dst = 0, alpha_func = 0;
  bool separate_alpha = false;
};
// CB_BLENDn_CONTROL; false for a factor or function code outside the companion's tables.
[[nodiscard]] bool cb_blend_control(const BlendTarget& blend, uint32_t* out);
// CB_COLOR_CONTROL and CB_BLEND0..7_CONTROL (independent blend on all targets).
[[nodiscard]] FbError build_blend_state(CbMode mode, uint32_t rop3, const BlendTarget (&targets)[kFullColorTargets], StateWrites* out);

// DB_ALPHA_TO_MASK: offsets 3,1,0,2 with OFFSET_ROUND when dithered, else 2,2,2,2.
uint32_t db_alpha_to_mask(bool enable, bool dithered);
// PA_SU_POINT_SIZE (12.4 half size in both halves) for a diameter in 1/16 pixel; PA_SU_LINE_CNTL for a width in 1/16 pixel.
uint32_t pa_su_point_size(uint32_t diameter_16ths);
uint32_t pa_su_line_cntl(uint32_t width_16ths);
// SPI_INTERP_CONTROL_0: point sprites (override X=2 Y=3 Z=0 W=1, PNT_SPRITE_TOP_1 for an upper-left sprite origin), flat shading.
uint32_t spi_interp_control_0(bool sprite, bool sprite_top_1, bool flat_shade);
// PA_SU_VTX_CNTL's register on the path and its value (PIX_CENTER, ROUND_MODE to even, QUANT_MODE 1/256).
uint32_t pa_su_vtx_cntl_register(const AmdEvergreenChip& chip);
uint32_t pa_su_vtx_cntl(bool half_pixel_center);
[[nodiscard]] FbError build_raster_state(const AmdEvergreenChip& chip, bool half_pixel_center, uint32_t point_diameter_16ths,
                                         uint32_t line_width_16ths, bool sprite, bool sprite_top_1, bool flat_shade, StateWrites* out);

struct Scissor {
  uint32_t minx = 0, miny = 0, maxx = 0, maxy = 0;   // maxx/maxy exclusive
};
// Clamps to 16384 and applies the 11.5 rules: maxx 0 -> minx 1; maxy 0 -> miny 1; Cayman widens 1x1 (maxx = maxy = 1) to maxx 2.
Scissor fix_scissor(const AmdEvergreenChip& chip, Scissor scissor);
// PA_SC_VPORT_SCISSOR_n_TL/BR for viewport `index` after fix_scissor.
[[nodiscard]] FbError build_viewport_scissor(const AmdEvergreenChip& chip, uint32_t index, const Scissor& scissor, StateWrites* out);
// PA_SC_WINDOW_SCISSOR for a framebuffer of `width` x `height` (Cayman writes a 1x1 framebuffer as (0,0)-(2,1)).
[[nodiscard]] FbError build_window_scissor(const AmdEvergreenChip& chip, uint32_t width, uint32_t height, StateWrites* out);

// The Cayman 1x1 workaround of 11.5: while it applies, PA_SC_CLIPRECT_RULE passes only pixels outside cliprect 0 and cliprect 0 is
// (1,0)-(2,1), so the column added by the widening is rejected; when it stops applying the rule goes back to 0xFFFF. Remembers what
// the CP last received and writes only on a change. Evergreen never needs it.
inline constexpr uint32_t kCliprectRuleAll = 0xFFFF;
inline constexpr uint32_t kCliprectRuleOutside0 = 0x5555;
class AmdEvergreenCliprectWorkaround {
 public:
  explicit AmdEvergreenCliprectWorkaround(const AmdEvergreenChip& chip) : cayman_(chip.cayman_path()) {}
  // Whether the workaround applies to a draw: a 1x1 framebuffer or a viewport scissor exactly (0,0)-(1,1), and no window
  // rectangles.
  bool applies(uint32_t fb_width, uint32_t fb_height, bool unit_viewport_scissor, bool window_rectangles) const;
  // Appends the writes for the draw's condition when it differs from the last one. False when the list overflowed.
  [[nodiscard]] FbError update(bool apply, StateWrites* out);
  bool active() const { return active_; }

 private:
  bool cayman_ = false;
  bool active_ = false;
};

}  // namespace hardware::amd_evergreen::framebuffer
