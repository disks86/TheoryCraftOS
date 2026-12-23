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

// LRZ, the low-resolution depth buffer of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.6): its layout and fast-clear buffer, the
// buffer registers, clears (fast, partial and through the 2D engine) and the per-draw GRAS_LRZ_CNTL / Z_MODE decision.
//
// Points the document leaves open, taken from Turnip (status file): A6xx fast-clears only to depth 0.0 and 1.0; the flag bits not covered by
// the 512-byte flag area are cleared with the 2D engine from the first uncovered 128-byte block of each layer (the cover ends on a 64 KiB
// boundary); after a normal clear the flag area is filled with ones (every block "not fast-cleared") so that a later pass that enables fast
// clear reads memory; Z_WRITE_ENABLE carries the draw's depth-write state; DIR_WRITE is set with depth writes on direction-tracking parts;
// the LRZ test is skipped (not invalidated) for EQUAL, NEVER, and ALWAYS/NOT_EQUAL without depth writes, and for a direction change without
// depth writes; stencil that may kill fragments disables LRZ writes for the rest of the pass.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kLrzBlockPixels = 8;
inline constexpr uint32_t kLrzAlignBlocks = 32;
inline constexpr uint32_t kLrzFlagBytes = 512;          // the fast-clear flag area
inline constexpr uint32_t kLrzFlagBlockBytes = 128;     // LRZ bytes per flag bit
inline constexpr uint32_t kLrzMetadataBytes = 6;        // u8 direction, u8 pad, u32 saved GRAS_LRZ_DEPTH_VIEW
inline constexpr uint32_t kLrzBufferAlign = 256;        // GRAS_LRZ_BUFFER_BASE alignment this driver requires (the array pitch unit)

// Direction-tracking metadata values.
enum class LrzStoredDirection : uint8_t { Disabled = 0, Less = 1, Greater = 2, NotSet = 3 };

struct LrzLayout {
  uint32_t pitch_blocks = 0;       // lrz_pitch (16-bit values per row)
  uint32_t height_blocks = 0;      // lrz_height per layer
  uint32_t layers = 0;
  uint32_t layer_bytes = 0;        // pitch * height * 2
  uint64_t data_bytes = 0;         // layer_bytes * layers
  bool has_fast_clear = false;     // the fast-clear buffer exists (enable_lrz_fast_clear or has_lrz_dir_tracking)
  uint64_t fc_offset = 0;          // from the LRZ base: flags, then metadata
  uint32_t fc_layer_pitch = 0;     // flag bytes per layer: align(layer_bytes >> 7, 512) / 8
  uint64_t fc_full_bytes = 0;      // flag bytes the whole buffer would need
  uint64_t total_bytes = 0;        // data plus the fast-clear buffer, a multiple of 64
  bool fc_fully_covered() const { return fc_full_bytes <= kLrzFlagBytes; }
  uint64_t metadata_offset() const { return fc_offset + kLrzFlagBytes; }
};

// The layout of the LRZ buffer of a depth image (`samples` 1, 2, 4 or 8). Empty when LRZ cannot be used: a zero size, another sample count,
// or `(lrz_height * layers - 1) >> 14` non-zero (the one-blit clear limit; LRZ stays off for such images), or a size beyond 32 bits.
[[nodiscard]] Optional<LrzLayout> lrz_layout(const tables::DeviceProperties& properties, uint32_t width, uint32_t height, uint32_t samples,
                                             uint32_t layers);
// The first LRZ byte of `layer` that the flag area does not cover (layer_bytes when all of it is covered, 0 when none is).
uint32_t lrz_first_uncovered(const LrzLayout& layout, uint32_t layer);

