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

// The 3D and 2D command layer of the NV30/NV40 family (docs/Hardware/Nvidia/NV30NV40.md section 11): the method sequences that the 3D
// object (Rankine 0x0397/0x0697/0x0497, Curie 0x4097/0x4497) and the 2D objects of the Mesa object set take, written into any method
// sink (the kernel channel through Nv30ChannelMethods, or a recorder). Every function checks its input against the document's limits
// before it writes anything, so a refused request leaves the stream untouched.
//
//   - object set: M2MF on subchannel 2, 2D surfaces 3, swizzled surface 4, SIFM 5 (COLOR_CONVERSION = truncate), 3D 7.
//   - start-up: the 13 DMA slots from 0x0180 (Curie also COLOR2/COLOR3), then the family's fixed words. The Curie set is Mesa's
//     (section 11 allows either column of the comparison table; the meaning of the words stays an open gap of the document).
//   - render targets: 0x1da4 = 0 first, RT_HORIZ/VERT/FORMAT, the pitches and offsets of both layouts (Rankine packs the zeta pitch
//     into COLOR0_PITCH, Curie has ZETA_PITCH and COLOR2/3), RT_ENABLE with MRT, VIEWPORT_TX_ORIGIN; the 64-byte offset workaround for
//     a target whose colour offset is not 64-byte aligned (the origin moves by the difference, returned to the caller for its viewport
//     and scissor); the multisample limits (1, 2, 4 samples, never swizzled, the stored width doubled).
//   - viewport (raw float bits: the AArch64 kernel has no floating point), depth range, scissor ("disabled" = 0x10000000), user clip
//     planes, vertex buffers and formats, constant attributes, the vertex cache invalidate (0x1710).
//   - draws: VERTEX_BEGIN_END around VB_VERTEX_BATCH, VB_INDEX_BATCH (the 0x4097 class only: on the others the document says to send
//     indices inline), VB_ELEMENT_U16/U32 (an odd 16-bit count sends the first index through U32), Curie's element base and primitive
//     restart.
//   - clears (Rankine: the three methods twice), textures (format, wrap, enable, swizzle, filter, size, border; Curie TEX_SIZE1 and
//     the texture-cache flush), vertex program upload, constants and start, ENGINE, Curie VP_ATTRIB_EN/RESULT_EN, fragment program
//     binding, queries, conditional rendering, the 3D fence, SIFM blits into swizzled or linear surfaces.
//
// Unit decisions (the status file lists them): VB_ELEMENT_U16/U32 are sent as non-incrementing methods like the batches; a vertex program
// is uploaded one instruction (4 words) per header with VP_UPLOAD_FROM_ID before each (section 11 allows 32 words a header, the Methods3D
// row only 4), constants 8 per header with VP_UPLOAD_CONST_ID before each, so nothing relies on the slot incrementing across headers;
// SIFM_SURFACE (0x0198) names the surface object of each blit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Channel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Surface.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv30 {

// Where methods go: an incrementing header (data[k] to method + 4k) or a non-incrementing one (every word to `method`).
class INv30MethodSink {
 public:
  [[nodiscard]] virtual Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) = 0;
  [[nodiscard]] virtual Nv30Status method_repeat(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) = 0;

 protected:
  ~INv30MethodSink() = default;
};

// The kernel channel (or a user channel opened through it) as a sink.
class Nv30ChannelMethods final : public INv30MethodSink {
 public:
  explicit Nv30ChannelMethods(Nv30KernelChannel& channel) : channel_(channel) {}
  [[nodiscard]] Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) override {
    return channel_.method(subchannel, method, data);
  }
  [[nodiscard]] Nv30Status method_repeat(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) override {
    return channel_.method_repeat(subchannel, method, data);
  }

 private:
  Nv30KernelChannel& channel_;
};

// Subchannels of the Mesa object set (section 11).
inline constexpr uint32_t kNv30SubM2mf = 2, kNv30SubSurface2d = 3, kNv30SubSwizzled = 4, kNv30SubSifm = 5, kNv30Sub3d = 7;

