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

// GMEM (tiled) and bypass rendering of one A3xx batch (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.10, 11.12, 16), over the bin layout and the VSC
// pipes of AdrenoA3xxBins:
//
//   - the plan: the bin layout of the framebuffer's buffers in GMEM, the pipes, and whether hardware binning is used;
//   - the binning pass (steps 1-12) with the A320 dummy resolve-pass draw before and after it (16);
//   - per bin: RB_MODE_CONTROL, the restore of the buffers whose contents are loaded, the depth / stencil GMEM registers, the bin selection
//     (visibility stream or none, CP_SET_BIN), the colour targets in GMEM, the window offset and screen scissor, the rendering stream, the resolve
//     of the buffers that are stored;
//   - the resolve (GMEM to memory) with RB_COPY_CONTROL / RB_COPY_DEST_* per buffer and a RECTLIST draw, 32-bit float depth with DEPTH32_RESOLVE;
//   - the restore (memory to GMEM): a textured rectangle over the bin per buffer, depth and stencil through their colour views (Z24 as RGBA8, Z16 as
//     RG8, S8 as R8) and 32-bit float depth through a shader that writes gl_FragDepth;
//   - bypass rendering straight to memory with GMEM_BYPASS and BIN_WIDTH = the colour pitch in pixels.
//
// The two draw streams are built by the caller (AdrenoA3xxGraphicsDevice) as indirect buffers: the binning stream (the binning-pass program and the
// draws with VIS_CULL ignore) and the rendering stream (every state the draws need, then the draws with VIS_CULL use when hardware binning is used).
// The rendering stream is called once per bin after the restore and the per-bin registers, so it must set again everything a restore or resolve
// changes: program, vertex fetch, textures, viewport, scissors, rasterizer, depth / stencil / blend, RB_RENDER_CONTROL (ENABLE_GMEM and BIN_WIDTH
// patched in with patch_bin_width).
//
// The blit programs are linked here for each buffer's format from the ShaderInfo of four small shaders the caller compiled with the ir3 unit:
// a solid program (position only; the FS writes a constant colour) for the resolve and the A320 workaround, a blit program (position and GENERIC[0]
// texture coordinate; the FS writes the sample of texture 0) for colour, depth and stencil restores, and a depth-blit FS (writes depth from the
// sample's x) for 32-bit float depth. Their vertex data is a kernel buffer the caller fills with fill_blit_vertices().
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kCopyAlignment = 32;              // RB_COPY_DEST_BASE / PITCH and RB_MRT[n].BUF_BASE / pitch are stored >> 5
inline constexpr uint32_t kMaxBinWidthField = 255 * 32;     // RB_RENDER_CONTROL.BIN_WIDTH: 8 bits of 32 pixels
inline constexpr uint32_t kA320ScratchPitch = 128;          // the A320 workaround's copy destination (16): pitch 128, RGBA8 linear
inline constexpr uint32_t kA320ScratchBytes = kA320ScratchPitch;   // one row of 32 pixels
// The blit vertex buffer (fill_blit_vertices): three positions (x, y, z floats) then the restore's texture coordinates (s0, t0, s1, t1), which the
// restore rewrites with CP_MEM_WRITE for each bin.
inline constexpr uint32_t kBlitPositionStride = 12, kBlitPositions = 3;
inline constexpr uint32_t kBlitTexcoordOffset = kBlitPositionStride * kBlitPositions;   // 36
inline constexpr uint32_t kBlitTexcoordStride = 8;
inline constexpr uint32_t kBlitVertexBytes = kBlitTexcoordOffset + 2 * kBlitTexcoordStride;   // 52

enum class GmemError : uint8_t {
  None,
  BadArgument,      // a missing stream, program or buffer, an unaligned address or pitch
  BadFramebuffer,   // an empty or oversized framebuffer, a format that cannot be rendered, a depth / stencil combination that does not exist
  DoesNotFit,       // even 32 x 32 bins of these buffers are larger than GMEM
  BadProgram,       // a blit program that does not link for a buffer's format
  BadTexture,       // a restore source the texture unit cannot sample
};
const char* gmem_error_name(GmemError error);

// One buffer of the framebuffer in memory: the level / layer that is rendered.
struct GmemSurface {
  Format format = Format::Count;   // Count: none
  uint32_t address = 0;            // 32-byte aligned
  uint32_t pitch = 0;              // bytes per row, a multiple of 32
  bool tiled = false;              // TILE_4X4 in memory (else linear)
  bool bound() const { return format != Format::Count; }
};

struct GmemFramebuffer {
  uint32_t width = 0, height = 0;
  GmemSurface colour[kMaxColourTargets];
  uint32_t colour_count = 0;       // MRT count: targets 0 .. colour_count - 1 (an unbound one in between is skipped)
  GmemSurface depth;               // depth or packed depth/stencil (Z16, Z24X8, Z24S8, Z32F, the Z32F part of Z32F_S8X24)
  GmemSurface stencil;             // separate stencil (S8_UINT): alone, or the S8 plane of Z32_FLOAT_S8X24_UINT
};

// What happens to each buffer at the start (load: restore from memory) and end (store: resolve to memory) of the batch.
struct GmemLoadStore {
  bool load_colour[kMaxColourTargets] = {};
  bool load_depth = false, load_stencil = false;
  bool store_colour[kMaxColourTargets] = {true, true, true, true};
  bool store_depth = true, store_stencil = true;
};