struct LrzView {
  uint32_t base_layer = 0;
  uint32_t layer_count = 1;
  uint32_t mip_level = 0;
};
// GRAS_LRZ_BUFFER_BASE, GRAS_LRZ_BUFFER_PITCH, GRAS_LRZ_FAST_CLEAR_BUFFER_BASE (0 without a fast-clear buffer) and GRAS_LRZ_VIEW_INFO. Refused:
// an unaligned or zero base, a view outside the layout or the fields, a pitch beyond its field.
void emit_lrz_buffer(StreamWriter& out, const LrzLayout& layout, uint64_t base, const LrzView& view);

// Whether a clear to `depth_code` (the 16-bit UNORM LRZ value) can be a fast clear on this layout.
bool lrz_fast_clear_possible(const StreamDevice& device, const LrzLayout& layout, uint16_t depth_code);

// The LRZ clear of a render pass or vkCmdClearDepthStencilImage: on a layout with a fast-clear buffer, GRAS_LRZ_CNTL ENABLE with FC_ENABLE (a
// fast clear) and DISABLE_ON_WRONG_DIR (direction-tracking parts), LRZ_CLEAR, then the rows the flags do not cover with the 2D engine; without
// a fast clear the whole buffer with the 2D engine and the flag area filled with ones. LRZ_FLUSH last. Returns nothing; refusals go into `out`
// (as emit_lrz_buffer). `target` is the scratch the cache-clean time stamps write.
void emit_lrz_clear(StreamWriter& out, const StreamDevice& device, const LrzLayout& layout, uint64_t base, uint16_t depth_code,
                    const EventTarget& target);

// ---- Per-draw state ----
enum class CompareFunc : uint8_t { Never = 0, Less = 1, Equal = 2, LessEqual = 3, Greater = 4, NotEqual = 5, GreaterEqual = 6, Always = 7 };
enum class ZMode : uint8_t { EarlyZ = 0, LateZ = 1, EarlyZLateZ = 2 };
enum class LrzDirection : uint8_t { Unknown, Less, Greater };

// What a render pass has learnt about its LRZ buffer so far. Start a pass with lrz_pass_begin().
struct LrzTracker {
  bool valid = false;               // LRZ can still be tested and written in this pass
  bool write_disabled = false;      // writes are off for the rest of the pass
  bool fast_clear = false;          // the buffer was fast-cleared for this pass
  bool gpu_direction_tracking = false;
  LrzDirection direction = LrzDirection::Unknown;   // the last direction written with depth writes
};
LrzTracker lrz_pass_begin(const tables::DeviceProperties& properties, bool has_lrz_buffer, bool fast_cleared);

struct LrzDrawInput {
  bool depth_test = false;
  bool depth_write = false;
  bool depth_bounds = false;
  CompareFunc depth_func = CompareFunc::Always;
  bool blend_reads_dest = false;        // blending, logic op or partial colour writes read the destination
  bool color_masked = false;            // some colour channels are masked
  bool alpha_to_coverage = false;
  bool shader_writes_depth = false;     // gl_FragDepth without early fragment tests
  bool shader_discards = false;         // discard / kill
  bool depth_or_occlusion_active = false;   // depth testing or an occlusion query is active (for the LATE_Z rule)
  bool stencil_may_kill = false;        // stencil test with a function other than ALWAYS
  bool z32f_s8_stencil_write = false;   // a Z32_FLOAT_S8X24_UINT attachment with stencil writes (QCTDD05884411)
};
struct LrzDrawState {
  uint32_t gras_lrz_cntl = 0;
  uint32_t rb_lrz_cntl = 0;
  ZMode z_mode = ZMode::EarlyZ;
};
// The draw's LRZ state, updating `tracker` (invalidation, write disable, stored direction) in the rules' order.
LrzDrawState lrz_draw_state(LrzTracker& tracker, const LrzDrawInput& input, const tables::DeviceProperties& properties);
// GRAS_LRZ_CNTL, RB_LRZ_CNTL, RB_DEPTH_PLANE_CNTL and GRAS_SU_DEPTH_PLANE_CNTL.
void emit_lrz_draw_state(StreamWriter& out, const LrzDrawState& state);

}  // namespace hardware::adreno_a6xx