// What the emitters need of the chip.
struct Nv30RenderFamily {
  bool curie = false;
  uint16_t class_3d = 0;     // 0x0397, 0x0697, 0x0497, 0x4097 or 0x4497

  uint32_t color_targets() const { return curie ? 4 : 2; }
  uint32_t vp_slots() const { return curie ? 512 : 256; }         // Mesa's allocator (section 11)
  uint32_t vp_constants() const { return curie ? 468 : 256; }
  uint32_t texture_units() const { return 8; }
  // VB_INDEX_BATCH from memory: the 0x4097 class only (section 11, "Needs a hardware test" for the others).
  bool index_buffers() const { return class_3d == 0x4097; }
};
[[nodiscard]] Nv30RenderFamily nv30_render_family(const Nv30Chip& chip);
// The 2D classes of the family (section 11 class table).
constexpr uint16_t nv30_surface2d_class(bool curie) { return curie ? 0x3062 : 0x0362; }
constexpr uint16_t nv30_swizzled_class(bool curie) { return curie ? 0x309e : 0x039e; }
constexpr uint16_t nv30_sifm_class(bool curie) { return curie ? 0x3089 : 0x0389; }

// ---- object set and start-up ----

struct Nv30ObjectHandles {
  uint32_t m2mf = 0, surface2d = 0, swizzled = 0, sifm = 0, three_d = 0;   // RAMHT handles of the objects, created by the caller
};
struct Nv30DmaHandles {
  uint32_t vram = 0, gart = 0, null_object = 0;   // the channel's VRAM and GART objects and a class 0x30 null object
  uint32_t notify = 0;                            // general notifier
  uint32_t fence = 0;                             // fence notifier (its start must be 4 KiB aligned: adjust 0, section 11)
  uint32_t query = 0;                             // query notifier (a null object raises an interrupt: required)
};
// OBJECT on subchannels 2, 3, 4, 5 and 7, the DMA objects of the 2D objects (VRAM), SIFM COLOR_CONVERSION = truncate. BadArgument for
// a zero handle.
[[nodiscard]] Nv30Status nv30_bind_object_set(INv30MethodSink& sink, const Nv30ObjectHandles& objects, const Nv30DmaHandles& dma);
// The 3D start-up sequence of section 11 (after the object is bound). BadArgument for a zero DMA handle.
[[nodiscard]] Nv30Status nv30_3d_startup(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30DmaHandles& dma);

// ---- render targets ----

enum class Nv30ZetaFormat : uint8_t { None, Z16, Z24S8 };

struct Nv30ColorSurface {
  uint32_t offset = 0;   // byte offset in the COLOR DMA object (VRAM)
  uint32_t pitch = 0;    // bytes per stored row (a multiple of 64 for linear targets)
};
struct Nv30RenderTargets {
  uint32_t width = 0, height = 0;       // pixels (1-4096)
  Nv30ColorFormat format = Nv30ColorFormat::A8R8G8B8;
  uint32_t color_count = 0;             // 0 (depth only) to color_targets()
  Nv30ColorSurface color[4];
  Nv30ZetaFormat zeta = Nv30ZetaFormat::None;
  Nv30ColorSurface depth;               // offset 64-byte aligned
  bool swizzled = false;                // power-of-two width and height; never with multisampling
  uint32_t samples = 1;                 // 1, 2 or 4
};
struct Nv30TargetOrigin {
  uint32_t x = 0, y = 0;                // what VIEWPORT_TX_ORIGIN got: the offset workaround's shift in pixels (0 normally)
};
// BadArgument for sizes, formats, counts, alignments or sample counts outside the rules of section 11 (an unaligned colour offset
// is accepted only when its distance to the 64-byte boundary below is whole pixels; then `origin` gets the shift).
[[nodiscard]] Nv30Status nv30_set_render_targets(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30RenderTargets& targets,
                                                 Nv30TargetOrigin* origin);
