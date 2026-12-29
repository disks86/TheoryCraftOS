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

// The render passes of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Render modes and tiling", "Restore state", "Clears and blits", and the
// LRZ clear of "Depth, stencil, LRZ, blending"), emitted into a command buffer through adreno_cs::StreamWriter:
//
//   emit_render_mode / emit_uche_flush / emit_lrz_flush   the three small sequences every pass uses
//   emit_restore_state                                    the state at the start of every batch, in the document's order, with the chip conditions
//   compute_bin_layout                                    bins that fit GMEM (64 x 32 granularity, at most 1024 x 1024, every buffer at a 16 KiB
//                                                         boundary), and the VSC pipes for hardware binning; use_hardware_binning() is Mesa's rule
//   emit_sysmem_pass / emit_gmem_pass                     a whole pass around the caller's draw IB: bypass, or bins with restore (mem2gmem), fast
//                                                         clears, render and resolve (gmem2mem), with the binning pass when it is used
//   emit_lrz_clear                                        the LRZ buffer cleared to a depth value through the colour path
//   emit_buffer_copy / emit_image_copy                    the 2D engine (CP_BLIT inside BLIT2D ... END2D)
//
// The draws themselves (state, shaders, draw packets) are in IBs the caller built; a pass calls them once (sysmem) or once per bin (GMEM). The
// binning pass calls the caller's binning IB (the same draws with a position-only vertex shader). Every event "with a timestamp" writes the next
// value of RenderContext::timestamp to RenderContext::timestamp_address, as Mesa does with its context seqno.
//
// No floating point: clear values come packed in the target format, the restore state's point sizes are fixed-point constants.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLimits.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a5xx {

enum class RenderError : uint8_t {
  None,
  BadArgument,     // a value the registers cannot hold (pitch not a multiple of 64, a rectangle outside 15 bits, misaligned address, ...)
  GmemTooSmall,    // the buffers do not fit GMEM even with 64 x 32 bins
  Unsupported,     // what the document says the hardware path does not do (a fast clear of Z32F, a 2D copy between formats, ...)
  Stream,          // the command writer failed (out of memory); StreamWriter::error() has the cause
};
const char* render_error_name(RenderError error);

// The values the restore state and the CCU layout depend on. `hbb` is the highest bank bit (13 to 16, section 9).
struct RenderContext {
  const ChipInfo* chip = nullptr;
  uint8_t hbb = 0;
  uint64_t timestamp_address = 0;   // 4-byte aligned scratch the timestamped events write to
  uint32_t timestamp = 0;           // the last value written; every timestamped event writes ++timestamp
  bool valid() const { return chip != nullptr && hbb >= 13 && hbb <= 16 && timestamp_address != 0 && (timestamp_address & 3) == 0; }
};

struct GpuRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

inline constexpr uint32_t kGmemAlignment = 16 * 1024;
inline constexpr uint32_t kBinWidthAlign = 64, kBinHeightAlign = 32, kMaxBinExtent = 1024;
inline constexpr uint32_t kMaxVscPipes = 16, kMaxPipeExtent = 15, kMaxBinsPerPipe = 32;
inline constexpr uint32_t kVscSizeBufferBytes = 64;   // 4 bytes per pipe
inline constexpr uint32_t kVscPipeDataBytes = 128 * 1024;   // Mesa's buffer per pipe
inline constexpr uint32_t kVscPipeDataSlack = 32;           // VSC_PIPE_DATA_LENGTH = size - 32
inline constexpr uint32_t kMaxRegisterCoordinate = 0x7FFF;  // the 15-bit X/Y fields of the scissor, resolve and window-offset registers

// One colour target in memory, with what the pass does to it. `cpp` counts every sample (bytes per pixel of the GMEM copy).
struct ColorTarget {
  uint64_t address = 0;             // 64-byte aligned
  uint32_t pitch = 0;               // bytes, multiple of 64
  uint32_t array_pitch = 0;         // bytes, multiple of 64
  uint8_t color_format = 0;         // a5xx_color_fmt
  uint8_t swap = 0;                 // a3xx_color_swap
  uint8_t cpp = 4;                  // 1 to 16 (samples included)
  bool srgb = false;
  bool tiled = false;               // TILE5_3 in memory
  bool load = false;                // restore the old contents into GMEM
  bool store = true;                // resolve to memory at the end of the bin
  bool clear = false;               // fast-clear in GMEM before the draws
  uint8_t clear_mask = 0xF;         // RB_CLEAR_CNTL MASK
  uint32_t clear_value[4] = {};     // RB_CLEAR_COLOR_DW0..3, packed in the target format
};