struct GmemPlan {
  BinLayout layout;
  PipePlan pipes;
  bool binning = false;            // hardware binning with the VSC pipes
  uint32_t mrt_count = 0;          // RB_MODE_CONTROL.MRT + 1 (at least 1)
};
// 11.10: the bins for the framebuffer's buffers in `gmem_bytes` of GMEM (the render area is the whole framebuffer), the pipes and the binning
// decision (more than 2 bins, the pipes within their limits; `allow_binning` false forces every draw to be replayed for every bin).
[[nodiscard]] GmemError plan_gmem(const GmemFramebuffer& fb, uint32_t gmem_bytes, bool allow_binning, GmemPlan* out);
// The checks plan_gmem makes on the framebuffer (BadFramebuffer, BadArgument).
[[nodiscard]] GmemError check_framebuffer(const GmemFramebuffer& fb);

// The shaders of the blit programs, compiled for this chip and placed in GPU memory (ShaderInfo::address), and the kernel buffers they use.
struct GmemShaders {
  const ShaderInfo* solid_vs = nullptr;   // reads a vec3 position, writes it as POSITION (w = 1)
  const ShaderInfo* solid_fs = nullptr;   // writes a constant COLOR
  const ShaderInfo* blit_vs = nullptr;    // reads a vec3 position and a vec2 texture coordinate, writes POSITION and GENERIC[0]
  const ShaderInfo* blit_fs = nullptr;    // writes the sample of texture 0 at GENERIC[0] to COLOR
  const ShaderInfo* depth_fs = nullptr;   // writes the x of the sample of texture 0 at GENERIC[0] as depth (no colour)
  uint8_t solid_position_regid = 0;       // the VS input registers of the attributes
  uint8_t blit_position_regid = 0, blit_texcoord_regid = 4;
  uint32_t vertices = 0;                  // the blit vertex buffer (kBlitVertexBytes, 4-byte aligned, filled by fill_blit_vertices)
  uint32_t scratch = 0;                   // A320: the workaround's copy destination (kA320ScratchBytes, 32-byte aligned)
};
// Writes the three positions (-1, 1, 0), (1, -1, 0), (-1, -1, 0) and zero texture coordinates. False on a short view.
[[nodiscard]] bool fill_blit_vertices(ByteView memory);

// The visibility-stream buffers of hardware binning (11.10 "Program once per batch").
struct GmemVisibility {
  uint32_t size_address = 0;              // kVscSizeBufferBytes, 4-byte aligned
  ArrayView<const uint32_t> pipe_data;    // one stream buffer per pipe
  uint32_t pipe_data_bytes = 0;           // the size of each (more than 32)
};

struct GmemStreams {
  uint32_t binning = 0, binning_dwords = 0;       // the binning stream (with hardware binning)
  uint32_t rendering = 0, rendering_dwords = 0;   // the rendering stream
};

struct GmemBatch {
  const GmemPlan* plan = nullptr;
  const GmemFramebuffer* fb = nullptr;
  GmemLoadStore ops;
  const GmemShaders* shaders = nullptr;
  GmemVisibility visibility;                      // with plan->binning
  GmemStreams streams;
  uint32_t query_base = 0;                        // non-zero: CP_SCRATCH_REG4 = this at the start of each bin (11.12)
  bool serpentine = true;                         // every other row of bins right to left (texture-cache locality, 11.10)
};

// --- the pieces (exposed for the tests; emit_gmem_batch strings them together) ---

// 16, A320 with hardware binning: the dummy resolve-pass draw with the solid program into the scratch destination.
void emit_a320_binning_workaround(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemPlan& plan, const GmemShaders& shaders);
// 11.10 "Binning pass", steps 1-12 (VSC setup excluded: emit_vsc_setup).
void emit_binning_pass(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch);
// 11.10 "Per bin" step 3: RB_DEPTH_INFO / PITCH and RB_STENCIL_INFO / PITCH for the GMEM buffers (0 where there is none).
void emit_bin_depth_stencil(adreno_cs::StreamWriter& out, const GmemPlan& plan, const GmemFramebuffer& fb);
// 11.10 "Per bin" step 6: RB_MRT[n].BUF_INFO / BUF_BASE in TILE_32X32 at the GMEM offsets and SP_FS_IMAGE_OUTPUT[n] (0 for unbound targets).
void emit_bin_colour_targets(adreno_cs::StreamWriter& out, const GmemPlan& plan, const GmemFramebuffer& fb);
// 11.10 "Restore" of the loaded buffers into GMEM for bin (column, row).
void emit_restore(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch, uint32_t column, uint32_t row);
// 11.10 "Resolve" of the stored buffers of the bin just rendered.
void emit_resolve(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch);
// Everything of one bin, steps 1-9.
void emit_bin(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch, uint32_t column, uint32_t row);
// The whole GMEM batch: (binning) the VSC registers and the binning pass, then every bin. Errors are recorded in the writer (BadArgument); check
// the batch first with check_batch for the reason.
void emit_gmem_batch(adreno_cs::StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch);
[[nodiscard]] GmemError check_batch(const ChipConfig& chip, const GmemBatch& batch);

// --- bypass ---

// The BIN_WIDTH of bypass rendering: colour target 0's pitch in pixels (a multiple of 32 up to 8160), or empty.
[[nodiscard]] Optional<uint32_t> bypass_bin_width(const GmemFramebuffer& fb);
// 11.10 "Bypass": a colour-only framebuffer rendered straight to memory, then the rendering stream. Refuses (BadFramebuffer) depth or stencil
// buffers (the document describes bypass for colour targets only) and a pitch BIN_WIDTH cannot carry.
[[nodiscard]] GmemError check_bypass(const GmemFramebuffer& fb, const GmemStreams& streams);
void emit_bypass_batch(adreno_cs::StreamWriter& out, const GmemFramebuffer& fb, const GmemStreams& streams);

}  // namespace hardware::adreno_a3xx
