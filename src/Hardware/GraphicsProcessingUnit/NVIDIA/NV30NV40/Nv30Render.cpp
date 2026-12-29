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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Render.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.generated.hpp"

namespace hardware::nv_nv30 {

namespace {

namespace m = nv30_3d;
namespace t = nv30_2d;

// Methods of section 11 that the generated tables have no name for (Mesa's raw methods).
constexpr uint32_t kRtPrepare = 0x1da4;          // write 0 before changing render targets
constexpr uint32_t kVertexCacheInvalidate = 0x1710;
constexpr uint32_t kRankineUnk1d80 = 0x1d80, kRankineUnk1e98 = 0x1e98, kRankineUnk17e0 = 0x17e0;
constexpr uint32_t kCurieUnk1ea4 = 0x1ea4, kCurieUnk1fc4 = 0x1fc4, kCurieUnk1fc8 = 0x1fc8, kCurieUnk1fd0 = 0x1fd0, kCurieUnk1fd4 = 0x1fd4;
constexpr uint32_t kCurieUnk1ef8 = 0x1ef8, kCurieUnk1d64 = 0x1d64;
constexpr uint32_t kTexCacheUnk1718 = 0x1718;
constexpr uint32_t kQueryZcullEnable = 0x1804;    // = 1 before a Z-cull statistics report (types 2-5)
constexpr uint32_t kConditional = 0x1e98;         // conditional rendering (the Rankine start-up writes it 0 too)
constexpr uint32_t kConditionalWait = 0x0110;
constexpr uint32_t kConditionalOn = 0x02000000, kConditionalOff = 0x01000000;
constexpr uint32_t kRankineFpRegControl = 0x00010004;
constexpr uint32_t kCurieFpRegControl = 4;
constexpr uint32_t kMethodWords = 32;              // words per VP_UPLOAD_CONST header (the 0x1f00-0x1f7c array)
// Words per VP_UPLOAD_INST header: one instruction. Section 11 says a header may carry up to 32 words, the Methods3D row gives the array
// as 4 words (i < 4); one instruction per header, with VP_UPLOAD_FROM_ID before it, is correct under either reading.
constexpr uint32_t kInstructionWords = 4;
constexpr uint32_t kFloatOne = 0x3f800000;
// Words per batch or element header: below the 2047 a header may carry, so that the buffer fits a kernel stack.
constexpr uint32_t kBatchWords = 256;

Nv30Status one(INv30MethodSink& sink, uint32_t subchannel, uint32_t method, uint32_t value) {
  const uint32_t data[] = {value};
  return sink.method(subchannel, method, ArrayView<const uint32_t>(data));
}
template <uint64_t N>
Nv30Status words(INv30MethodSink& sink, uint32_t subchannel, uint32_t method, const uint32_t (&data)[N]) {
  return sink.method(subchannel, method, ArrayView<const uint32_t>(data));
}

#define NV30_TRY(expression)                                   \
  do {                                                         \
    const Nv30Status nv30_try_status = (expression);           \
    if (nv30_try_status != Nv30Status::Ok) [[unlikely]] {      \
      return nv30_try_status;                                  \
    }                                                          \
  } while (false)

bool valid_primitive(Nv30Primitive primitive) {
  const uint32_t p = static_cast<uint32_t>(primitive);
  return p >= 1 && p <= 0xa;
}

// The batch words of `count` vertices or indices from `first`: (n - 1) << 24 | start, at most 256 each, in non-incrementing headers
// of kBatchWords words.
Nv30Status emit_batches(INv30MethodSink& sink, uint32_t method, uint32_t first, uint32_t count) {
  uint32_t buffer[kBatchWords];
  uint32_t used = 0;
  while (count > 0) {
    const uint32_t n = count < kNv30BatchVertices ? count : kNv30BatchVertices;
    buffer[used++] = (n - 1) << 24 | first;
    first += n;
    count -= n;
    if (used == kBatchWords || count == 0) {
      NV30_TRY(sink.method_repeat(kNv30Sub3d, method, ArrayView<const uint32_t>(buffer, used)));
      used = 0;
    }
  }
  return Nv30Status::Ok;
}

Nv30Status begin(INv30MethodSink& sink, Nv30Primitive primitive) {
  return one(sink, kNv30Sub3d, m::VERTEX_BEGIN_END, static_cast<uint32_t>(primitive));
}
Nv30Status end(INv30MethodSink& sink) { return one(sink, kNv30Sub3d, m::VERTEX_BEGIN_END, m::VERTEX_BEGIN_END_STOP); }

Nv30Status element_base(INv30MethodSink& sink, const Nv30RenderFamily& family, int32_t base) {
  if (!family.curie) return base == 0 ? Nv30Status::Ok : Nv30Status::Unsupported;
  return one(sink, kNv30Sub3d, m::VB_ELEMENT_BASE, static_cast<uint32_t>(base));
}

}  // namespace

Nv30RenderFamily nv30_render_family(const Nv30Chip& chip) {
  Nv30RenderFamily family;
  family.curie = chip.curie;
  family.class_3d = chip.row.class_3d;
  return family;
}

// ---- object set and start-up ----

Nv30Status nv30_bind_object_set(INv30MethodSink& sink, const Nv30ObjectHandles& o, const Nv30DmaHandles& dma) {
  if (o.m2mf == 0 || o.surface2d == 0 || o.swizzled == 0 || o.sifm == 0 || o.three_d == 0 || dma.vram == 0 || dma.notify == 0) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  NV30_TRY(one(sink, kNv30SubM2mf, nv30_common::OBJECT, o.m2mf));
  NV30_TRY(one(sink, kNv30SubSurface2d, nv30_common::OBJECT, o.surface2d));
  NV30_TRY(one(sink, kNv30SubSwizzled, nv30_common::OBJECT, o.swizzled));
  NV30_TRY(one(sink, kNv30SubSifm, nv30_common::OBJECT, o.sifm));
  NV30_TRY(one(sink, kNv30Sub3d, nv30_common::OBJECT, o.three_d));
  // The 2D objects write VRAM; their notifiers are the general notifier.
  NV30_TRY(words(sink, kNv30SubM2mf, t::M2MF_DMA_NOTIFY, {dma.notify}));
  NV30_TRY(words(sink, kNv30SubSurface2d, t::SURFACE_2D_DMA_NOTIFY, {dma.notify, dma.vram, dma.vram}));
  NV30_TRY(words(sink, kNv30SubSwizzled, t::SURFACE_SWZ_DMA_NOTIFY, {dma.notify, dma.vram}));
  NV30_TRY(one(sink, kNv30SubSifm, t::SIFM_DMA_NOTIFY, dma.notify));
  return one(sink, kNv30SubSifm, t::SIFM_COLOR_CONVERSION, t::SIFM_COLOR_CONVERSION_TRUNCATE);
}

Nv30Status nv30_3d_startup(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30DmaHandles& d) {
  if (d.vram == 0 || d.gart == 0 || d.null_object == 0 || d.notify == 0 || d.fence == 0 || d.query == 0) [[unlikely]] return Nv30Status::BadArgument;
  // NOTIFY, TEXTURE0, TEXTURE1, COLOR1, 0x0190, COLOR0, ZETA, VTXBUF0, VTXBUF1, FENCE, QUERY, 0x01ac, 0x01b0.
  NV30_TRY(words(sink, kNv30Sub3d, m::DMA_NOTIFY,
                 {d.notify, d.vram, d.gart, d.vram, d.null_object, d.vram, d.vram, d.vram, d.gart, d.fence, d.query, d.null_object, d.null_object}));
  if (family.curie) {
    NV30_TRY(words(sink, kNv30Sub3d, m::DMA_COLOR2, {d.vram, d.vram}));
    NV30_TRY(one(sink, kNv30Sub3d, m::FP_REG_CONTROL, kCurieFpRegControl));
    NV30_TRY(words(sink, kNv30Sub3d, kCurieUnk1ea4, {0x00000010u, 0x01000100u, 0xff800006u}));
    NV30_TRY(one(sink, kNv30Sub3d, kCurieUnk1fc4, 0x06144321u));
    NV30_TRY(words(sink, kNv30Sub3d, kCurieUnk1fc8, {0xedcba987u, 0x0000006fu}));
    NV30_TRY(one(sink, kNv30Sub3d, kCurieUnk1fd0, 0x00171615u));
    NV30_TRY(one(sink, kNv30Sub3d, kCurieUnk1fd4, 0x001b1a19u));
    NV30_TRY(one(sink, kNv30Sub3d, kCurieUnk1ef8, 0x0020ffffu));
    NV30_TRY(one(sink, kNv30Sub3d, kCurieUnk1d64, 0x01d300d4u));
    return one(sink, kNv30Sub3d, m::MIPMAP_ROUNDING, m::MIPMAP_ROUNDING_MODE_DOWN);
  }
  NV30_TRY(one(sink, kNv30Sub3d, m::MIPMAP_ROUNDING, 0x00100000u));
  NV30_TRY(one(sink, kNv30Sub3d, kRankineUnk1d80, 3));
  NV30_TRY(one(sink, kNv30Sub3d, kRankineUnk1e98, 0));
  NV30_TRY(words(sink, kNv30Sub3d, kRankineUnk17e0, {0u, 0u, kFloatOne}));
  uint32_t block[16] = {};
  block[8] = 0x0000ffff;
  NV30_TRY(words(sink, kNv30Sub3d, m::UNK1F80(0), block));
  return one(sink, kNv30Sub3d, m::RC_ENABLE, 0);
}

// ---- render targets ----

Nv30Status nv30_set_render_targets(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30RenderTargets& rt, Nv30TargetOrigin* origin) {
  if (origin == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  if (rt.width == 0 || rt.height == 0 || rt.width > kNv30MaxSurfaceSize || rt.height > kNv30MaxSurfaceSize) [[unlikely]] return Nv30Status::BadArgument;
  if (rt.color_count > family.color_targets() || (rt.color_count == 0 && rt.zeta == Nv30ZetaFormat::None)) [[unlikely]] return Nv30Status::BadArgument;
  if (rt.samples != 1 && rt.samples != 2 && rt.samples != 4) [[unlikely]] return Nv30Status::BadArgument;
  if (rt.swizzled && (rt.samples != 1 || !nv30_power_of_two(rt.width) || !nv30_power_of_two(rt.height))) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t across = rt.samples == 1 ? 1 : 2;     // 2x and 4x store twice the width, 4x also twice the height
  const uint32_t bytes = nv30_color_format_bytes(rt.format);
  const uint32_t zeta_bytes = rt.zeta == Nv30ZetaFormat::Z16 ? 2 : 4;

  // The colour offsets: the first may sit off the 64-byte grid by whole pixels (the tiny-target workaround); every other must not.
  Nv30TargetOrigin shift;
  uint32_t color_offset[4] = {};
  for (uint32_t i = 0; i < rt.color_count; ++i) {
    const Nv30ColorSurface& c = rt.color[i];
    const uint32_t delta = c.offset & (kNv30PitchAlignment - 1);
    if (!rt.swizzled && (c.pitch == 0 || c.pitch % kNv30PitchAlignment != 0 || c.pitch > 0xffff || c.pitch < uint64_t{rt.width} * across * bytes)) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    if (delta != 0) {
      if (i != 0 || rt.color_count != 1 || rt.samples != 1 || delta % bytes != 0) [[unlikely]] return Nv30Status::BadArgument;
      shift.x = delta / bytes;
    }
    color_offset[i] = c.offset - delta;
  }
  if (rt.zeta != Nv30ZetaFormat::None) {
    if ((rt.depth.offset & (kNv30PitchAlignment - 1)) != 0 || shift.x != 0) [[unlikely]] return Nv30Status::BadArgument;
    if (!rt.swizzled && (rt.depth.pitch == 0 || rt.depth.pitch % kNv30PitchAlignment != 0 || rt.depth.pitch > 0xffff ||
                         rt.depth.pitch < uint64_t{rt.width} * across * zeta_bytes)) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
  }
  const uint32_t zeta_field = rt.zeta == Nv30ZetaFormat::Z16 ? m::RT_FORMAT_ZETA_Z16 : m::RT_FORMAT_ZETA_Z24S8;
  const uint32_t ms_field = rt.samples == 2 ? 0x3000u : rt.samples == 4 ? 0x4000u : 0u;
  const uint32_t format = nv30_color_format_code(rt.format) | zeta_field | ms_field |
                    (rt.swizzled ? m::RT_FORMAT_TYPE_SWIZZLED | nv30_log2_ceil(rt.width) << 16 | nv30_log2_ceil(rt.height) << 24
                                 : m::RT_FORMAT_TYPE_LINEAR);
  const uint32_t color_pitch = rt.color_count > 0 && !rt.swizzled ? rt.color[0].pitch : (rt.swizzled ? rt.width * bytes : kNv30PitchAlignment);
  const uint32_t depth_pitch = rt.zeta != Nv30ZetaFormat::None && !rt.swizzled ? rt.depth.pitch
                                                                               : (rt.swizzled ? rt.width * zeta_bytes : kNv30PitchAlignment);
  uint32_t enable = 0;
  for (uint32_t i = 0; i < rt.color_count; ++i) enable |= 1u << i;
  enable |= rt.color_count > 1 ? m::RT_ENABLE_MRT : 0u;

  NV30_TRY(one(sink, kNv30Sub3d, kRtPrepare, 0));
  // RT_HORIZ, RT_VERT, RT_FORMAT, COLOR0_PITCH, COLOR0_OFFSET, ZETA_OFFSET (0x0200-0x0214).
  const uint32_t pitch_word = family.curie ? color_pitch : (depth_pitch << 16 | color_pitch);
  NV30_TRY(words(sink, kNv30Sub3d, m::RT_HORIZ,
                 {rt.width << 16 | 0u, rt.height << 16 | 0u, format, pitch_word, color_offset[0], rt.zeta != Nv30ZetaFormat::None ? rt.depth.offset : 0u}));
  if (rt.color_count > 1) NV30_TRY(words(sink, kNv30Sub3d, m::COLOR1_OFFSET, {color_offset[1], rt.color[1].pitch}));
  if (family.curie) {
    NV30_TRY(one(sink, kNv30Sub3d, m::ZETA_PITCH, depth_pitch));
    if (rt.color_count > 2) {
      NV30_TRY(words(sink, kNv30Sub3d, m::COLOR2_PITCH,
                     {rt.color[2].pitch, rt.color_count > 3 ? rt.color[3].pitch : kNv30PitchAlignment, color_offset[2], rt.color_count > 3 ? color_offset[3] : 0u}));
    }
  }
  NV30_TRY(one(sink, kNv30Sub3d, m::RT_ENABLE, enable));
  NV30_TRY(one(sink, kNv30Sub3d, m::VIEWPORT_TX_ORIGIN, shift.y << 16 | shift.x));
  *origin = shift;
  return Nv30Status::Ok;
}

Nv30Status nv30_set_multisample(INv30MethodSink& sink, bool enable, bool alpha_to_coverage, bool alpha_to_one, uint16_t mask) {
  return one(sink, kNv30Sub3d, m::MULTISAMPLE_CONTROL,
             (enable ? m::MULTISAMPLE_CONTROL_ENABLE : 0u) | (alpha_to_coverage ? m::MULTISAMPLE_CONTROL_SAMPLE_ALPHA_TO_COVERAGE : 0u) |
                 (alpha_to_one ? m::MULTISAMPLE_CONTROL_SAMPLE_ALPHA_TO_ONE : 0u) | uint32_t{mask} << 16);
}

// ---- viewport, scissor, clipping ----

Nv30Status nv30_set_viewport(INv30MethodSink& sink, const Nv30Viewport& v) {
  if (v.width == 0 || v.height == 0 || uint32_t{v.x} + v.width > kNv30MaxSurfaceSize || uint32_t{v.y} + v.height > kNv30MaxSurfaceSize) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  NV30_TRY(words(sink, kNv30Sub3d, m::VIEWPORT_HORIZ, {uint32_t{v.width} << 16 | v.x, uint32_t{v.height} << 16 | v.y}));
  // VIEWPORT_TRANSLATE (0x0a20) and VIEWPORT_SCALE (0x0a30) are adjacent: one header of eight words.
  NV30_TRY(words(sink, kNv30Sub3d, m::VIEWPORT_TRANSLATE_X,
                 {v.translate[0], v.translate[1], v.translate[2], v.translate[3], v.scale[0], v.scale[1], v.scale[2], v.scale[3]}));
  return words(sink, kNv30Sub3d, m::DEPTH_RANGE_NEAR, {v.depth_near, v.depth_far});
}

Nv30Status nv30_set_scissor(INv30MethodSink& sink, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || x > kNv30MaxSurfaceSize || y > kNv30MaxSurfaceSize || width > kNv30MaxSurfaceSize - x ||
      height > kNv30MaxSurfaceSize - y) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return words(sink, kNv30Sub3d, m::SCISSOR_HORIZ, {width << 16 | x, height << 16 | y});
}

Nv30Status nv30_disable_scissor(INv30MethodSink& sink) { return words(sink, kNv30Sub3d, m::SCISSOR_HORIZ, {0x10000000u, 0x10000000u}); }

Nv30Status nv30_set_clip_planes(INv30MethodSink& sink, uint32_t planes) {
  if ((planes & ~0x3fu) != 0) [[unlikely]] return Nv30Status::BadArgument;
  uint32_t value = 0;
  for (uint32_t i = 0; i < 6; ++i) value |= ((planes >> i) & 1u) * (2u << (4 * i));
  return one(sink, kNv30Sub3d, m::VP_CLIP_PLANES_ENABLE, value);
}

// ---- vertex input ----

Nv30Status nv30_set_vertex_attributes(INv30MethodSink& sink, ArrayView<const Nv30VertexAttribute> attributes) {
  if (attributes.size() > kNv30VertexAttributes) [[unlikely]] return Nv30Status::BadArgument;
  uint32_t buffers[kNv30VertexAttributes] = {};
  uint32_t formats[kNv30VertexAttributes];
  for (uint32_t& f : formats) f = m::VTXFMT_TYPE_V32_FLOAT;   // unused: V32_FLOAT with 0 components
  for (uint32_t i = 0; i < attributes.size(); ++i) {
    const Nv30VertexAttribute& a = attributes[i];
    if (!a.enabled) continue;
    const uint32_t type = static_cast<uint32_t>(a.type);
    if (a.offset > m::VTXBUF_OFFSET__MASK || a.components == 0 || a.components > 4 || type == 6 || type > 7 ||
        (a.type == Nv30VertexType::B8G8R8A8Unorm && a.components != 4)) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    buffers[i] = a.offset | (a.gart ? m::VTXBUF_DMA1 : 0u);
    formats[i] = type | uint32_t{a.components} << 4 | uint32_t{a.stride} << 8;
  }
  NV30_TRY(words(sink, kNv30Sub3d, m::VTXBUF(0), buffers));
  return words(sink, kNv30Sub3d, m::VTXFMT(0), formats);
}

Nv30Status nv30_set_constant_attribute(INv30MethodSink& sink, uint32_t index, ArrayView<const uint32_t> values) {
  if (index >= kNv30VertexAttributes || values.empty() || values.size() > 4) [[unlikely]] return Nv30Status::BadArgument;
  uint32_t method = 0;
  switch (values.size()) {
    case 1: method = m::VTX_ATTR_1F(index); break;
    case 2: method = m::VTX_ATTR_2F(index); break;
    case 3: method = m::VTX_ATTR_3F(index); break;
    default: method = m::VTX_ATTR_4F(index); break;
  }
  return sink.method(kNv30Sub3d, method, values);
}

Nv30Status nv30_invalidate_vertex_cache(INv30MethodSink& sink) { return one(sink, kNv30Sub3d, kVertexCacheInvalidate, 0); }

// ---- draws ----

Nv30Status nv30_draw_arrays(INv30MethodSink& sink, Nv30Primitive primitive, uint32_t first, uint32_t count) {
  if (!valid_primitive(primitive) || count == 0 || first > kNv30MaxFirstVertex || count - 1 > kNv30MaxFirstVertex - first) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  NV30_TRY(begin(sink, primitive));
  NV30_TRY(emit_batches(sink, m::VB_VERTEX_BATCH, first, count));
  return end(sink);
}

Nv30Status nv30_draw_indexed(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive, const Nv30IndexBuffer& buffer,
                             uint32_t first, uint32_t count, int32_t base) {
  if (!family.index_buffers()) [[unlikely]] return Nv30Status::Unsupported;
  const uint32_t size = buffer.sixteen_bit ? 2 : 4;
  if (!valid_primitive(primitive) || count == 0 || buffer.offset % size != 0 || first > kNv30MaxFirstVertex ||
      count - 1 > kNv30MaxFirstVertex - first) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  NV30_TRY(element_base(sink, family, base));
  NV30_TRY(words(sink, kNv30Sub3d, m::IDXBUF_OFFSET,
                 {buffer.offset, (buffer.gart ? m::IDXBUF_FORMAT_DMA1 : 0u) | (buffer.sixteen_bit ? m::IDXBUF_FORMAT_TYPE_U16 : m::IDXBUF_FORMAT_TYPE_U32)}));
  NV30_TRY(begin(sink, primitive));
  NV30_TRY(emit_batches(sink, m::VB_INDEX_BATCH, first, count));
  return end(sink);
}

Nv30Status nv30_draw_inline_u16(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive, ArrayView<const uint16_t> indices,
                                int32_t base) {
  if (!valid_primitive(primitive) || indices.empty()) [[unlikely]] return Nv30Status::BadArgument;
  if (!family.curie && base != 0) [[unlikely]] return Nv30Status::Unsupported;
  if (family.curie) NV30_TRY(element_base(sink, family, base));
  NV30_TRY(begin(sink, primitive));
  uint64_t at = 0;
  if (indices.size() % 2 != 0) {
    NV30_TRY(one(sink, kNv30Sub3d, m::VB_ELEMENT_U32, indices[0]));
    at = 1;
  }
  uint32_t buffer[kBatchWords];
  while (at < indices.size()) {
    uint32_t used = 0;
    for (; used < kBatchWords && at < indices.size(); ++used, at += 2) buffer[used] = uint32_t{indices[at + 1]} << 16 | indices[at];
    NV30_TRY(sink.method_repeat(kNv30Sub3d, m::VB_ELEMENT_U16, ArrayView<const uint32_t>(buffer, used)));
  }
  return end(sink);
}

Nv30Status nv30_draw_inline_u32(INv30MethodSink& sink, const Nv30RenderFamily& family, Nv30Primitive primitive, ArrayView<const uint32_t> indices,
                                int32_t base) {
  if (!valid_primitive(primitive) || indices.empty()) [[unlikely]] return Nv30Status::BadArgument;
  if (!family.curie && base != 0) [[unlikely]] return Nv30Status::Unsupported;
  if (family.curie) NV30_TRY(element_base(sink, family, base));
  NV30_TRY(begin(sink, primitive));
  for (uint64_t at = 0; at < indices.size(); at += kBatchWords) {
    const uint64_t left = indices.size() - at;
    NV30_TRY(sink.method_repeat(kNv30Sub3d, m::VB_ELEMENT_U32, indices.subview(at, left < kBatchWords ? left : kBatchWords)));
  }
  return end(sink);
}

Nv30Status nv30_set_primitive_restart(INv30MethodSink& sink, const Nv30RenderFamily& family, bool enable, uint32_t index) {
  if (!family.curie) [[unlikely]] return Nv30Status::Unsupported;
  // PRIMITIVE_RESTART_ENABLE (0x1dac) and INDEX (0x1db0) are adjacent.
  return words(sink, kNv30Sub3d, m::PRIMITIVE_RESTART_ENABLE, {enable ? 1u : 0u, index});
}

// ---- clears ----

Nv30Status nv30_clear(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t depth_stencil, uint32_t color, uint32_t buffers) {
  if (buffers == 0 || (buffers & ~0xf3u) != 0) [[unlikely]] return Nv30Status::BadArgument;
  // CLEAR_DEPTH_VALUE, CLEAR_COLOR_VALUE, CLEAR_BUFFERS (0x1d8c-0x1d94). Rankine: twice, because one clear sometimes has no effect.
  NV30_TRY(words(sink, kNv30Sub3d, m::CLEAR_DEPTH_VALUE, {depth_stencil, color, buffers}));
  if (!family.curie) return words(sink, kNv30Sub3d, m::CLEAR_DEPTH_VALUE, {depth_stencil, color, buffers});
  return Nv30Status::Ok;
}

// ---- programs ----

Nv30Status nv30_upload_vertex_program(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t first_slot, ArrayView<const uint32_t> code) {
  const uint64_t instructions = code.size() / 4;
  if (code.empty() || code.size() % 4 != 0 || first_slot >= family.vp_slots() || instructions > family.vp_slots() - first_slot) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  for (uint64_t at = 0; at < code.size(); at += kInstructionWords) {
    NV30_TRY(one(sink, kNv30Sub3d, m::VP_UPLOAD_FROM_ID, first_slot + static_cast<uint32_t>(at / 4)));
    NV30_TRY(sink.method(kNv30Sub3d, m::VP_UPLOAD_INST(0), code.subview(at, kInstructionWords)));
  }
  return Nv30Status::Ok;
}

Nv30Status nv30_upload_vertex_constants(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t first, ArrayView<const uint32_t> values) {
  const uint64_t constants = values.size() / 4;
  if (values.empty() || values.size() % 4 != 0 || first >= family.vp_constants() || constants > family.vp_constants() - first) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  for (uint64_t at = 0; at < values.size(); at += kMethodWords) {
    const uint64_t left = values.size() - at;
    NV30_TRY(one(sink, kNv30Sub3d, m::VP_UPLOAD_CONST_ID, first + static_cast<uint32_t>(at / 4)));
    NV30_TRY(sink.method(kNv30Sub3d, m::VP_UPLOAD_CONST(0), values.subview(at, left < kMethodWords ? left : kMethodWords)));
  }
  return Nv30Status::Ok;
}

Nv30Status nv30_bind_vertex_program(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30VertexProgramBind& bind) {
  if (bind.start_slot >= family.vp_slots()) [[unlikely]] return Nv30Status::BadArgument;
  NV30_TRY(one(sink, kNv30Sub3d, m::VP_START_FROM_ID, bind.start_slot));
  if (!family.curie) return Nv30Status::Ok;
  return words(sink, kNv30Sub3d, m::VP_ATTRIB_EN, {bind.attrib_en, bind.result_en});
}

Nv30Status nv30_set_engine(INv30MethodSink& sink, uint32_t engine) {
  if (engine == 0 || (engine & ~0x117u) != 0) [[unlikely]] return Nv30Status::BadArgument;   // bits 0-2 named, 4 and 8 as Mesa sends them
  return one(sink, kNv30Sub3d, m::ENGINE, engine);
}

Nv30Status nv30_bind_fragment_program(INv30MethodSink& sink, const Nv30RenderFamily& family, const Nv30FragmentProgramBind& bind) {
  if ((bind.offset & 3u) != 0) [[unlikely]] return Nv30Status::BadArgument;
  if (!family.curie && (bind.tex_units & ~0xffu) != 0) [[unlikely]] return Nv30Status::BadArgument;
  NV30_TRY(one(sink, kNv30Sub3d, m::FP_ACTIVE_PROGRAM, bind.offset | (bind.dma1 ? 2u : 1u)));
  NV30_TRY(one(sink, kNv30Sub3d, m::FP_CONTROL, bind.control));
  if (family.curie) return one(sink, kNv30Sub3d, m::UNK0B40(0), 0);
  NV30_TRY(one(sink, kNv30Sub3d, m::FP_REG_CONTROL, kRankineFpRegControl));
  return one(sink, kNv30Sub3d, m::TEX_UNITS_ENABLE, bind.tex_units);
}

// ---- textures ----

Nv30Status nv30_set_texture(INv30MethodSink& sink, const Nv30RenderFamily& family, uint32_t unit, const Nv30TextureWords& w) {
  if (unit >= family.texture_units()) [[unlikely]] return Nv30Status::BadArgument;
  NV30_TRY(words(sink, kNv30Sub3d, m::TEX_OFFSET(unit), {w.offset, w.format, w.wrap, w.enable, w.swizzle, w.filter, w.npot_size, w.border}));
  if (family.curie) return one(sink, kNv30Sub3d, m::TEX_SIZE1(unit), w.size1);
  return Nv30Status::Ok;
}

Nv30Status nv30_disable_texture(INv30MethodSink& sink, uint32_t unit) {
  if (unit >= 8) [[unlikely]] return Nv30Status::BadArgument;
  return one(sink, kNv30Sub3d, m::TEX_ENABLE(unit), 0);
}

Nv30Status nv30_flush_texture_cache(INv30MethodSink& sink, const Nv30RenderFamily& family) {
  if (!family.curie) return Nv30Status::Ok;
  NV30_TRY(one(sink, kNv30Sub3d, m::TEX_CACHE_CTL, 2));
  NV30_TRY(one(sink, kNv30Sub3d, m::TEX_CACHE_CTL, 1));
  const uint32_t zeros[] = {0, 0, 0};
  return sink.method_repeat(kNv30Sub3d, kTexCacheUnk1718, ArrayView<const uint32_t>(zeros));
}

// ---- queries, conditional rendering, fences ----

Nv30Status nv30_query_reset(INv30MethodSink& sink, uint32_t type) {
  if (type < 1 || type > 5) [[unlikely]] return Nv30Status::BadArgument;
  return one(sink, kNv30Sub3d, m::QUERY_RESET, type);
}

Nv30Status nv30_query_enable(INv30MethodSink& sink, bool enable) { return one(sink, kNv30Sub3d, m::QUERY_ENABLE, enable ? 1u : 0u); }

Nv30Status nv30_query_get(INv30MethodSink& sink, uint32_t type, uint32_t offset) {
  if (type < 1 || type > 5 || (offset % kNv30ReportBytes) != 0 || offset > m::QUERY_GET_OFFSET__MASK) [[unlikely]] return Nv30Status::BadArgument;
  if (type >= 2) NV30_TRY(one(sink, kNv30Sub3d, kQueryZcullEnable, 1));
  return one(sink, kNv30Sub3d, m::QUERY_GET, type << 24 | offset);
}

bool nv30_read_report(ConstByteView report, Nv30Report* out) {
  if (out == nullptr || report.size() < kNv30ReportBytes) [[unlikely]] return false;
  auto word = [&](uint32_t at) {
    return uint32_t{report[at]} | uint32_t{report[at + 1]} << 8 | uint32_t{report[at + 2]} << 16 | uint32_t{report[at + 3]} << 24;
  };
  out->timestamp = uint64_t{word(4)} << 32 | word(0);
  out->value = word(8);
  out->done = (word(12) >> 24) == 0;
  return true;
}

Nv30Status nv30_conditional_render(INv30MethodSink& sink, bool enable, uint32_t report_offset, bool wait) {
  if (!enable) return one(sink, kNv30Sub3d, kConditional, kConditionalOff);
  if ((report_offset % kNv30ReportBytes) != 0 || report_offset > 0x00ffffffu) [[unlikely]] return Nv30Status::BadArgument;
  if (wait) NV30_TRY(one(sink, kNv30Sub3d, kConditionalWait, 0));
  return one(sink, kNv30Sub3d, kConditional, kConditionalOn | report_offset);
}

Nv30Status nv30_3d_fence(INv30MethodSink& sink, uint32_t value) { return words(sink, kNv30Sub3d, m::FENCE_OFFSET, {0u, value}); }

// ---- 2D: SIFM ----

Nv30Status nv30_sifm_blit(INv30MethodSink& sink, const Nv30ObjectHandles& objects, const Nv30SifmBlit& b) {
  const uint32_t bytes = nv30_sifm_format_bytes(b.format);
  if (bytes == 0 || b.source_handle == 0 || objects.swizzled == 0 || objects.surface2d == 0) [[unlikely]] return Nv30Status::BadArgument;
  if (b.source_width < 2 || b.source_width > 1024 || b.source_height < 2 || b.source_height > 1024) [[unlikely]] return Nv30Status::BadArgument;
  if (b.source_pitch == 0 || b.source_pitch > 0xffff || b.source_pitch < b.source_width * bytes) [[unlikely]] return Nv30Status::BadArgument;
  if (b.source_x > 0xfff0 || b.source_y > 0xfff0) [[unlikely]] return Nv30Status::BadArgument;   // 12.4: 12 integer bits
  if ((b.dest_offset & (kNv30PitchAlignment - 1)) != 0 || b.dest_width == 0 || b.dest_height == 0 || b.dest_width > 2048 ||
      b.dest_height > 2048) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (b.out_width == 0 || b.out_height == 0 || b.out_x >= b.dest_width || b.out_y >= b.dest_height || b.out_width > b.dest_width - b.out_x ||
      b.out_height > b.dest_height - b.out_y) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t surface_format = nv30_sifm_surface_format(b.format);
  if (b.dest_swizzled) {
    if (!nv30_power_of_two(b.dest_width) || !nv30_power_of_two(b.dest_height)) [[unlikely]] return Nv30Status::BadArgument;
    NV30_TRY(words(sink, kNv30SubSwizzled, t::SURFACE_SWZ_FORMAT,
                   {surface_format | nv30_log2_ceil(b.dest_width) << 16 | nv30_log2_ceil(b.dest_height) << 24, b.dest_offset}));
    NV30_TRY(one(sink, kNv30SubSifm, t::SIFM_SURFACE, objects.swizzled));
  } else {
    if (b.dest_pitch == 0 || b.dest_pitch % kNv30PitchAlignment != 0 || b.dest_pitch > 0xffff || b.dest_pitch < b.dest_width * bytes) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    // FORMAT, PITCH (source in 15:0, destination 31:16), OFFSET_SOURCE, OFFSET_DESTIN.
    NV30_TRY(words(sink, kNv30SubSurface2d, t::SURFACE_2D_FORMAT, {surface_format, b.dest_pitch << 16 | b.dest_pitch, b.dest_offset, b.dest_offset}));
    NV30_TRY(one(sink, kNv30SubSifm, t::SIFM_SURFACE, objects.surface2d));
  }
  NV30_TRY(one(sink, kNv30SubSifm, t::SIFM_DMA_IMAGE, b.source_handle));
  // du/dx and dv/dy in 12.20 fixed point: source size over output size.
  const uint32_t du_dx = static_cast<uint32_t>((uint64_t{b.source_width} << 20) / b.out_width);
  const uint32_t dv_dy = static_cast<uint32_t>((uint64_t{b.source_height} << 20) / b.out_height);
  // COLOR_FORMAT, OPERATION, CLIP_POINT, CLIP_SIZE, OUT_POINT, OUT_SIZE, DU_DX, DV_DY (0x0300-0x031c).
  const uint32_t point = b.out_y << 16 | b.out_x, size = b.out_height << 16 | b.out_width;
  NV30_TRY(words(sink, kNv30SubSifm, t::SIFM_COLOR_FORMAT,
                 {static_cast<uint32_t>(b.format), t::SIFM_OPERATION_SRCCOPY, point, size, point, size, du_dx, dv_dy}));
  const uint32_t width = (b.source_width + 1) & ~1u, height = (b.source_height + 1) & ~1u;
  const uint32_t filter = b.bilinear ? (t::SIFM_FORMAT_ORIGIN_CORNER | t::SIFM_FORMAT_FILTER_BILINEAR)
                                     : (t::SIFM_FORMAT_ORIGIN_CENTER | t::SIFM_FORMAT_FILTER_POINT_SAMPLE);
  // SIZE, FORMAT, OFFSET, POINT (0x0400-0x040c); POINT is y << 20 | x << 4 for 12.4 inputs already scaled by 16.
  return words(sink, kNv30SubSifm, t::SIFM_SIZE, {height << 16 | width, b.source_pitch | filter, b.source_offset, b.source_y << 16 | b.source_x});
}

}  // namespace hardware::nv_nv30
