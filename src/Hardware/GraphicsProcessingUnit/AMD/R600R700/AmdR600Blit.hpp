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

#pragma once

// Blits, copies, clears, MSAA resolves and depth decompression of an R600/R700 (docs/Hardware/AMD/R600R700.md 11.15, with the
// rows of section 16 that belong to them). There is no 2D engine: everything but a plain buffer copy is a full-pipeline draw of one
// rectangle (DI_PT_RECTLIST, three vertices of 8 floats: position x, y, z, 1 in window coordinates and a texture coordinate x, y,
// layer, sample) through the identity viewport with the maximum scissor, written into an AmdR600CommandStream.
//
// The blit shaders are built once per chip (build_blit_shaders) into one image the caller uploads; the vertices, clear constants and
// the R6xx resolve scratch metadata go into a CPU-visible upload arena of the caller. Each operation sets all the pipeline state its
// draw needs and leaves it behind: the caller re-emits its own state afterwards (Mesa saves and restores around the helper draws).
//
// What the caller decides from the results: a colour buffer without FMASK cleared by a draw needs no expansion (ClearResult), an R6xx
// MSAA depth buffer is not decompressed but marked clean (DepthFlushResult), and a resolve the hardware cannot do goes through a
// temporary 2D-tiled texture (resolve_in_hardware() false: resolve into the temporary, then blit()).
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Command.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"

namespace hardware::amd_r600 {

// --- Shaders ---------------------------------------------------------------------------------------------------------------------
struct AmdR600BlitProgram {
  AmdR600BufferRef where;        // 256-byte aligned
  AmdR600ProgramInfo info;
};
inline constexpr uint32_t kBlitClearTargets = 8;
inline constexpr uint32_t kBlitFillComponents = 4;
struct AmdR600BlitShaders {
  AmdR600BlitProgram rect_fetch;     // FS: position and texture coordinate (two float4 of vertex buffer 0, stride 32) into R1, R2
  AmdR600BlitProgram rect_vertex;    // VS: CALL_FS, position from R1, parameter 0 (semantic 0) from R2
  AmdR600BlitProgram copy;           // PS: SAMPLE resource 0 / sampler 0 at the unnormalised parameter 0, to colour 0
  AmdR600BlitProgram copy_msaa;      // PS: LD from a 2D (array) MSAA texture at the integer parameter 0, sample in .w, to colour 0
  AmdR600BlitProgram copy_depth;     // PS: SAMPLE as `copy`, .x exported as depth (ARRAY_BASE 61)
  AmdR600BlitProgram pass;           // PS: parameter 0 to colour 0 (the DB copy, expand and resolve draws, whose colour the CB replaces)
  AmdR600BlitProgram empty;          // PS: one masked colour export (depth-only draws)
  AmdR600BlitProgram clear[kBlitClearTargets];          // PS: constant 0 of constant buffer 0 to colours 0..n (clear[n - 1])
  AmdR600BlitProgram fill_fetch[kBlitFillComponents];   // FS: n dwords of vertex buffer 0 (stride 0) into R1 (fill_fetch[n - 1])
  AmdR600BlitProgram fill_vertex[kBlitFillComponents];  // VS: CALL_FS, MEM_STREAM0 of n channels of R1

  // Gives every program the handle of the buffer the image was uploaded to, at `base` (a multiple of 256) in it.
  void place(uint32_t handle, uint64_t base);
};
// Builds every blit program into `image` (cleared first), each at a 256-byte-aligned offset recorded in `shaders` relative to the
// start of the image (handle 0). Fails with the assembler's status.
[[nodiscard]] AmdR600AsmStatus build_blit_shaders(const AmdR600Chip& chip, allocators::IAllocator& allocator, List<uint32_t>& image,
                                                  AmdR600BlitShaders* shaders);

// --- Upload arena ----------------------------------------------------------------------------------------------------------------
// A CPU-visible piece of one of the caller's buffers: `cpu` maps the buffer from `base.offset` on. take() hands out aligned pieces
// front to back; reset() starts again once the GPU is done with the stream that used them.
struct AmdR600UploadArena {
  AmdR600BufferRef base;
  ArrayView<uint32_t> cpu;
  uint64_t used_bytes = 0;

