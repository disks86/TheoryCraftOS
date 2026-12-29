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

// The draw-time rules of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 ("Draw-time rules and per-chip differences") that the
// rectangle draw (IntelGen7RectDraw: constants slots, the Ivy Bridge GT2 GS-enable CS stall, the SF depth format) does not cover:
//
//  - primitive restart: Ivy Bridge / Bay Trail cut-index enable in 3DSTATE_INDEX_BUFFER (only the all-ones cut index of the format;
//    another one needs the caller to split the draw), Haswell 3DSTATE_VF with any cut index;
//  - vertex buffers: the inclusive end address, Ivy Bridge's two extra bytes;
//  - vertex formats fetched in another form on Ivy Bridge and Bay Trail, with the conversion the vertex shader must apply;
//  - 3DSTATE_GS's reorder bit (set on both generations);
//  - samplers: 1D textures wrap T, cube maps (one mode on all three coordinates, CUBE or CLAMP, CLAMP for integer formats before
//    Haswell), the border colour layouts and their alignment;
//  - texture swizzle (Haswell's channel selects; the shader swizzles on Ivy Bridge and Bay Trail);
//  - the pixel shader with side effects (Haswell PS UAV only, the early depth/stencil control);
//  - stream output: the write offsets loaded (LRI, LRM) and saved (SRM), SO_DECL_LIST with the four streams interleaved per row and
//    shorter streams padded with holes;
//  - indirect draws (the 3DPRIM registers by MI_LOAD_REGISTER_MEM, 3DPRIMITIVE's indirect bit) and draw-count predication with
//    MI_PREDICATE (MI_MATH exists only on Haswell);
//  - the end of a render batch (Haswell's CC_STATE_POINTERS workaround, the two PIPE_CONTROLs, MI_BATCH_BUFFER_END).
//
// Every emitter writes all of its commands or nothing (NoSpace).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// --- Primitive restart and the index buffer -------------------------------------------------------------------------------------

enum class IndexFormat : uint8_t { Byte = 0, Word = 1, Dword = 2 };
uint32_t index_bytes(IndexFormat format);
// The all-ones value of the format (the only cut index Ivy Bridge and Bay Trail know).
uint32_t all_ones_index(IndexFormat format);

struct IndexBuffer {
  uint32_t address = 0;   // aligned to the index size
  uint32_t bytes = 0;     // a multiple of the index size, > 0
  IndexFormat format = IndexFormat::Word;
  uint8_t mocs = 0;
};
struct PrimitiveRestart {
  bool enable = false;
  uint32_t cut_index = 0xffffffffu;
};
// 3DSTATE_INDEX_BUFFER (end address inclusive), and on Haswell 3DSTATE_VF. `*software_restart` is set when restart is wanted with a
// cut index the hardware cannot match (Ivy Bridge, Bay Trail: not all-ones): the caller splits the draw at the cut indices.
inline constexpr uint32_t kIndexBufferMaxDwords = 5;
[[nodiscard]] intel_mem::MemStatus emit_index_buffer(intel_mem::IntelMemCommandWriter& w, const Gen7Variant& variant, const IndexBuffer& ib,
                                                     const PrimitiveRestart& restart, bool* software_restart);

// --- Vertex buffers and formats ---------------------------------------------------------------------------------------------------

struct VertexBuffer {
  uint32_t index = 0;           // 0..32
  uint32_t address = 0;
  uint32_t bytes = 0;           // the data the draw reads (0 with `null_buffer`)
  uint32_t pitch = 0;           // bytes between vertices, at most 2048
  bool per_instance = false;
  uint32_t step_rate = 0;       // instances per element when per_instance
  bool null_buffer = false;
  uint8_t mocs = 0;
};
inline constexpr uint32_t kMaxVertexBuffers = 33;
inline constexpr uint32_t kMaxVertexPitch = 2048;
// The bytes to map for `bytes` of vertex data: Ivy Bridge fetches up to 2 bytes past the last element.
uint32_t vertex_buffer_allocation(const Gen7Variant& variant, uint32_t bytes);
// 3DSTATE_VERTEX_BUFFERS. BadArgument for no buffers or more than 33, an index above 32 or used twice, a pitch above 2048, an empty
// buffer or one that wraps 4 GiB.
[[nodiscard]] intel_mem::MemStatus emit_vertex_buffers(intel_mem::IntelMemCommandWriter& w, ArrayView<const VertexBuffer> buffers);