// The depth buffer (and the separate stencil of Z32F_S8). Z24S8 keeps its stencil inside the depth buffer.
struct DepthTarget {
  bool present = false;
  DepthFormat format = DepthFormat::Z24S8;
  uint64_t address = 0;
  uint32_t pitch = 0, array_pitch = 0;
  bool load = false, store = true, clear = false;
  uint8_t clear_mask = 0xF;
  uint32_t clear_value = 0;         // packed: Z16, or Z24 | S8 << 24
  bool separate_stencil = false;    // Z32F_S8: a 1-byte-per-pixel stencil surface
  uint64_t stencil_address = 0;
  uint32_t stencil_pitch = 0, stencil_array_pitch = 0;
  bool stencil_load = false, stencil_store = true, stencil_clear = false;
  uint32_t stencil_clear_value = 0;
};

struct Framebuffer {
  ColorTarget color[kMaxRenderTargets];
  uint8_t color_count = 0;
  DepthTarget depth;
  uint32_t width = 0, height = 0;
  uint8_t samples = 1;              // 1, 2 or 4
};

struct VscPipe {
  uint32_t x = 0, y = 0;            // first bin
  uint8_t w = 0, h = 0;             // bins
};

struct BinLayout {
  GpuRect area;
  uint32_t bin_width = 0, bin_height = 0;
  uint32_t bins_x = 0, bins_y = 0;
  uint32_t color_offset[kMaxRenderTargets] = {};
  uint32_t depth_offset = 0, stencil_offset = 0;
  uint32_t gmem_used = 0;
  // VSC pipes; pipe_count 0 when the bins cannot be covered by 16 pipes of at most 15 x 15 (no hardware binning then).
  VscPipe pipe[kMaxVscPipes];
  uint8_t pipe_count = 0;
  uint32_t bin_count() const { return bins_x * bins_y; }
  // The pipe holding bin (bx, by) and the bin's index inside it.
  [[nodiscard]] bool pipe_of(uint32_t bx, uint32_t by, uint32_t* pipe_index, uint32_t* index_in_pipe) const;
};

[[nodiscard]] RenderError compute_bin_layout(const ChipInfo& chip, const Framebuffer& fb, GpuRect area, BinLayout* out);
// Mesa's rule: the area starts at (0, 0), every pipe is at most 15 x 15 bins and 32 bins, more than 2 bins, at least one draw.
bool use_hardware_binning(const BinLayout& layout, uint32_t draw_count);

// The caller's IBs: the draws, and for hardware binning the same draws with a position-only vertex shader and the VSC buffers.
struct IbRef {
  uint64_t address = 0;
  uint32_t dwords = 0;
  bool valid() const { return address != 0 && (address & 3) == 0 && dwords != 0 && dwords <= adreno_cs::kMaxIbDwords; }
};
struct BinningBuffers {
  IbRef binning_ib;
  uint64_t size_buffer = 0;                  // kVscSizeBufferBytes, 4-byte aligned
  uint64_t pipe_data[kMaxVscPipes] = {};     // kVscPipeDataBytes each
  uint32_t pipe_data_bytes = kVscPipeDataBytes;
};

struct PassOptions {
  bool fragment_reads_framebuffer = false;   // GRAS_SC_CNTL FLUSH_PER_OVERLAP
  uint32_t draw_count = 0;                   // for use_hardware_binning
  const BinningBuffers* binning = nullptr;   // nullptr: no hardware binning
};

// Whether emit_gmem_pass runs the binning pass: buffers given and use_hardware_binning(). The draw IB must then use USE_VISIBILITY.
bool gmem_pass_uses_binning(const BinLayout& layout, const PassOptions& options);

// --- Small sequences ---
void emit_render_mode(adreno_cs::StreamWriter& out, uint32_t mode);   // render_mode_cmd
void emit_uche_flush(adreno_cs::StreamWriter& out);
void emit_lrz_flush(adreno_cs::StreamWriter& out);
// CP_EVENT_WRITE `event` with the next timestamp (CCU_RESOLVE, PC_CCU_FLUSH_*_TS, CACHE_FLUSH_TS).
void emit_timestamped_event(adreno_cs::StreamWriter& out, RenderContext& ctx, uint8_t event);