// MULTISAMPLE_CONTROL (0x1d7c): bit 0 enable, 4 alpha to coverage, 8 alpha to one, bits 31:16 the sample mask.
[[nodiscard]] Nv30Status nv30_set_multisample(INv30MethodSink& sink, bool enable, bool alpha_to_coverage, bool alpha_to_one, uint16_t mask);

// ---- viewport, scissor, clipping ----

struct Nv30Viewport {
  uint16_t x = 0, y = 0, width = 0, height = 0;   // VIEWPORT_HORIZ/VERT (the window the transform maps to)
  uint32_t translate[4] = {};                      // float bits, VIEWPORT_TRANSLATE x y z w
  uint32_t scale[4] = {};                          // float bits, VIEWPORT_SCALE x y z w
  uint32_t depth_near = 0, depth_far = 0x3f800000; // float bits, DEPTH_RANGE
};
[[nodiscard]] Nv30Status nv30_set_viewport(INv30MethodSink& sink, const Nv30Viewport& viewport);
// SCISSOR_HORIZ/VERT. BadArgument for an empty rectangle or one beyond 4096.
[[nodiscard]] Nv30Status nv30_set_scissor(INv30MethodSink& sink, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
[[nodiscard]] Nv30Status nv30_disable_scissor(INv30MethodSink& sink);
// VP_CLIP_PLANES_ENABLE: bit i of `planes` (6 planes) enables plane i.
[[nodiscard]] Nv30Status nv30_set_clip_planes(INv30MethodSink& sink, uint32_t planes);

// ---- vertex input ----

enum class Nv30VertexType : uint8_t { B8G8R8A8Unorm = 0, V16Snorm = 1, V32Float = 2, V16Float = 3, U8Unorm = 4, V16Sscaled = 5, U8Uscaled = 7 };
inline constexpr uint32_t kNv30VertexAttributes = 16;

struct Nv30VertexAttribute {
  bool enabled = false;
  uint32_t offset = 0;      // byte offset in the buffer's DMA object (28 bits)
  bool gart = false;        // VTXBUF1 (GART) instead of VTXBUF0 (VRAM)
  Nv30VertexType type = Nv30VertexType::V32Float;
  uint8_t components = 0;   // 1-4
  uint8_t stride = 0;       // bytes (0-255)
};
// VTXBUF(0-15) and VTXFMT(0-15) in two headers; a disabled attribute is V32_FLOAT with 0 components. BadArgument for an enabled
// attribute with an offset above 28 bits, 0 or more than 4 components, or a B8G8R8A8 attribute with other than 4.
[[nodiscard]] Nv30Status nv30_set_vertex_attributes(INv30MethodSink& sink, ArrayView<const Nv30VertexAttribute> attributes);
// A constant attribute: VTX_ATTR_1F/2F/3F/4F by `values.size()` (1-4 float bits).
[[nodiscard]] Nv30Status nv30_set_constant_attribute(INv30MethodSink& sink, uint32_t index, ArrayView<const uint32_t> values);
// 0x1710 = 0: after vertex or index data changed.
[[nodiscard]] Nv30Status nv30_invalidate_vertex_cache(INv30MethodSink& sink);

// ---- draws ----

enum class Nv30Primitive : uint8_t {
  Points = 1, Lines, LineLoop, LineStrip, Triangles, TriangleStrip, TriangleFan, Quads, QuadStrip, Polygon
};
inline constexpr uint32_t kNv30BatchVertices = 256;         // per VB_VERTEX_BATCH / VB_INDEX_BATCH word
inline constexpr uint32_t kNv30MaxFirstVertex = 0x00ffffff;  // the word's 24-bit start

// Non-indexed: BadArgument for no vertices or a range whose last vertex is above 24 bits.
[[nodiscard]] Nv30Status nv30_draw_arrays(INv30MethodSink& sink, Nv30Primitive primitive, uint32_t first, uint32_t count);
struct Nv30IndexBuffer {
  uint32_t offset = 0;      // byte offset of index 0 in the DMA object
  bool gart = false;        // DMA1
  bool sixteen_bit = true;  // u16 (else u32)
};
// Indices from memory (IDXBUF_OFFSET/FORMAT, VB_INDEX_BATCH; Curie VB_ELEMENT_BASE = base). Unsupported on every class but 0x4097;
// BadArgument for no indices or a misaligned offset.
[[nodiscard]] Nv30Status nv30_draw_indexed(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive,
                                           const Nv30IndexBuffer& buffer, uint32_t first, uint32_t count, int32_t base);
// Indices inline: 16-bit pairs through VB_ELEMENT_U16 (the first through U32 for an odd count) or 32-bit through VB_ELEMENT_U32. A
// non-zero `base` needs Curie (VB_ELEMENT_BASE); Unsupported on Rankine.
[[nodiscard]] Nv30Status nv30_draw_inline_u16(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive,
                                              ArrayView<const uint16_t> indices, int32_t base);
[[nodiscard]] Nv30Status nv30_draw_inline_u32(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive,
                                              ArrayView<const uint32_t> indices, int32_t base);
// Curie: PRIMITIVE_RESTART_ENABLE and INDEX. Unsupported on Rankine.
[[nodiscard]] Nv30Status nv30_set_primitive_restart(INv30MethodSink& sink, const Nv30RenderFamily& family, bool enable, uint32_t index);

// ---- clears ----

inline constexpr uint32_t kNv30ClearDepth = 0x1, kNv30ClearStencil = 0x2, kNv30ClearColor = 0xf0;
// CLEAR_DEPTH_VALUE, CLEAR_COLOR_VALUE, CLEAR_BUFFERS (sent twice on Rankine). BadArgument for no buffer bit or a bit outside 0xf3.
[[nodiscard]] Nv30Status nv30_clear(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t depth_stencil, uint32_t color, uint32_t buffers);

// ---- programs ----

// VP_UPLOAD_FROM_ID + VP_UPLOAD_INST (4 words per instruction). BadArgument for words not whole instructions, none, or beyond the
// family's slots.
[[nodiscard]] Nv30Status nv30_upload_vertex_program(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t first_slot,
                                                    ArrayView<const uint32_t> words);
// VP_UPLOAD_CONST_ID + VP_UPLOAD_CONST (4 float bits per constant).
[[nodiscard]] Nv30Status nv30_upload_vertex_constants(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t first,
                                                      ArrayView<const uint32_t> values);
struct Nv30VertexProgramBind {
  uint32_t start_slot = 0;
  uint32_t attrib_en = 0;   // Curie VP_ATTRIB_EN (the compiler's kNv30VpTargetAttribEn)
  uint32_t result_en = 0;   // Curie VP_RESULT_EN (kNv30VpTargetResultEn)
};
// VP_START_FROM_ID, and on Curie VP_ATTRIB_EN/RESULT_EN.
[[nodiscard]] Nv30Status nv30_bind_vertex_program(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30VertexProgramBind& bind);
// ENGINE (0x1e94): Mesa's 0x13 (Rankine) / 0x11 (Curie) for normal drawing.
constexpr uint32_t nv30_engine_default(const Nv30RenderFamily& family) { return family.curie ? 0x11u : 0x13u; }
[[nodiscard]] Nv30Status nv30_set_engine(INv30MethodSink& sink, uint32_t engine);
struct Nv30FragmentProgramBind {
  uint32_t offset = 0;      // byte offset of the program in VRAM (in the TEXTURE0 object), 4-byte aligned
  bool dma1 = false;        // in the TEXTURE1 object instead
  uint32_t control = 0;     // FP_CONTROL (the compiler's kNv30FpTargetControl)
  uint32_t tex_units = 0;   // Rankine TEX_UNITS_ENABLE (kNv30FpTargetTexUnits)
};
// FP_ACTIVE_PROGRAM and FP_CONTROL, then Rankine FP_REG_CONTROL = 0x00010004 and TEX_UNITS_ENABLE, Curie 0x0b40 = 0. Send it again after
// the program's memory (or its inline constants) changed.
[[nodiscard]] Nv30Status nv30_bind_fragment_program(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30FragmentProgramBind& bind);

// ---- textures ----

// TEX_OFFSET..TEX_BORDER_COLOR of unit `unit` (8 words), Curie TEX_SIZE1. The words come from nv30_texture_words.
[[nodiscard]] Nv30Status nv30_set_texture(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t unit, const Nv30TextureWords& words);
// TEX_ENABLE(unit) = 0.
[[nodiscard]] Nv30Status nv30_disable_texture(INv30MethodSink& sink, uint32_t unit);
// Curie: TEX_CACHE_CTL = 2, = 1, 0x1718 = 0 three times. Nothing on Rankine (Ok).
[[nodiscard]] Nv30Status nv30_flush_texture_cache(INv30MethodSink& sink, const Nv30RenderFamily& family);

// ---- queries, conditional rendering, fences ----

inline constexpr uint32_t kNv30ReportOcclusion = 1;
inline constexpr uint32_t kNv30ReportBytes = 16;
// QUERY_RESET = type (1-5).
[[nodiscard]] Nv30Status nv30_query_reset(INv30MethodSink& sink, uint32_t type);
// QUERY_ENABLE = 1 / 0 (count passing samples).
[[nodiscard]] Nv30Status nv30_query_enable(INv30MethodSink& sink, bool enable);
// QUERY_GET = type << 24 | offset (16-byte aligned, below 16 MiB); types 2-5 send 0x1804 = 1 first.
[[nodiscard]] Nv30Status nv30_query_get(INv30MethodSink& sink, uint32_t type, uint32_t offset);
// A 16-byte report (section 10): timestamp, value, status (bits 31:24 = 0 once written).
struct Nv30Report {
  uint64_t timestamp = 0;
  uint32_t value = 0;
  bool done = false;
};
[[nodiscard]] bool nv30_read_report(ConstByteView report, Nv30Report* out);
// The status word a report is initialised with to detect completion.
inline constexpr uint32_t kNv30ReportPending = 0x01000000;
// 0x1e98 = 0x02000000 | offset (draw only if that occlusion report is non-zero; with `wait`, 0x0110 = 0 first), or 0x01000000.
[[nodiscard]] Nv30Status nv30_conditional_render(INv30MethodSink& sink, bool enable, uint32_t report_offset, bool wait);
// FENCE_OFFSET = 0, FENCE_VALUE = value.
[[nodiscard]] Nv30Status nv30_3d_fence(INv30MethodSink& sink, uint32_t value);

// ---- 2D: SIFM into a swizzled or linear surface ----

struct Nv30SifmBlit {
  uint32_t source_handle = 0;          // DMA object of the source image
  uint32_t source_offset = 0;
  uint32_t source_pitch = 0;           // bytes (below 65536)
  uint32_t source_width = 0, source_height = 0;   // 2-1024 pixels
  uint32_t source_x = 0, source_y = 0; // 12.4 fixed point start point (pixels << 4)
  bool bilinear = false;               // corner origin with bilinear filtering, else centre with point sampling
  Nv30SifmFormat format = Nv30SifmFormat::A8R8G8B8;
  uint32_t dest_offset = 0;            // in VRAM, 64-byte aligned
  uint32_t dest_width = 0, dest_height = 0;       // at most 2048 wide; swizzled: powers of two
  uint32_t dest_pitch = 0;             // linear destination: a multiple of 64; 0 for a swizzled one
  bool dest_swizzled = true;
  uint32_t out_x = 0, out_y = 0, out_width = 0, out_height = 0;   // the written rectangle (clip and output)
};
// The swizzled-surface (or 2D-surface) set-up, SIFM_SURFACE, DMA_IMAGE, COLOR_FORMAT and its 7 words, SIZE/FORMAT/OFFSET/POINT.
[[nodiscard]] Nv30Status nv30_sifm_blit(INv30MethodSink& sink, const Nv30ObjectHandles& objects, const Nv30SifmBlit& blit);

}  // namespace hardware::nv_nv30