  // `bytes` (a multiple of 4) at a multiple of `alignment` (a power of two, at least 4) from the start of the buffer.
  [[nodiscard]] bool take(uint64_t bytes, uint64_t alignment, AmdR600BufferRef* where, ArrayView<uint32_t>* view);
  void reset() { used_bytes = 0; }
};

// --- Surfaces --------------------------------------------------------------------------------------------------------------------
// One surface as the blitter binds it: where its level 0 is, its layout from surface_layout(), and its metadata.
struct AmdR600BlitSurface {
  AmdR600BufferRef buffer;           // level 0
  AmdR600FormatId format = 0;
  AmdR600Block block;
  AmdR600ArrayMode mode = AmdR600ArrayMode::LinearAligned;
  AmdR600SurfaceKind kind = AmdR600SurfaceKind::Plain2D;
  uint32_t samples = 1;
  bool depth_buffer = false;         // laid out for the DB (TILE_TYPE 1, non-displayable order), bound as a depth target
  const AmdR600SurfaceLayout* layout = nullptr;
  // Colour metadata (MSAA colour buffers have both).
  bool cmask = false, fmask = false;
  AmdR600BufferRef cmask_at, fmask_at;
  uint32_t cmask_block_max = 0, fmask_tile_max = 0;
  // Depth metadata (HTILE of level 0, 9.5).
  bool htile = false;
  AmdR600BufferRef htile_at;
  AmdR600F32 depth_clear_value = kF32One;   // the value DB_DEPTH_CLEAR holds for this buffer's HTILE (its last fast clear)
};

// A box of a level: x, y in pixels; z the first layer, face or slice; w, h, d its size.
struct AmdR600Box {
  int32_t x = 0, y = 0, z = 0;
  int32_t w = 0, h = 0, d = 1;
};

enum class AmdR600BlitStatus : uint8_t {
  Ok,
  BadArgument,      // a level, layer or box outside the surface, mismatched sample counts or sizes, a format the operation cannot take
  Unsupported,      // the hardware cannot do it this way (the caller takes the fallback: CPU copy, temporary resolve target)
  UploadFull,       // the upload arena has no room left
  StreamError,      // the command stream refused a value or ran out of memory (its status() tells which)
};
const char* blit_status_name(AmdR600BlitStatus status);

// --- Decisions of 11.15 ----------------------------------------------------------------------------------------------------------
// A depth buffer the texture unit can sample in place: single-sample 16-bit or 32-bit float depth without stencil.
bool depth_samplable_in_place(AmdR600FormatId format, uint32_t samples);
// The copy (resource_copy_region) format of a surface format: whole blocks of compressed formats as 16_16_16_16 or 32_32_32_32
// UINT, float, signed-normalised and depth/stencil data by element size (R8, R8G8, R8G8B8A8 UNORM, 16_16_16_16 or 32_32_32_32
// UINT), 4:2:2 subsampled formats as R8G8B8A8 UINT at half width; other formats as themselves. `divide_x`/`divide_y`: what
// coordinates and sizes are divided by. False when the format cannot be rendered in any of these ways (a CPU copy is needed).
struct AmdR600CopyFormat {
  AmdR600FormatId format = 0;
  uint32_t divide_x = 1, divide_y = 1;
};
[[nodiscard]] bool copy_format(AmdR600FormatId format, const AmdR600Block& block, AmdR600CopyFormat* out);
// Every condition of 11.15 for resolving `src` into `dst` with the hardware.
struct AmdR600ResolveRequest {
  const AmdR600BlitSurface* src = nullptr;
  const AmdR600BlitSurface* dst = nullptr;
  uint32_t src_level = 0, dst_level = 0;
  AmdR600Box src_box, dst_box;
  bool scissor = false;
  uint8_t colour_mask = 0xF;         // RGBA write mask the API asked for
  bool swizzle = false;              // the API view swizzles
  bool formats_compatible = true;    // same format, or one the resolve may convert to (the caller's decision)
  bool dst_pending_fast_clear = false;
  bool predicated = false;
};
bool resolve_in_hardware(const AmdR600ResolveRequest& request);

// --- The blitter -----------------------------------------------------------------------------------------------------------------
struct AmdR600ClearRequest {
  const AmdR600BlitSurface* colour[8] = {};   // the bound colour buffers, nullptr for none
  uint32_t colour_level[8] = {};
  uint8_t clear_colour = 0;          // which of them to clear (bit n: colour[n])
  uint32_t colour_value[4] = {};     // R, G, B, A as the buffer's export takes them (float bits, or integers for integer formats)
  const AmdR600BlitSurface* depth = nullptr;
  uint32_t depth_level = 0;
  bool clear_depth = false, clear_stencil = false;
  AmdR600F32 depth_value = kF32One;
  uint8_t stencil_value = 0;
  uint32_t first_layer = 0, last_layer = 0;
  AmdR600Box box;                    // w or h 0: the whole level
  bool predicated = false;           // the API asked for conditional rendering
};
struct AmdR600ClearResult {
  uint8_t no_expansion = 0;          // colour buffers without FMASK now cleared by a draw (bit n: colour[n])
  bool depth_fast_cleared = false;   // DB_DEPTH_CLEAR now holds the clear value for the HTILE fast clear
};
struct AmdR600DepthFlushResult {
  bool in_place = false;             // decompressed in place (the depth buffer itself is now samplable)
  bool marked_clean = false;         // R6xx MSAA: not decompressed, only marked clean (Mesa's behaviour; broken on the hardware)
};

class AmdR600Blitter {
 public:
  // `tiling`: the chip's tiling configuration (7.5/7.6), for the R6xx resolve's scratch CMASK and FMASK.
  AmdR600Blitter(const AmdR600Chip& chip, const AmdR600Tiling& tiling, const AmdR600BlitShaders& shaders);