enum class VertexFixup : uint8_t {
  None,      // fetched natively
  Unorm,     // fetched as R10G10B10A2_UINT: x / (2^n - 1)
  Snorm,     // fetched as R10G10B10A2_UINT: sign-extend, then max(x / (2^(n-1) - 1), -1)
  Uscaled,   // fetched as R10G10B10A2_UINT: float(x)
  Sscaled,   // fetched as R10G10B10A2_UINT: float(sign-extend(x))
  Uint,      // fetched as R10G10B10A2_UINT: as is (only the B and R swap)
  Sint,      // fetched as R10G10B10A2_UINT: sign-extend
};
struct VertexFetch {
  uint16_t format = 0;          // what VERTEX_ELEMENT_STATE gets
  VertexFixup fixup = VertexFixup::None;
  bool swap_red_blue = false;   // B10G10R10A2: the shader swaps x and z after the conversion
  bool alpha_one = false;       // a three-component integer format fetched as four components: component 3 gets STORE_1_INT
};
// The fetch for a vertex format (a value of the Formats companion). BadArgument for a format that is not a vertex input on the chip
// and has no fix-up.
[[nodiscard]] intel_mem::MemStatus vertex_fetch(const Gen7Variant& variant, uint16_t format, VertexFetch* out);
// VERTEX_ELEMENT_STATE (2 dwords) for one element using `fetch`: components 0 to 2 from the source (or 0 past the format's
// components), component 3 from the source, 1 (STORE_1_INT for alpha_one, STORE_1_FP otherwise) when the format has none.
struct VertexElement {
  uint32_t buffer = 0;          // 0..32
  uint32_t offset = 0;          // bytes in the vertex, < 2048
  uint16_t format = 0;          // the API format (vertex_fetch is applied)
  bool edge_flag = false;
};
[[nodiscard]] intel_mem::MemStatus encode_vertex_element(const Gen7Variant& variant, const VertexElement& element, uint32_t (&out)[2],
                                                         VertexFetch* fetch);

// 3DSTATE_GS's reorder mode bit, set on both generations (section 11): the DW5 mask to OR in.
uint32_t gs_reorder_bit(const Gen7Variant& variant);

// --- Samplers ---------------------------------------------------------------------------------------------------------------------

enum class TextureTarget : uint8_t { Tex1D, Tex2D, Tex3D, Cube, Buffer };
enum class Wrap : uint8_t { Wrap = 0, Mirror = 1, Clamp = 2, Cube = 3, ClampBorder = 4, MirrorOnce = 5 };
enum class Filter : uint8_t { Nearest = 0, Linear = 1, Anisotropic = 2 };
enum class MipFilter : uint8_t { None = 0, Nearest = 1, Linear = 3 };

struct SamplerDesc {
  TextureTarget target = TextureTarget::Tex2D;
  Wrap s = Wrap::Wrap, t = Wrap::Wrap, r = Wrap::Wrap;
  bool cube_seamless = true;          // cube maps: CUBE (seamless) or CLAMP
  bool integer_format = false;        // the bound texture's format is an integer format
  Filter min = Filter::Linear, mag = Filter::Linear;
  MipFilter mip = MipFilter::None;
  uint32_t max_anisotropy = 2;        // 2..16 in steps of 2 (Filter::Anisotropic)
  int32_t lod_bias_256ths = 0;        // S4.8: -16 to 15.996
  uint32_t min_lod_256ths = 0;        // u4.8: 0 to 0xfff
  uint32_t max_lod_256ths = 14 * 256;
  uint32_t base_level = 0;            // whole levels 0..15 (u4.1 in the state)
  bool shadow = false;
  uint32_t shadow_function = 0;       // the compare function 0..7 when `shadow`
  bool non_normalized = false;
  uint32_t border_color = 0;          // offset from the dynamic state base, aligned as border_color_alignment()
};
// SAMPLER_STATE (4 dwords) with the rules of section 11. BadArgument for a field out of range or a misaligned border colour.
[[nodiscard]] intel_mem::MemStatus encode_sampler(const Gen7Variant& variant, const SamplerDesc& desc, uint32_t (&out)[4]);