// RB_RENDER_CNTL / GRAS_SC_CNTL values of "Render control".
constexpr uint32_t render_cntl(bool binning, bool blit) {
  return blit ? 0u : (0x8u | (binning ? (1u << 0) | (1u << 7) : 0u));
}
constexpr uint32_t sc_cntl(bool binning, bool reads_framebuffer) { return 0x8u | (binning ? 1u : 0u) | (reads_framebuffer ? 1u << 6 : 0u); }

// The restore state (11), every batch.
[[nodiscard]] RenderError emit_restore_state(adreno_cs::StreamWriter& out, const RenderContext& ctx);

// The MSAA registers of the three blocks for `samples` (1, 2 or 4).
[[nodiscard]] RenderError emit_msaa_state(adreno_cs::StreamWriter& out, uint8_t samples);

// --- Passes ---
[[nodiscard]] RenderError emit_sysmem_pass(adreno_cs::StreamWriter& out, RenderContext& ctx, const Framebuffer& fb, const IbRef& draws,
                                           const PassOptions& options);
[[nodiscard]] RenderError emit_gmem_pass(adreno_cs::StreamWriter& out, RenderContext& ctx, const Framebuffer& fb, const BinLayout& layout,
                                         const IbRef& draws, const PassOptions& options);

// The colour format that moves a depth or stencil surface between GMEM and memory (the Formats companion).
constexpr uint32_t depth_resolve_format(DepthFormat format) { return format == DepthFormat::Z16 ? 0x15u : format == DepthFormat::Z24S8 ? 0x30u : 0x4au; }
inline constexpr uint32_t kStencilResolveFormat = 0x03;   // RB5_R8_UNORM

// --- LRZ clear (part of the prologue when depth is cleared) ---
struct LrzClear {
  uint64_t buffer = 0;              // the LRZ buffer (its fast-clear area first, LrzLayout::data_offset)
  uint32_t pitch = 0, height = 0;   // LrzLayout
  uint64_t bytes = 0;
  uint16_t depth_z16 = 0;           // the clear depth as Z16
};
[[nodiscard]] RenderError emit_lrz_clear(adreno_cs::StreamWriter& out, RenderContext& ctx, const LrzClear& clear);

// --- 2D engine ---
inline constexpr uint32_t kBlitRowMaxBytes = 0x4000 - 0x40;
inline constexpr uint32_t kBlitBufferArrayPitch = 128;
// Copies `bytes` from `src` to `dst` as 1-pixel-high R8 rows of at most 0x4000 - 0x40 bytes; each row starts at a 64-byte aligned base with the
// address's low six bits as its X offset, so neither address needs an alignment.
[[nodiscard]] RenderError emit_buffer_copy(adreno_cs::StreamWriter& out, const RenderContext& ctx, uint64_t dst, uint64_t src, uint64_t bytes);
struct BlitSurface {
  uint64_t address = 0;
  uint32_t pitch = 0, array_pitch = 0;   // bytes, multiples of 64
  uint32_t width = 0, height = 0;
  uint8_t color_format = 0, swap = 0;
  bool srgb = false, tiled = false;
};
// A same-format copy of `src_rect` to (`dst_x`, `dst_y`), without scaling or blending. Unsupported for formats whose 2D intermediate format the
// document does not give (packed 5/6/10/11-bit formats).
[[nodiscard]] RenderError emit_image_copy(adreno_cs::StreamWriter& out, const RenderContext& ctx, const BlitSurface& dst, uint32_t dst_x, uint32_t dst_y,
                                          const BlitSurface& src, GpuRect src_rect);
// The 2D intermediate format (adreno_2d_ifmt) of a colour format, and the SP output type; empty for the packed formats.
struct TwoDFormat {
  uint8_t ifmt = 0;        // adreno_2d_ifmt
  uint8_t output_type = 0; // adreno_2d_output_ifmt_type
  bool half = false;       // SP_A2D_OUTPUT_INFO HALF_PRECISION
};
[[nodiscard]] Optional<TwoDFormat> two_d_format(uint32_t color_format, bool srgb);

}  // namespace hardware::adreno_a5xx