  // Depth decompression of `layers` of `level`: in place when the buffer is samplable, else a copy into `flushed` (a colour-layout
  // surface of the same format and size; may be nullptr only for samplable buffers). `stencil`: the stencil aspect (in place).
  [[nodiscard]] AmdR600BlitStatus flush_depth(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& depth,
                                              const AmdR600BlitSurface* flushed, uint32_t level, uint32_t first_layer,
                                              uint32_t last_layer, bool stencil, AmdR600DepthFlushResult* result);
  // MSAA colour decompression (EXPAND_SAMPLES) of `layers` of `level`.
  [[nodiscard]] AmdR600BlitStatus expand_colour(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& colour,
                                                uint32_t level, uint32_t first_layer, uint32_t last_layer);
  [[nodiscard]] AmdR600BlitStatus clear(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600ClearRequest& request,
                                        AmdR600ClearResult* result);
  // Buffer to buffer with CP_DMA (10.7), split at (1 << 21) - 8 bytes, then WAIT_CP_DMA_IDLE.
  [[nodiscard]] AmdR600BlitStatus copy_buffer(AmdR600CommandStream& cs, AmdR600BufferRef dst, AmdR600BufferRef src, uint64_t bytes);
  // Buffer fill with a stream-out draw: `components` (1..4) dwords repeated over `bytes` from `dst` (offset and size multiples of
  // 4, size a multiple of the value). Unsupported for other sizes (the CPU writes the buffer).
  [[nodiscard]] AmdR600BlitStatus clear_buffer(AmdR600CommandStream& cs, AmdR600UploadArena& upload, AmdR600BufferRef dst, uint64_t bytes,
                                               const uint32_t* value, uint32_t components);
  // resource_copy_region: `src_box` of `src_level` to `dst_level` at (dst_x, dst_y, dst_z), bit-exact. MSAA colour sources are
  // expanded first; a depth/stencil source must already be samplable (flush_depth). Same sample count on both sides.
  [[nodiscard]] AmdR600BlitStatus copy_region(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                              uint32_t dst_level, int32_t dst_x, int32_t dst_y, int32_t dst_z, const AmdR600BlitSurface& src,
                                              uint32_t src_level, const AmdR600Box& src_box);
  // Blit with scaling and format conversion: `src_box` to `dst_box` (layer counts equal), linear or point filtering, the API's
  // formats; honours conditional rendering when `predicated`.
  [[nodiscard]] AmdR600BlitStatus blit(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                       uint32_t dst_level, const AmdR600Box& dst_box, const AmdR600BlitSurface& src, uint32_t src_level,
                                       const AmdR600Box& src_box, bool linear, bool predicated);
  // Hardware MSAA resolve (resolve_in_hardware() must hold); R6xx scratch CMASK (0xCC) and FMASK for the destination come from
  // `upload`.
  [[nodiscard]] AmdR600BlitStatus resolve(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600ResolveRequest& request);

 private:
  struct Rect {
    int32_t x1, y1, x2, y2;
    AmdR600F32 s1, t1, s2, t2, layer, sample;
  };
  [[nodiscard]] AmdR600BlitStatus draw_rect(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const Rect& rect, AmdR600F32 depth,
                                            uint32_t target_width, uint32_t target_height, bool predicated);
  void bind_programs(AmdR600CommandStream& cs, const AmdR600BlitProgram& fetch, const AmdR600BlitProgram& vertex,
                     const AmdR600BlitProgram& ps, uint32_t colour_exports, bool exports_depth, bool reads_parameter);
  void common_state(AmdR600CommandStream& cs, uint32_t samples, uint8_t sample_mask, bool discard);
  void unbind_colour_from(AmdR600CommandStream& cs, uint32_t first);
  void helper_depth_state(AmdR600CommandStream& cs, bool htile);
  void colour_blend(AmdR600CommandStream& cs, uint32_t colour_mask);
  [[nodiscard]] bool colour_target(AmdR600CommandStream& cs, uint32_t n, const AmdR600BlitSurface& s, uint32_t level, uint32_t first,
                                   uint32_t last, AmdR600FormatId format) const;
  [[nodiscard]] bool depth_target(AmdR600CommandStream& cs, const AmdR600BlitSurface& s, uint32_t level, uint32_t first,
                                  uint32_t last, AmdR600F32 clear_value) const;
  [[nodiscard]] bool texture_view(const AmdR600BlitSurface& s, uint32_t level, AmdR600FormatId format, uint32_t divide_x,
                                  uint32_t divide_y, AmdR600TextureView* view) const;
  [[nodiscard]] AmdR600BlitStatus copy_layers(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                              uint32_t dst_level, const AmdR600Box& dst_box, const AmdR600BlitSurface& src,
                                              uint32_t src_level, const AmdR600Box& src_box, AmdR600FormatId dst_format,
                                              AmdR600FormatId src_format, uint32_t divide_x, uint32_t divide_y, bool linear,
                                              bool predicated);
  AmdR600BlitStatus stream_status(const AmdR600CommandStream& cs) const;
  bool rv6x0_depth_quirk() const;

  const AmdR600Chip& chip_;
  const AmdR600Tiling& tiling_;
  const AmdR600BlitShaders& shaders_;
};

}  // namespace hardware::amd_r600