// The border colour's alignment in the dynamic state: 32 bytes; Haswell integer formats 512.
uint32_t border_color_alignment(const Gen7Variant& variant, bool integer_format);
inline constexpr uint32_t kBorderColorMaxDwords = 20;
// The border colour state: Ivy Bridge / Bay Trail 4 dwords (float), Haswell 20 (float, then the integer layout for `channel_bits`).
// `rgba` are float bit patterns for a float or normalized format, integers for an integer format. Integer formats: channels past
// `channels` are 0, a missing alpha 1. Returns the dword count in `*dwords`. BadArgument for channel_bits other than 8, 16, 32 or
// channels other than 1 to 4.
struct BorderColor {
  uint32_t rgba[4] = {};
  bool integer_format = false;
  uint32_t channel_bits = 32;
  uint32_t channels = 4;
};
[[nodiscard]] intel_mem::MemStatus encode_border_color(const Gen7Variant& variant, const BorderColor& color, uint32_t (&out)[kBorderColorMaxDwords],
                                                       uint32_t* dwords);

// --- Texture swizzle --------------------------------------------------------------------------------------------------------------

enum class Swizzle : uint8_t { Zero = 0, One = 1, Red = 4, Green = 5, Blue = 6, Alpha = 7 };
// Haswell: the shader channel selects into RENDER_SURFACE_STATE DW7 (`*dw7` updated). Ivy Bridge and Bay Trail: `*shader_swizzle` is
// set unless the swizzle is the identity (the shader must apply it); DW7 is left.
[[nodiscard]] intel_mem::MemStatus apply_texture_swizzle(const Gen7Variant& variant, const Swizzle (&swizzle)[4], uint32_t* dw7, bool* shader_swizzle);

// --- Pixel shader side effects ----------------------------------------------------------------------------------------------------

struct PixelShaderEffects {
  bool side_effects = false;        // stores or atomics
  bool writable_render_target = false;
  bool writes_depth = false;
  bool force_early_tests = false;
};
// The 3DSTATE_WM bits: DW1 early depth/stencil control (PSEXEC with side effects, PREPS when early tests are forced), DW2 PS UAV only
// (Haswell, side effects with no render target and no depth write).
void wm_side_effect_bits(const Gen7Variant& variant, const PixelShaderEffects& ps, uint32_t* dw1, uint32_t* dw2);

// --- Stream output ----------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kSoWriteOffset0 = 0x5280;
inline constexpr uint32_t kSoBuffers = 4, kSoStreams = 4;
// The write offsets of the buffers in `mask` loaded from memory (resume: `addresses[n]` holds the saved offset) or saved to memory
// (pause). `ggtt`: GGTT addresses. NoSpace / BadArgument (misaligned, empty mask).
[[nodiscard]] intel_mem::MemStatus emit_so_offsets_load(intel_mem::IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&addresses)[kSoBuffers], bool ggtt);
[[nodiscard]] intel_mem::MemStatus emit_so_offsets_save(intel_mem::IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&addresses)[kSoBuffers], bool ggtt);
// The write offsets of the buffers in `mask` set by MI_LOAD_REGISTER_IMM.
[[nodiscard]] intel_mem::MemStatus emit_so_offsets_set(intel_mem::IntelMemCommandWriter& w, uint32_t mask, const uint32_t (&offsets)[kSoBuffers]);

struct SoDecl {
  uint8_t buffer = 0;            // output buffer slot 0..3
  uint8_t register_index = 0;    // 0..63
  uint8_t component_mask = 0;    // 4 bits
  bool hole = false;
};
inline constexpr uint32_t kMaxSoDecls = 128;
// 3DSTATE_SO_DECL_LIST: row i holds entry i of every stream, a stream with fewer entries a hole there. BadArgument for a field out of
// range, a stream with more than 128 entries, or a stream writing a buffer its select bits do not name.
[[nodiscard]] intel_mem::MemStatus emit_so_decl_list(intel_mem::IntelMemCommandWriter& w, const ArrayView<const SoDecl> (&streams)[kSoStreams],
                                                     const uint8_t (&buffer_selects)[kSoStreams]);

// --- Indirect draws and draw-count predication -------------------------------------------------------------------------------------

inline constexpr uint32_t k3dPrimEndOffset = 0x2420, k3dPrimStartVertex = 0x2430, k3dPrimVertexCount = 0x2434,
                          k3dPrimInstanceCount = 0x2438, k3dPrimStartInstance = 0x243c, k3dPrimBaseVertex = 0x2440;
struct IndirectDraw {
  uint32_t address = 0;          // the parameter record (dword aligned)
  bool ggtt = false;             // false: PPGTT
  bool indexed = false;
  uint32_t topology = 0;         // 3DPRIM topology type
  bool predicated = false;       // obey MI_PREDICATE (draw-count predication)
  // Byte offsets of the parameters in the record (defaults: the GL / Vulkan layouts:
  // non-indexed {count, instances, first, base instance}, indexed {count, instances, first index, base vertex, base instance}).
  uint32_t vertex_count = 0, instance_count = 4, start = 8, base_vertex = 12, start_instance = 12;
};
// The default offsets of an indexed record (start_instance at 16).
IndirectDraw indexed_indirect_defaults();
inline constexpr uint32_t kIndirectDrawMaxDwords = 5 * 3 + 3 + 7;
// The MI_LOAD_REGISTER_MEMs of the 3DPRIM registers (base vertex 0 by MI_LOAD_REGISTER_IMM for a non-indexed draw) and the
// 3DPRIMITIVE with the indirect parameter bit.
[[nodiscard]] intel_mem::MemStatus emit_indirect_draw(intel_mem::IntelMemCommandWriter& w, const IndirectDraw& draw);
// Draw `index` of a multi-draw runs only when the count at `count_address` (a dword) is above `index`: MI_PREDICATE compares only for
// equality, so draw i is enabled when the count equals none of 0..i (draw 0 sets the predicate, the later ones AND into it; the draws
// must be emitted in order). The high halves of SRC0 and SRC1 are cleared.
inline constexpr uint32_t kDrawCountPredicateMaxDwords = 7 + 3 + 1;
[[nodiscard]] intel_mem::MemStatus emit_draw_count_predicate(intel_mem::IntelMemCommandWriter& w, uint32_t count_address, bool ggtt, uint32_t index);
// MI_MATH exists only on Haswell: elsewhere the caller reads register values back on the CPU.
inline bool has_mi_math(const Gen7Variant& variant) { return variant.hsw(); }

// --- End of a render batch --------------------------------------------------------------------------------------------------------

// Haswell: a flush (render target and depth cache flush with CS stall), 3DSTATE_CC_STATE_POINTERS with `cc_state` (a valid
// COLOR_CALC_STATE, 64-byte aligned offset from the dynamic state base) and a render-target flush with CS stall; then on every chip a
// PIPE_CONTROL stall at scoreboard | CS stall, a PIPE_CONTROL indirect-state-pointers disable | CS stall, MI_BATCH_BUFFER_END, padded
// to an even dword count. The next batch must emit its constants again (the context no longer points at them).
inline constexpr uint32_t kEndOfBatchMaxDwords = 2 + 4 * IntelGen7PipeControl::kMaxCommands * pc::kDwords + 2;
[[nodiscard]] intel_mem::MemStatus emit_end_of_batch(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& pipe_control,
                                                     const Gen7Variant& variant, uint32_t cc_state);

}  // namespace hardware::intel_gen7
